/*
*********************************************************************************************************
*    函 数 名: FatFs 文件系统演示程序
*    功能说明: demo_fatfs.c
*    形    参: V1.0
*    返 回 值: 通过串口命令菜单测试 TF 卡文件系统的挂载、建文件、读写校验、目录浏览、测速与格式化
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-11-27   zb/zh    新建，参考 demo_sdio.c 的串口命令菜单方式，
*                                      文件名用 GBK 转义表示中文，验证 FF_CODE_PAGE=936 + LFN
*        V1.1    2026-11-27   zb/zh    挂载/卸载改走 sd_fs.c 统一管理，菜单期间暂停后台刷新，新增 Q 退出
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/
#include "demo_fatfs.h"
#include "main.h"
#include "ff.h"
#include "sd_fs.h"
#include <string.h>

/* 逻辑盘符：diskio.c 中物理盘 0 对应 TF 卡 */
#define FATFS_DRIVE             "0:"
#define FATFS_ROOT              "0:/"

/* 中文文件名用 GBK 字节转义，避免依赖源文件编码：
   \xB2\xE2\xCA\xD4\xCA\xFD\xBE\xDD = "测试数据", \xBC\xC7\xC2\xBC = "记录" */
#define FATFS_FILE_BIN          "0:/\xB2\xE2\xCA\xD4\xCA\xFD\xBE\xDD.bin"
#define FATFS_FILE_TXT          "0:/\xB2\xE2\xCA\xD4\xBC\xC7\xC2\xBC.txt"

/* 单次读写缓冲 4KB */
#define FATFS_BUF_SIZE          (4u * 1024u)
/* 建文件写入长度 64KB */
#define FATFS_WRITE_SIZE        (64u * 1024u)
/* 读写测速长度 512KB */
#define FATFS_SPEED_SIZE        (512u * 1024u)
/* 格式化工作缓冲，不小于一个扇区即可，给 4KB 更宽松 */
#define FATFS_MKFS_WORK_SIZE    (4u * 1024u)
/* 内容显示的最大字节数 */
#define FATFS_VIEW_SIZE         (256u)

/* 仅允许本文件内调用的函数声明 */
static void fatfsMenuLoop(void);
static void fatfsDispMenu(void);
static uint8_t fatfsMount(void);
static void fatfsShowInfo(void);
static void fatfsListDir(void);
static void fatfsWriteFile(void);
static void fatfsVerifyFile(void);
static void fatfsAppendLine(void);
static void fatfsShowFile(void);
static void fatfsDeleteFiles(void);
static void fatfsSpeedTest(void);
static void fatfsFormat(void);
static void fatfsUnmount(void);
static uint8_t fatfsFillPattern(uint8_t *pbuf, uint32_t len, uint32_t offset);
static uint32_t fatfsCheckPattern(const uint8_t *pbuf, uint32_t len, uint32_t offset);
static const char *fatfsResultStr(FRESULT res);

/* 文件系统工作区统一由 sd_fs.c 管理，这里不再单独定义 FATFS 对象，避免同一盘挂两个对象 */
/* 卷是否已成功挂载，0=未挂载 */
static uint8_t s_fatfs_mounted = 0;
/* 读写缓冲，SDIO 驱动内部按 4 字节访问，这里用 uint32_t 数组保证对齐 */
static uint32_t s_buf32[FATFS_BUF_SIZE / 4u];
#define S_BUF                   ((uint8_t *)s_buf32)
/* 格式化工作缓冲 */
static uint32_t s_mkfs_work32[FATFS_MKFS_WORK_SIZE / 4u];

