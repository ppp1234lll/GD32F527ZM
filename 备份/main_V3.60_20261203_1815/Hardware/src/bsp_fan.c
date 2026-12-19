/*
*********************************************************************************************************
*    函 数 名: 风扇驱动
*    功能说明: bsp_fan.c
*    形    参: V1.1
*    返 回 值: 提供风扇输出的初始化与控制
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.1    2026-11-24   zb/zh    适配雅江改进板(LQFP144)，风扇由单路 PE11 改双路 PG0/PG1
*        V1.2    2026-11-25   zb/zh    修正 fan_test() 通道号(原 0/1 均指向风扇1，改 1/2)
*        V1.3    2026-11-25   zb/zh    fan_test() 循环内补 FeedFwdgt()，防止12s看门狗复位导致循环跑不完
*********************************************************************************************************
*/
#include "bsp_fan.h"
#include "bsp.h"
#include "appconfig.h"

#if ( configUSE_EXT_FAN == 1 )
/* 15、风扇输出：FAN_1 : PG0, FAN_2 : PG1 */
#define FAN_GPIO_CLK            RCU_GPIOG
#define FAN_GPIO_PORT           GPIOG
#define FAN_GPIO_PIN            GPIO_PIN_0   /* FAN_1 */

#define FAN2_GPIO_CLK           RCU_GPIOG
#define FAN2_GPIO_PORT          GPIOG
#define FAN2_GPIO_PIN           GPIO_PIN_1   /* FAN_2 */

/*
*********************************************************************************************************
*    函 数 名: bsp_InitFan
*    功能说明: 风扇初始化
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void bsp_InitFan(void)
{
    /* enable the fan clock */
    rcu_periph_clock_enable(FAN_GPIO_CLK);
    rcu_periph_clock_enable(FAN2_GPIO_CLK);

    /* configure fan GPIO port */ 
    gpio_mode_set(FAN_GPIO_PORT, GPIO_MODE_OUTPUT, GPIO_PUPD_NONE,FAN_GPIO_PIN);
    gpio_output_options_set(FAN_GPIO_PORT, GPIO_OTYPE_PP, GPIO_OSPEED_50MHZ,FAN_GPIO_PIN);
    gpio_mode_set(FAN2_GPIO_PORT, GPIO_MODE_OUTPUT, GPIO_PUPD_NONE,FAN2_GPIO_PIN);
    gpio_output_options_set(FAN2_GPIO_PORT, GPIO_OTYPE_PP, GPIO_OSPEED_50MHZ,FAN2_GPIO_PIN);
    
    gpio_bit_set(FAN_GPIO_PORT,FAN_GPIO_PIN);
    gpio_bit_set(FAN2_GPIO_PORT,FAN2_GPIO_PIN);
}

/*
*********************************************************************************************************
*    函 数 名: fan_control
*    功能说明: 风扇1控制(兼容原接口)
*    形    参: state - FAN_ON/FAN_OFF
*    返 回 值: 无
*********************************************************************************************************
*/
void fan_control( FAN_STATUS state)
{
    gpio_bit_write(FAN_GPIO_PORT, FAN_GPIO_PIN, (state == FAN_OFF) ? SET : RESET);
}

/*
*********************************************************************************************************
*    函 数 名: fan_control_ex
*    功能说明: 指定风扇通道控制(1=PG0 / 2=PG1)
*    形    参: channel - 风扇编号(1或2); state - FAN_ON/FAN_OFF
*    返 回 值: 无
*********************************************************************************************************
*/
void fan_control_ex(uint8_t channel, FAN_STATUS state)
{
    uint32_t port = (channel == 2) ? FAN2_GPIO_PORT : FAN_GPIO_PORT;
    uint32_t pin  = (channel == 2) ? FAN2_GPIO_PIN  : FAN_GPIO_PIN;
    gpio_bit_write(port, pin, (state == FAN_OFF) ? SET : RESET);
}

/*
*********************************************************************************************************
*    函 数 名: fan_test
*    功能说明: 风扇测试
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void fan_test(void)
{
    while(1)
    {
        fan_control_ex(1,FAN_ON); 
        fan_control_ex(2,FAN_ON); 
        dwt_delay_ms(5000);
        FeedFwdgt();
        fan_control_ex(1,FAN_OFF);  
        fan_control_ex(2,FAN_OFF);
        dwt_delay_ms(5000);
        FeedFwdgt();
    }
}

#endif


