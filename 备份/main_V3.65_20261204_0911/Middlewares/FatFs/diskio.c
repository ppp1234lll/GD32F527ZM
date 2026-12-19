/*
*********************************************************************************************************
*    函 数 名: FatFs 底层磁盘 I/O 接口(对接 SDIO TF 卡)
*    功能说明: diskio.c
*    形    参: V1.0
*    返 回 值: 为 FatFs 提供 disk_initialize/disk_status/disk_read/disk_write/disk_ioctl 与 get_fattime()
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-11-26   zb/zh    新建；物理盘 0 映射 TF 卡，读写走 sdcard.c 的
*                                      sd_read_sectors/sd_write_sectors，时间戳取板载 RTC
*        V1.1    2026-12-02   zb/zh    读写扇区期间禁止任务切换(多扇区按 16 扇区分段，单段约 1.5ms)，读失败重试 3 次：
*                                      SDIO 是轮询收发，传输中被任务抢占几十微秒就会 RXORE/TXURE，
*                                      这是之前 FR_DISK_ERR、f_open 失败、读 io error 的来源
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/

#include <string.h>
#include "FreeRTOS.h"           /* vTaskSuspendAll / xTaskResumeAll */
#include "task.h"
#include "ff.h"                 /* FatFs 基本定义 */
#include "diskio.h"             /* FatFs 底层接口声明 */
#include "Driver/inc/sdcard.h"  /* sd_card_init_all / sd_read_sectors / sd_write_sectors */
#include "bsp_rtc.h"            /* RTC_Get_Time */

/* 物理盘编号映射：本工程只挂 TF 卡一个盘 */
#define DEV_SD      0

/* 卡容量、卡类型等信息由 sdcard.c 在识别后填充，card_rca 非 0 表示已识别到卡 */
#define SD_IS_READY()   (0U != g_sd_card_info.card_rca)

/* 每个扇区固定 512 字节 */
#define SD_SS       SD_SECTOR_SIZE

/*
 * sd_block_read/sd_block_write 内部按 uint32_t* 访问缓冲区，
 * 这里准备一块天然 4 字节对齐的中转缓冲，用于用户缓冲区未对齐的场合。
 */
static uint32_t s_align_buf32[SD_SS / 4U];
#define S_ALIGN_BUF     ((uint8_t *)s_align_buf32)

/*
 * SDIO 收发是轮询方式：传输期间一旦被别的任务抢占几十微秒，FIFO 就会溢出(RXORE)/下溢(TXURE)。
 * 所以每段传输期间禁止任务切换(中断不受影响)；多扇区传输按下面的扇区数分段，
 * 把单次禁止任务切换的时间限制在 1.5ms 左右，不长期饿死高优先级任务。
 */
#define DISK_IO_CHUNK_SECTORS   16U
/* 读失败重试次数：被打断的传输清场后重试一般即可成功；写不在这里重试，交给上层(拍照重试/f_lseek) */
#define DISK_IO_RETRY_MAX       3U

static DSTATUS s_sd_status = STA_NOINIT;

/*
*********************************************************************************************************
*    函 数 名: disk_io_read
*    功能说明: 读扇区(带保护与重试)：每段传输期间禁止任务切换，失败重试
*    形    参: buff   - 接收缓冲区，需 4 字节对齐
*              sector - 起始扇区号(LBA)
*              count  - 扇区个数
*    返 回 值: SD_OK 成功，其它为错误码
*    说    明: 调度器未启动时(开机 sd_fs_init)同样可以调用
*********************************************************************************************************
*/
static sd_error_enum disk_io_read(uint8_t *buff, uint32_t sector, uint32_t count)
{
    sd_error_enum status = SD_ERROR;
    uint32_t attempt;

    for(attempt = 0U; attempt < DISK_IO_RETRY_MAX; attempt++) {
        vTaskSuspendAll();
        status = sd_read_sectors(buff, sector, count);
        (void)xTaskResumeAll();
        if(SD_OK == status) {
            break;
        }
    }
    return status;
}

