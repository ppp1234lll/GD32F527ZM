/*
*********************************************************************************************************
*    函 数 名: TF(SDIO)卡演示程序
*    功能说明: demo_sdio.c
*    形    参: V1.0
*    返 回 值: 通过串口命令菜单测试 TF 卡的识别、单块/多块读写、数据查看与读写速度
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-11-26   zb/zh    新建，配合 bsp_sdio.c/sdcard.c 做 SDIO 硬件自检
*        V1.1    2026-11-26   zb/zh    改为参考 demo_spi_flash.c 的串口命令菜单方式，分项测试
*        V1.2    2026-11-26   zb/zh    拆出 sdMenuLoop()，新增 sd_test_init() 开机自检与 sd_test_task() 测试任务
*        V1.3    2026-11-26   zb/zh    删除 sd_test_task()，模块内不创建任务
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/
#include "demo_sdio.h"
#include "main.h"
#include "Driver/inc/sdcard.h"

/* 测试区：卡末尾 1MB，尽量避开前面的正常数据 */
#define SDIO_TEST_TAIL_SECTOR       ((uint32_t)2048)
/* 多块测试块数：16 块 = 8KB，同时也是测速的分块长度 */
#define SDIO_TEST_BLOCK_NUM         ((uint32_t)16)
/* 每次显示的数据长度：2 个扇区 = 1KB */
#define SDIO_TEST_VIEW_SECTOR       ((uint32_t)2)
/* 测速长度：2048 个扇区 = 1MB */
#define SDIO_TEST_SPEED_SECTOR      ((uint32_t)2048)

/* 仅允许本文件内调用的函数声明 */
static void sdMenuLoop(void);
static void sdDispMenu(void);
static uint8_t sdInit(void);
static uint8_t sdSingleBlockTest(void);
static void sdMultiBlockTest(void);
static void sdWriteTestData(void);
static void sdViewData(uint32_t sector);
static void sdReadSpeedTest(void);
static void sdWriteSpeedTest(void);
static void sdFillData(uint8_t *pbuf, uint32_t len);
static uint8_t sdCheckData(const uint8_t *pbuf, uint32_t len);
static const char *sdCardTypeStr(sdio_card_type_enum cardtype);

/* 读写测试缓冲区，SDIO 要求 4 字节对齐 */
static uint32_t s_sdio_buf[SDIO_TEST_BLOCK_NUM * SD_SECTOR_SIZE / 4] __attribute__((aligned(4)));
/* 卡是否已识别，0=未识别 */
static uint8_t s_sdio_inited = 0;
/* 测试区起始扇区 */
static uint32_t s_sdio_base_sector = 0;
/* 当前查看数据的扇区号 */
static uint32_t s_sdio_view_sector = 0;
/* 卡内最后一个有效扇区号 */
static uint32_t s_sdio_last_sector = 0;

/*
*********************************************************************************************************
*    函 数 名: sdMenuLoop
*    功能说明: 串口命令菜单循环，读取一个字符并执行对应测试项
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
static void sdMenuLoop(void)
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
            printf("\r\n[1 - Init card and show information]\r\n");
            sdInit();
            break;

        case '2':
            printf("\r\n[2 - Single block write/read/verify, 512B]\r\n");
            sdSingleBlockTest();
            break;

        case '3':
            printf("\r\n[3 - Multi block write/read/verify, %u block]\r\n",
                   (unsigned int)SDIO_TEST_BLOCK_NUM);
            sdMultiBlockTest();
            break;

        case '4':
            printf("\r\n[4 - Write 1KB test data, sector %u]\r\n",
                   (unsigned int)s_sdio_base_sector);
            sdWriteTestData();
            break;

        case '5':
            printf("\r\n[5 - Read 1KB and display, sector %u]\r\n",
                   (unsigned int)s_sdio_view_sector);
            sdViewData(s_sdio_view_sector);
            break;

        case '6':
            printf("\r\n[6 - Read speed test, 1MB]\r\n");
            sdReadSpeedTest();
            break;

        case '7':
            printf("\r\n[7 - Write speed test, 1MB]\r\n");
            sdWriteSpeedTest();
            break;

        case 'z':
        case 'Z': /* 向前查看 1KB */
            if(s_sdio_view_sector > s_sdio_base_sector) {
                s_sdio_view_sector -= SDIO_TEST_VIEW_SECTOR;
            } else {
                printf("Already at the beginning of test area\r\n");
            }
            sdViewData(s_sdio_view_sector);
            break;

        case 'x':
        case 'X': /* 向后查看 1KB */
            if((s_sdio_view_sector + SDIO_TEST_VIEW_SECTOR) <= s_sdio_last_sector) {
                s_sdio_view_sector += SDIO_TEST_VIEW_SECTOR;
            } else {
                printf("Already at the end of card\r\n");
            }
            sdViewData(s_sdio_view_sector);
            break;

        default:
            sdDispMenu();    /* 无效命令，重新打印命令提示 */
            break;
        }
    }
}

