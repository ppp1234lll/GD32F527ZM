/*
*********************************************************************************************************
*    函 数 名: DCI 摄像头接口模块
*    功能说明: bsp_dci.c
*    形    参: V1.8
*    返 回 值: 提供 OV5640 DVP 并口采集所需的 DCI/DMA 底层驱动
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-01   zb/zh    新建，适配雅江通用板 DVP 引脚与 DMA1_CH7
*        V1.1    2026-12-01   zb/zh    新增 bsp_DciDmaRestart()，供连续拍照时重启下一帧采集
*        V1.2    2026-12-01   zb/zh    开启 DCI JPEG 捕获模式，解决采到无效同步区数据的问题
*        V1.3    2026-12-01   zb/zh    按参考例程恢复引脚(PC11/PB6/PB7)与上拉配置，撤销 JPEG 模式试验
*        V1.4    2026-12-01   zb/zh    按用户要求恢复本板电路图引脚(PE4/PD3/PE5/PE6/PG9)，仅保留参考例程驱动逻辑与上拉配置
*        V1.5    2026-12-01   zb/zh    对照官方 OV2640 例程，GPIO 上下拉恢复为 GPIO_PUPD_NONE
*        V1.6    2026-12-01   zb/zh    PCLK 采样边沿由上升沿改为下降沿(现场诊断 HREF 内 D 线有数据但上升沿采到全 0)
*        V1.7    2026-12-01   zb/zh    dci_init() 之后调用 dci_jpeg_enable()(HSYNC 门控模式读回全 0，JPEG 模式可读到 SOI)
*        V1.8    2026-12-01   zb/zh    按参考例程在 dma_channel_enable() 之后延时 10ms 再 dci_capture_enable()，启动前清除 OVR 标志
*        V1.9    2026-12-01   zb/zh    按 GD 库例程(实验30 照相机 OV5640)对齐: 恢复 PCLK 上升沿采样、取消 JPEG 模式、取消启动延时
*        V2.0    2026-12-01   zb/zh    修复根因: memory_inc 传入 1 被库判为"固定地址"(DMA_MEMORY_INCREASE_ENABLE 宏值为0)，
*                                    导致整块数据写到同一地址、采集数据几乎全 0；改为传宏值使能地址增量
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/
#include "bsp_dci.h"
#include "bsp.h"

/*
*********************************************************************************************************
*                                           引脚定义
*********************************************************************************************************
*/
/* 本板电路图: HSYNC: PA4, PCLK: PA6, VSYNC: PG9 */
#define DCI_HS_PORT                     GPIOA
#define DCI_HS_PIN                      GPIO_PIN_4
#define DCI_PCLK_PORT                   GPIOA
#define DCI_PCLK_PIN                    GPIO_PIN_6
#define DCI_VS_PORT                     GPIOG
#define DCI_VS_PIN                      GPIO_PIN_9

/* 本板电路图: D0~D7 = PC6/PC7/PC8/PC9/PE4/PD3/PE5/PE6 */
#define DCI_D0_PORT                     GPIOC
#define DCI_D0_PIN                      GPIO_PIN_6
#define DCI_D1_PORT                     GPIOC
#define DCI_D1_PIN                      GPIO_PIN_7
#define DCI_D2_PORT                     GPIOC
#define DCI_D2_PIN                      GPIO_PIN_8
#define DCI_D3_PORT                     GPIOC
#define DCI_D3_PIN                      GPIO_PIN_9
#define DCI_D4_PORT                     GPIOE
#define DCI_D4_PIN                      GPIO_PIN_4
#define DCI_D5_PORT                     GPIOD
#define DCI_D5_PIN                      GPIO_PIN_3
#define DCI_D6_PORT                     GPIOE
#define DCI_D6_PIN                      GPIO_PIN_5
#define DCI_D7_PORT                     GPIOE
#define DCI_D7_PIN                      GPIO_PIN_6

/*
*********************************************************************************************************
*                                           变量定义
*********************************************************************************************************
*/
static void (*s_dci_frame_callback)(void) = NULL;   /* 帧结束回调 */
static void (*s_dci_dma_callback)(void) = NULL;     /* DMA 传输完成回调 */
static volatile uint32_t s_dci_frame_count = 0;     /* 帧计数器 */
static uint32_t s_dci_mem1_addr = 0;                /* 双缓冲存储器1地址，重启采集时使用 */

