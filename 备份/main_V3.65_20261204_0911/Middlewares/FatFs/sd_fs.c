/*
*********************************************************************************************************
*    函 数 名: TF 卡在线检测与 FatFs 挂载管理
*    功能说明: sd_fs.c
*    形    参: V1.3
*    返 回 值: CD(PA15) 去抖检测插拔，自动识别/挂载/卸载 TF 卡，并缓存卡与文件系统信息供 Web 显示
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-11-27   zb/zh    新建；CD(PA15) 去抖检测插拔并自动重挂载，信息由 sd_task 周期刷新
*        V1.1    2026-11-27   zb/zh    sd_fs_init() 增加 SDIO 硬件初始化(bsp_InitSDIO)，未插卡时也把
*                                      外设与 CD 检测脚配置好，再读 CD 决定是否识别卡与挂载 FatFs
*        V1.2    2026-12-01   zb/zh    新增 sd_fs_lock()/sd_fs_unlock()(递归互斥)，sd_fs_poll 持锁执行，
*                                      避免拍照写卡、上传读卡与后台刷新并发访问同一 FATFS
*        V1.3    2026-12-02   zb/zh    修复网页拍照后 queue.c:1503 断言卡死的受害点：FATFS 的扇区窗口 win[] 是
*                                      结构体最后一个成员，驱动单扇区读越界会写进它后面的内存(此前紧跟的
*                                      s_fs_mutex 被卡数据覆盖)。现把工作区与 128 字节护栏放进同一个结构体，
*                                      sd_fs_poll 每轮检查护栏，仍有越界会打印 [SDFS] win overrun
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/

#include <string.h>
#include "sd_fs.h"
#include "main.h"
#include "bsp_sdio.h"
#include "Driver/inc/sdcard.h"

/* CD 去抖次数：poll 周期 500ms，连续 3 次一致(约 1.5s)才确认插拔 */
#define SD_FS_CD_DEBOUNCE_CNT       3u
/* 识别/挂载失败后的重试间隔 */
#define SD_FS_RETRY_MS              5000u
/* 容量与剩余空间刷新间隔 */
#define SD_FS_INFO_MS               3000u
/* 根目录项数刷新间隔 */
#define SD_FS_DIR_MS                10000u
/* 连续读错误达到该次数判定卡掉线 */
#define SD_FS_IO_ERR_MAX            3u
/* 根目录项数统计上限，防止超长目录耗时 */
#define SD_FS_DIR_ITEM_MAX          999u

/* 逻辑盘号 0 对应 diskio.c 中的物理盘 0(TF 卡) */
#define SD_FS_DRIVE                 "0:"
#define SD_FS_ROOT                  "0:/"

/* 共享文件系统工作区，demo_fatfs 通过 sd_fs_get_fatfs() 复用，避免同一盘挂两个对象。
   FatFs R0.16 的 FATFS 把扇区窗口 win[512] 放在结构体最后，底层单扇区读一旦越界，写到的就是它
   后面的内存：V3.43 及之前那里正好是 s_fs_mutex，被卡数据覆盖后取锁触发 queue.c:1503 断言。
   现在工作区与护栏放在同一个结构体里，越界只会踩到护栏，并由 sd_fs_win_guard_check() 报告 */
#define SD_FS_WIN_GUARD_WORDS       32U             /* 护栏字数：SDIO FIFO 32 个字全部越界也放得下 */
#define SD_FS_WIN_GUARD_INIT        0x5AA5F00FU     /* 护栏初值(不在扇区数据里出现的固定值) */
static struct
{
    FATFS    fs;
    uint32_t win_guard[SD_FS_WIN_GUARD_WORDS];
} s_fs_space;
static SemaphoreHandle_t s_fs_mutex = NULL;   /* FatFs 访问锁(递归) */
/* 当前状态缓存 */
static sd_fs_info_t s_info;
/* CD 去抖状态 */
static uint8_t s_cd_raw = 0;
static uint8_t s_cd_stable = 0;
static uint8_t s_cd_cnt = 0;
/* 各定时器基准 */
static uint32_t s_retry_tick = 0;
static uint32_t s_info_tick = 0;
static uint32_t s_dir_tick = 0;
/* 后台刷新暂停标志：调试菜单独占访问时置 1 */
static uint8_t s_suspended = 0;
/* 初始化标志 */
static uint8_t s_inited = 0;

