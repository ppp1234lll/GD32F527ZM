/*
*********************************************************************************************************
*    函 数 名: 继电器驱动模块
*    功能说明: bsp_relay.c
*    形    参: V1.1
*    返 回 值: 提供8路继电器的初始化与控制函数
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.1    2026-11-24   zb/zh    适配雅江改进板(LQFP144)，3路改8路(PE3/PE2/PF2~PF6/PF10)
*********************************************************************************************************
*/
#include "bsp_relay.h"
#include "bsp.h"

/*
    14、继电器输出（8 路）
            继电器1：    PE3
            继电器2：    PE2
            继电器3：    PF2
            继电器4：    PF3
            继电器5：    PF4
            继电器6：    PF5
            继电器7：    PF6
            继电器8：    PF10
*/
#define RELAY1_GPIO_CLK         RCU_GPIOE
#define RELAY1_GPIO_PORT        GPIOE
#define RELAY1_GPIO_PIN         GPIO_PIN_3

#define RELAY2_GPIO_CLK         RCU_GPIOE
#define RELAY2_GPIO_PORT        GPIOE
#define RELAY2_GPIO_PIN         GPIO_PIN_2

#define RELAY3_GPIO_CLK         RCU_GPIOF
#define RELAY3_GPIO_PORT        GPIOF
#define RELAY3_GPIO_PIN         GPIO_PIN_2

#define RELAY4_GPIO_CLK         RCU_GPIOF
#define RELAY4_GPIO_PORT        GPIOF
#define RELAY4_GPIO_PIN         GPIO_PIN_3

#define RELAY5_GPIO_CLK         RCU_GPIOF
#define RELAY5_GPIO_PORT        GPIOF
#define RELAY5_GPIO_PIN         GPIO_PIN_4

#define RELAY6_GPIO_CLK         RCU_GPIOF
#define RELAY6_GPIO_PORT        GPIOF
#define RELAY6_GPIO_PIN         GPIO_PIN_5

#define RELAY7_GPIO_CLK         RCU_GPIOF
#define RELAY7_GPIO_PORT        GPIOF
#define RELAY7_GPIO_PIN         GPIO_PIN_6

#define RELAY8_GPIO_CLK         RCU_GPIOF
#define RELAY8_GPIO_PORT        GPIOF
#define RELAY8_GPIO_PIN         GPIO_PIN_10

static rcu_periph_enum RELAY_GPIO_CLK[RELAY_NUM] = {RELAY1_GPIO_CLK, RELAY2_GPIO_CLK, RELAY3_GPIO_CLK, RELAY4_GPIO_CLK, RELAY5_GPIO_CLK, RELAY6_GPIO_CLK, RELAY7_GPIO_CLK, RELAY8_GPIO_CLK};
static uint32_t RELAY_GPIO_PORT[RELAY_NUM] = {RELAY1_GPIO_PORT, RELAY2_GPIO_PORT, RELAY3_GPIO_PORT, RELAY4_GPIO_PORT, RELAY5_GPIO_PORT, RELAY6_GPIO_PORT, RELAY7_GPIO_PORT, RELAY8_GPIO_PORT};
static uint32_t RELAY_GPIO_PIN[RELAY_NUM] = {RELAY1_GPIO_PIN, RELAY2_GPIO_PIN, RELAY3_GPIO_PIN, RELAY4_GPIO_PIN, RELAY5_GPIO_PIN, RELAY6_GPIO_PIN, RELAY7_GPIO_PIN, RELAY8_GPIO_PIN};
                                            
/*
*********************************************************************************************************
*    函 数 名: bsp_InitRelay
*    功能说明: 继电器初始化
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void bsp_InitRelay(void)
{
    for(uint8_t i=0;i<RELAY_NUM;i++)
    {
        rcu_periph_clock_enable(RELAY_GPIO_CLK[i]);
        gpio_mode_set(RELAY_GPIO_PORT[i], GPIO_MODE_OUTPUT, GPIO_PUPD_NONE,RELAY_GPIO_PIN[i]);
        gpio_output_options_set(RELAY_GPIO_PORT[i], GPIO_OTYPE_PP, GPIO_OSPEED_50MHZ,RELAY_GPIO_PIN[i]);
        gpio_bit_reset(RELAY_GPIO_PORT[i],RELAY_GPIO_PIN[i]);        
    }
}

/*
*********************************************************************************************************
*    函 数 名: relay_control
*    功能说明: 继电器控制
*    形    参: dev  : 继电器序号
*    返 回 值: 继电器状态
*    返 回 值: 无
*********************************************************************************************************
*/
void relay_control(RELAY_DEV dev, RELAY_STATUS state)
{
    gpio_bit_write(RELAY_GPIO_PORT[dev],RELAY_GPIO_PIN[dev],(bit_status)(state?0:1));
}

/*
*********************************************************************************************************
*    函 数 名: relay_get_status
*    功能说明: 获取继电器状态
*    形    参: 无
*    返 回 值: 继电器状态
*********************************************************************************************************
*/
uint8_t relay_get_status(RELAY_DEV dev)
{
    return (gpio_output_bit_get(RELAY_GPIO_PORT[dev],RELAY_GPIO_PIN[dev]))?0:1;
}

/*
*********************************************************************************************************
*    函 数 名: relay_test
*    功能说明: 继电器测试
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void relay_test(void)
{
    while(1)
    {
        for(uint8_t i=0;i<RELAY_NUM;i++)
        {
            relay_control((RELAY_DEV)i,RELAY_ON); 
            delay_ms(1000);
        }
        delay_ms(2000);
        
        for(uint8_t i=0;i<RELAY_NUM;i++)
        {
            relay_control((RELAY_DEV)i,RELAY_OFF); 
            delay_ms(1000);
        }
        delay_ms(2000);
    }
}