/*
*********************************************************************************************************
*    函 数 名: DCI_IRQHandler
*    功能说明: DCI 帧结束中断服务程序
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void DCI_IRQHandler(void)
{
    if (dci_interrupt_flag_get(DCI_INT_FLAG_EF) == SET)
    {
        dci_interrupt_flag_clear(DCI_INT_FLAG_EF);
        s_dci_frame_count++;

        if (s_dci_frame_callback != NULL)
        {
            s_dci_frame_callback();
        }
    }
}

/*
*********************************************************************************************************
*    函 数 名: DMA1_Channel7_IRQHandler
*    功能说明: DCI DMA 传输完成中断服务程序(仅双缓冲模式使用)
*    形    参: 无
*    返 回 值: 无
*    说    明: bsp_usart0.c 中的 USE_USART0_TX_DMA 与本中断共用 DMA1_CH7，二者不能同时开启
*********************************************************************************************************
*/
void DMA1_Channel7_IRQHandler(void)
{
    if (dma_interrupt_flag_get(BSP_DCI_DMA, BSP_DCI_DMA_CHANNEL, DMA_INT_FLAG_FTF) == SET)
    {
        dma_interrupt_flag_clear(BSP_DCI_DMA, BSP_DCI_DMA_CHANNEL, DMA_INT_FLAG_FTF);

        if (s_dci_dma_callback != NULL)
        {
            s_dci_dma_callback();
        }
    }
}

/*
*********************************************************************************************************
*    函 数 名: bsp_DciGpioConfig
*    功能说明: 配置 DVP 并口 GPIO(AF13)
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
static void bsp_DciGpioConfig(void)
{
    rcu_periph_clock_enable(RCU_GPIOA);
    rcu_periph_clock_enable(RCU_GPIOB);
    rcu_periph_clock_enable(RCU_GPIOC);
    rcu_periph_clock_enable(RCU_GPIOD);
    rcu_periph_clock_enable(RCU_GPIOE);
    rcu_periph_clock_enable(RCU_GPIOG);

    gpio_af_set(DCI_HS_PORT, GPIO_AF_13, DCI_HS_PIN);
    gpio_af_set(DCI_PCLK_PORT, GPIO_AF_13, DCI_PCLK_PIN);
    gpio_af_set(DCI_VS_PORT, GPIO_AF_13, DCI_VS_PIN);

    gpio_af_set(DCI_D0_PORT, GPIO_AF_13, DCI_D0_PIN);
    gpio_af_set(DCI_D1_PORT, GPIO_AF_13, DCI_D1_PIN);
    gpio_af_set(DCI_D2_PORT, GPIO_AF_13, DCI_D2_PIN);
    gpio_af_set(DCI_D3_PORT, GPIO_AF_13, DCI_D3_PIN);
    gpio_af_set(DCI_D4_PORT, GPIO_AF_13, DCI_D4_PIN);
    gpio_af_set(DCI_D5_PORT, GPIO_AF_13, DCI_D5_PIN);
    gpio_af_set(DCI_D6_PORT, GPIO_AF_13, DCI_D6_PIN);
    gpio_af_set(DCI_D7_PORT, GPIO_AF_13, DCI_D7_PIN);

    gpio_mode_set(DCI_HS_PORT, GPIO_MODE_AF, GPIO_PUPD_NONE, DCI_HS_PIN);
    gpio_output_options_set(DCI_HS_PORT, GPIO_OTYPE_PP, GPIO_OSPEED_MAX, DCI_HS_PIN);
    gpio_mode_set(DCI_PCLK_PORT, GPIO_MODE_AF, GPIO_PUPD_NONE, DCI_PCLK_PIN);
    gpio_output_options_set(DCI_PCLK_PORT, GPIO_OTYPE_PP, GPIO_OSPEED_MAX, DCI_PCLK_PIN);
    gpio_mode_set(DCI_VS_PORT, GPIO_MODE_AF, GPIO_PUPD_NONE, DCI_VS_PIN);
    gpio_output_options_set(DCI_VS_PORT, GPIO_OTYPE_PP, GPIO_OSPEED_MAX, DCI_VS_PIN);

    gpio_mode_set(DCI_D0_PORT, GPIO_MODE_AF, GPIO_PUPD_NONE, DCI_D0_PIN);
    gpio_output_options_set(DCI_D0_PORT, GPIO_OTYPE_PP, GPIO_OSPEED_MAX, DCI_D0_PIN);
    gpio_mode_set(DCI_D1_PORT, GPIO_MODE_AF, GPIO_PUPD_NONE, DCI_D1_PIN);
    gpio_output_options_set(DCI_D1_PORT, GPIO_OTYPE_PP, GPIO_OSPEED_MAX, DCI_D1_PIN);
    gpio_mode_set(DCI_D2_PORT, GPIO_MODE_AF, GPIO_PUPD_NONE, DCI_D2_PIN);
    gpio_output_options_set(DCI_D2_PORT, GPIO_OTYPE_PP, GPIO_OSPEED_MAX, DCI_D2_PIN);
    gpio_mode_set(DCI_D3_PORT, GPIO_MODE_AF, GPIO_PUPD_NONE, DCI_D3_PIN);
    gpio_output_options_set(DCI_D3_PORT, GPIO_OTYPE_PP, GPIO_OSPEED_MAX, DCI_D3_PIN);
    gpio_mode_set(DCI_D4_PORT, GPIO_MODE_AF, GPIO_PUPD_NONE, DCI_D4_PIN);
    gpio_output_options_set(DCI_D4_PORT, GPIO_OTYPE_PP, GPIO_OSPEED_MAX, DCI_D4_PIN);
    gpio_mode_set(DCI_D5_PORT, GPIO_MODE_AF, GPIO_PUPD_NONE, DCI_D5_PIN);
    gpio_output_options_set(DCI_D5_PORT, GPIO_OTYPE_PP, GPIO_OSPEED_MAX, DCI_D5_PIN);
    gpio_mode_set(DCI_D6_PORT, GPIO_MODE_AF, GPIO_PUPD_NONE, DCI_D6_PIN);
    gpio_output_options_set(DCI_D6_PORT, GPIO_OTYPE_PP, GPIO_OSPEED_MAX, DCI_D6_PIN);
    gpio_mode_set(DCI_D7_PORT, GPIO_MODE_AF, GPIO_PUPD_NONE, DCI_D7_PIN);
    gpio_output_options_set(DCI_D7_PORT, GPIO_OTYPE_PP, GPIO_OSPEED_MAX, DCI_D7_PIN);
}

/*
*********************************************************************************************************
*    函 数 名: bsp_InitDCI
*    功能说明: 初始化 DCI 外设并使能帧结束中断
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void bsp_InitDCI(void)
{
    dci_parameter_struct dci_struct;

    bsp_DciGpioConfig();
    rcu_periph_clock_enable(RCU_DCI);
    rcu_periph_clock_enable(BSP_DCI_DMA_CLK);

    dci_struct.capture_mode    = DCI_CAPTURE_MODE_CONTINUOUS;
    /* 按 GD 库例程(实验30 照相机 OV5640): PCLK 上升沿捕获 */
    dci_struct.clock_polarity  = DCI_CK_POLARITY_RISING;
    dci_struct.hsync_polarity  = DCI_HSYNC_POLARITY_LOW;
    dci_struct.vsync_polarity  = DCI_VSYNC_POLARITY_LOW;
    dci_struct.frame_rate      = DCI_FRAME_RATE_ALL;
    dci_struct.interface_format = DCI_INTERFACE_FORMAT_8BITS;
    dci_init(&dci_struct);
    /* 按参考例程: 不开启 JPEG 模式(JM=0)，JPEG 数据同样由 HREF 门控硬件同步模式采集 */

    dci_interrupt_flag_clear(DCI_INT_FLAG_EF);
    dci_interrupt_enable(DCI_INT_EF);
    nvic_irq_enable(DCI_IRQn, 5, 0);
    dci_enable();
}

