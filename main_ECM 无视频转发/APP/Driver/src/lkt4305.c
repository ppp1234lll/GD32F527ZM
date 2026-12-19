/*
*********************************************************************************************************
*    函 数 名: LKT4305-GM 国密芯片驱动（SPI4）
*    功能说明: lkt4305.c
*    形    参: V1.0
*    返 回 值: 提供 APDU 交互与 SM4 密钥写入、加解密（ECB，芯片内完成）
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-02   zb/zh    新建：手册5.4节 SM4 指令(80D4写密钥 / 0088加解密)，CS=PC3 RST=PC0 BUSY=PC2
*        V1.1    2026-12-03   zb/zh    dummy 改为静态避免 DMA 踩栈、BUSY 等待改 HAL_GetTick 超时、SPI4 访问加互斥锁
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/

#include "./Driver/inc/lkt4305.h"
#include "bsp.h"
#include "bsp_hspi4.h"
#include "main.h"

/* 板级引脚：SPI4_SCK PF7 / MISO PF8 / MOSI PF9；CS PC3 / RST PC0 / BUSY PC2 */
#define LKT_GPIO_CLK            RCU_GPIOC
#define LKT_CS_PORT             GPIOC
#define LKT_CS_PIN              GPIO_PIN_3
#define LKT_RST_PORT            GPIOC
#define LKT_RST_PIN             GPIO_PIN_0
#define LKT_BUSY_PORT           GPIOC
#define LKT_BUSY_PIN            GPIO_PIN_2

#define LKT_CS_LOW()            gpio_bit_reset(LKT_CS_PORT, LKT_CS_PIN)
#define LKT_CS_HIGH()           gpio_bit_set(LKT_CS_PORT, LKT_CS_PIN)
#define LKT_BUSY()              (gpio_input_bit_get(LKT_BUSY_PORT, LKT_BUSY_PIN) ? 1 : 0)

#define LKT_APDU_MAX            272
#define LKT_RESP_MAX            300
#define LKT_BUSY_TIMEOUT_MS     200U

static uint8_t s_tx[LKT_APDU_MAX];
static uint8_t s_rx[LKT_RESP_MAX];
static uint8_t s_dummy[LKT_RESP_MAX];
static uint8_t s_key_set = 0;
static SemaphoreHandle_t s_lkt_mutex = NULL;

static void lkt4305_lock(void)
{
    if ((s_lkt_mutex != NULL) && (xTaskGetSchedulerState() == taskSCHEDULER_RUNNING))
    {
        (void)xSemaphoreTake(s_lkt_mutex, portMAX_DELAY);
    }
}

static void lkt4305_unlock(void)
{
    if ((s_lkt_mutex != NULL) && (xTaskGetSchedulerState() == taskSCHEDULER_RUNNING))
    {
        (void)xSemaphoreGive(s_lkt_mutex);
    }
}