/* 仅允许本文件内调用的函数声明 */
static void sd_fs_try_mount(void);
static void sd_fs_read_card_info(void);
static void sd_fs_refresh_free(void);
static void sd_fs_count_dir(void);
static void sd_fs_win_guard_check(void);

/*
*********************************************************************************************************
*    函 数 名: sd_fs_init
*    功能说明: 上电初始化：SDIO 硬件(含 CD 脚)初始化 -> 读 CD 判断插卡 -> 识别 SD 卡 -> 挂载 FatFs
*    形    参: 无
*    返 回 值: 无
*    说    明: 不阻塞、不进入菜单；未插卡时只完成 SDIO 外设初始化，插卡后由 sd_fs_poll 自动识别
*********************************************************************************************************
*/
void sd_fs_init(void)
{
    uint32_t i;

    memset(&s_info, 0, sizeof(s_info));
    for(i = 0U; i < SD_FS_WIN_GUARD_WORDS; i++) {
        s_fs_space.win_guard[i] = SD_FS_WIN_GUARD_INIT;
    }

    /* 1. SD 卡硬件初始化：SDIO 引脚/时钟/外设复位 + CD 检测脚(PA15)配置为输入上拉。
          未插卡时也执行，保证外设与检测脚状态确定 */
    bsp_InitSDIO();

    /* 2. 读 CD 判断是否插卡，并以当前电平作为去抖基准 */
    s_cd_raw = (0u != bsp_SDIO_CardInserted()) ? 1u : 0u;
    s_cd_stable = s_cd_raw;
    s_cd_cnt = SD_FS_CD_DEBOUNCE_CNT;
    s_info.cd_inserted = s_cd_stable;
    s_inited = 1u;

    s_retry_tick = HAL_GetTick();
    s_info_tick = s_retry_tick;
    s_dir_tick = s_retry_tick;

    printf("[SDFS] SDIO init done, CD(PA15)=%u, card %s\r\n",
           (unsigned int)s_cd_stable, s_cd_stable ? "inserted" : "not inserted");

    if(0u == s_cd_stable) {
        printf("[SDFS] no card, FatFs not mounted (wait for insert)\r\n");
        return;    /* 未插卡，等 sd_fs_poll 检测到插入后再识别 */
    }

    /* 3. 卡识别 + 4. FatFs 挂载(内部依次调用 sd_card_init_all / f_mount / 卷校验) */
    sd_fs_try_mount();
    sd_fs_win_guard_check();
}

/*
*********************************************************************************************************
*    函 数 名: sd_fs_win_guard_check
*    功能说明: 检查扇区窗口后面的护栏，发现被改写说明底层读仍在越界(现在只踩到护栏，不再波及其它变量)
*    形    参: 无
*    返 回 值: 无
*    说    明: 打印一次后重新布防，每轮 sd_fs_poll 调用
*********************************************************************************************************
*/
static void sd_fs_win_guard_check(void)
{
    uint32_t i;

    for(i = 0u; i < SD_FS_WIN_GUARD_WORDS; i++) {
        if(s_fs_space.win_guard[i] != SD_FS_WIN_GUARD_INIT) {
            printf("[SDFS] win overrun at word %u: %08X (driver still overruns sector window)\r\n",
                   (unsigned int)i, (unsigned int)s_fs_space.win_guard[i]);
            for(; i < SD_FS_WIN_GUARD_WORDS; i++) {
                s_fs_space.win_guard[i] = SD_FS_WIN_GUARD_INIT;
            }
            return;
        }
    }
}

