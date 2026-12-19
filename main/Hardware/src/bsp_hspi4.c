/*
*********************************************************************************************************
*    函 数 名: 硬件SPI4驱动
*    功能说明: bsp_hspi4.c
*    形    参: V1.8
*    返 回 值: 提供 SPI4 主机模式的初始化、单字节收发、缓冲区发送函数（轮询/DMA 可切换）
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-11-26   zb/zh    参考 bsp_hspi3.c 新建，PF7/8/9 AF4
*        V1.1    2026-11-26   zb/zh    参考 bsp_hspi0.c 增加 DMA 发送，宏 USE_SPI4_DMA/USE_SPI4_POLL 切换
*        V1.2    2026-11-26   zb/zh    按用户手册表14-3修正 DMA 为 DMA1_CH4/SUBPERI2（仅TX），RX改轮询
*        V1.3    2026-11-26   zb/zh    SPI0 改轮询让出 DMA1_CH3，SPI4 恢复 TX/RX 全 DMA（CH4/CH3）
*        V1.4    2026-12-02   zb/zh    按 LKT4305-GM 手册改为模式0(CKPOL=0/CKPHA=0)
*        V1.5    2026-12-03   zb/zh    DMA 等待改为 HAL_GetTick 100ms 超时并超时停通道、关通道等 CHEN 清零、
*                                      修复 HSPI4_Send_Buffer TX-only 不置完成态、全双工先开 RX DMA 再开 TX DMA
*        V1.6    2026-12-07   zb/zh    SPI4 复用由 GPIO_AF_4 改为统一宏 HSPI4_GPIO_AF(默认 AF5)：实测 AF4 下
*                                      MISO 读回全 0，而其它 SPI 均为 AF5/AF6，疑为参照 bsp_hspi3 套用错值
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/

#include "bsp_hspi4.h"
#include "bsp_timers.h"

/*
*********************************************************************************************************
*                                 选择 DMA 或 查询方式（二选一）
*********************************************************************************************************
*/
#define USE_SPI4_DMA    /* DMA 方式 */
// #define USE_SPI4_POLL   /* 查询方式 */

/*
*********************************************************************************************************
*                                 时钟、引脚、DMA、中断宏定义
*********************************************************************************************************
*/
/* SPI4 复用编号：GD32F4/F5 系列 AF 表中 SPI0/SPI1/SPI3/SPI5 均为 AF5、SPI2 为 AF6，
   原实现用 AF4(与其它 SPI 不一致，为当年参照 bsp_hspi3 套用)，实测 MISO 读回全 0(芯片收不到/不回)，
   故统一为一个宏便于切换：先用 AF5，仍无波形再试 AF6 */
#define HSPI4_GPIO_AF                   GPIO_AF_5

#define HSPI4_SCLK_GPIO_CLK             RCU_GPIOF
#define HSPI4_SCLK_GPIO                 GPIOF
#define HSPI4_SCLK_PIN                  GPIO_PIN_7
#define HSPI4_SCLK_PIN_AF               HSPI4_GPIO_AF

#define HSPI4_MISO_GPIO_CLK             RCU_GPIOF
#define HSPI4_MISO_GPIO                 GPIOF
#define HSPI4_MISO_PIN                  GPIO_PIN_8
#define HSPI4_MISO_PIN_AF               HSPI4_GPIO_AF

#define HSPI4_MOSI_GPIO_CLK             RCU_GPIOF
#define HSPI4_MOSI_GPIO                 GPIOF
#define HSPI4_MOSI_PIN                  GPIO_PIN_9
#define HSPI4_MOSI_PIN_AF               HSPI4_GPIO_AF

/* 用户手册 Table 14-3：SPI4_TX=DMA1_CH4，SPI4_RX=DMA1_CH3，均 PERIEN[2:0]=010(SUBPERI2) */
#define HSPI4_DMA_CLK                   RCU_DMA1
#define HSPI4_DMA                       DMA1
#define HSPI4_TX_DMA_CHANNEL            DMA_CH4
#define HSPI4_RX_DMA_CHANNEL            DMA_CH3
#define HSPI4_TX_DMA_PERIEN             DMA_SUBPERI2
#define HSPI4_RX_DMA_PERIEN             DMA_SUBPERI2
#define HSPI4_DMA_TX_IRQn               DMA1_Channel4_IRQn
#define HSPI4_DMA_RX_IRQn               DMA1_Channel3_IRQn