/*
*********************************************************************************************************
*    函 数 名: fatfsMenuLoop
*    功能说明: 串口命令菜单循环，读取一个字符并执行对应测试项
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
static void fatfsMenuLoop(void)
{
    char ch;

    while(1) {
        ch = getchar();
        FeedFwdgt();

        if(('\r' == ch) || ('\n' == ch)) {
            continue;    /* 忽略回车换行 */
        }
        printf("Received char: %c\r\n", ch);

        switch(ch) {
        case '1':
            printf("\r\n[1 - Mount volume and show information]\r\n");
            fatfsShowInfo();
            break;

        case '2':
            printf("\r\n[2 - List root directory]\r\n");
            fatfsListDir();
            break;

        case '3':
            printf("\r\n[3 - Create file and write %uKB pattern data]\r\n",
                   (unsigned int)(FATFS_WRITE_SIZE / 1024u));
            fatfsWriteFile();
            break;

        case '4':
            printf("\r\n[4 - Read back and verify the test file]\r\n");
            fatfsVerifyFile();
            break;

        case '5':
            printf("\r\n[5 - Append text line to the txt file]\r\n");
            fatfsAppendLine();
            break;

        case '6':
            printf("\r\n[6 - Display txt file content, first %u bytes]\r\n",
                   (unsigned int)FATFS_VIEW_SIZE);
            fatfsShowFile();
            break;

        case '7':
            printf("\r\n[7 - Delete test files]\r\n");
            fatfsDeleteFiles();
            break;

        case '8':
            printf("\r\n[8 - Read/Write speed test, %uKB each]\r\n",
                   (unsigned int)(FATFS_SPEED_SIZE / 1024u));
            fatfsSpeedTest();
            break;

        case '9':
            printf("\r\n[9 - Format the volume, ALL DATA WILL BE LOST]\r\n");
            fatfsFormat();
            break;

        case '0':
            printf("\r\n[0 - Unmount volume]\r\n");
            fatfsUnmount();
            break;

        case 'q':
        case 'Q':
            printf("\r\n[Q - Quit demo, resume background refresh]\r\n");
            return;

        default:
            fatfsDispMenu();    /* 无效命令，重新打印命令提示 */
            break;
        }
    }
}

/*
*********************************************************************************************************
*    函 数 名: fatfs_test_init
*    功能说明: 开机自检：挂载卷、打印容量与剩余空间、统计根目录项数，不做写操作
*    形    参: 无
*    返 回 值: FATFS_TEST_PASS 成功，FATFS_TEST_FAIL 失败
*    说    明: 可在 start_bsp_init() 中调用；SD 卡硬件识别由 sd_test_init() 负责
*********************************************************************************************************
*/
uint8_t fatfs_test_init(void)
{
    printf("\r\n========== FatFs (TF card) self test ==========\r\n");

    if(FATFS_TEST_FAIL == fatfsMount()) {
        printf("[FATFS] self test: FAIL, mount failed\r\n");
        return FATFS_TEST_FAIL;
    }

    fatfsShowInfo();
    fatfsListDir();
    printf("[FATFS] self test: PASS\r\n");
    return FATFS_TEST_PASS;
}

/*
*********************************************************************************************************
*    函 数 名: DemoFatfs
*    功能说明: 手动调用入口：挂载卷后进入串口命令菜单
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void DemoFatfs(void)
{
    printf("\r\n========== FatFs (TF card) demo ==========\r\n");

    if(FATFS_TEST_FAIL == fatfsMount()) {
        printf("Volume mount failed, exit demo!\r\n");
        return;
    }

    /* 菜单期间独占 FATFS，暂停 sd_task 的后台刷新，避免并发访问同一卷 */
    sd_fs_suspend();

    fatfsDispMenu();
    fatfsMenuLoop();

    sd_fs_resume();
}

