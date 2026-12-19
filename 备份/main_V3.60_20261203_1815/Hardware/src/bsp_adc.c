/********************************************************************************
* @File name  : ADC采集
* @Description: 交流电压检测(N线 VN_IN / L线 VL_IN)
* @Author     : ZHLE
*  Version Date        Modification Description
*    V1.0                F460(StdPeriph) 版本
*    V2.0  2026-11-21   zb/zh
*        1) 按 GD32F527 官方例程 Examples/ADC/ADC0_software_trigger_routine_channel_polling
*           重写为 F527 标准外设库接口（adc_deinit/adc_clock_config/adc_routine_channel_config ...）；
*        2) 引脚依据 Doc/03.硬件资源.txt：
*             输入电压检测 ADC_IN   : PC0（8）  ADC012_IN10（分压网络 + R28 1K/C33 100nF 滤波）
*             市电检测   AC220V_IN  : PC3（11） ADC012_IN13（经光耦 U7 隔离后送入）
*        3) 去掉原 F460 的 DMA 分支，改为软件触发 + 轮询（两路都是低速监测，无需 DMA）；
*        4) 修正原代码 AC 通道“GPIO 时钟写成 GPIOA、端口却是 GPIOC”的错误。
*    V2.1  2026-11-24   zb/zh
*        1) 适配雅江改进板(LQFP144)：直流检测 PC0/IN10 改 PA0/IN0，市电检测 PC3/IN13 改 PA3/IN3；
*        2) 新板 VN_IN=PA0、VL_IN=PA3，与旧板直流/市电命名不同，通道语义保持不变(DC 通道读 PA0、AC 通道读 PA3)。
*    V2.2  2026-11-25   zb/zh
*        1) 更正 V2.1 描述：新板 PA0(VN_IN)/PA3(VL_IN) 均为交流电压检测(N线/L线)，非"直流检测/市电检测"；
*        2) 仅更正注释，代码与宏名(DC_ADC_/AC_ADC_)保持不变。
*    V2.3  2026-11-25   zb/zh
*        1) 删除旧板遗留的 AC_ADC_ENABLE 开关：两路均为交流电压检测，AC 通道(VL_IN/PA3)不再默认关闭，
*           bsp_InitADC() 两路均初始化为模拟输入，Get_Adc_Values(ADC_ACIN) 正常采集
********************************************************************************/

#include "bsp_adc.h"
#include "bsp.h"

/*
*********************************************************************************************************
*                                          通道与参数定义
*********************************************************************************************************
*/
/* 交流电压检测(N线) VN_IN：PA0 / ADC012_IN0 */
#define DC_ADC_CLK                      RCU_ADC0
#define DC_ADC_GPIO_CLK                 RCU_GPIOA
#define DC_ADC_GPIO_PORT                GPIOA
#define DC_ADC_PIN                      GPIO_PIN_0
#define DC_ADC_CH                       ADC_CHANNEL_0

/* 交流电压检测(L线) VL_IN：PA3 / ADC012_IN3 */
#define AC_ADC_CLK                      RCU_ADC0
#define AC_ADC_GPIO_CLK                 RCU_GPIOA
#define AC_ADC_GPIO_PORT                GPIOA
#define AC_ADC_PIN                      GPIO_PIN_3
#define AC_ADC_CH                       ADC_CHANNEL_3

#define ADC_AVG_TIMES                   10U         /* 每次取值的平均次数 */
#define ADC_VREF_MV                     3300U       /* 参考电压 3.3V */
#define ADC_FULL_SCALE                  4096U       /* 12bit */

static uint8_t  s_adc_inited    = 0;                /* ADC 是否已初始化 */
static uint16_t s_adc_value_mv[2] = {0};            /* 最近一次换算结果(mV)，[0]=DC_IN [1]=AC_IN */

//
static uint16_t adc_sample_channel(uint8_t channel)	;

/*
*********************************************************************************************************
*    函 数 名: bsp_InitADC
*    功能说明: 初始化ADC所用GPIO为模拟输入
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void bsp_InitADC(void)
{
    /* 使能GPIO时钟 */
    rcu_periph_clock_enable(DC_ADC_GPIO_CLK);
    rcu_periph_clock_enable(AC_ADC_GPIO_CLK);

    /* 配置为模拟模式，无上下拉 */
    gpio_mode_set(DC_ADC_GPIO_PORT, GPIO_MODE_ANALOG, GPIO_PUPD_NONE, DC_ADC_PIN);
    gpio_mode_set(AC_ADC_GPIO_PORT, GPIO_MODE_ANALOG, GPIO_PUPD_NONE, AC_ADC_PIN);
}