enum {
    SPI4_TRANSFER_WAIT,
    SPI4_TRANSFER_COMPLETE,
    SPI4_TRANSFER_ERROR
};

#define HSPI4_DMA_TIMEOUT_MS            100U

static __IO uint32_t s_spi4TransferState = SPI4_TRANSFER_WAIT;
static __IO uint8_t  s_spi4TxOnly        = 0U;

#ifdef USE_SPI4_DMA
static void hspi4_dma_stop(dma_channel_enum ch)
{
    uint32_t guard = 100000U;

    dma_channel_disable(HSPI4_DMA, ch);
    while ((DMA_CHCTL(HSPI4_DMA, ch) & DMA_CHXCTL_CHEN) && (guard > 0U))
    {
        guard--;
    }
    dma_interrupt_flag_clear(HSPI4_DMA, ch, DMA_INT_FLAG_FTF);
    dma_interrupt_flag_clear(HSPI4_DMA, ch, DMA_INT_FLAG_TAE);
}
#endif

/*
*********************************************************************************************************
*    函 数 名: bsp_InitHSPI4
*    功能说明: 硬件初始化
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void bsp_InitHSPI4(void)
{
    /* 1. 使能时钟 */
    rcu_periph_clock_enable(HSPI4_SCLK_GPIO_CLK);
    rcu_periph_clock_enable(HSPI4_MISO_GPIO_CLK);
    rcu_periph_clock_enable(HSPI4_MOSI_GPIO_CLK);

    rcu_periph_clock_enable(RCU_SPI4);

    /* 2. 配置GPIO复用功能 */
    gpio_af_set(HSPI4_SCLK_GPIO, HSPI4_SCLK_PIN_AF, HSPI4_SCLK_PIN);
    gpio_af_set(HSPI4_MOSI_GPIO, HSPI4_MOSI_PIN_AF, HSPI4_MOSI_PIN);
    gpio_af_set(HSPI4_MISO_GPIO, HSPI4_MISO_PIN_AF, HSPI4_MISO_PIN);

    /* 3. GPIO模式设置 */
    gpio_mode_set(HSPI4_SCLK_GPIO, GPIO_MODE_AF, GPIO_PUPD_NONE, HSPI4_SCLK_PIN);
    gpio_output_options_set(HSPI4_SCLK_GPIO, GPIO_OTYPE_PP, GPIO_OSPEED_50MHZ, HSPI4_SCLK_PIN);

    gpio_mode_set(HSPI4_MOSI_GPIO, GPIO_MODE_AF, GPIO_PUPD_NONE, HSPI4_MOSI_PIN);
    gpio_output_options_set(HSPI4_MOSI_GPIO, GPIO_OTYPE_PP, GPIO_OSPEED_50MHZ, HSPI4_MOSI_PIN);

    gpio_mode_set(HSPI4_MISO_GPIO, GPIO_MODE_AF, GPIO_PUPD_NONE, HSPI4_MISO_PIN);
    gpio_output_options_set(HSPI4_MISO_GPIO, GPIO_OTYPE_PP, GPIO_OSPEED_50MHZ, HSPI4_MISO_PIN);

    /* 4. 复位SPI4并初始化参数 */
    spi_i2s_deinit(SPI4);
    spi_parameter_struct spi_init_struct;
    spi_struct_para_init(&spi_init_struct);

    spi_init_struct.trans_mode           = SPI_TRANSMODE_FULLDUPLEX;
    spi_init_struct.device_mode          = SPI_MASTER;
    spi_init_struct.frame_size           = SPI_FRAMESIZE_8BIT;
    spi_init_struct.clock_polarity_phase = SPI_CK_PL_LOW_PH_1EDGE;  /* LKT4305-GM: CKPOL=0 CKPHA=0 */
    spi_init_struct.nss                  = SPI_NSS_SOFT;
    spi_init_struct.prescale             = SPI_PSC_256;
    spi_init_struct.endian               = SPI_ENDIAN_MSB;
    spi_init(SPI4, &spi_init_struct);

    /* 5. 使能SPI4 */
    spi_enable(SPI4);

    /* 6. 配置DMA */
    bsp_InitHSPI4_DMA();
}

