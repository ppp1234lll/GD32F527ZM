/*
*********************************************************************************************************
*    函 数 名: LKT4305-GM 国密芯片驱动（SPI4）
*    功能说明: lkt4305.c
*    形    参: V1.25
*    返 回 值: 提供 IIC/SPI 可切换 APDU 交互与 SM4 密钥写入、加解密、硬件自测（ECB，芯片内完成）
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-02   zb/zh    新建：手册5.4节 SM4 指令(80D4写密钥 / 0088加解密)，CS=PC3 RST=PC0 BUSY=PC2
*        V1.1    2026-12-03   zb/zh    dummy 改静态避免 DMA 踩栈，BUSY 等待改 HAL_GetTick 超时，SPI4 访问加互斥锁
*        V1.3    2026-12-07   zb/zh    BUSY 电平约定改为宏，支持按芯片手册切换极性
*        V1.7    2026-12-07   zb/zh    按手册修正 SPI 帧结构(2字节长度+APDU)、Mode0、复位与片选时序
*        V1.16   2026-12-08   zb/zh    按手册修正 IIC 帧：写命令与读地址分帧、等待 SCL 变高、超时恢复总线
*        V1.17   2026-12-08   zb/zh    正式 APDU 通道由 SPI 切到 IIC(PF7=SDA PF9=SCL)，SM4 仍在芯片内完成
*        V1.18   2026-12-08   zb/zh    补充 IIC APDU 前置声明并清理多余 #endif，修复编译错误
*        V1.20   2026-12-08   zb/zh    修正密钥文件号为 LKCOS 标准 0000，0102 是密钥标识而非文件号
*        V1.21   2026-12-08   zb/zh    写密钥返回 6900 时用芯片内 SM4 自测复用已有密钥，支持重复上电
*        V1.22   2026-12-08   zb/zh    删除总线诊断代码；新增 LKT_COMM_IFACE 宏切换 IIC/SPI；
*                                      增加 lkt4305_sm4_selftest() 硬件 SM4 加解密自测
*        V1.23   2026-12-08   zb/zh    精简文件头修改记录，仅保留问题修复；补齐函数头注释
*        V1.24   2026-12-08   zb/zh    IIC 底层时序移至 bsp_lkt_iic.c/h，本文件仅保留芯片 APDU/密钥/SM4 操作
*        V1.25   2026-12-08   zb/zh    删除 SPI4 运行时极性切换调用，极性由 bsp_InitHSPI4() 固定为 mode0
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/

#include "./Driver/inc/lkt4305.h"
#include "bsp.h"
#include "bsp_hspi4.h"
#include "main.h"
#if (LKT_COMM_IFACE == LKT_COMM_IIC)
#include "bsp_lkt_iic.h"
#endif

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

/* BUSY 电平约定：仅 SPI 通道使用，IIC 通道不读 BUSY。
   LKT_BUSY_LEVEL_BEFORE : 发命令前等待的电平
   LKT_BUSY_LEVEL_AFTER  : 发完命令后等待的电平 */
#define LKT_BUSY_LEVEL_BEFORE   1U
#define LKT_BUSY_LEVEL_AFTER    0U

#if (LKT_COMM_IFACE != LKT_COMM_IIC) && (LKT_COMM_IFACE != LKT_COMM_SPI)
#error "LKT_COMM_IFACE must be LKT_COMM_IIC or LKT_COMM_SPI"
#endif

#if (LKT_COMM_IFACE == LKT_COMM_SPI)
static uint8_t s_tx[LKT_APDU_MAX];
static uint8_t s_dummy[LKT_RESP_MAX];
#elif (LKT_COMM_IFACE == LKT_COMM_IIC)
static uint8_t s_iic_tx[LKT_APDU_MAX];
#endif
static uint8_t s_rx[LKT_RESP_MAX];
static uint8_t s_key_set = 0;
static uint8_t s_keywarn_cnt = 0;       /* 仅用于限制"密钥未写入"日志条数，避免每条上行帧刷屏 */
static SemaphoreHandle_t s_lkt_mutex = NULL;

