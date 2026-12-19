/*
*********************************************************************************************************
*    函 数 名: SDIO 总线底层驱动
*    功能说明: bsp_sdio.c
*    形    参: V1.0
*    返 回 值: 配置 SDIO 引脚/时钟/外设/DMA，并为 sdcard.c 提供上电、总线宽度、卡检测等接口
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-11-26   zb/zh    参考 GD32F527 官方 SDIO 例程新建，按雅江改进板管脚分配
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/

#include "bsp_sdio.h"

/*
    TF 卡(SDIO 总线) 引脚分配，见 Doc/03.硬件资源.txt 第 8 节：
        SDIO_CLK  : PC12
        SDIO_CMD  : PD2
        SDIO_DAT0 : PB4
        SDIO_DAT1 : PA8
        SDIO_DAT2 : PC10
        SDIO_DAT3 : PC11
        SDIO_CD   : PA15
*/

#define SDIO_CLK_GPIO_CLK           RCU_GPIOC
#define SDIO_CLK_GPIO               GPIOC
#define SDIO_CLK_PIN                GPIO_PIN_12

#define SDIO_CMD_GPIO_CLK           RCU_GPIOD
#define SDIO_CMD_GPIO               GPIOD
#define SDIO_CMD_PIN                GPIO_PIN_2

#define SDIO_DAT0_GPIO_CLK          RCU_GPIOB
#define SDIO_DAT0_GPIO              GPIOB
#define SDIO_DAT0_PIN               GPIO_PIN_4

#define SDIO_DAT1_GPIO_CLK          RCU_GPIOA
#define SDIO_DAT1_GPIO              GPIOA
#define SDIO_DAT1_PIN               GPIO_PIN_8

#define SDIO_DAT2_GPIO_CLK          RCU_GPIOC
#define SDIO_DAT2_GPIO              GPIOC
#define SDIO_DAT2_PIN               GPIO_PIN_10

#define SDIO_DAT3_GPIO_CLK          RCU_GPIOC
#define SDIO_DAT3_GPIO              GPIOC
#define SDIO_DAT3_PIN               GPIO_PIN_11

#define SDIO_CD_GPIO_CLK            RCU_GPIOA
#define SDIO_CD_GPIO                GPIOA
#define SDIO_CD_PIN                 GPIO_PIN_15

/* GD32F4/F5 系列 SDIO 的复用功能号为 AF12 */
#define SDIO_GPIO_AF                GPIO_AF_12

/* SDIO DMA 请求：用户手册 Table 14-3，SDIO = DMA1 通道 3，PERIEN=100(SUBPERI4) */
#define SDIO_DMA                    DMA1
#define SDIO_DMA_CLK                RCU_DMA1
#define SDIO_DMA_CHANNEL            DMA_CH3
#define SDIO_DMA_PERIEN             DMA_SUBPERI4