/*
*********************************************************************************************************
*    函 数 名: bsp_InitHSPI4_DMA
*    功能说明: 配置SPI4 DMA（仅 USE_SPI4_DMA 时有效）
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void bsp_InitHSPI4_DMA(void)
{
#ifdef USE_SPI4_DMA
    dma_single_data_parameter_struct dma_tx_struct;
    dma_single_data_parameter_struct dma_rx_struct;

    rcu_periph_clock_enable(HSPI4_DMA_CLK);

    /* SPI4 DMA 发送配置（表14-3: SPI4_TX = DMA1_CH4 @ PERIEN=010） */
    dma_deinit(HSPI4_DMA, HSPI4_TX_DMA_CHANNEL);
    dma_tx_struct.periph_addr         = (uint32_t)&SPI_DATA(SPI4);
    dma_tx_struct.memory0_addr        = 0;
    dma_tx_struct.direction           = DMA_MEMORY_TO_PERIPH;
    dma_tx_struct.periph_memory_width = DMA_PERIPH_WIDTH_8BIT;
    dma_tx_struct.priority            = DMA_PRIORITY_LOW;
    dma_tx_struct.number              = 0;
    dma_tx_struct.periph_inc          = DMA_PERIPH_INCREASE_DISABLE;
    dma_tx_struct.memory_inc          = DMA_MEMORY_INCREASE_ENABLE;
    dma_tx_struct.circular_mode       = DMA_CIRCULAR_MODE_DISABLE;
    dma_single_data_mode_init(HSPI4_DMA, HSPI4_TX_DMA_CHANNEL, &dma_tx_struct);
    dma_channel_subperipheral_select(HSPI4_DMA, HSPI4_TX_DMA_CHANNEL, HSPI4_TX_DMA_PERIEN);

    /* SPI4 DMA 接收配置（表14-3: SPI4_RX = DMA1_CH3 @ PERIEN=010） */
    dma_deinit(HSPI4_DMA, HSPI4_RX_DMA_CHANNEL);
    dma_rx_struct.periph_addr         = (uint32_t)&SPI_DATA(SPI4);
    dma_rx_struct.memory0_addr        = 0;
    dma_rx_struct.direction           = DMA_PERIPH_TO_MEMORY;
    dma_rx_struct.periph_memory_width = DMA_PERIPH_WIDTH_8BIT;
    dma_rx_struct.priority            = DMA_PRIORITY_HIGH;
    dma_rx_struct.number              = 0;
    dma_rx_struct.periph_inc          = DMA_PERIPH_INCREASE_DISABLE;
    dma_rx_struct.memory_inc          = DMA_MEMORY_INCREASE_ENABLE;
    dma_rx_struct.circular_mode       = DMA_CIRCULAR_MODE_DISABLE;
    dma_single_data_mode_init(HSPI4_DMA, HSPI4_RX_DMA_CHANNEL, &dma_rx_struct);
    dma_channel_subperipheral_select(HSPI4_DMA, HSPI4_RX_DMA_CHANNEL, HSPI4_RX_DMA_PERIEN);

    spi_dma_enable(SPI4, SPI_DMA_TRANSMIT);
    spi_dma_enable(SPI4, SPI_DMA_RECEIVE);

    /* DMA 中断 */
    nvic_irq_enable(HSPI4_DMA_TX_IRQn, 5, 0);
    dma_interrupt_enable(HSPI4_DMA, HSPI4_TX_DMA_CHANNEL, DMA_INT_FTF);
    nvic_irq_enable(HSPI4_DMA_RX_IRQn, 5, 0);
    dma_interrupt_enable(HSPI4_DMA, HSPI4_RX_DMA_CHANNEL, DMA_INT_FTF);
#endif
}