/*
*********************************************************************************************************
*    函 数 名: lkt4305_init
*    功能说明: 初始化 SPI4 与芯片控制脚，硬件复位芯片
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void lkt4305_init(void)
{
    if (s_lkt_mutex == NULL)
    {
        s_lkt_mutex = xSemaphoreCreateMutex();
    }
    memset(s_dummy, 0xFF, sizeof(s_dummy));

    rcu_periph_clock_enable(LKT_GPIO_CLK);

    gpio_mode_set(LKT_CS_PORT, GPIO_MODE_OUTPUT, GPIO_PUPD_NONE, LKT_CS_PIN);
    gpio_output_options_set(LKT_CS_PORT, GPIO_OTYPE_PP, GPIO_OSPEED_50MHZ, LKT_CS_PIN);
    LKT_CS_HIGH();

    gpio_mode_set(LKT_RST_PORT, GPIO_MODE_OUTPUT, GPIO_PUPD_NONE, LKT_RST_PIN);
    gpio_output_options_set(LKT_RST_PORT, GPIO_OTYPE_PP, GPIO_OSPEED_50MHZ, LKT_RST_PIN);
    gpio_bit_reset(LKT_RST_PORT, LKT_RST_PIN);
    delay_ms(10);
    gpio_bit_set(LKT_RST_PORT, LKT_RST_PIN);
    delay_ms(20);

    gpio_mode_set(LKT_BUSY_PORT, GPIO_MODE_INPUT, GPIO_PUPD_PULLUP, LKT_BUSY_PIN);

    bsp_InitHSPI4();
    s_key_set = 0;
}

/*
*********************************************************************************************************
*    函 数 名: lkt4305_wait_busy
*    功能说明: 等待 BUSY 达到指定电平
*    形    参: level 期望电平
*    返 回 值: 0-成功 -1-超时
*********************************************************************************************************
*/
static int8_t lkt4305_wait_busy(uint8_t level)
{
    uint32_t i;
    uint32_t start_tick;

    /* 短忙等覆盖微秒级响应，避免频繁切任务 */
    for (i = 0; i < 2000U; i++)
    {
        if (LKT_BUSY() == level) return 0;
    }

    start_tick = HAL_GetTick();
    while ((HAL_GetTick() - start_tick) < LKT_BUSY_TIMEOUT_MS)
    {
        if (LKT_BUSY() == level) return 0;
        if (xTaskGetSchedulerState() == taskSCHEDULER_RUNNING)
        {
            vTaskDelay(1);
        }
    }
    return (LKT_BUSY() == level) ? 0 : -1;
}

/*
*********************************************************************************************************
*    函 数 名: lkt4305_apdu
*    功能说明: 发送一条 APDU 并读取响应；61XX 自动发 GETRESPONSE 取回数据（调用方需持 s_lkt_mutex）
*    形    参: apdu APDU 字节串(CLA INS P1 P2 Lc Data)，apdu_len 长度
*              resp 响应缓冲，resp_len 输出实际长度(含 SW1SW2)
*    返 回 值: 0-成功(响应 SW=9000) -1-失败
*********************************************************************************************************
*/
static int8_t lkt4305_apdu(const uint8_t *apdu, uint16_t apdu_len, uint8_t *resp, uint16_t *resp_len)
{
    uint16_t rlen, i, retry;

    if ((apdu_len == 0) || (apdu_len + 2 > LKT_APDU_MAX)) return -1;
    if (lkt4305_wait_busy(1) != 0) return -1;

    memset(s_tx, 0, sizeof(s_tx));
    s_tx[0] = (uint8_t)(apdu_len >> 8);
    s_tx[1] = (uint8_t)(apdu_len & 0xFF);
    memcpy(s_tx + 2, apdu, apdu_len);

    LKT_CS_LOW();
    HSPI4_Transfer_Buffer(s_tx, s_rx, (uint16_t)(apdu_len + 2));  /* 前两字节为后续长度 */

    if (lkt4305_wait_busy(0) != 0) { LKT_CS_HIGH(); return -1; }

    HSPI4_Transfer_Buffer(s_dummy, s_rx, 2);                      /* 响应长度 */
    rlen = ((uint16_t)s_rx[0] << 8) | s_rx[1];
    if ((rlen == 0) || (rlen > LKT_RESP_MAX - 2)) { LKT_CS_HIGH(); return -1; }

    HSPI4_Transfer_Buffer(s_dummy, s_rx, rlen);                   /* 响应数据 + SW1SW2 */
    LKT_CS_HIGH();

    /* 61XX：有 XX 字节数据待取 */
    for (retry = 0; (retry < 4) && (rlen >= 2) && (s_rx[0] == 0x61); retry++)
    {
        uint8_t get[5] = {0x00, 0xC0, 0x00, 0x00, s_rx[1]};
        uint16_t n;

        if (lkt4305_apdu(get, sizeof(get), resp, resp_len) != 0) return -1;
        n = *resp_len;
        if (n < 2) return -1;
        return 0;   /* 递归已取回数据与 SW */
    }

    for (i = 0; i < rlen; i++) resp[i] = s_rx[i];
    *resp_len = rlen;

    if ((rlen < 2) || (resp[rlen - 2] != 0x90) || (resp[rlen - 1] != 0x00)) return -1;
    return 0;
}