/*
*********************************************************************************************************
*    函 数 名: sd_test_init
*    功能说明: 开机自检：识别卡并打印信息，再做一次单块写-读-比对
*    形    参: 无
*    返 回 值: 无
*    说    明: 在 start_bsp_init() 中调用，执行时间约几十 ms，会写卡末尾 1MB 内的 1 个扇区
*********************************************************************************************************
*/
void sd_test_init(void)
{
    printf("\r\n========== TF card (SDIO) self test ==========\r\n");

    if(SD_TEST_FAIL == sdInit()) {
        printf("[SDIO] self test: FAIL, card not ready\r\n");
        /* 失败时打印硬件配置状态，便于定位：CLKCTL[8]=CLKEN 应为1，[7:0]=分频(0x76)；
           PWRCTL[0]=1 表示已上电；STAT 中的标志位可看是否发生超时/CRC错 */
        printf("[SDIO] CLKCTL=0x%08X, PWRCTL=0x%08X, STAT=0x%08X\r\n",
               (unsigned int)SDIO_CLKCTL, (unsigned int)SDIO_PWRCTL, (unsigned int)SDIO_STAT);
        printf("[SDIO] RCU ADDCTL=0x%08X, PLL=0x%08X, APB2EN=0x%08X\r\n",
               (unsigned int)RCU_ADDCTL, (unsigned int)RCU_PLL, (unsigned int)RCU_APB2EN);
        return;
    }

    if(SD_TEST_PASS == sdSingleBlockTest()) {
        printf("[SDIO] self test: PASS\r\n");
    } else {
        printf("[SDIO] self test: FAIL\r\n");
    }
}