/*
*********************************************************************************************************
*    函 数 名: fatfsMount
*    功能说明: 挂载逻辑盘 0，并检查卷上是否存在有效的 FAT 文件系统
*    形    参: 无
*    返 回 值: FATFS_TEST_PASS 成功，FATFS_TEST_FAIL 失败
*********************************************************************************************************
*/
static uint8_t fatfsMount(void)
{
    FRESULT res;

    if(0u != s_fatfs_mounted) {
        return FATFS_TEST_PASS;    /* 已挂载，直接复用 */
    }

    /* 挂载与卡识别统一由 sd_fs.c 负责，这里只消费结果 */
    res = sd_fs_mount();
    if(FR_OK != res) {
        printf("[FATFS] mount failed: %s (%d)\r\n", fatfsResultStr(res), (int)res);
        printf("[FATFS] check CD(PA15) and card format, or run command 9 to format\r\n");
        return FATFS_TEST_FAIL;
    }

    s_fatfs_mounted = 1u;
    printf("[FATFS] mount %s ok\r\n", FATFS_DRIVE);
    return FATFS_TEST_PASS;
}

/*
*********************************************************************************************************
*    函 数 名: fatfsShowInfo
*    功能说明: 打印卷的总容量、剩余空间、簇大小与文件系统类型
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
static void fatfsShowInfo(void)
{
    FRESULT res;
    FATFS *pfs = NULL;
    DWORD fre_clust = 0;
    uint32_t total_kb, free_kb, cluster_kb;

    if(FATFS_TEST_FAIL == fatfsMount()) {
        return;
    }

    res = f_getfree(FATFS_DRIVE, &fre_clust, &pfs);
    if((FR_OK != res) || (NULL == pfs)) {
        printf("f_getfree failed: %s (%d)\r\n", fatfsResultStr(res), (int)res);
        return;
    }

    /* n_fatent 为簇数+2，csize 为一个簇的扇区数(每扇区 512 字节) */
    cluster_kb = (uint32_t)pfs->csize / 2u;
    total_kb = (uint32_t)(pfs->n_fatent - 2u) * cluster_kb;
    free_kb = (uint32_t)fre_clust * cluster_kb;

    printf("Volume %s information:\r\n", FATFS_DRIVE);
    printf("    Type        : %s\r\n",
           (pfs->fs_type == FS_FAT12) ? "FAT12" :
           (pfs->fs_type == FS_FAT16) ? "FAT16" :
           (pfs->fs_type == FS_FAT32) ? "FAT32" : "unknown");
    printf("    Total space : %u KB (%u MB)\r\n",
           (unsigned int)total_kb, (unsigned int)(total_kb / 1024u));
    printf("    Free space  : %u KB (%u MB)\r\n",
           (unsigned int)free_kb, (unsigned int)(free_kb / 1024u));
    printf("    Cluster size: %u KB\r\n", (unsigned int)cluster_kb);
    printf("    Free cluster: %u\r\n", (unsigned int)fre_clust);
}

/*
*********************************************************************************************************
*    函 数 名: fatfsListDir
*    功能说明: 列出根目录下的文件/目录名称、大小、修改时间与属性
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
static void fatfsListDir(void)
{
    FRESULT res;
    DIR dir;
    FILINFO fno;
    uint16_t t_date, t_time;
    uint16_t count = 0;

    if(FATFS_TEST_FAIL == fatfsMount()) {
        return;
    }

    res = f_opendir(&dir, FATFS_ROOT);
    if(FR_OK != res) {
        printf("f_opendir failed: %s (%d)\r\n", fatfsResultStr(res), (int)res);
        return;
    }

    printf("-----------------------------------------------\r\n");
    printf("Attr  Size(byte)  Date       Time   Name\r\n");
    printf("-----------------------------------------------\r\n");

    while(1) {
        res = f_readdir(&dir, &fno);
        if((FR_OK != res) || (0u == fno.fname[0])) {
            break;    /* 读完或出错 */
        }

        /* FAT 时间格式：日期 bit15:9 年(1980起) bit8:5 月 bit4:0 日
                         时间 bit15:11 时 bit10:5 分 bit4:0 秒/2 */
        t_date = fno.fdate;
        t_time = fno.ftime;
        printf("%c     %10u  %04u-%02u-%02u %02u:%02u  %s\r\n",
               (0u != (fno.fattrib & AM_DIR)) ? 'd' : '-',
               (unsigned int)fno.fsize,
               (unsigned int)(1980u + ((t_date >> 9) & 0x7Fu)),
               (unsigned int)((t_date >> 5) & 0x0Fu),
               (unsigned int)(t_date & 0x1Fu),
               (unsigned int)((t_time >> 11) & 0x1Fu),
               (unsigned int)((t_time >> 5) & 0x3Fu),
               fno.fname);
        count++;
        FeedFwdgt();
    }
    f_closedir(&dir);

    printf("-----------------------------------------------\r\n");
    printf("Total %u item(s)\r\n", (unsigned int)count);
}