/*
*********************************************************************************************************
*    函 数 名: lkt4305_present
*    功能说明: 探测芯片是否在线（取 4 字节随机数 0084000004）
*    形    参: 无
*    返 回 值: 1-在线 0-不在线
*********************************************************************************************************
*/
uint8_t lkt4305_present(void)
{
    uint8_t apdu[5] = {0x00, 0x84, 0x00, 0x00, 0x04};
    uint8_t resp[LKT_RESP_MAX];
    uint16_t rlen = 0;
    uint8_t ok;

    lkt4305_lock();
    ok = (lkt4305_apdu(apdu, sizeof(apdu), resp, &rlen) == 0) ? 1U : 0U;
    lkt4305_unlock();
    return ok;
}

/*
*********************************************************************************************************
*    函 数 名: lkt4305_sm4_set_key
*    功能说明: 写入 SM4 加密/解密密钥（手册5.4.1/5.4.2，P2=02 算法标识04）
*    形    参: key16 16 字节密钥
*    返 回 值: 0-成功 -1-失败
*********************************************************************************************************
*/
int8_t lkt4305_sm4_set_key(const uint8_t *key16)
{
    uint8_t apdu[5 + 5 + 16];
    uint8_t resp[LKT_RESP_MAX];
    uint16_t rlen = 0;
    int8_t ret = -1;

    if (key16 == 0) return -1;

    lkt4305_lock();
    /* 加密密钥：80 D4 01 02 15 30 F0 FA 01 04 + key（解密密钥 31 同样写一遍） */
    apdu[0] = 0x80; apdu[1] = 0xD4; apdu[2] = 0x01; apdu[3] = 0x02; apdu[4] = 0x15;
    apdu[5] = 0x30; apdu[6] = 0xF0; apdu[7] = 0xFA; apdu[8] = 0x01; apdu[9] = 0x04;
    memcpy(apdu + 10, key16, 16);
    if (lkt4305_apdu(apdu, sizeof(apdu), resp, &rlen) == 0)
    {
        apdu[5] = 0x31;
        if (lkt4305_apdu(apdu, sizeof(apdu), resp, &rlen) == 0)
        {
            s_key_set = 1;
            ret = 0;
        }
    }
    lkt4305_unlock();
    return ret;
}

/*
*********************************************************************************************************
*    函 数 名: lkt4305_sm4_crypt
*    功能说明: SM4 ECB 加/解密（手册5.4.3/5.4.4：00 88 P1 P2 Lc Data）
*    形    参: in 输入(长度必须是16倍数) len 长度 out 输出 encrypt 1-加密 0-解密
*    返 回 值: 0-成功 -1-失败
*********************************************************************************************************
*/
int8_t lkt4305_sm4_crypt(const uint8_t *in, uint16_t len, uint8_t *out, uint8_t encrypt)
{
    uint8_t apdu[5 + LKT_APDU_MAX];
    uint8_t resp[LKT_RESP_MAX];
    uint16_t rlen = 0;
    int8_t ret = -1;

    if ((in == 0) || (out == 0) || (len == 0) || (len > 240) || (len % 16 != 0)) return -1;

    lkt4305_lock();
    if (s_key_set != 0U)
    {
        apdu[0] = 0x00; apdu[1] = 0x88; apdu[2] = encrypt ? 0x00 : 0x01; apdu[3] = 0x02; apdu[4] = (uint8_t)len;
        memcpy(apdu + 5, in, len);

        if ((lkt4305_apdu(apdu, (uint16_t)(5 + len), resp, &rlen) == 0) && (rlen == (uint16_t)(len + 2)))
        {
            memcpy(out, resp, len);
            ret = 0;
        }
    }
    lkt4305_unlock();
    return ret;
}
/******************************************  (END OF FILE) **********************************************/