/*
*********************************************************************************************************
*    函 数 名: HSPI4_Transmit_Byte
*    功能说明: 读写字节函数（查询方式）
*    形    参: @TxData : 写入字节
*    返 回 值: 读取到的字节
*********************************************************************************************************
*/
uint8_t HSPI4_Transmit_Byte(uint8_t TxData)
{
    uint8_t retry = 0;

    while(RESET == spi_i2s_flag_get(SPI4, SPI_FLAG_TBE))
    {
        retry++;
        if(retry > 200) return 0;
    }
    spi_i2s_data_transmit(SPI4, TxData);
    retry = 0;

    while(RESET == spi_i2s_flag_get(SPI4, SPI_FLAG_RBNE))
    {
        retry++;
        if(retry > 200) return 0;
    }
    return spi_i2s_data_receive(SPI4);
}

/*
*********************************************************************************************************
*    函 数 名: HSPI4_Send_Buffer
*    功能说明: SPI 发送缓冲区（USE_SPI4_DMA 走 DMA，USE_SPI4_POLL 走查询）
*    形    参: @buff : 数据缓冲区
*              @len  : 长度
*    返 回 值: 无
*********************************************************************************************************
*/
void HSPI4_Send_Buffer(uint8_t *buff, uint16_t len)
{
#ifdef USE_SPI4_DMA
    uint32_t start_tick;

    if ((buff == 0) || (len == 0U)) return;

    hspi4_dma_stop(HSPI4_TX_DMA_CHANNEL);
    hspi4_dma_stop(HSPI4_RX_DMA_CHANNEL);
    s_spi4TxOnly = 1U;
    s_spi4TransferState = SPI4_TRANSFER_WAIT;

    dma_memory_address_config(HSPI4_DMA, HSPI4_TX_DMA_CHANNEL, DMA_MEMORY_0, (uint32_t)buff);
    dma_transfer_number_config(HSPI4_DMA, HSPI4_TX_DMA_CHANNEL, len);
    dma_interrupt_flag_clear(HSPI4_DMA, HSPI4_TX_DMA_CHANNEL, DMA_INT_FLAG_FTF);
    dma_channel_enable(HSPI4_DMA, HSPI4_TX_DMA_CHANNEL);

    start_tick = HAL_GetTick();
    while (s_spi4TransferState == SPI4_TRANSFER_WAIT)
    {
        if ((HAL_GetTick() - start_tick) >= HSPI4_DMA_TIMEOUT_MS)
        {
            hspi4_dma_stop(HSPI4_TX_DMA_CHANNEL);
            s_spi4TransferState = SPI4_TRANSFER_ERROR;
            break;
        }
    }
    /* 等待最后一个字节从移位寄存器发完并清掉接收残留 */
    start_tick = HAL_GetTick();
    while ((RESET != spi_i2s_flag_get(SPI4, SPI_FLAG_TRANS)) &&
           ((HAL_GetTick() - start_tick) < 10U))
    {
    }
    (void)spi_i2s_data_receive(SPI4);
    s_spi4TxOnly = 0U;
#endif

#ifdef USE_SPI4_POLL
    while(len--)
    {
        HSPI4_Transmit_Byte(buff[0]);
        buff++;
    }
#endif
}

