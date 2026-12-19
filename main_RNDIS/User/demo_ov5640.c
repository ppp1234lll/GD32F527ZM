/*
*********************************************************************************************************
*    函 数 名: OV5640 摄像头演示程序
*    功能说明: demo_ov5640.c
*    形    参: V1.0
*    返 回 值: 通过串口打印 OV5640 ID/初始化结果，并验证 DCI/DMA 帧中断
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-01   zb/zh    新建，提供非阻塞自检与手动采集测试
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/
#include "demo_ov5640.h"
#include "main.h"
#include "bsp.h"
#include "./Driver/inc/ov5640.h"

/* DCI DMA 测试缓冲，DMA 要求 4 字节对齐 */
#define OV5640_TEST_DMA_WORDS           1024
static uint32_t s_ov5640_test_buf[OV5640_TEST_DMA_WORDS] __attribute__((aligned(4)));

/*
*********************************************************************************************************
*    函 数 名: ov5640_test_init
*    功能说明: 开机非阻塞自检：校验 ID、初始化 OV5640、切换 JPEG 模式后关闭摄像头
*    形    参: 无
*    返 回 值: 0=PASS，1=FAIL
*    说    明: 可在 start_bsp_init() 中用 configUSE_OV5640 控制是否调用
*********************************************************************************************************
*/
uint8_t ov5640_test_init(void)
{
    uint16_t id;

    printf("\r\n[OV5640] self test start\r\n");

    if (ov5640_init() != 0)
    {
        printf("[OV5640] init FAIL\r\n");
        ov5640_power_down(1);
        return 1;
    }

    id  = ((uint16_t)ov5640_read_reg(OV5640_CHIPIDH) << 8);
    id |= ov5640_read_reg(OV5640_CHIPIDL);

    if (id != OV5640_ID)
    {
        printf("[OV5640] ID FAIL: 0x%04X\r\n", id);
        ov5640_power_down(1);
        return 1;
    }

    ov5640_jpeg_mode();
    ov5640_outsize_set(16, 4, 640, 480);
    ov5640_test_pattern(1);
    dwt_delay_ms(20);
    ov5640_test_pattern(0);

    printf("[OV5640] self test PASS, ID=0x%04X\r\n", id);
    ov5640_power_down(1);
    return 0;
}

/*
*********************************************************************************************************
*    函 数 名: ov5640_test_capture
*    功能说明: 手动 DCI/DMA 采集测试：启动摄像头采集并等待 2 帧结束中断
*    形    参: timeout_ms : 等待超时(ms)
*    返 回 值: 0=PASS，1=FAIL
*    说    明: DCI 固定使用 DMA1_CH7，测试时不要开启 USART0 的 TX DMA
*********************************************************************************************************
*/
uint8_t ov5640_test_capture(uint16_t timeout_ms)
{
    uint32_t start_frame;
    uint32_t end_frame;
    uint16_t wait_cnt;

    printf("\r\n[OV5640] capture test start\r\n");

    if (ov5640_init() != 0)
    {
        printf("[OV5640] init FAIL\r\n");
        return 1;
    }

    ov5640_jpeg_mode();
    ov5640_outsize_set(16, 4, 640, 480);
    ov5640_test_pattern(1);

    bsp_InitDCI();
    bsp_DciDmaInit((uint32_t)s_ov5640_test_buf, 0, OV5640_TEST_DMA_WORDS, 2, 1);

    start_frame = bsp_DciGetFrameCount();
    bsp_DciStart();

    wait_cnt = 0;

    while ((bsp_DciGetFrameCount() - start_frame) < 2)
    {
        dwt_delay_ms(1);
        FeedFwdgt();

        if (++wait_cnt >= timeout_ms)
        {
            break;
        }
    }

    bsp_DciStop();
    end_frame = bsp_DciGetFrameCount();
    ov5640_test_pattern(0);
    ov5640_power_down(1);

    printf("[OV5640] capture frames=%d\r\n", (int)(end_frame - start_frame));

    if ((end_frame - start_frame) < 2)
    {
        printf("[OV5640] capture test FAIL\r\n");
        return 1;
    }

    printf("[OV5640] capture test PASS\r\n");
    return 0;
}
/*****************************************  (END OF FILE) *********************************************/
