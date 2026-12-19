/*
*********************************************************************************************************
*    函 数 名: LKT4305 软件 IIC 底层驱动模块
*    功能说明: bsp_lkt_iic.c
*    形    参: V1.0
*    返 回 值: 提供 LKT4305 软件 IIC 引脚、位时序、帧读写与总线恢复
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-08   zb/zh    新建：从 lkt4305.c 移入软件 IIC 底层时序与总线恢复
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/

#include "bsp_lkt_iic.h"
#include "bsp.h"

/* 板级引脚：PF7=SDA，PF9=SCL，开漏上拉；总线恢复时复位脚为 PC0 */
#define LKT_IIC_GPIO_CLK            RCU_GPIOF
#define LKT_IIC_GPIO                GPIOF
#define LKT_IIC_SDA_PIN             GPIO_PIN_7
#define LKT_IIC_SCL_PIN             GPIO_PIN_9
#define LKT_IIC_RST_PORT            GPIOC
#define LKT_IIC_RST_PIN             GPIO_PIN_0

#define LKT_IIC_SCL_HIGH_GUARD      500000U
#define LKT_IIC_ACK_TIMEOUT_MS      300U
#define LKT_IIC_READ_DELAY_MS       10U
#define LKT_IIC_RETRY_DELAY_MS      5U

static uint8_t s_iic_fault = 0U;      /* 1=SCL 长时间被拉低，本帧无效 */

/*
*********************************************************************************************************
*    函 数 名: lkt_iic_sda
*    功能说明: 设置软件 IIC 的 SDA 引脚电平
*    形    参: v 0-低电平 1-高电平
*    返 回 值: 无
*********************************************************************************************************
*/
static void lkt_iic_sda(uint8_t v)
{
    gpio_bit_write(LKT_IIC_GPIO, LKT_IIC_SDA_PIN, v ? SET : RESET);
}

/*
*********************************************************************************************************
*    函 数 名: lkt_iic_scl
*    功能说明: 设置软件 IIC 的 SCL 引脚电平
*    形    参: v 0-低电平 1-高电平
*    返 回 值: 无
*********************************************************************************************************
*/
static void lkt_iic_scl(uint8_t v)
{
    gpio_bit_write(LKT_IIC_GPIO, LKT_IIC_SCL_PIN, v ? SET : RESET);
}

/*
*********************************************************************************************************
*    函 数 名: lkt_iic_sda_read
*    功能说明: 读取软件 IIC 的 SDA 引脚电平
*    形    参: 无
*    返 回 值: 0-低电平 1-高电平
*********************************************************************************************************
*/
static uint8_t lkt_iic_sda_read(void)
{
    return gpio_input_bit_get(LKT_IIC_GPIO, LKT_IIC_SDA_PIN) ? 1U : 0U;
}

/*
*********************************************************************************************************
*    函 数 名: lkt_iic_scl_read
*    功能说明: 读取软件 IIC 的 SCL 引脚电平，用于等待时钟延展结束
*    形    参: 无
*    返 回 值: 0-低电平 1-高电平
*********************************************************************************************************
*/
static uint8_t lkt_iic_scl_read(void)
{
    return gpio_input_bit_get(LKT_IIC_GPIO, LKT_IIC_SCL_PIN) ? 1U : 0U;
}

/*
*********************************************************************************************************
*    函 数 名: lkt_iic_dly
*    功能说明: 软件 IIC 位时序延时(约 5us)
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
static void lkt_iic_dly(void)
{
    delay_us(5);
}

/*
*********************************************************************************************************
*    函 数 名: lkt_iic_scl_high
*    功能说明: 释放 SCL 后等待引脚真正变高，兼容从机时钟延展
*    形    参: 无
*    返 回 值: 1-SCL 已为高 0-等待超时并置位 s_iic_fault
*********************************************************************************************************
*/
static uint8_t lkt_iic_scl_high(void)
{
    uint32_t guard;

    lkt_iic_scl(1U);
    for (guard = 0U; guard < LKT_IIC_SCL_HIGH_GUARD; guard++)
    {
        if (lkt_iic_scl_read() != 0U)
        {
            lkt_iic_dly();
            return 1U;
        }
        delay_us(1);
    }
    s_iic_fault = 1U;
    return 0U;
}