/*
*********************************************************************************************************
*    函 数 名: bsp_DciDmaInit
*    功能说明: 配置 DCI 的 DMA 采集通道
*    形    参: mem0addr : 存储器0地址
*              mem1addr : 存储器1地址，0 表示单缓冲
*              memsize  : 传输数据量(0~65535)
*              memblen  : 存储器传输宽度(0=8位, 1=16位, 2=32位)
*              meminc   : 存储器地址增量使能
*    返 回 值: 无
*********************************************************************************************************
*/
void bsp_DciDmaInit(uint32_t mem0addr, uint32_t mem1addr, uint16_t memsize, uint32_t memblen, uint32_t meminc)
{
    dma_single_data_parameter_struct dma_struct;

    dma_deinit(BSP_DCI_DMA, BSP_DCI_DMA_CHANNEL);

    dma_struct.periph_addr         = BSP_DCI_DATA_ADDRESS;
    dma_struct.periph_inc          = DMA_PERIPH_INCREASE_DISABLE;
    dma_struct.memory0_addr        = mem0addr;
    /* 注意: DMA_MEMORY_INCREASE_ENABLE 宏值为 0，库函数按"等于宏值"判断，不能直接传 1/0 */
    dma_struct.memory_inc          = (meminc != 0U) ? DMA_MEMORY_INCREASE_ENABLE : DMA_MEMORY_INCREASE_DISABLE;
    dma_struct.periph_memory_width = DMA_PERIPH_WIDTH_32BIT;
    dma_struct.circular_mode       = DMA_CIRCULAR_MODE_ENABLE;
    dma_struct.direction           = DMA_PERIPH_TO_MEMORY;
    dma_struct.number              = memsize;
    dma_struct.priority            = DMA_PRIORITY_HIGH;
    dma_single_data_mode_init(BSP_DCI_DMA, BSP_DCI_DMA_CHANNEL, &dma_struct);

    dma_memory_width_config(BSP_DCI_DMA, BSP_DCI_DMA_CHANNEL, memblen);
    dma_channel_subperipheral_select(BSP_DCI_DMA, BSP_DCI_DMA_CHANNEL, BSP_DCI_DMA_SUBPERI);
    s_dci_mem1_addr = mem1addr;

    if (mem1addr != 0)
    {
        dma_switch_buffer_mode_enable(BSP_DCI_DMA, BSP_DCI_DMA_CHANNEL, ENABLE);
        dma_switch_buffer_mode_config(BSP_DCI_DMA, BSP_DCI_DMA_CHANNEL, mem1addr, DMA_MEMORY_0);

        dma_interrupt_flag_clear(BSP_DCI_DMA, BSP_DCI_DMA_CHANNEL, DMA_INT_FLAG_FTF);
        dma_interrupt_enable(BSP_DCI_DMA, BSP_DCI_DMA_CHANNEL, DMA_CHXCTL_FTFIE);
        nvic_irq_enable(BSP_DCI_DMA_IRQn, 5, 0);
    }
}