/*
*********************************************************************************************************
*    函 数 名: bsp_InitSDIO
*    功能说明: SDIO 底层初始化：使能时钟，配置 CLK/CMD/DAT0~3 复用及卡检测输入，复位 SDIO
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void bsp_InitSDIO(void)
{
    /* 1. 使能 GPIO、SDIO、DMA 时钟 */
    rcu_periph_clock_enable(RCU_GPIOA);
    rcu_periph_clock_enable(RCU_GPIOB);
    rcu_periph_clock_enable(RCU_GPIOC);
    rcu_periph_clock_enable(RCU_GPIOD);
    rcu_periph_clock_enable(RCU_SDIO);
    rcu_periph_clock_enable(SDIO_DMA_CLK);

    /* 2. SDIO_CLK：复用推挽，无上下拉 */
    gpio_af_set(SDIO_CLK_GPIO, SDIO_GPIO_AF, SDIO_CLK_PIN);
    gpio_mode_set(SDIO_CLK_GPIO, GPIO_MODE_AF, GPIO_PUPD_NONE, SDIO_CLK_PIN);
    gpio_output_options_set(SDIO_CLK_GPIO, GPIO_OTYPE_PP, GPIO_OSPEED_50MHZ, SDIO_CLK_PIN);

    /* 3. SDIO_CMD：复用推挽，上拉 */
    gpio_af_set(SDIO_CMD_GPIO, SDIO_GPIO_AF, SDIO_CMD_PIN);
    gpio_mode_set(SDIO_CMD_GPIO, GPIO_MODE_AF, GPIO_PUPD_PULLUP, SDIO_CMD_PIN);
    gpio_output_options_set(SDIO_CMD_GPIO, GPIO_OTYPE_PP, GPIO_OSPEED_50MHZ, SDIO_CMD_PIN);

    /* 4. SDIO_DAT0~DAT3：复用推挽，上拉 */
    gpio_af_set(SDIO_DAT0_GPIO, SDIO_GPIO_AF, SDIO_DAT0_PIN);
    gpio_mode_set(SDIO_DAT0_GPIO, GPIO_MODE_AF, GPIO_PUPD_PULLUP, SDIO_DAT0_PIN);
    gpio_output_options_set(SDIO_DAT0_GPIO, GPIO_OTYPE_PP, GPIO_OSPEED_50MHZ, SDIO_DAT0_PIN);

    gpio_af_set(SDIO_DAT1_GPIO, SDIO_GPIO_AF, SDIO_DAT1_PIN);
    gpio_mode_set(SDIO_DAT1_GPIO, GPIO_MODE_AF, GPIO_PUPD_PULLUP, SDIO_DAT1_PIN);
    gpio_output_options_set(SDIO_DAT1_GPIO, GPIO_OTYPE_PP, GPIO_OSPEED_50MHZ, SDIO_DAT1_PIN);

    gpio_af_set(SDIO_DAT2_GPIO, SDIO_GPIO_AF, SDIO_DAT2_PIN);
    gpio_mode_set(SDIO_DAT2_GPIO, GPIO_MODE_AF, GPIO_PUPD_PULLUP, SDIO_DAT2_PIN);
    gpio_output_options_set(SDIO_DAT2_GPIO, GPIO_OTYPE_PP, GPIO_OSPEED_50MHZ, SDIO_DAT2_PIN);

    gpio_af_set(SDIO_DAT3_GPIO, SDIO_GPIO_AF, SDIO_DAT3_PIN);
    gpio_mode_set(SDIO_DAT3_GPIO, GPIO_MODE_AF, GPIO_PUPD_PULLUP, SDIO_DAT3_PIN);
    gpio_output_options_set(SDIO_DAT3_GPIO, GPIO_OTYPE_PP, GPIO_OSPEED_50MHZ, SDIO_DAT3_PIN);

    /* 5. 卡检测 CD：输入上拉，卡插入时被卡座拉低 */
    gpio_mode_set(SDIO_CD_GPIO, GPIO_MODE_INPUT, GPIO_PUPD_PULLUP, SDIO_CD_PIN);

    /* 6. 复位 SDIO 外设，清掉上电残留状态 */
    sdio_deinit();
}

/*
*********************************************************************************************************
*    函 数 名: bsp_SDIO_PowerOn
*    功能说明: 打 TF 卡电源，初始化为 SD 规范要求的低速 1 线模式并输出 SDIO_CLK
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void bsp_SDIO_PowerOn(void)
{
    sdio_clock_config(SDIO_SDIOCLKEDGE_RISING, SDIO_CLOCKBYPASS_DISABLE,
                      SDIO_CLOCKPWRSAVE_DISABLE, BSP_SDIO_CLK_DIV_INIT);
    sdio_bus_mode_set(SDIO_BUSMODE_1BIT);
    sdio_hardware_clock_disable();
    sdio_power_state_set(SDIO_POWER_ON);
    sdio_clock_enable();
}

/*
*********************************************************************************************************
*    函 数 名: bsp_SDIO_PowerOff
*    功能说明: 关闭 TF 卡电源
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void bsp_SDIO_PowerOff(void)
{
    sdio_power_state_set(SDIO_POWER_OFF);
}

/*
*********************************************************************************************************
*    函 数 名: bsp_SDIO_IsPowerOn
*    功能说明: 查询 SDIO 卡电源状态
*    形    参: 无
*    返 回 值: 1=已上电，0=未上电
*********************************************************************************************************
*/
uint8_t bsp_SDIO_IsPowerOn(void)
{
    return (SDIO_POWER_ON == sdio_power_state_get()) ? 1 : 0;
}