/*
*********************************************************************************************************
*    函 数 名: lkt4305_lock
*    功能说明: 调度器运行后获取 LKT4305 访问互斥锁
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
static void lkt4305_lock(void)
{
    if ((s_lkt_mutex != NULL) && (xTaskGetSchedulerState() == taskSCHEDULER_RUNNING))
    {
        (void)xSemaphoreTake(s_lkt_mutex, portMAX_DELAY);
    }
}

/*
*********************************************************************************************************
*    函 数 名: lkt4305_unlock
*    功能说明: 调度器运行后释放 LKT4305 访问互斥锁
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
static void lkt4305_unlock(void)
{
    if ((s_lkt_mutex != NULL) && (xTaskGetSchedulerState() == taskSCHEDULER_RUNNING))
    {
        (void)xSemaphoreGive(s_lkt_mutex);
    }
}

/* 正式 APDU 通道按 LKT_COMM_IFACE 选择，两个实现分别位于文件后部 */
#if (LKT_COMM_IFACE == LKT_COMM_IIC)
static int8_t lkt4305_iic_apdu(const uint8_t *apdu, uint16_t apdu_len,
                               uint8_t *resp, uint16_t *resp_len);
#else
static int8_t lkt4305_spi_apdu(const uint8_t *apdu, uint16_t apdu_len,
                               uint8_t *resp, uint16_t *resp_len);
#endif

/*
*********************************************************************************************************
*    函 数 名: lkt_pins_setup
*    功能说明: 配置 CS/RST/BUSY 三个控制脚
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
static void lkt_pins_setup(void)
{
    gpio_mode_set(LKT_CS_PORT, GPIO_MODE_OUTPUT, GPIO_PUPD_NONE, LKT_CS_PIN);
    gpio_output_options_set(LKT_CS_PORT, GPIO_OTYPE_PP, GPIO_OSPEED_50MHZ, LKT_CS_PIN);
    LKT_CS_HIGH();

    gpio_mode_set(LKT_RST_PORT, GPIO_MODE_OUTPUT, GPIO_PUPD_NONE, LKT_RST_PIN);
    gpio_output_options_set(LKT_RST_PORT, GPIO_OTYPE_PP, GPIO_OSPEED_50MHZ, LKT_RST_PIN);

    gpio_mode_set(LKT_BUSY_PORT, GPIO_MODE_INPUT, GPIO_PUPD_PULLUP, LKT_BUSY_PIN);
}

/*
*********************************************************************************************************
*    函 数 名: lkt4305_init
*    功能说明: 初始化芯片控制脚与所选通信接口，硬件复位芯片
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
#if (LKT_COMM_IFACE == LKT_COMM_SPI)
    memset(s_dummy, 0xFF, sizeof(s_dummy));
#endif

    rcu_periph_clock_enable(LKT_GPIO_CLK);
    lkt_pins_setup();

    /* 手册：RST 拉低 2~10ms 后拉高，复位操作 10ms 内完成 */
    gpio_bit_reset(LKT_RST_PORT, LKT_RST_PIN);
    delay_ms(10);
    gpio_bit_set(LKT_RST_PORT, LKT_RST_PIN);
    delay_ms(20);

#if (LKT_COMM_IFACE == LKT_COMM_IIC)
    bsp_lkt_iic_init();                 /* PF7=SDA PF9=SCL，开漏上拉 */
#else
    bsp_InitHSPI4();                    /* PF7=SCK PF8=MISO PF9=MOSI，模式0 */
#endif
    s_key_set = 0;
    s_keywarn_cnt = 0;
}

/*
*********************************************************************************************************
*    函 数 名: lkt4305_apdu
*    功能说明: 按 LKT_COMM_IFACE 发送 APDU 并读取响应；61XX 由底层取回数据（调用方需持 s_lkt_mutex）
*    形    参: apdu APDU 字节串(CLA INS P1 P2 Lc Data)，apdu_len 长度
*              resp 响应缓冲，resp_len 输出实际长度(含 SW1SW2)
*    返 回 值: 0-成功(响应 SW=9000) -1-失败
*********************************************************************************************************
*/
static int8_t lkt4305_apdu(const uint8_t *apdu, uint16_t apdu_len, uint8_t *resp, uint16_t *resp_len)
{
    if ((apdu == 0) || (resp == 0) || (resp_len == 0) ||
        (apdu_len == 0U) || (apdu_len > (LKT_APDU_MAX - 2U)))
    {
        return -1;
    }

#if (LKT_COMM_IFACE == LKT_COMM_IIC)
    return lkt4305_iic_apdu(apdu, apdu_len, resp, resp_len);
#else
    return lkt4305_spi_apdu(apdu, apdu_len, resp, resp_len);
#endif
}