/*
*********************************************************************************************************
*    函 数 名: lkt_iic_start
*    功能说明: 产生 IIC START 条件(SCL 为高时 SDA 由高变低)
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
static void lkt_iic_start(void)
{
    lkt_iic_sda(1U); lkt_iic_scl_high();
    lkt_iic_sda(0U); lkt_iic_dly();
    lkt_iic_scl(0U); lkt_iic_dly();
}

/*
*********************************************************************************************************
*    函 数 名: lkt_iic_stop
*    功能说明: 产生 IIC STOP 条件(SCL 为高时 SDA 由低变高)
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
static void lkt_iic_stop(void)
{
    lkt_iic_scl(0U); lkt_iic_sda(0U); lkt_iic_dly();
    lkt_iic_scl_high();
    lkt_iic_sda(1U); lkt_iic_dly();
}

/*
*********************************************************************************************************
*    函 数 名: lkt_iic_wr
*    功能说明: 向 IIC 总线写一个字节并读取第 9 位 ACK
*    形    参: b 待写字节
*    返 回 值: 0-收到 ACK 1-NACK 或总线卡住
*********************************************************************************************************
*/
static uint8_t lkt_iic_wr(uint8_t b)
{
    uint8_t i;
    uint8_t ack = 1U;

    for (i = 0U; i < 8U; i++)
    {
        lkt_iic_sda((b & 0x80U) ? 1U : 0U);
        lkt_iic_dly();
        if (lkt_iic_scl_high() == 0U) goto wr_out;
        lkt_iic_scl(0U); lkt_iic_dly();
        b = (uint8_t)(b << 1);
    }
    lkt_iic_sda(1U); lkt_iic_dly();
    if (lkt_iic_scl_high() == 0U) goto wr_out;
    ack = lkt_iic_sda_read();
wr_out:
    lkt_iic_scl(0U); lkt_iic_dly();
    return ack;
}

/*
*********************************************************************************************************
*    函 数 名: lkt_iic_rd
*    功能说明: 从 IIC 总线读取一个字节并发送 ACK/NACK
*    形    参: send_ack 1-回 ACK(继续读) 0-回 NACK(最后一字节)
*    返 回 值: 读取的字节；0xFF 表示总线卡住
*********************************************************************************************************
*/
static uint8_t lkt_iic_rd(uint8_t send_ack)
{
    uint8_t i;
    uint8_t b = 0U;

    lkt_iic_sda(1U); lkt_iic_dly();
    for (i = 0U; i < 8U; i++)
    {
        if (lkt_iic_scl_high() == 0U) return 0xFFU;
        b = (uint8_t)((b << 1) | lkt_iic_sda_read());
        lkt_iic_scl(0U); lkt_iic_dly();
    }
    lkt_iic_sda(send_ack ? 0U : 1U);
    lkt_iic_dly();
    if (lkt_iic_scl_high() == 0U) return 0xFFU;
    lkt_iic_scl(0U); lkt_iic_dly();
    lkt_iic_sda(1U);
    return b;
}