/*
*********************************************************************************************************
*    函 数 名: HSPI4_Transfer_Buffer
*    功能说明: SPI 全双工传输（USE_SPI4_DMA 走 DMA，USE_SPI4_POLL 走查询）
*    形    参: @txbuf : 发送缓冲区
*              @rxbuf : 接收缓冲区
*              @len   : 长度
*    返 回 值: 无
*********************************************************************************************************
*/
void HSPI4_Transfer_Buffer(uint8_t *txbuf, uint8_t *rxbuf, uint16_t len)
{
#ifdef USE_SPI4_DMA
    uint32_t start_tick;

    if ((txbuf == 0) || (rxbuf == 0) || (len == 0U)) return;

    /* TX/RX 均走 DMA：先彻底停通道再配地址与计数 */
    hspi4_dma_stop(HSPI4_TX_DMA_CHANNEL);
    hspi4_dma_stop(HSPI4_RX_DMA_CHANNEL);
    s_spi4TxOnly = 0U;
    s_spi4TransferState = SPI4_TRANSFER_WAIT;

    dma_memory_address_config(HSPI4_DMA, HSPI4_TX_DMA_CHANNEL, DMA_MEMORY_0, (uint32_t)txbuf);
    dma_transfer_number_config(HSPI4_DMA, HSPI4_TX_DMA_CHANNEL, len);
    dma_memory_address_config(HSPI4_DMA, HSPI4_RX_DMA_CHANNEL, DMA_MEMORY_0, (uint32_t)rxbuf);
    dma_transfer_number_config(HSPI4_DMA, HSPI4_RX_DMA_CHANNEL, len);
    (void)spi_i2s_data_receive(SPI4);

    dma_interrupt_flag_clear(HSPI4_DMA, HSPI4_TX_DMA_CHANNEL, DMA_INT_FLAG_FTF);
    dma_interrupt_flag_clear(HSPI4_DMA, HSPI4_RX_DMA_CHANNEL, DMA_INT_FLAG_FTF);

    /* 先使能 RX DMA 再使能 TX DMA，避免首字节漏收 */
    dma_channel_enable(HSPI4_DMA, HSPI4_RX_DMA_CHANNEL);
    dma_channel_enable(HSPI4_DMA, HSPI4_TX_DMA_CHANNEL);

    start_tick = HAL_GetTick();
    while (s_spi4TransferState == SPI4_TRANSFER_WAIT)
    {
        if ((HAL_GetTick() - start_tick) >= HSPI4_DMA_TIMEOUT_MS)
        {
            hspi4_dma_stop(HSPI4_TX_DMA_CHANNEL);
            hspi4_dma_stop(HSPI4_RX_DMA_CHANNEL);
            s_spi4TransferState = SPI4_TRANSFER_ERROR;
            break;
        }
    }
#endif

#ifdef USE_SPI4_POLL
    while(len--)
    {
        *rxbuf = HSPI4_Transmit_Byte(*txbuf);
        txbuf++;
        rxbuf++;
    }
#endif
}

/*
*********************************************************************************************************
*    函 数 名: DMA1_Channel4_IRQHandler / DMA1_Channel3_IRQHandler
*    功能说明: SPI4 DMA 发送/接收完成中断
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
#ifdef USE_SPI4_DMA
void DMA1_Channel4_IRQHandler(void)
{
    if(dma_interrupt_flag_get(HSPI4_DMA, HSPI4_TX_DMA_CHANNEL, DMA_INT_FLAG_FTF) != RESET)
    {
        dma_interrupt_flag_clear(HSPI4_DMA, HSPI4_TX_DMA_CHANNEL, DMA_INT_FLAG_FTF);
        dma_channel_disable(HSPI4_DMA, HSPI4_TX_DMA_CHANNEL);
        if (s_spi4TxOnly != 0U)
        {
            s_spi4TransferState = SPI4_TRANSFER_COMPLETE;
        }
    }
    if(dma_interrupt_flag_get(HSPI4_DMA, HSPI4_TX_DMA_CHANNEL, DMA_INT_FLAG_TAE) != RESET)
    {
        dma_interrupt_flag_clear(HSPI4_DMA, HSPI4_TX_DMA_CHANNEL, DMA_INT_FLAG_TAE);
        s_spi4TransferState = SPI4_TRANSFER_ERROR;
    }
}

void DMA1_Channel3_IRQHandler(void)
{
    if(dma_interrupt_flag_get(HSPI4_DMA, HSPI4_RX_DMA_CHANNEL, DMA_INT_FLAG_FTF) != RESET)
    {
        dma_interrupt_flag_clear(HSPI4_DMA, HSPI4_RX_DMA_CHANNEL, DMA_INT_FLAG_FTF);
        dma_channel_disable(HSPI4_DMA, HSPI4_RX_DMA_CHANNEL);
        s_spi4TransferState = SPI4_TRANSFER_COMPLETE;
    }
    if(dma_interrupt_flag_get(HSPI4_DMA, HSPI4_RX_DMA_CHANNEL, DMA_INT_FLAG_TAE) != RESET)
    {
        dma_interrupt_flag_clear(HSPI4_DMA, HSPI4_RX_DMA_CHANNEL, DMA_INT_FLAG_TAE);
        s_spi4TransferState = SPI4_TRANSFER_ERROR;
    }
}
#endif

/*************************************************  (END OF FILE)  *************************************************/