/*
*********************************************************************************************************
*    函 数 名: sd_fs_poll
*    功能说明: 周期调用(建议 500ms)：CD 去抖、插拔处理、挂载重试、信息刷新
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
static void sd_fs_poll_once(void)
{
    uint32_t now;
    uint8_t raw;

    if(0u == s_inited) {
        return;
    }

    now = HAL_GetTick();
    raw = (0u != bsp_SDIO_CardInserted()) ? 1u : 0u;

    /* CD 电平变化则重新计数，连续稳定达到阈值才认为状态真的变了 */
    if(raw != s_cd_raw) {
        s_cd_raw = raw;
        s_cd_cnt = 0u;
    } else if(s_cd_cnt < SD_FS_CD_DEBOUNCE_CNT) {
        s_cd_cnt++;
    }

    if((s_cd_cnt >= SD_FS_CD_DEBOUNCE_CNT) && (s_cd_stable != s_cd_raw)) {
        s_cd_stable = s_cd_raw;
        s_info.cd_inserted = s_cd_stable;
        printf("[SDFS] card %s detected\r\n", s_cd_stable ? "inserted" : "removed");

        if(0u == s_cd_stable) {
            /* 拔卡：立即卸载，清掉卡信息，避免后续访问超时 */
            sd_fs_unmount();
            s_retry_tick = now;
            printf("[SDFS] volume unmounted\r\n");
        } else {
            /* 插卡：立刻尝试识别 */
            s_retry_tick = now - SD_FS_RETRY_MS;
        }
    }

    if((0u == s_cd_stable) || (0u != s_suspended)) {
        return;
    }

    if(0u == s_info.mounted) {
        /* 未挂载：按间隔重试识别(卡接触不良或初次识别失败) */
        if((now - s_retry_tick) >= SD_FS_RETRY_MS) {
            s_retry_tick = now;
            sd_fs_try_mount();
            if(0u != s_info.mounted) {
                s_info_tick = now;
                s_dir_tick = now;
            }
        }
        return;
    }

    if((now - s_info_tick) >= SD_FS_INFO_MS) {
        s_info_tick = now;
        sd_fs_refresh_free();
    }

    if((now - s_dir_tick) >= SD_FS_DIR_MS) {
        s_dir_tick = now;
        sd_fs_count_dir();
    }
}

/*
*********************************************************************************************************
*    函 数 名: sd_fs_lock
*    功能说明: 取 FatFs 访问锁(递归互斥)，避免拍照写卡与后台刷新并发访问同一 FATFS 对象
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void sd_fs_lock(void)
{
    taskENTER_CRITICAL();
    if(s_fs_mutex == NULL) {
        s_fs_mutex = xSemaphoreCreateRecursiveMutex();
    }
    taskEXIT_CRITICAL();

    if(s_fs_mutex != NULL) {
        (void)xSemaphoreTakeRecursive(s_fs_mutex, portMAX_DELAY);
    }
}

/*
*********************************************************************************************************
*    函 数 名: sd_fs_unlock
*    功能说明: 释放 FatFs 访问锁
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void sd_fs_unlock(void)
{
    if(s_fs_mutex != NULL) {
        (void)xSemaphoreGiveRecursive(s_fs_mutex);
    }
}

/*
*********************************************************************************************************
*    函 数 名: sd_fs_poll
*    功能说明: 周期调用(建议 500ms)：先检查扇区窗口护栏，再持锁执行后台刷新，与拍照/上传的文件访问互斥
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void sd_fs_poll(void)
{
    sd_fs_win_guard_check();
    sd_fs_lock();
    sd_fs_poll_once();
    sd_fs_unlock();
}

/*
*********************************************************************************************************
*    函 数 名: sd_fs_try_mount
*    功能说明: 识别卡并挂载逻辑盘 0，成功后才读取卡与文件系统信息
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
static void sd_fs_try_mount(void)
{
    sd_error_enum status;
    FRESULT res;
    DIR dir;

    s_info.card_ready = 0u;
    s_info.mounted = 0u;

    status = sd_card_init_all();
    s_info.init_err = (uint16_t)status;
    if(SD_OK != status) {
        printf("[SDFS] card init failed, err=%d\r\n", (int)status);
        return;
    }
    s_info.card_ready = 1u;

    res = f_mount(&s_fs_space.fs, SD_FS_DRIVE, 1);
    if(FR_OK != res) {
        printf("[SDFS] f_mount failed, res=%d\r\n", (int)res);
        return;
    }

    /* f_mount 不校验 BPB，打开根目录才能确认卷上有 FAT 文件系统 */
    res = f_opendir(&dir, SD_FS_ROOT);
    if(FR_OK != res) {
        printf("[SDFS] no FAT volume, res=%d\r\n", (int)res);
        f_mount(NULL, SD_FS_DRIVE, 0);
        return;
    }
    f_closedir(&dir);

    s_info.mounted = 1u;
    s_info.mount_cnt++;
    s_info.io_err = 0u;

    sd_fs_read_card_info();
    sd_fs_refresh_free();
    sd_fs_count_dir();

    printf("[SDFS] mounted: %s, %u MB, free %u MB\r\n",
           sd_fs_type_str(s_info.fs_type),
           (unsigned int)(s_info.total_kb / 1024u),
           (unsigned int)(s_info.free_kb / 1024u));
}