/*
*********************************************************************************************************
*    函 数 名: DemoSdio
*    功能说明: 手动调用入口：先识别卡，再进入串口命令菜单
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void DemoSdio(void)
{
    printf("\r\n========== TF card (SDIO) demo ==========\r\n");

    if(SD_TEST_FAIL == sdInit()) {
        printf("SD card not ready, exit demo!\r\n");
        return;
    }

    sdDispMenu();
    sdMenuLoop();
}

/*
*********************************************************************************************************
*    函 数 名: sdInit
*    功能说明: 识别卡并打印卡类型、容量、块大小、RCA、CID，同时计算测试区起始扇区
*    形    参: 无
*    返 回 值: SD_TEST_PASS 成功，SD_TEST_FAIL 失败
*********************************************************************************************************
*/
static uint8_t sdInit(void)
{
    sd_error_enum status;
    uint8_t pnm[5];
    uint32_t capacity_kb = 0, total_sector = 0;

    s_sdio_inited = 0;

    printf("Card detect: %s\r\n", bsp_SDIO_CardInserted() ? "inserted" : "no card");
    status = sd_card_init_all();
    if(SD_OK != status) {
        printf("SD card init failed, err=%d\r\n", (int)status);
        return SD_TEST_FAIL;
    }
    s_sdio_inited = 1;

    capacity_kb = sd_card_capacity_get();
    printf("SD card init ok\r\n");
    printf("    Type      : %s\r\n", sdCardTypeStr(g_sd_card_info.card_type));
    printf("    Capacity  : %u KB (%u MB)\r\n",
           (unsigned int)capacity_kb, (unsigned int)(capacity_kb / 1024u));
    printf("    Block size: %u byte\r\n", (unsigned int)g_sd_card_info.card_blocksize);
    printf("    RCA       : 0x%04X\r\n", (unsigned int)g_sd_card_info.card_rca);

    /* 产品名 PNM 为 5 个 ASCII 字符 */
    pnm[0] = (uint8_t)(g_sd_card_info.card_cid.pnm0 >> 24);
    pnm[1] = (uint8_t)(g_sd_card_info.card_cid.pnm0 >> 16);
    pnm[2] = (uint8_t)(g_sd_card_info.card_cid.pnm0 >> 8);
    pnm[3] = (uint8_t)(g_sd_card_info.card_cid.pnm0);
    pnm[4] = (uint8_t)(g_sd_card_info.card_cid.pnm1);
    printf("    CID       : MID 0x%02X, OEM 0x%04X, PNM %c%c%c%c%c, PSN 0x%08X\r\n",
           (unsigned int)g_sd_card_info.card_cid.mid,
           (unsigned int)g_sd_card_info.card_cid.oid,
           pnm[0], pnm[1], pnm[2], pnm[3], pnm[4],
           (unsigned int)g_sd_card_info.card_cid.psn);

    /* 测试区取卡末尾 1MB，容量过小时从头开始并给出提示 */
    total_sector = capacity_kb * 2u;
    if(total_sector > SDIO_TEST_TAIL_SECTOR) {
        s_sdio_base_sector = total_sector - SDIO_TEST_TAIL_SECTOR;
        printf("    Test area : sector %u ~ %u\r\n",
               (unsigned int)s_sdio_base_sector, (unsigned int)(total_sector - 1u));
    } else {
        s_sdio_base_sector = 0;
        printf("    Test area : whole card (card is small, data may be overwritten)\r\n");
    }
    s_sdio_view_sector = s_sdio_base_sector;
    s_sdio_last_sector = (total_sector > 0u) ? (total_sector - 1u) : 0u;

    return SD_TEST_PASS;
}

/*
*********************************************************************************************************
*    函 数 名: sdFillData
*    功能说明: 生成测试数据：每扇区首字节从 0 递增，且与扇区序号异或，便于区分块
*    形    参: pbuf - 数据缓冲区
*              len  - 数据总长度(字节)
*    返 回 值: 无
*********************************************************************************************************
*/
static void sdFillData(uint8_t *pbuf, uint32_t len)
{
    uint32_t i;

    for(i = 0; i < len; i++) {
        pbuf[i] = (uint8_t)(i ^ (uint8_t)(i / SD_SECTOR_SIZE));
    }
}

/*
*********************************************************************************************************
*    函 数 名: sdCheckData
*    功能说明: 校验读回的数据与 sdFillData 生成的数据是否一致
*    形    参: pbuf - 读回的数据缓冲区
*              len  - 数据总长度(字节)
*    返 回 值: 1=一致，0=不一致
*********************************************************************************************************
*/
static uint8_t sdCheckData(const uint8_t *pbuf, uint32_t len)
{
    uint32_t i;
    uint8_t expect;

    for(i = 0; i < len; i++) {
        expect = (uint8_t)(i ^ (uint8_t)(i / SD_SECTOR_SIZE));
        if(pbuf[i] != expect) {
            printf("Verify failed at offset %u: 0x%02X, expect 0x%02X\r\n",
                   (unsigned int)i, pbuf[i], expect);
            return 0u;
        }
    }
    return 1u;
}

