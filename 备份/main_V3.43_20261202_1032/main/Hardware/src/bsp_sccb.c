/*
*********************************************************************************************************
*    函 数 名: OV5640 SCCB 接口模块
*    功能说明: bsp_sccb.c
*    形    参: V1.2
*    返 回 值: 通过 PB6/PB7 软件模拟 SCCB，供 OV5640 读写寄存器
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-01   zb/zh    新建，适配雅江通用板 PB6/PB7
*        V1.1    2026-12-01   zb/zh    按参考例程改为 PA7(SCL)/PC4(SDA)
*        V1.2    2026-12-01   zb/zh    现场 ID 读取失败，回退本板实际引脚 PB6/PB7
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/
#include "bsp_sccb.h"
#include "bsp_core_dwt.h"

/*
*********************************************************************************************************
*    函 数 名: sccb_delay
*    功能说明: SCCB 位速率延时
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
static void sccb_delay(void)
{
    dwt_delay_us(5);
}

/*
*********************************************************************************************************
*    函 数 名: bsp_InitSCCB
*    功能说明: 初始化 SCCB 的 IO 口
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void bsp_InitSCCB(void)
{
    rcu_periph_clock_enable(SCCB_SCL_GPIO_CLK);
    rcu_periph_clock_enable(SCCB_SDA_GPIO_CLK);

    /* SCL 推挽输出 */
    gpio_mode_set(SCCB_SCL_GPIO_PORT, GPIO_MODE_OUTPUT, GPIO_PUPD_PULLUP, SCCB_SCL_GPIO_PIN);
    gpio_output_options_set(SCCB_SCL_GPIO_PORT, GPIO_OTYPE_PP, GPIO_OSPEED_50MHZ, SCCB_SCL_GPIO_PIN);

    /* SDA 开漏输出，释放总线后可直接读取外部电平 */
    gpio_mode_set(SCCB_SDA_GPIO_PORT, GPIO_MODE_OUTPUT, GPIO_PUPD_PULLUP, SCCB_SDA_GPIO_PIN);
    gpio_output_options_set(SCCB_SDA_GPIO_PORT, GPIO_OTYPE_OD, GPIO_OSPEED_50MHZ, SCCB_SDA_GPIO_PIN);

    SCCB_SCL(1);
    SCCB_SDA(1);
    sccb_delay();
    sccb_stop();
}

/*
*********************************************************************************************************
*    函 数 名: sccb_start
*    功能说明: 产生 SCCB 起始信号
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void sccb_start(void)
{
    SCCB_SDA(1);
    SCCB_SCL(1);
    sccb_delay();
    SCCB_SDA(0);
    sccb_delay();
    SCCB_SCL(0);
    sccb_delay();
}

/*
*********************************************************************************************************
*    函 数 名: sccb_stop
*    功能说明: 产生 SCCB 停止信号
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void sccb_stop(void)
{
    SCCB_SDA(0);
    sccb_delay();
    SCCB_SCL(1);
    sccb_delay();
    SCCB_SDA(1);
    sccb_delay();
}

/*
*********************************************************************************************************
*    函 数 名: sccb_nack
*    功能说明: 读完毕后发送不应答信号
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void sccb_nack(void)
{
    SCCB_SDA(1);
    sccb_delay();
    SCCB_SCL(1);
    sccb_delay();
    SCCB_SCL(0);
    sccb_delay();
}

/*
*********************************************************************************************************
*    函 数 名: sccb_send_byte
*    功能说明: SCCB 发送一个字节并读取应答位
*    形    参: data : 待发送字节
*    返 回 值: 0=收到 ACK，1=未收到 ACK
*********************************************************************************************************
*/
uint8_t sccb_send_byte(uint8_t data)
{
    uint8_t i;
    uint8_t res;

    for (i = 0; i < 8; i++)
    {
        SCCB_SDA((data & 0x80) >> 7);
        sccb_delay();
        SCCB_SCL(1);
        sccb_delay();
        SCCB_SCL(0);
        data <<= 1;
    }

    SCCB_SDA(1);
    sccb_delay();
    SCCB_SCL(1);
    sccb_delay();

    res = (SCCB_READ_SDA != 0) ? 1 : 0;

    SCCB_SCL(0);
    return res;
}

/*
*********************************************************************************************************
*    函 数 名: sccb_read_byte
*    功能说明: SCCB 读取一个字节
*    形    参: 无
*    返 回 值: 读到的字节
*********************************************************************************************************
*/
uint8_t sccb_read_byte(void)
{
    uint8_t i;
    uint8_t receive = 0;

    for (i = 0; i < 8; i++)
    {
        receive <<= 1;
        SCCB_SCL(1);
        sccb_delay();

        if (SCCB_READ_SDA)
        {
            receive++;
        }

        SCCB_SCL(0);
        sccb_delay();
    }

    return receive;
}
/*****************************************  (END OF FILE) *********************************************/