/*
*********************************************************************************************************
*    函 数 名: sd_fs_read_card_info
*    功能说明: 从 g_sd_card_info 读取卡类型、容量、RCA、CID 等基本信息
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
static void sd_fs_read_card_info(void)
{
    uint8_t pnm[5];
    uint8_t i;

    s_info.card_type = (uint8_t)g_sd_card_info.card_type;
    s_info.rca = g_sd_card_info.card_rca;
    s_info.mid = g_sd_card_info.card_cid.mid;
    s_info.psn = g_sd_card_info.card_cid.psn;
    s_info.capacity_kb = sd_card_capacity_get();

    /* 产品名 PNM 为 5 个 ASCII 字符，非可打印字符用空格替代 */
    pnm[0] = (uint8_t)(g_sd_card_info.card_cid.pnm0 >> 24);
    pnm[1] = (uint8_t)(g_sd_card_info.card_cid.pnm0 >> 16);
    pnm[2] = (uint8_t)(g_sd_card_info.card_cid.pnm0 >> 8);
    pnm[3] = (uint8_t)(g_sd_card_info.card_cid.pnm0);
    pnm[4] = (uint8_t)(g_sd_card_info.card_cid.pnm1);

    for(i = 0u; i < 5u; i++) {
        s_info.pnm[i] = ((pnm[i] >= 0x20u) && (pnm[i] <= 0x7Eu)) ? (char)pnm[i] : ' ';
    }
    s_info.pnm[5] = '\0';
}

/*
*********************************************************************************************************
*    函 数 名: sd_fs_refresh_free
*    功能说明: 通过 f_getfree 刷新文件系统类型、簇大小、总/剩余空间
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
static void sd_fs_refresh_free(void)
{
    FATFS *pfs = NULL;
    DWORD free_clust = 0;
    FRESULT res;

    res = f_getfree(SD_FS_DRIVE, &free_clust, &pfs);
    if((FR_OK != res) || (NULL == pfs)) {
        /* 读失败可能是卡被拔出或接触不良，连续出错则卸载 */
        if(s_info.io_err < 0xFFFFu) {
            s_info.io_err++;
        }
        if(s_info.io_err >= SD_FS_IO_ERR_MAX) {
            printf("[SDFS] io error %u times, unmount\r\n", (unsigned int)s_info.io_err);
            sd_fs_unmount();
        }
        return;
    }

    s_info.io_err = 0u;
    s_info.fs_type = pfs->fs_type;
    s_info.cluster_kb = (uint32_t)pfs->csize / 2u;
    s_info.total_kb = (uint32_t)(pfs->n_fatent - 2u) * s_info.cluster_kb;
    s_info.free_kb = (uint32_t)free_clust * s_info.cluster_kb;
    s_info.used_kb = (s_info.total_kb > s_info.free_kb) ? (s_info.total_kb - s_info.free_kb) : 0u;
}

/*
*********************************************************************************************************
*    函 数 名: sd_fs_count_dir
*    功能说明: 统计根目录下文件与目录的总项数（受 SD_FS_DIR_ITEM_MAX 限制）
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
static void sd_fs_count_dir(void)
{
    DIR dir;
    FILINFO fno;
    FRESULT res;
    uint16_t count = 0u;

    res = f_opendir(&dir, SD_FS_ROOT);
    if(FR_OK != res) {
        return;
    }

    while(1) {
        res = f_readdir(&dir, &fno);
        if((FR_OK != res) || (0u == fno.fname[0])) {
            break;
        }
        count++;
        if(count >= SD_FS_DIR_ITEM_MAX) {
            break;
        }
    }
    f_closedir(&dir);

    s_info.item_count = count;
}

/*
*********************************************************************************************************
*    函 数 名: sd_fs_mount
*    功能说明: 挂载逻辑盘 0（已挂载则直接返回成功）
*    形    参: 无
*    返 回 值: FR_OK 成功，其它为错误码
*********************************************************************************************************
*/
FRESULT sd_fs_mount(void)
{
    if(0u != s_info.mounted) {
        return FR_OK;
    }

    if(0u == s_cd_stable) {
        return FR_NOT_READY;
    }

    sd_fs_try_mount();
    return (0u != s_info.mounted) ? FR_OK : FR_DISK_ERR;
}