/*
*********************************************************************************************************
*    函 数 名: fatfsFillPattern
*    功能说明: 生成可校验的测试图案：第 i 字节 = (offset+i) ^ ((offset+i)>>8)
*    形    参: pbuf   - 数据缓冲区
*              len    - 本次填充长度
*              offset - 该段数据在整个文件中的偏移
*    返 回 值: 本段数据累加和，便于粗对比
*********************************************************************************************************
*/
static uint8_t fatfsFillPattern(uint8_t *pbuf, uint32_t len, uint32_t offset)
{
    uint32_t i, v;
    uint8_t sum = 0;

    for(i = 0u; i < len; i++) {
        v = offset + i;
        pbuf[i] = (uint8_t)(v ^ (v >> 8));
        sum = (uint8_t)(sum + pbuf[i]);
    }
    return sum;
}

/*
*********************************************************************************************************
*    函 数 名: fatfsCheckPattern
*    功能说明: 校验读回数据与 fatfsFillPattern() 生成的图案是否一致
*    形    参: pbuf   - 读回的数据缓冲区
*              len    - 本段校验长度
*              offset - 该段数据在整个文件中的偏移
*    返 回 值: 出错的字节数，0 表示全部一致
*********************************************************************************************************
*/
static uint32_t fatfsCheckPattern(const uint8_t *pbuf, uint32_t len, uint32_t offset)
{
    uint32_t i, v, err = 0;

    for(i = 0u; i < len; i++) {
        v = offset + i;
        if(pbuf[i] != (uint8_t)(v ^ (v >> 8))) {
            if(0u == err) {
                printf("Mismatch at file offset %u: read 0x%02X, expect 0x%02X\r\n",
                       (unsigned int)v, pbuf[i], (uint8_t)(v ^ (v >> 8)));
            }
            err++;
        }
    }
    return err;
}

/*
*********************************************************************************************************
*    函 数 名: fatfsWriteFile
*    功能说明: 新建文件并顺序写入 64KB 图案数据，统计写速度
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
static void fatfsWriteFile(void)
{
    FIL fil;
    FRESULT res;
    UINT bw;
    uint32_t off, len, tick_start, tick_used;

    if(FATFS_TEST_FAIL == fatfsMount()) {
        return;
    }

    res = f_open(&fil, FATFS_FILE_BIN, FA_CREATE_ALWAYS | FA_WRITE);
    if(FR_OK != res) {
        printf("f_open for write failed: %s (%d)\r\n", fatfsResultStr(res), (int)res);
        return;
    }

    tick_start = HAL_GetTick();
    for(off = 0u; off < FATFS_WRITE_SIZE; off += len) {
        len = ((FATFS_WRITE_SIZE - off) > FATFS_BUF_SIZE) ? FATFS_BUF_SIZE : (FATFS_WRITE_SIZE - off);
        fatfsFillPattern(S_BUF, len, off);

        res = f_write(&fil, S_BUF, len, &bw);
        if((FR_OK != res) || (bw != len)) {
            printf("f_write failed at offset %u: %s (%d), wrote %u/%u\r\n",
                   (unsigned int)off, fatfsResultStr(res), (int)res,
                   (unsigned int)bw, (unsigned int)len);
            f_close(&fil);
            return;
        }
        FeedFwdgt();
    }
    /* f_close 内部会做 f_sync，把缓存数据与目录项真正写入卡 */
    res = f_close(&fil);
    tick_used = HAL_GetTick() - tick_start;

    if(FR_OK != res) {
        printf("f_close failed: %s (%d)\r\n", fatfsResultStr(res), (int)res);
        return;
    }

    printf("Write %uKB ok, file size=%u, time=%ums, speed=%uKB/s\r\n",
           (unsigned int)(FATFS_WRITE_SIZE / 1024u),
           (unsigned int)FATFS_WRITE_SIZE,
           (unsigned int)tick_used,
           (unsigned int)((FATFS_WRITE_SIZE * 1000u) / ((tick_used ? tick_used : 1u) * 1024u)));
}