#if (LKT_COMM_IFACE == LKT_COMM_SPI)
/*
*********************************************************************************************************
*    函 数 名: lkt4305_spi_wait_busy
*    功能说明: 等待 SPI 通道 BUSY 引脚到达指定电平，带超时保护
*    形    参: level 期望电平(0 或 1)
*    返 回 值: 1-到达期望电平 0-超时
*********************************************************************************************************
*/
static uint8_t lkt4305_spi_wait_busy(uint8_t level)
{
    uint32_t start = HAL_GetTick();

    while (LKT_BUSY() != level)
    {
        if ((HAL_GetTick() - start) >= LKT_BUSY_TIMEOUT_MS) return 0U;
    }
    return 1U;
}

/*
*********************************************************************************************************
*    函 数 名: lkt4305_spi_apdu_ex
*    功能说明: SPI 通道 APDU 收发：手册3.3.2 帧=2字节长度+APDU，发送后 CS 拉高，
*              等 BUSY 变低再重新拉低 CS 读长度+数据+SW；61XX 递归取回剩余数据
*    形    参: apdu APDU 字节串，apdu_len 长度，resp 响应缓冲，resp_len 响应长度，depth GETRESPONSE 递归深度
*    返 回 值: 0-成功(SW=9000) -1-失败
*********************************************************************************************************
*/
static int8_t lkt4305_spi_apdu_ex(const uint8_t *apdu, uint16_t apdu_len,
                                  uint8_t *resp, uint16_t *resp_len, uint8_t depth)
{
    uint16_t frame_len, rlen, i;
    uint8_t get_resp[5];

    if ((lkt4305_spi_wait_busy(LKT_BUSY_LEVEL_BEFORE) == 0U) ||
        (apdu == 0) || (resp == 0) || (resp_len == 0) ||
        (apdu_len == 0U) || (apdu_len > (LKT_APDU_MAX - 2U)))
    {
        return -1;
    }

    frame_len = (uint16_t)(apdu_len + 2U);
    s_tx[0] = (uint8_t)(frame_len >> 8);
    s_tx[1] = (uint8_t)(frame_len & 0xFFU);
    memcpy(s_tx + 2, apdu, apdu_len);

    LKT_CS_LOW();
    HSPI4_Transfer_Buffer(s_tx, s_rx, frame_len);
    LKT_CS_HIGH();
    if (lkt4305_spi_wait_busy(LKT_BUSY_LEVEL_AFTER) == 0U) return -1;

    LKT_CS_LOW();
    memset(s_rx, 0U, 2U);
    HSPI4_Transfer_Buffer(s_dummy, s_rx, 2U);
    rlen = (uint16_t)(((uint16_t)s_rx[0] << 8) | s_rx[1]);
    if ((rlen < 2U) || (rlen > LKT_RESP_MAX))
    {
        LKT_CS_HIGH();
        return -1;
    }

    memset(s_rx, 0U, rlen);
    HSPI4_Transfer_Buffer(s_dummy, s_rx, rlen);
    LKT_CS_HIGH();

    /* 61XX：还有数据待取，递归发 00 C0 00 00 XX */
    if ((s_rx[0] == 0x61U) && (depth < 4U))
    {
        get_resp[0] = 0x00U; get_resp[1] = 0xC0U;
        get_resp[2] = 0x00U; get_resp[3] = 0x00U; get_resp[4] = s_rx[1];
        return lkt4305_spi_apdu_ex(get_resp, sizeof(get_resp), resp, resp_len,
                                   (uint8_t)(depth + 1U));
    }

    for (i = 0U; i < rlen; i++) resp[i] = s_rx[i];
    *resp_len = rlen;
    return ((resp[rlen - 2U] == 0x90U) && (resp[rlen - 1U] == 0x00U)) ? 0 : -1;
}

/*
*********************************************************************************************************
*    函 数 名: lkt4305_spi_apdu
*    功能说明: SPI 通道 APDU 入口，重置 GETRESPONSE 递归深度后调用 lkt4305_spi_apdu_ex()
*    形    参: apdu APDU 字节串，apdu_len 长度，resp 响应缓冲，resp_len 响应长度
*    返 回 值: 0-成功(SW=9000) -1-失败
*********************************************************************************************************
*/
static int8_t lkt4305_spi_apdu(const uint8_t *apdu, uint16_t apdu_len,
                               uint8_t *resp, uint16_t *resp_len)
{
    return lkt4305_spi_apdu_ex(apdu, apdu_len, resp, resp_len, 0U);
}
#endif /* LKT_COMM_SPI */