/*
*********************************************************************************************************
*    函 数 名: sd_fs_unmount
*    功能说明: 卸载逻辑盘 0 并清掉卡相关的缓存信息（保留 CD 状态）
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void sd_fs_unmount(void)
{
    uint8_t cd = s_info.cd_inserted;

    if(0u != s_info.mounted) {
        f_mount(NULL, SD_FS_DRIVE, 0);
    }

    memset(&s_info, 0, sizeof(s_info));
    s_info.cd_inserted = cd;
    s_info.init_err = 0u;

    /* 这里不断电：格式化/调试场景卸载后会立刻重新访问，保持上电由下次 try_mount 统一处理 */
}

/*
*********************************************************************************************************
*    函 数 名: sd_fs_is_mounted
*    功能说明: 查询当前是否已挂载
*    形    参: 无
*    返 回 值: 1=已挂载，0=未挂载
*********************************************************************************************************
*/
uint8_t sd_fs_is_mounted(void)
{
    return s_info.mounted;
}

/*
*********************************************************************************************************
*    函 数 名: sd_fs_get_fatfs
*    功能说明: 取共享的 FATFS 工作区
*    形    参: 无
*    返 回 值: FATFS 对象指针
*********************************************************************************************************
*/
FATFS *sd_fs_get_fatfs(void)
{
    return &s_fs_space.fs;
}

/*
*********************************************************************************************************
*    函 数 名: sd_fs_get_info
*    功能说明: 拷贝一份状态信息（整体拷贝，避免调用者持有内部缓冲）
*    形    参: info - 输出缓冲
*    返 回 值: 无
*********************************************************************************************************
*/
void sd_fs_get_info(sd_fs_info_t *info)
{
    if(NULL == info) {
        return;
    }
    memcpy(info, &s_info, sizeof(sd_fs_info_t));
}

/*
*********************************************************************************************************
*    函 数 名: sd_fs_suspend / sd_fs_resume
*    功能说明: 暂停/恢复后台刷新，调试菜单独占 FATFS 时使用
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void sd_fs_suspend(void)
{
    s_suspended = 1u;
}

void sd_fs_resume(void)
{
    s_suspended = 0u;
    s_info_tick = HAL_GetTick();
    s_dir_tick = s_info_tick;
}

/*
*********************************************************************************************************
*    函 数 名: sd_fs_card_type_str
*    功能说明: 卡类型转字符串
*    形    参: type - sd_fs_info_t.card_type
*    返 回 值: 类型名称
*********************************************************************************************************
*/
const char *sd_fs_card_type_str(uint8_t type)
{
    switch(type) {
    case SDIO_STD_CAPACITY_SD_CARD_V1_1:
        return "SDSC V1.1";
    case SDIO_STD_CAPACITY_SD_CARD_V2_0:
        return "SDSC V2.0";
    case SDIO_HIGH_CAPACITY_SD_CARD:
        return "SDHC/SDXC";
    case SDIO_SECURE_DIGITAL_IO_CARD:
        return "SDIO";
    case SDIO_SECURE_DIGITAL_IO_COMBO_CARD:
        return "SDIO combo";
    case SDIO_MULTIMEDIA_CARD:
        return "MMC";
    case SDIO_HIGH_CAPACITY_MULTIMEDIA_CARD:
        return "MMC HC";
    case SDIO_HIGH_SPEED_MULTIMEDIA_CARD:
        return "MMC HS";
    default:
        return "unknown";
    }
}

/*
*********************************************************************************************************
*    函 数 名: sd_fs_type_str
*    功能说明: 文件系统类型转字符串
*    形    参: fs_type - sd_fs_info_t.fs_type
*    返 回 值: 类型名称
*********************************************************************************************************
*/
const char *sd_fs_type_str(uint8_t fs_type)
{
    switch(fs_type) {
    case FS_FAT12:
        return "FAT12";
    case FS_FAT16:
        return "FAT16";
    case FS_FAT32:
        return "FAT32";
    case FS_EXFAT:
        return "exFAT";
    default:
        return "unknown";
    }
}

/******************************************  (END OF FILE)  **********************************************/