/*
*********************************************************************************************************
*    函 数 名: fatfsVerifyFile
*    功能说明: 读回测试文件并逐字节校验图案，统计读速度
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
static void fatfsVerifyFile(void)
{
    FIL fil;
    FRESULT res;
    UINT br;
    uint32_t off, err_sum = 0, read_size, tick_start, tick_used;

    if(FATFS_TEST_FAIL == fatfsMount()) {
        return;
    }

    res = f_open(&fil, FATFS_FILE_BIN, FA_READ);
    if(FR_OK != res) {
        printf("f_open for read failed: %s (%d)\r\n", fatfsResultStr(res), (int)res);
        return;
    }

    read_size = (uint32_t)f_size(&fil);
    printf("File size: %u byte\r\n", (unsigned int)read_size);

    tick_start = HAL_GetTick();
    for(off = 0u; off < read_size; off += br) {
        res = f_read(&fil, S_BUF, FATFS_BUF_SIZE, &br);
        if(FR_OK != res) {
            printf("f_read failed at offset %u: %s (%d)\r\n",
                   (unsigned int)off, fatfsResultStr(res), (int)res);
            f_close(&fil);
            return;
        }
        if(0u == br) {
            break;    /* 文件结束 */
        }
        err_sum += fatfsCheckPattern(S_BUF, br, off);
        FeedFwdgt();
    }
    tick_used = HAL_GetTick() - tick_start;
    f_close(&fil);

    printf("Read %u byte, time=%ums, speed=%uKB/s\r\n",
           (unsigned int)read_size, (unsigned int)tick_used,
           (unsigned int)((read_size * 1000u) / ((tick_used ? tick_used : 1u) * 1024u)));

    if(0u != err_sum) {
        printf("Verify FAILED, %u byte(s) mismatch\r\n", (unsigned int)err_sum);
    } else {
        printf("Verify PASS, all data matched\r\n");
    }
}

/*
*********************************************************************************************************
*    函 数 名: fatfsAppendLine
*    功能说明: 以追加方式向文本文件写一行内容(含中文)，用于验证 LFN 与时间戳
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
static void fatfsAppendLine(void)
{
    FIL fil;
    FRESULT res;
    UINT bw;
    uint32_t sec = HAL_GetTick() / 1000u;
    /* 中文内容同样用 GBK 转义：B2E2 CAD4 BCC7 C2BC D7B7 BCD3 = "测试记录追加" */
    const char *line = "\xB2\xE2\xCA\xD4\xBC\xC7\xC2\xBC\xD7\xB7\xBC\xD3\r\n";

    if(FATFS_TEST_FAIL == fatfsMount()) {
        return;
    }

    res = f_open(&fil, FATFS_FILE_TXT, FA_OPEN_ALWAYS | FA_WRITE);
    if(FR_OK != res) {
        printf("f_open for append failed: %s (%d)\r\n", fatfsResultStr(res), (int)res);
        return;
    }

    res = f_lseek(&fil, f_size(&fil));    /* 定位到文件末尾 */
    if(FR_OK != res) {
        printf("f_lseek failed: %s (%d)\r\n", fatfsResultStr(res), (int)res);
        f_close(&fil);
        return;
    }

    res = f_write(&fil, line, (UINT)strlen(line), &bw);
    if((FR_OK != res) || (bw != (UINT)strlen(line))) {
        printf("f_write failed: %s (%d)\r\n", fatfsResultStr(res), (int)res);
        f_close(&fil);
        return;
    }

    res = f_close(&fil);    /* 关闭时写入时间戳(get_fattime 取 RTC) */
    if(FR_OK != res) {
        printf("f_close failed: %s (%d)\r\n", fatfsResultStr(res), (int)res);
        return;
    }

    printf("Append ok, %u byte(s) written, uptime=%us\r\n",
           (unsigned int)bw, (unsigned int)sec);
}