#if (LKT_COMM_IFACE == LKT_COMM_IIC)
/*
*********************************************************************************************************
*    函 数 名: lkt4305_iic_apdu_ex
*    功能说明: IIC 通道 APDU 收发：按手册3.3.1组装“2字节长度+命令”帧交给 bsp_lkt_iic，
*              响应由 bsp_lkt_iic 在同一 START/STOP 内读回；61XX 递归取回剩余数据，失败返回 -1 由上层丢帧
*    形    参: apdu APDU 字节串，apdu_len 长度，resp 响应缓冲，resp_len 响应长度，depth GETRESPONSE 递归深度
*    返 回 值: 0-成功(SW=9000) -1-失败
*********************************************************************************************************
*/
static int8_t lkt4305_iic_apdu_ex(const uint8_t *apdu, uint16_t apdu_len,
                                  uint8_t *resp, uint16_t *resp_len, uint8_t depth)
{
    uint16_t i;
    uint16_t rlen;
    uint16_t frame_len;
    uint8_t get_resp[5];

    if ((apdu == 0) || (resp == 0) || (resp_len == 0) ||
        (apdu_len == 0U) || (apdu_len > (LKT_APDU_MAX - 2U)))
    {
        return -1;
    }

    frame_len = (uint16_t)(apdu_len + 2U);
    s_iic_tx[0] = (uint8_t)(apdu_len >> 8);
    s_iic_tx[1] = (uint8_t)(apdu_len & 0xFFU);
    memcpy(s_iic_tx + 2, apdu, apdu_len);

    if (bsp_lkt_iic_write_frame(s_iic_tx, frame_len) != 0) return -1;
    if (bsp_lkt_iic_read_frame(s_rx, LKT_RESP_MAX, &rlen) != 0) return -1;

    /* 61XX：还有数据待取，递归发 00 C0 00 00 XX */
    if ((s_rx[0] == 0x61U) && (depth < 4U))
    {
        get_resp[0] = 0x00U; get_resp[1] = 0xC0U;
        get_resp[2] = 0x00U; get_resp[3] = 0x00U; get_resp[4] = s_rx[1];
        return lkt4305_iic_apdu_ex(get_resp, sizeof(get_resp), resp, resp_len,
                                   (uint8_t)(depth + 1U));
    }

    for (i = 0U; i < rlen; i++) resp[i] = s_rx[i];
    *resp_len = rlen;
    return ((resp[rlen - 2U] == 0x90U) && (resp[rlen - 1U] == 0x00U)) ? 0 : -1;
}

/*
*********************************************************************************************************
*    函 数 名: lkt4305_iic_apdu
*    功能说明: IIC 通道 APDU 入口，重置 GETRESPONSE 递归深度后调用 lkt4305_iic_apdu_ex()
*    形    参: apdu APDU 字节串，apdu_len 长度，resp 响应缓冲，resp_len 响应长度
*    返 回 值: 0-成功(SW=9000) -1-失败
*********************************************************************************************************
*/
static int8_t lkt4305_iic_apdu(const uint8_t *apdu, uint16_t apdu_len,
                               uint8_t *resp, uint16_t *resp_len)
{
    return lkt4305_iic_apdu_ex(apdu, apdu_len, resp, resp_len, 0U);
}
#endif /* LKT_COMM_IIC */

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
    printf("[LKT] present(0084 取随机数): %s, rlen=%u\r\n", ok ? "OK" : "FAIL", (unsigned)rlen);
    return ok;
}