/*
*********************************************************************************************************
*    函 数 名: disk_io_write
*    功能说明: 写扇区(带保护)：每段传输期间禁止任务切换，不重试
*    形    参: buff   - 待写数据缓冲区，需 4 字节对齐
*              sector - 起始扇区号(LBA)
*              count  - 扇区个数
*    返 回 值: SD_OK 成功，其它为错误码
*********************************************************************************************************
*/
static sd_error_enum disk_io_write(const uint8_t *buff, uint32_t sector, uint32_t count)
{
    sd_error_enum status;

    vTaskSuspendAll();
    status = sd_write_sectors(buff, sector, count);
    (void)xTaskResumeAll();
    return status;
}

/*
*********************************************************************************************************
*    函 数 名: disk_status
*    功能说明: 获取磁盘状态
*    形    参: pdrv - 物理盘号
*    返 回 值: DSTATUS 状态位
*********************************************************************************************************
*/
DSTATUS disk_status(BYTE pdrv)
{
    if(DEV_SD != pdrv) {
        return STA_NOINIT;
    }
    return s_sd_status;
}

/*
*********************************************************************************************************
*    函 数 名: disk_initialize
*    功能说明: 初始化磁盘（识别 TF 卡）
*    形    参: pdrv - 物理盘号
*    返 回 值: DSTATUS 状态位，0 表示就绪
*    说    明: start_bsp_init() 里的 sd_test_init() 已做过一次识别，这里直接复用结果，
*              避免重复上电初始化；若那时失败(如未插卡)则在此重新识别一次
*********************************************************************************************************
*/
DSTATUS disk_initialize(BYTE pdrv)
{
    if(DEV_SD != pdrv) {
        return STA_NOINIT;
    }

    if(SD_IS_READY()) {
        s_sd_status = 0U;
        return s_sd_status;
    }

    s_sd_status = STA_NOINIT;
    if(SD_OK == sd_card_init_all()) {
        s_sd_status = 0U;
    }
    return s_sd_status;
}

/*
*********************************************************************************************************
*    函 数 名: disk_read
*    功能说明: 读扇区
*    形    参: pdrv   - 物理盘号
*              buff   - 数据缓冲区
*              sector - 起始扇区号(LBA)
*              count  - 扇区个数
*    返 回 值: RES_OK 成功，RES_NOTRDY 未就绪，RES_ERROR 读写错误，RES_PARERR 参数错误
*********************************************************************************************************
*/
DRESULT disk_read(BYTE pdrv, BYTE *buff, LBA_t sector, UINT count)
{
    UINT i;
    uint32_t piece;

    if(DEV_SD != pdrv) {
        return RES_PARERR;
    }
    if(0U != (s_sd_status & STA_NOINIT)) {
        return RES_NOTRDY;
    }
    if((NULL == buff) || (0U == count)) {
        return RES_PARERR;
    }

    /* 4 字节对齐时按段读完，否则逐扇区经对齐缓冲中转 */
    if(0U != (((uint32_t)buff) & 0x03U)) {
        for(i = 0U; i < count; i++) {
            if(SD_OK != disk_io_read(S_ALIGN_BUF, (uint32_t)sector + i, 1U)) {
                return RES_ERROR;
            }
            memcpy(buff + (uint32_t)i * SD_SS, S_ALIGN_BUF, SD_SS);
        }
        return RES_OK;
    }

    while(0U != count) {
        piece = (((uint32_t)count > DISK_IO_CHUNK_SECTORS) ? DISK_IO_CHUNK_SECTORS : (uint32_t)count);
        if(SD_OK != disk_io_read(buff, (uint32_t)sector, piece)) {
            return RES_ERROR;
        }
        buff += piece * SD_SS;
        sector += piece;
        count -= piece;
    }
    return RES_OK;
}