/*
*********************************************************************************************************
*    函 数 名: fatfsShowFile
*    功能说明: 读取文本文件前 256 字节并按行显示
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
static void fatfsShowFile(void)
{
    FIL fil;
    FRESULT res;
    UINT br = 0;
    uint32_t i;

    if(FATFS_TEST_FAIL == fatfsMount()) {
        return;
    }

    res = f_open(&fil, FATFS_FILE_TXT, FA_READ);
    if(FR_OK != res) {
        printf("f_open for view failed: %s (%d)\r\n", fatfsResultStr(res), (int)res);
        return;
    }

    res = f_read(&fil, S_BUF, FATFS_VIEW_SIZE, &br);
    if(FR_OK != res) {
        printf("f_read failed: %s (%d)\r\n", fatfsResultStr(res), (int)res);
        f_close(&fil);
        return;
    }
    f_close(&fil);

    printf("File size=%u byte, display %u byte:\r\n",
           (unsigned int)FATFS_VIEW_SIZE, (unsigned int)br);
    printf("--------------- begin ---------------\r\n");
    for(i = 0u; i < br; i++) {
        if(0x0A == S_BUF[i]) {
            printf("\r\n");        /* LF 时统一输出 CRLF，适配串口终端 */
        } else if(0x0D != S_BUF[i]) {
            printf("%c", S_BUF[i]);    /* CR 跳过，避免重复换行 */
        }
    }
    printf("\r\n--------------- end -----------------\r\n");
}