/*
*********************************************************************************************************
*    函 数 名: Adc_Init
*    功能说明: 初始化ADC0（时钟、模式、校准）
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void Adc_Init(void)
{
    bsp_InitADC();

    /* 使能ADC时钟（ADC0 在 APB2） */
    rcu_periph_clock_enable(DC_ADC_CLK);

    /* 复位ADC */
    adc_deinit();
    /* ADC时钟：PCLK2/8 -> 100MHz/8 = 12.5MHz（不超过ADC最高时钟） */
    adc_clock_config(ADC_ADCCK_PCLK2_DIV8);
    /* 独立模式 */
    adc_sync_mode_config(ADC_SYNC_MODE_INDEPENDENT);
    /* 关闭连续转换 */
    adc_special_function_config(ADC0, ADC_CONTINUOUS_MODE, DISABLE);
    /* 关闭扫描模式（每次只采一个通道） */
    adc_special_function_config(ADC0, ADC_SCAN_MODE, DISABLE);
    /* 数据右对齐 */
    adc_data_alignment_config(ADC0, ADC_DATAALIGN_RIGHT);
    /* 规则组通道数 = 1 */
    adc_channel_length_config(ADC0, ADC_ROUTINE_CHANNEL, 1U);

    /* 外部触发源先设好，但关闭外部触发，只用软件触发 */
    adc_external_trigger_source_config(ADC0, ADC_ROUTINE_CHANNEL, ADC_EXTTRIG_ROUTINE_T0_CH0);
    adc_external_trigger_config(ADC0, ADC_ROUTINE_CHANNEL, EXTERNAL_TRIGGER_DISABLE);

    /* 使能ADC并做校准 */
    adc_enable(ADC0);
    delay_ms(1);
    adc_calibration_enable(ADC0);

    s_adc_inited = 1;
}

/*
*********************************************************************************************************
*    函 数 名: Get_Key_Adc
*    功能说明: 读取 VN_IN(N线交流电压)通道的原始AD值
*    形    参: 无
*    返 回 值: 12位原始值
*********************************************************************************************************
*/
uint16_t Get_Key_Adc(void)
{
    if(s_adc_inited == 0U)
    {
        Adc_Init();
    }
    return adc_sample_channel(DC_ADC_CH);
}

/*
*********************************************************************************************************
*    函 数 名: Get_Adc_Average
*    功能说明: VN_IN(N线交流电压)通道多次采样取平均（原始值）
*    形    参: times - 采样次数
*    返 回 值: 平均后的12位原始值
*********************************************************************************************************
*/
uint16_t Get_Adc_Average(uint8_t times)
{
    uint32_t sum = 0;
    uint8_t  t;

    if(s_adc_inited == 0U)
    {
        Adc_Init();
    }
    if(times == 0U)
    {
        times = 1U;
    }

    for(t = 0; t < times; t++)
    {
        sum += adc_sample_channel(DC_ADC_CH);
        delay_ms(2);
    }

    return (uint16_t)(sum / times);
}

/*
*********************************************************************************************************
*    函 数 名: Get_Adc_Values
*    功能说明: 读取指定通道的电压值
*    形    参: id - ADC_DCIN(0:输入电压) / ADC_ACIN(1:市电检测)
*    返 回 值: 电压值，单位 mV
*********************************************************************************************************
*/
uint16_t Get_Adc_Values(uint8_t id)
{
    uint32_t raw = 0;
    uint8_t  ch;
    uint8_t  t;
    uint8_t  idx;

    if(s_adc_inited == 0U)
    {
        Adc_Init();
    }

    idx = (id == (uint8_t)ADC_DCIN) ? 0U : 1U;
    ch  = (idx == 0U) ? DC_ADC_CH : AC_ADC_CH;

    for(t = 0; t < ADC_AVG_TIMES; t++)
    {
        raw += adc_sample_channel(ch);
    }
    raw /= ADC_AVG_TIMES;

    s_adc_value_mv[idx] = (uint16_t)((raw * ADC_VREF_MV) / ADC_FULL_SCALE);

    return s_adc_value_mv[idx];
}

/*
*********************************************************************************************************
*    函 数 名: adc_sample_channel
*    功能说明: 采样单通道一次，返回12位原始值（须先完成 Adc_Init）
*    形    参: channel - ADC_CHANNEL_x
*    返 回 值: 原始转换值
*********************************************************************************************************
*/
static uint16_t adc_sample_channel(uint8_t channel)
{
    uint32_t guard = 0;

    /* 规则组序列0配置为该通道，采样时间 480 周期（与分压电阻/滤波电容匹配，提高精度） */
    adc_routine_channel_config(ADC0, 0U, channel, ADC_SAMPLETIME_480);
    /* 软件触发启动常规通道转换 */
    adc_software_trigger_enable(ADC0, ADC_ROUTINE_CHANNEL);

    /* 等待转换结束（加超时保护，避免ADC异常时死等） */
    while(RESET == adc_flag_get(ADC0, ADC_FLAG_EOC))
    {
        if(++guard > 1000000U)
        {
            return 0U;
        }
    }
    adc_flag_clear(ADC0, ADC_FLAG_EOC);

    return (uint16_t)adc_routine_data_read(ADC0);
}

/*
*********************************************************************************************************
*    函 数 名: Adc_Test
*    功能说明: ADC 采集测试（打印两路电压）
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void Adc_Test(void)
{
    while(1)
    {
        printf("ADC: DC_IN=%dmV  AC_IN=%dmV\r\n",
               Get_Adc_Values(ADC_DCIN),
               Get_Adc_Values(ADC_ACIN));
        delay_ms(1000);
    }
}

/******************************************  (END OF FILE)  **********************************************/
