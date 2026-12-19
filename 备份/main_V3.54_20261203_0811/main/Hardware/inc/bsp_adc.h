/*
*********************************************************************************************************
*    函 数 名: ADC驱动头文件
*    功能说明: bsp_adc.h
*    形    参: V1.1
*    返 回 值: ADC 通道枚举与检测接口
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.1    2026-11-25   zb/zh    更正通道注释为交流 N线/L线；配合 bsp_adc.c 去除 AC_ADC_ENABLE 开关
*********************************************************************************************************
*/
#ifndef __BSP_ADC_H
#define __BSP_ADC_H	

#include "./SYSTEM/sys/sys.h"

typedef enum
{
	ADC_DCIN = 0,  // 交流电压检测(N线) VN_IN  PA0 / ADC012_IN0
	ADC_ACIN = 1,  // 交流电压检测(L线) VL_IN  PA3 / ADC012_IN3

}Adc_Value_t;

/* 供外部检测使用 */
void bsp_InitADC(void);
void Adc_Init(void);
uint16_t  Get_Key_Adc(void); 
uint16_t Get_Adc_Average(uint8_t times);
uint16_t Get_Adc_Values(uint8_t id);
void bat_set_control_status_detection(uint8_t status);
uint8_t bat_get_control_status_detection(void);

void Adc_Test(void);
#endif 