/*
*********************************************************************************************************
*    函 数 名: bsp_lkt_iic_init
*    功能说明: 配置 PF7(SDA)/PF9(SCL) 为开漏上拉的软件 IIC 引脚
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void bsp_lkt_iic_init(void)
{
    rcu_periph_clock_enable(LKT_IIC_GPIO_CLK);
    gpio_mode_set(LKT_IIC_GPIO, GPIO_MODE_OUTPUT, GPIO_PUPD_PULLUP,
                  LKT_IIC_SDA_PIN | LKT_IIC_SCL_PIN);
    gpio_output_options_set(LKT_IIC_GPIO, GPIO_OTYPE_OD, GPIO_OSPEED_50MHZ,
                            LKT_IIC_SDA_PIN | LKT_IIC_SCL_PIN);
    lkt_iic_sda(1U);
    lkt_iic_scl(1U);
    delay_ms(2);
}

/*
*********************************************************************************************************
*    函 数 名: bsp_lkt_iic_recover
*    功能说明: SCL 被从机长期拉低时补 9 个时钟并硬件复位芯片，结束后 SCL/SDA 回到空闲高电平
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void bsp_lkt_iic_recover(void)
{
    uint8_t i;

    lkt_iic_sda(1U);
    for (i = 0U; i < 9U; i++)
    {
        lkt_iic_scl(0U); lkt_iic_dly();
        lkt_iic_scl(1U); lkt_iic_dly();
        if (lkt_iic_scl_read() != 0U) break;
    }
    lkt_iic_stop();
    gpio_bit_reset(LKT_IIC_RST_PORT, LKT_IIC_RST_PIN);
    delay_ms(10);
    gpio_bit_set(LKT_IIC_RST_PORT, LKT_IIC_RST_PIN);
    delay_ms(20);
    lkt_iic_sda(1U);
    lkt_iic_scl(1U);
    s_iic_fault = 0U;
}

/*
*********************************************************************************************************
*    函 数 名: bsp_lkt_iic_write_frame
*    功能说明: 向 0x50 写地址发送一帧数据(调用方已组装 2 字节长度域)，失败时按故障类型恢复总线
*    形    参: data 待发送帧，len 帧长
*    返 回 值: 0- ACK 正常 -1- NACK 或总线故障
*********************************************************************************************************
*/
int8_t bsp_lkt_iic_write_frame(const uint8_t *data, uint16_t len)
{
    uint16_t i;
    uint8_t ack;

    if ((data == 0) || (len == 0U)) return -1;

    bsp_lkt_iic_init();
    s_iic_fault = 0U;

    lkt_iic_start();
    ack = lkt_iic_wr(BSP_LKT_IIC_ADDR_W);
    for (i = 0U; (i < len) && (ack == 0U); i++)
    {
        ack = lkt_iic_wr(data[i]);
    }
    lkt_iic_stop();

    if ((ack != 0U) || (s_iic_fault != 0U))
    {
        if (s_iic_fault != 0U) bsp_lkt_iic_recover();
        return -1;
    }
    return 0;
}

/*
*********************************************************************************************************
*    函 数 名: bsp_lkt_iic_read_frame
*    功能说明: 从 0x51 读地址读取一帧(前 2 字节为长度域)，在一次 START/STOP 内读完，带 300ms 重试
*    形    参: buf 响应缓冲，buf_size 缓冲长度，frame_len 输出实际帧长(含长度域)
*    返 回 值: 0-成功 -1-超时/NACK/总线故障
*********************************************************************************************************
*/
int8_t bsp_lkt_iic_read_frame(uint8_t *buf, uint16_t buf_size, uint16_t *frame_len)
{
    uint16_t i;
    uint16_t rlen;
    uint8_t ack;
    uint8_t len_hi;
    uint8_t len_lo;
    uint32_t start;

    if ((buf == 0) || (frame_len == 0) || (buf_size < 2U)) return -1;
    *frame_len = 0U;

    delay_ms(LKT_IIC_READ_DELAY_MS);
    start = HAL_GetTick();
    while ((HAL_GetTick() - start) < LKT_IIC_ACK_TIMEOUT_MS)
    {
        lkt_iic_start();
        ack = lkt_iic_wr(BSP_LKT_IIC_ADDR_R);
        if (s_iic_fault != 0U) break;

        if (ack == 0U)
        {
            len_hi = lkt_iic_rd(1U);
            len_lo = lkt_iic_rd(1U);
            if (s_iic_fault != 0U) break;

            rlen = (uint16_t)(((uint16_t)len_hi << 8) | len_lo);
            if ((rlen >= 2U) && (rlen <= buf_size))
            {
                for (i = 0U; i < rlen; i++)
                {
                    buf[i] = lkt_iic_rd(((uint16_t)(i + 1U) == rlen) ? 0U : 1U);
                    if (s_iic_fault != 0U) break;
                }
                lkt_iic_stop();
                if (s_iic_fault != 0U) break;

                *frame_len = rlen;
                return 0;
            }
        }
        lkt_iic_stop();
        delay_ms(LKT_IIC_RETRY_DELAY_MS);
    }

    if (s_iic_fault != 0U) bsp_lkt_iic_recover();
    return -1;
}
/******************************************  (END OF FILE) **********************************************/