/*
*********************************************************************************************************
*    函 数 名: bsp_SDIO_ClockDivSet
*    功能说明: 设置 SDIO_CK 输出时钟分频
*    形    参: div - 分频值，SDIO_CK = CK48M / (div + 2)
*    返 回 值: 无
*********************************************************************************************************
*/
void bsp_SDIO_ClockDivSet(uint16_t div)
{
    sdio_clock_config(SDIO_SDIOCLKEDGE_RISING, SDIO_CLOCKBYPASS_DISABLE,
                      SDIO_CLOCKPWRSAVE_DISABLE, div);
}

/*
*********************************************************************************************************
*    函 数 名: bsp_SDIO_BusModeSet
*    功能说明: 设置总线宽度并关闭硬件时钟控制
*    形    参: busmode - SDIO_BUSMODE_1BIT / SDIO_BUSMODE_4BIT
*    返 回 值: 无
*********************************************************************************************************
*/
void bsp_SDIO_BusModeSet(uint32_t busmode)
{
    sdio_bus_mode_set(busmode);
    sdio_hardware_clock_disable();
}

/*
*********************************************************************************************************
*    函 数 名: bsp_SDIO_CardInserted
*    功能说明: 读卡检测脚 CD(PA15)
*    形    参: 无
*    返 回 值: 1=卡已插入，0=无卡
*********************************************************************************************************
*/
uint8_t bsp_SDIO_CardInserted(void)
{
    return (BSP_SDIO_CD_INSERT_LEVEL == gpio_input_bit_get(SDIO_CD_GPIO, SDIO_CD_PIN)) ? 1 : 0;
}

/*
*********************************************************************************************************
*    函 数 名: bsp_SDIO_IrqEnable
*    功能说明: 使能 SDIO 中断（DMA 方式传输依赖 SDIO 中断收尾）
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void bsp_SDIO_IrqEnable(void)
{
    nvic_irq_enable(SDIO_IRQn, 6, 0);
}

/*
*********************************************************************************************************
*    函 数 名: bsp_SDIO_DmaConfig
*    功能说明: 配置 DMA1 通道 3 为 SDIO 收发，流量由外设(SDIO)控制
*    形    参: buf       - 数据缓冲区，需 4 字节对齐
*              direction - DMA_MEMORY_TO_PERIPH / DMA_PERIPH_TO_MEMORY
*    返 回 值: 无
*********************************************************************************************************
*/
static void bsp_SDIO_DmaConfig(uint32_t *buf, uint32_t direction)
{
    dma_multi_data_parameter_struct dma_struct;

    /* 清标志并复位通道 */
    dma_flag_clear(SDIO_DMA, SDIO_DMA_CHANNEL, DMA_FLAG_FEE);
    dma_flag_clear(SDIO_DMA, SDIO_DMA_CHANNEL, DMA_FLAG_SDE);
    dma_flag_clear(SDIO_DMA, SDIO_DMA_CHANNEL, DMA_FLAG_TAE);
    dma_flag_clear(SDIO_DMA, SDIO_DMA_CHANNEL, DMA_FLAG_HTF);
    dma_flag_clear(SDIO_DMA, SDIO_DMA_CHANNEL, DMA_FLAG_FTF);
    dma_channel_disable(SDIO_DMA, SDIO_DMA_CHANNEL);
    dma_deinit(SDIO_DMA, SDIO_DMA_CHANNEL);

    dma_struct.periph_addr         = (uint32_t)&SDIO_FIFO;
    dma_struct.memory0_addr        = (uint32_t)buf;
    dma_struct.direction           = direction;
    dma_struct.number              = 0;     /* 由 SDIO 外设控制传输数量 */
    dma_struct.periph_inc          = DMA_PERIPH_INCREASE_DISABLE;
    dma_struct.memory_inc          = DMA_MEMORY_INCREASE_ENABLE;
    dma_struct.periph_width        = DMA_PERIPH_WIDTH_32BIT;
    dma_struct.memory_width        = DMA_MEMORY_WIDTH_32BIT;
    dma_struct.priority            = DMA_PRIORITY_ULTRA_HIGH;
    dma_struct.periph_burst_width  = DMA_PERIPH_BURST_4_BEAT;
    dma_struct.memory_burst_width  = DMA_MEMORY_BURST_4_BEAT;
    dma_struct.circular_mode       = DMA_CIRCULAR_MODE_DISABLE;
    dma_struct.critical_value      = DMA_FIFO_4_WORD;
    dma_multi_data_mode_init(SDIO_DMA, SDIO_DMA_CHANNEL, &dma_struct);

    dma_flow_controller_config(SDIO_DMA, SDIO_DMA_CHANNEL, DMA_FLOW_CONTROLLER_PERI);
    dma_channel_subperipheral_select(SDIO_DMA, SDIO_DMA_CHANNEL, SDIO_DMA_PERIEN);
    dma_channel_enable(SDIO_DMA, SDIO_DMA_CHANNEL);
}