/*
*********************************************************************************************************
*    函 数 名: bsp_DciDmaRestart
*    功能说明: 重启一帧 DCI/DMA 采集(连续拍照时丢弃前几帧用)
*    形    参: memsize : 本帧传输数据量
*    返 回 值: 无
*********************************************************************************************************
*/
void bsp_DciDmaRestart(uint16_t memsize)
{
    uint32_t timeout = 100000;

    while ((DCI_CTL & DCI_CTL_CAP) && (timeout > 0))
    {
        timeout--;
    }

    if (s_dci_mem1_addr != 0)
    {
        dma_switch_buffer_mode_config(BSP_DCI_DMA, BSP_DCI_DMA_CHANNEL, s_dci_mem1_addr, DMA_MEMORY_0);
    }

    dma_transfer_number_config(BSP_DCI_DMA, BSP_DCI_DMA_CHANNEL, memsize);
    dma_interrupt_flag_clear(BSP_DCI_DMA, BSP_DCI_DMA_CHANNEL, DMA_INT_FLAG_FTF);
    dma_channel_enable(BSP_DCI_DMA, BSP_DCI_DMA_CHANNEL);
    dci_capture_enable();
}

/*
*********************************************************************************************************
*    函 数 名: bsp_DciStart
*    功能说明: 启动 DCI 采集
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void bsp_DciStart(void)
{
    dma_channel_enable(BSP_DCI_DMA, BSP_DCI_DMA_CHANNEL);
    dci_capture_enable();
}

/*
*********************************************************************************************************
*    函 数 名: bsp_DciStop
*    功能说明: 停止 DCI 采集
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void bsp_DciStop(void)
{
    uint32_t timeout = 100000;

    dci_capture_disable();

    while ((DCI_CTL & DCI_CTL_CAP) && (timeout > 0))
    {
        timeout--;
    }

    dma_channel_disable(BSP_DCI_DMA, BSP_DCI_DMA_CHANNEL);
    timeout = 100000;
    while ((DMA_CHCTL(BSP_DCI_DMA, BSP_DCI_DMA_CHANNEL) & DMA_CHXCTL_CHEN) && (timeout > 0))
    {
        timeout--;
    }
    dma_interrupt_flag_clear(BSP_DCI_DMA, BSP_DCI_DMA_CHANNEL, DMA_INT_FLAG_FTF);
}

/*
*********************************************************************************************************
*    函 数 名: bsp_DciGetFrameCount
*    功能说明: 读取帧结束中断计数
*    形    参: 无
*    返 回 值: 帧计数
*********************************************************************************************************
*/
uint32_t bsp_DciGetFrameCount(void)
{
    return s_dci_frame_count;
}

/*
*********************************************************************************************************
*    函 数 名: bsp_DciSetFrameCallback
*    功能说明: 注册帧结束回调
*    形    参: callback : 回调函数指针，NULL 表示注销
*    返 回 值: 无
*********************************************************************************************************
*/
void bsp_DciSetFrameCallback(void (*callback)(void))
{
    s_dci_frame_callback = callback;
}

/*
*********************************************************************************************************
*    函 数 名: bsp_DciSetDmaCallback
*    功能说明: 注册 DMA 传输完成回调
*    形    参: callback : 回调函数指针，NULL 表示注销
*    返 回 值: 无
*********************************************************************************************************
*/
void bsp_DciSetDmaCallback(void (*callback)(void))
{
    s_dci_dma_callback = callback;
}
/*****************************************  (END OF FILE) *********************************************/