/*
*********************************************************************************************************
*    函 数 名: fatfsDeleteFiles
*    功能说明: 删除测试用的两个文件
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
static void fatfsDeleteFiles(void)
{
    FRESULT res;

    if(FATFS_TEST_FAIL == fatfsMount()) {
        return;
    }

    res = f_unlink(FATFS_FILE_BIN);
    if(FR_OK == res) {
        printf("Deleted: test data file\r\n");
    } else if(FR_NO_FILE == res) {
        printf("Not exist: test data file\r\n");
    } else {
        printf("Delete test data file failed: %s (%d)\r\n", fatfsResultStr(res), (int)res);
    }

    res = f_unlink(FATFS_FILE_TXT);
    if(FR_OK == res) {
        printf("Deleted: test record file\r\n");
    } else if(FR_NO_FILE == res) {
        printf("Not exist: test record file\r\n");
    } else {
        printf("Delete test record file failed: %s (%d)\r\n", fatfsResultStr(res), (int)res);
    }
}

/*
*********************************************************************************************************
*    函 数 名: fatfsSpeedTest
*    功能说明: 连续写、读 512KB 数据，统计文件系统的读写速度
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
static void fatfsSpeedTest(void)
{
    FIL fil;
    FRESULT res;
    UINT bw, br;
    uint32_t off, len, tick_start, tick_used;

    if(FATFS_TEST_FAIL == fatfsMount()) {
        return;
    }

    /* ---------------- 写速度 ---------------- */
    res = f_open(&fil, FATFS_FILE_BIN, FA_CREATE_ALWAYS | FA_WRITE);
    if(FR_OK != res) {
        printf("f_open for speed write failed: %s (%d)\r\n", fatfsResultStr(res), (int)res);
        return;
    }
    tick_start = HAL_GetTick();
    for(off = 0u; off < FATFS_SPEED_SIZE; off += len) {
        len = ((FATFS_SPEED_SIZE - off) > FATFS_BUF_SIZE) ? FATFS_BUF_SIZE : (FATFS_SPEED_SIZE - off);
        fatfsFillPattern(S_BUF, len, off);
        res = f_write(&fil, S_BUF, len, &bw);
        if((FR_OK != res) || (bw != len)) {
            printf("f_write failed at offset %u: %s (%d)\r\n",
                   (unsigned int)off, fatfsResultStr(res), (int)res);
            f_close(&fil);
            return;
        }
        FeedFwdgt();
    }
    res = f_close(&fil);
    tick_used = HAL_GetTick() - tick_start;
    if(FR_OK != res) {
        printf("f_close failed: %s (%d)\r\n", fatfsResultStr(res), (int)res);
        return;
    }
    printf("Write %uKB time=%ums, speed=%uKB/s\r\n",
           (unsigned int)(FATFS_SPEED_SIZE / 1024u), (unsigned int)tick_used,
           (unsigned int)((FATFS_SPEED_SIZE * 1000u) / ((tick_used ? tick_used : 1u) * 1024u)));

    /* ---------------- 读速度 ---------------- */
    res = f_open(&fil, FATFS_FILE_BIN, FA_READ);
    if(FR_OK != res) {
        printf("f_open for speed read failed: %s (%d)\r\n", fatfsResultStr(res), (int)res);
        return;
    }
    tick_start = HAL_GetTick();
    for(off = 0u; off < FATFS_SPEED_SIZE; off += br) {
        res = f_read(&fil, S_BUF, FATFS_BUF_SIZE, &br);
        if(FR_OK != res) {
            printf("f_read failed at offset %u: %s (%d)\r\n",
                   (unsigned int)off, fatfsResultStr(res), (int)res);
            f_close(&fil);
            return;
        }
        if(0u == br) {
            break;
        }
        FeedFwdgt();
    }
    tick_used = HAL_GetTick() - tick_start;
    f_close(&fil);
    printf("Read  %uKB time=%ums, speed=%uKB/s\r\n",
           (unsigned int)(FATFS_SPEED_SIZE / 1024u), (unsigned int)tick_used,
           (unsigned int)((FATFS_SPEED_SIZE * 1000u) / ((tick_used ? tick_used : 1u) * 1024u)));

    printf("Note: speed test file is still on card, run command 7 to delete it\r\n");
}

/*
*********************************************************************************************************
*    函    数: fatfsFormat
*    功能说明: 格式化逻辑盘 0(整卡)，需输入 Y 二次确认
*    形    参: 无
*    返 回 值: 无
*    说    明: 采用 f_mkfs 默认参数：自动选择 FAT/FAT32 并创建 MBR 分区表；
*              格式化会清空整卡数据，正式产品中应删除此功能
*********************************************************************************************************
*/
static void fatfsFormat(void)
{
    FRESULT res;
    char ch;
    uint32_t tick_start;

    printf("!!! ALL DATA on %s WILL BE LOST. Press 'Y' to confirm: ", FATFS_DRIVE);
    ch = getchar();
    printf("%c\r\n", ch);
    if(('Y' != ch) && ('y' != ch)) {
        printf("Format cancelled\r\n");
        return;
    }

    /* 格式化前先卸载卷 */
    sd_fs_unmount();
    s_fatfs_mounted = 0u;

    tick_start = HAL_GetTick();
    /* opt = NULL：使用默认参数(自动 FAT/FAT32 + MBR 分区表)；work 缓冲不小于一个扇区 */
    res = f_mkfs(FATFS_DRIVE, NULL, s_mkfs_work32, (UINT)sizeof(s_mkfs_work32));
    FeedFwdgt();

    if(FR_OK != res) {
        printf("f_mkfs failed: %s (%d)\r\n", fatfsResultStr(res), (int)res);
        return;
    }
    printf("Format ok, time=%ums\r\n", (unsigned int)(HAL_GetTick() - tick_start));

    /* 重新挂载并显示信息 */
    fatfsMount();
    fatfsShowInfo();
}