/*
*********************************************************************************************************
*    函 数 名: disk_write
*    功能说明: 写扇区
*    形    参: pdrv   - 物理盘号
*              buff   - 数据缓冲区
*              sector - 起始扇区号(LBA)
*              count  - 扇区个数
*    返 回 值: RES_OK 成功，其余同 disk_read
*********************************************************************************************************
*/
#if FF_FS_READONLY == 0
DRESULT disk_write(BYTE pdrv, const BYTE *buff, LBA_t sector, UINT count)
{
    UINT i;
    uint32_t piece;

    if(DEV_SD != pdrv) {
        return RES_PARERR;
    }
    if(0U != (s_sd_status & STA_NOINIT)) {
        return RES_NOTRDY;
    }
    if((NULL == buff) || (0U == count)) {
        return RES_PARERR;
    }

    /* 4 字节对齐时按段写完，否则逐扇区经对齐缓冲中转 */
    if(0U != (((uint32_t)buff) & 0x03U)) {
        for(i = 0U; i < count; i++) {
            memcpy(S_ALIGN_BUF, buff + (uint32_t)i * SD_SS, SD_SS);
            if(SD_OK != disk_io_write(S_ALIGN_BUF, (uint32_t)sector + i, 1U)) {
                return RES_ERROR;
            }
        }
        return RES_OK;
    }

    while(0U != count) {
        piece = (((uint32_t)count > DISK_IO_CHUNK_SECTORS) ? DISK_IO_CHUNK_SECTORS : (uint32_t)count);
        if(SD_OK != disk_io_write(buff, (uint32_t)sector, piece)) {
            return RES_ERROR;
        }
        buff += piece * SD_SS;
        sector += piece;
        count -= piece;
    }
    return RES_OK;
}
#endif

/*
*********************************************************************************************************
*    函 数 名: disk_ioctl
*    功能说明: 磁盘控制命令
*    形    参: pdrv - 物理盘号
*              cmd  - 控制码
*              buff - 传入/传出缓冲
*    返 回 值: RES_OK 成功，RES_PARERR 不支持的命令
*********************************************************************************************************
*/
DRESULT disk_ioctl(BYTE pdrv, BYTE cmd, void *buff)
{
    DRESULT res = RES_OK;

    if(DEV_SD != pdrv) {
        return RES_PARERR;
    }
    if(0U != (s_sd_status & STA_NOINIT)) {
        return RES_NOTRDY;
    }

    switch(cmd) {
    case CTRL_SYNC:
        /* 写操作在 sd_write_sectors 内已阻塞完成，无需额外同步 */
        res = RES_OK;
        break;

    case GET_SECTOR_COUNT:
        /* card_capacity 单位是字节 */
        *(LBA_t *)buff = (LBA_t)(g_sd_card_info.card_capacity / SD_SS);
        break;

    case GET_SECTOR_SIZE:
        *(WORD *)buff = (WORD)SD_SS;
        break;

    case GET_BLOCK_SIZE:
        /* 返回擦除块大小(单位扇区)，f_mkfs 用；SD 卡按 1 处理最稳妥 */
        *(DWORD *)buff = 1U;
        break;

    case CTRL_TRIM:
        /* FF_USE_TRIM == 0，正常不会被调用，直接返回成功 */
        res = RES_OK;
        break;

    default:
        res = RES_PARERR;
        break;
    }

    return res;
}

/*
*********************************************************************************************************
*    函 数 名: get_fattime
*    功能说明: 取当前时间，供 FatFs 写文件/目录时间戳使用
*    形    参: 无
*    返 回 值: FAT 时间格式: bit31:25 年(1980起) bit24:21 月 bit20:16 日
*                        bit15:11 时 bit10:5 分 bit4:0 秒/2
*    说    明: FF_FS_NORTC == 0 时由 ff.c 内部调用，时间取板载 RTC
*********************************************************************************************************
*/
#if FF_FS_NORTC == 0
DWORD get_fattime(void)
{
    rtc_time_t now;

    RTC_Get_Time(&now);

    /* RTC 未初始化/走时异常时返回固定合法时间，避免写入非法时间戳(1980-01-01 00:00:00) */
    if((now.year < 1980U) || (now.year > 2107U) || (now.month < 1U) || (now.month > 12U) ||
       (now.data < 1U) || (now.data > 31U) || (now.hour > 23U) || (now.min > 59U) || (now.sec > 59U)) {
        return ((DWORD)0U << 25) | ((DWORD)1U << 21) | ((DWORD)1U << 16);
    }

    return ((DWORD)(now.year - 1980U) << 25)
           | ((DWORD)now.month << 21)
           | ((DWORD)now.data << 16)
           | ((DWORD)now.hour << 11)
           | ((DWORD)now.min << 5)
           | ((DWORD)(now.sec >> 1));
}
#endif

/******************************************  (END OF FILE)  **********************************************/