/*
*********************************************************************************************************
*    函 数 名: bsp_SDIO_DmaRxConfig
*    功能说明: 配置 SDIO 接收 DMA
*    形    参: dstbuf - 接收缓冲区，需 4 字节对齐
*    返 回 值: 无
*********************************************************************************************************
*/
void bsp_SDIO_DmaRxConfig(uint32_t *dstbuf)
{
    bsp_SDIO_DmaConfig(dstbuf, DMA_PERIPH_TO_MEMORY);
}

/*
*********************************************************************************************************
*    函 数 名: bsp_SDIO_DmaTxConfig
*    功能说明: 配置 SDIO 发送 DMA
*    形    参: srcbuf - 发送缓冲区，需 4 字节对齐
*    返 回 值: 无
*********************************************************************************************************
*/
void bsp_SDIO_DmaTxConfig(uint32_t *srcbuf)
{
    bsp_SDIO_DmaConfig(srcbuf, DMA_MEMORY_TO_PERIPH);
}

/*
*********************************************************************************************************
*    函 数 名: bsp_SDIO_DmaStop
*    功能说明: 停止 SDIO DMA 并清除通道标志
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void bsp_SDIO_DmaStop(void)
{
    dma_channel_disable(SDIO_DMA, SDIO_DMA_CHANNEL);
    dma_flag_clear(SDIO_DMA, SDIO_DMA_CHANNEL, DMA_FLAG_FEE);
    dma_flag_clear(SDIO_DMA, SDIO_DMA_CHANNEL, DMA_FLAG_SDE);
    dma_flag_clear(SDIO_DMA, SDIO_DMA_CHANNEL, DMA_FLAG_TAE);
    dma_flag_clear(SDIO_DMA, SDIO_DMA_CHANNEL, DMA_FLAG_HTF);
    dma_flag_clear(SDIO_DMA, SDIO_DMA_CHANNEL, DMA_FLAG_FTF);
}

/*
*********************************************************************************************************
*    函 数 名: bsp_SDIO_DmaComplete
*    功能说明: 查询 DMA 传输完成标志
*    形    参: 无
*    返 回 值: 1=传输完成，0=未完成
*********************************************************************************************************
*/
uint8_t bsp_SDIO_DmaComplete(void)
{
    return (RESET != dma_flag_get(SDIO_DMA, SDIO_DMA_CHANNEL, DMA_FLAG_FTF)) ? 1 : 0;
}

/***************************** 蜂鸟 www.flybee.com (END OF FILE) *********************************/
