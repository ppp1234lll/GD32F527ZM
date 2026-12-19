/*
*********************************************************************************************************
* @File name  : 按键模块
* @Description: 头文件
* @Author     : ZHLE
*  Version Date        Modification Description
*    3、按键
*        复位按键 S1 : PB1，低电平有效
*    V1.1  2026-11-24  zb/zh  适配雅江改进板(LQFP144)，复位按键由 PB1 改 PE10
*********************************************************************************************************
*/
#ifndef _KEY_H_
#define _KEY_H_

#include "./SYSTEM/sys/sys.h"

#define RESET_TST_READ        gpio_input_bit_get(GPIOE,GPIO_PIN_10)    // 复位按键检测（低电平有效）

/* 函数声明 */
void bsp_InitKey(void);

void key_demo(void);

#endif