/*
*********************************************************************************************************
*    函 数 名: sdCardTypeStr
*    功能说明: 卡类型转字符串，便于串口打印
*    形    参: cardtype - 卡类型枚举
*    返 回 值: 类型名称字符串
*********************************************************************************************************
*/
static const char *sdCardTypeStr(sdio_card_type_enum cardtype)
{
    switch(cardtype) {
    case SDIO_STD_CAPACITY_SD_CARD_V1_1:
        return "SDSC V1.1";
    case SDIO_STD_CAPACITY_SD_CARD_V2_0:
        return "SDSC V2.0";
    case SDIO_HIGH_CAPACITY_SD_CARD:
        return "SDHC/SDXC";
    case SDIO_SECURE_DIGITAL_IO_CARD:
        return "SDIO card";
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
*    函 数 名: sdSingleBlockTest
*    功能说明: 单块写-读-比对测试（512 字节），验证 CMD24/CMD17 通路
*    形    参: 无
*    返 回 值: SD_TEST_PASS 成功，SD_TEST_FAIL 失败
*********************************************************************************************************
*/
static uint8_t sdSingleBlockTest(void)
{
    sd_error_enum status;
    uint32_t sector, tick_start, tick_used;

    if(0u == s_sdio_inited) {
        printf("Please run command 1 to init card first!\r\n");
        return SD_TEST_FAIL;
    }

    sector = s_sdio_base_sector;

    sdFillData((uint8_t *)s_sdio_buf, SD_SECTOR_SIZE);
    tick_start = HAL_GetTick();
    status = sd_write_sectors((const uint8_t *)s_sdio_buf, sector, 1u);
    tick_used = HAL_GetTick() - tick_start;
    if(SD_OK != status) {
        printf("Write single block failed, sector=%u, err=%d\r\n",
               (unsigned int)sector, (int)status);
        return SD_TEST_FAIL;
    }
    printf("Write single block ok, sector=%u, time=%ums\r\n",
           (unsigned int)sector, (unsigned int)tick_used);

    memset(s_sdio_buf, 0, SD_SECTOR_SIZE);
    tick_start = HAL_GetTick();
    status = sd_read_sectors((uint8_t *)s_sdio_buf, sector, 1u);
    tick_used = HAL_GetTick() - tick_start;
    if(SD_OK != status) {
        printf("Read single block failed, sector=%u, err=%d\r\n",
               (unsigned int)sector, (int)status);
        return SD_TEST_FAIL;
    }
    printf("Read single block ok, time=%ums\r\n", (unsigned int)tick_used);

    if(0u == sdCheckData((const uint8_t *)s_sdio_buf, SD_SECTOR_SIZE)) {
        printf("Single block verify failed!\r\n");
        return SD_TEST_FAIL;
    }
    printf("Single block verify ok\r\n");
    return SD_TEST_PASS;
}

/*
*********************************************************************************************************
*    函 数 名: sdMultiBlockTest
*    功能说明: 多块写-读-比对测试（16 块 8KB），验证 CMD25/CMD18 通路与 CRC
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
static void sdMultiBlockTest(void)
{
    sd_error_enum status;
    uint32_t sector, len, tick_start, tick_used;

    if(0u == s_sdio_inited) {
        printf("Please run command 1 to init card first!\r\n");
        return;
    }

    sector = s_sdio_base_sector;
    len = SDIO_TEST_BLOCK_NUM * SD_SECTOR_SIZE;

    sdFillData((uint8_t *)s_sdio_buf, len);
    tick_start = HAL_GetTick();
    status = sd_write_sectors((const uint8_t *)s_sdio_buf, sector, SDIO_TEST_BLOCK_NUM);
    tick_used = HAL_GetTick() - tick_start;
    if(SD_OK != status) {
        printf("Write multi block failed, sector=%u, err=%d\r\n",
               (unsigned int)sector, (int)status);
        return;
    }
    printf("Write %u block ok, time=%ums, speed=%uKB/s\r\n",
           (unsigned int)SDIO_TEST_BLOCK_NUM, (unsigned int)tick_used,
           (unsigned int)((len * 1000u) / ((tick_used ? tick_used : 1u) * 1024u)));

    memset(s_sdio_buf, 0, len);
    tick_start = HAL_GetTick();
    status = sd_read_sectors((uint8_t *)s_sdio_buf, sector, SDIO_TEST_BLOCK_NUM);
    tick_used = HAL_GetTick() - tick_start;
    if(SD_OK != status) {
        printf("Read multi block failed, sector=%u, err=%d\r\n",
               (unsigned int)sector, (int)status);
        return;
    }
    printf("Read %u block ok, time=%ums, speed=%uKB/s\r\n",
           (unsigned int)SDIO_TEST_BLOCK_NUM, (unsigned int)tick_used,
           (unsigned int)((len * 1000u) / ((tick_used ? tick_used : 1u) * 1024u)));

    if(0u == sdCheckData((const uint8_t *)s_sdio_buf, len)) {
        printf("Multi block verify failed!\r\n");
        return;
    }
    printf("Multi block verify ok\r\n");
}

/*
*********************************************************************************************************
*    函 数 名: sdWriteTestData
*    功能说明: 在测试区写入 1KB 测试数据，供命令 5 查看
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
static void sdWriteTestData(void)
{
    sd_error_enum status;
    uint32_t sector, len, tick_start, tick_used;

    if(0u == s_sdio_inited) {
        printf("Please run command 1 to init card first!\r\n");
        return;
    }

    sector = s_sdio_base_sector;
    len = SDIO_TEST_VIEW_SECTOR * SD_SECTOR_SIZE;

    sdFillData((uint8_t *)s_sdio_buf, len);
    tick_start = HAL_GetTick();
    status = sd_write_sectors((const uint8_t *)s_sdio_buf, sector, SDIO_TEST_VIEW_SECTOR);
    tick_used = HAL_GetTick() - tick_start;

    if(SD_OK != status) {
        printf("Write test data failed, err=%d\r\n", (int)status);
        return;
    }
    printf("Write %u bytes ok, time=%ums\r\n", (unsigned int)len, (unsigned int)tick_used);
}

/*
*********************************************************************************************************
*    函 数 名: sdViewData
*    功能说明: 读取并显示 1KB 数据，每行 32 字节
*    形    参: sector - 起始扇区号
*    返 回 值: 无
*********************************************************************************************************
*/
static void sdViewData(uint32_t sector)
{
    sd_error_enum status;
    uint32_t i, len;

    if(0u == s_sdio_inited) {
        printf("Please run command 1 to init card first!\r\n");
        return;
    }

    len = SDIO_TEST_VIEW_SECTOR * SD_SECTOR_SIZE;
    status = sd_read_sectors((uint8_t *)s_sdio_buf, sector, SDIO_TEST_VIEW_SECTOR);
    if(SD_OK != status) {
        printf("Read data failed, sector=%u, err=%d\r\n", (unsigned int)sector, (int)status);
        return;
    }

    printf("Sector: %u; Data length = %u\r\n", (unsigned int)sector, (unsigned int)len);
    for(i = 0; i < len; i++) {
        printf(" %02X", ((uint8_t *)s_sdio_buf)[i]);

        if((i & 31u) == 31u) {
            printf("\r\n");    /* 每行显示 32 字节数据 */
        } else if((i & 31u) == 15u) {
            printf(" - ");
        }
    }
}

/*
*********************************************************************************************************
*    函 数 名: sdReadSpeedTest
*    功能说明: 顺序读取测试区 1MB 数据，统计读速度
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
static void sdReadSpeedTest(void)
{
    sd_error_enum status = SD_OK;
    uint32_t sector, i, len, tick_start, tick_used, bytes;

    if(0u == s_sdio_inited) {
        printf("Please run command 1 to init card first!\r\n");
        return;
    }

    sector = s_sdio_base_sector;
    len = SDIO_TEST_BLOCK_NUM * SD_SECTOR_SIZE;
    bytes = SDIO_TEST_SPEED_SECTOR * SD_SECTOR_SIZE;

    tick_start = HAL_GetTick();
    for(i = 0; i < (SDIO_TEST_SPEED_SECTOR / SDIO_TEST_BLOCK_NUM); i++) {
        status = sd_read_sectors((uint8_t *)s_sdio_buf,
                                 sector + i * SDIO_TEST_BLOCK_NUM, SDIO_TEST_BLOCK_NUM);
        if(SD_OK != status) {
            break;
        }
        FeedFwdgt();
    }
    tick_used = HAL_GetTick() - tick_start;

    if(SD_OK != status) {
        printf("Read speed test failed, err=%d\r\n", (int)status);
        return;
    }
    printf("Data length: %uKB, Read time: %ums, Read speed: %uKB/s\r\n",
           (unsigned int)(bytes / 1024u), (unsigned int)tick_used,
           (unsigned int)((bytes * 1000u) / ((tick_used ? tick_used : 1u) * 1024u)));
}

/*
*********************************************************************************************************
*    函 数 名: sdWriteSpeedTest
*    功能说明: 向测试区顺序写入 1MB 数据，统计写速度
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
static void sdWriteSpeedTest(void)
{
    sd_error_enum status = SD_OK;
    uint32_t sector, i, len, tick_start, tick_used, bytes;

    if(0u == s_sdio_inited) {
        printf("Please run command 1 to init card first!\r\n");
        return;
    }

    sector = s_sdio_base_sector;
    len = SDIO_TEST_BLOCK_NUM * SD_SECTOR_SIZE;
    bytes = SDIO_TEST_SPEED_SECTOR * SD_SECTOR_SIZE;

    sdFillData((uint8_t *)s_sdio_buf, len);

    tick_start = HAL_GetTick();
    for(i = 0; i < (SDIO_TEST_SPEED_SECTOR / SDIO_TEST_BLOCK_NUM); i++) {
        status = sd_write_sectors((const uint8_t *)s_sdio_buf,
                                  sector + i * SDIO_TEST_BLOCK_NUM, SDIO_TEST_BLOCK_NUM);
        if(SD_OK != status) {
            break;
        }
        FeedFwdgt();
    }
    tick_used = HAL_GetTick() - tick_start;

    if(SD_OK != status) {
        printf("Write speed test failed, err=%d\r\n", (int)status);
        return;
    }
    printf("Data length: %uKB, Write time: %ums, Write speed: %uKB/s\r\n",
           (unsigned int)(bytes / 1024u), (unsigned int)tick_used,
           (unsigned int)((bytes * 1000u) / ((tick_used ? tick_used : 1u) * 1024u)));
}

/*
*********************************************************************************************************
*    函 数 名: sdDispMenu
*    功能说明: 显示操作提示菜单
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
static void sdDispMenu(void)
{
    printf("\r\n*******************************************\r\n");
    printf("Please select command:\r\n");
    printf("[1 - Init card and show information]\r\n");
    printf("[2 - Single block write/read/verify, 512B]\r\n");
    printf("[3 - Multi block write/read/verify, %u block]\r\n", (unsigned int)SDIO_TEST_BLOCK_NUM);
    printf("[4 - Write 1KB test data at test area]\r\n");
    printf("[5 - Read 1KB and display]\r\n");
    printf("[6 - Read speed test, 1MB]\r\n");
    printf("[7 - Write speed test, 1MB]\r\n");
    printf("[Z - Read previous 1KB, sector auto decrease]\r\n");
    printf("[X - Read next 1KB, sector auto increase]\r\n");
    printf("Any other key - show command menu\r\n");
    printf("\r\n");
}

/***************************** 蜂鸟 www.flybee.com (END OF FILE) *********************************/