/*
*********************************************************************************************************
*    函 数 名: lkt4305_sm4_ensure_key_file
*    功能说明: 首次写 SM4 密钥前建立 LKCOS 的 MF(3F00) 与 KEY 文件(0000)；0102 是密钥标识不是文件号，
*              文件已存在时芯片拒绝，忽略即可
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
static void lkt4305_sm4_ensure_key_file(void)
{
    static const uint8_t create_key[] = {
        0x80U, 0xE0U, 0x00U, 0x00U, 0x07U,
        0x3FU, 0x00U, 0x50U, 0xFFU, 0xF0U, 0xFFU, 0xFFU
    };
    static const uint8_t create_mf[] = {
        0x80U, 0xE0U, 0x3FU, 0x00U, 0x0DU,
        0x38U, 0xFFU, 0xFFU, 0xF0U, 0xF0U,
        0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU
    };
    uint8_t resp[LKT_RESP_MAX];
    uint16_t rlen = 0U;
    uint8_t sw1 = 0U;
    uint8_t sw2 = 0U;
    static uint8_t done = 0U;

    if (done != 0U) return;
    done = 1U;

    /* 先直接建 KEY 文件：已存在(6A89)说明文件结构已就绪，不能再建 MF；空片若因无 MF 失败，再建 MF 后重试 */
    if (lkt4305_apdu(create_key, sizeof(create_key), resp, &rlen) != 0)
    {
        if (rlen >= 2U)
        {
            sw1 = resp[rlen - 2U];
            sw2 = resp[rlen - 1U];
        }
        if (!((sw1 == 0x6AU) && (sw2 == 0x89U)))
        {
            (void)lkt4305_apdu(create_mf, sizeof(create_mf), resp, &rlen);
            (void)lkt4305_apdu(create_key, sizeof(create_key), resp, &rlen);
        }
    }
    printf("[LKT] ensure key file: done\r\n");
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
    uint8_t sw1 = 0U;
    uint8_t sw2 = 0U;
    int8_t ret = -1;

    if (key16 == 0) return -1;
    lkt4305_lock();
    lkt4305_sm4_ensure_key_file();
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
        else if (rlen >= 2U)
        {
            sw1 = resp[rlen - 2U];
            sw2 = resp[rlen - 1U];
        }
    }
    else if (rlen >= 2U)
    {
        sw1 = resp[rlen - 2U];
        sw2 = resp[rlen - 1U];
    }
    lkt4305_unlock();

    /* 已写过密钥时芯片返回 6900：用芯片内 SM4 自测验证已有密钥，通过就复用，不强行重写 */
    if ((ret != 0) && (sw1 == 0x69U) && (sw2 == 0x00U))
    {
        s_key_set = 1U;
        if (lkt4305_sm4_selftest(0) != 0)
        {
            s_key_set = 0U;
        }
        else
        {
            ret = 0;
        }
    }
    printf("[LKT] set_key: %s (s_key_set=%u)\r\n", (ret == 0) ? "OK" : "FAIL", (unsigned)s_key_set);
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

        if ((lkt4305_apdu(apdu, (uint16_t)(5 + len), resp, &rlen) == 0) &&
            (rlen == (uint16_t)(len + 2)))
        {
            memcpy(out, resp, len);
            ret = 0;
        }
    }
    lkt4305_unlock();
    /* 密钥未写入是"chip=OK 但全部丢帧"的典型原因，只提示前 3 次避免刷屏 */
    if ((s_key_set == 0U) && (s_keywarn_cnt < 3U))
    {
        s_keywarn_cnt++;
        printf("[LKT] crypt skipped: SM4 key not written (s_key_set=0)\r\n");
    }
    return ret;
}

/*
*********************************************************************************************************
*    函 数 名: lkt4305_sm4_selftest
*    功能说明: 用当前芯片内密钥做 SM4 加密/解密回环，验证硬件加密通道可用
*    形    参: cipher16 可选，输出 16 字节密文；传 0 表示不输出
*    返 回 值: 0-成功 -1-失败
*********************************************************************************************************
*/
int8_t lkt4305_sm4_selftest(uint8_t *cipher16)
{
    static const uint8_t pt[16] = {
        0x00U, 0x11U, 0x22U, 0x33U, 0x44U, 0x55U, 0x66U, 0x77U,
        0x88U, 0x99U, 0xAAU, 0xBBU, 0xCCU, 0xDDU, 0xEEU, 0xFFU
    };
    uint8_t enc[16];
    uint8_t dec[16];

    if (s_key_set == 0U) return -1;
    if (lkt4305_sm4_crypt(pt, 16U, enc, 1U) != 0) return -1;
    if (cipher16 != 0) memcpy(cipher16, enc, 16U);
    if (lkt4305_sm4_crypt(enc, 16U, dec, 0U) != 0) return -1;
    if (memcmp(pt, dec, 16U) != 0) return -1;
    return 0;
}
/******************************************  (END OF FILE) **********************************************/