/*
*********************************************************************************************************
*    函 数 名: fatfsUnmount
*    功能说明: 注销逻辑盘 0，卸载后需重新挂载才能继续访问
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
static void fatfsUnmount(void)
{
    if(0u == s_fatfs_mounted) {
        printf("Volume is not mounted\r\n");
        return;
    }

    sd_fs_unmount();
    s_fatfs_mounted = 0u;
    printf("Volume %s unmounted\r\n", FATFS_DRIVE);
}

/*
*********************************************************************************************************
*    函 数 名: fatfsResultStr
*    功能说明: FRESULT 返回值转字符串，便于串口定位错误
*    形    参: res - f_xxx 系列函数返回值
*    返 回 值: 错误名称字符串
*********************************************************************************************************
*/
static const char *fatfsResultStr(FRESULT res)
{
    switch(res) {
    case FR_OK:
        return "FR_OK";
    case FR_DISK_ERR:
        return "FR_DISK_ERR";
    case FR_INT_ERR:
        return "FR_INT_ERR";
    case FR_NOT_READY:
        return "FR_NOT_READY";
    case FR_NO_FILE:
        return "FR_NO_FILE";
    case FR_NO_PATH:
        return "FR_NO_PATH";
    case FR_INVALID_NAME:
        return "FR_INVALID_NAME";
    case FR_DENIED:
        return "FR_DENIED";
    case FR_EXIST:
        return "FR_EXIST";
    case FR_INVALID_OBJECT:
        return "FR_INVALID_OBJECT";
    case FR_WRITE_PROTECTED:
        return "FR_WRITE_PROTECTED";
    case FR_INVALID_DRIVE:
        return "FR_INVALID_DRIVE";
    case FR_NOT_ENABLED:
        return "FR_NOT_ENABLED";
    case FR_NO_FILESYSTEM:
        return "FR_NO_FILESYSTEM";
    case FR_MKFS_ABORTED:
        return "FR_MKFS_ABORTED";
    case FR_TIMEOUT:
        return "FR_TIMEOUT";
    case FR_LOCKED:
        return "FR_LOCKED";
    case FR_NOT_ENOUGH_CORE:
        return "FR_NOT_ENOUGH_CORE";
    case FR_TOO_MANY_OPEN_FILES:
        return "FR_TOO_MANY_OPEN_FILES";
    case FR_INVALID_PARAMETER:
        return "FR_INVALID_PARAMETER";
    default:
        return "unknown";
    }
}

/*
*********************************************************************************************************
*    函 数 名: fatfsDispMenu
*    功能说明: 显示操作提示菜单
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
static void fatfsDispMenu(void)
{
    printf("\r\n*******************************************\r\n");
    printf("Please select command:\r\n");
    printf("[1 - Mount volume and show information]\r\n");
    printf("[2 - List root directory]\r\n");
    printf("[3 - Create file and write %uKB pattern data]\r\n", (unsigned int)(FATFS_WRITE_SIZE / 1024u));
    printf("[4 - Read back and verify the test file]\r\n");
    printf("[5 - Append text line to the txt file]\r\n");
    printf("[6 - Display txt file content]\r\n");
    printf("[7 - Delete test files]\r\n");
    printf("[8 - Read/Write speed test, %uKB each]\r\n", (unsigned int)(FATFS_SPEED_SIZE / 1024u));
    printf("[9 - Format the volume (data will be lost)]\r\n");
    printf("[0 - Unmount volume]\r\n");
    printf("Any other key - show command menu\r\n");
    printf("\r\n");
}

/***************************** 蜂鸟 www.flybee.com (END OF FILE) *********************************/
