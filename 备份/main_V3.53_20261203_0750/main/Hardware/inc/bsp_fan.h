/*
*********************************************************************************************************
*    函 数 名: 风扇驱动头文件
*    功能说明: bsp_fan.h
*    形    参: V1.1
*    返 回 值: 风扇状态与初始化/控制接口
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.1    2026-11-24   zb/zh    适配雅江改进板(LQFP144)，新增双路风扇 fan_control_ex 接口
*********************************************************************************************************
*/
#ifndef _BSP_FAN_H_
#define _BSP_FAN_H_

#include "./SYSTEM/sys/sys.h"

typedef enum
{
    FAN_OFF = 0, // 关闭
    FAN_ON  = 1 // 打开
} FAN_STATUS;


/* 提供给其他C文件调用的函数 */
void bsp_InitFan(void); // 初始化函数
void fan_control( FAN_STATUS state);          // 风扇1控制(兼容原接口)
void fan_control_ex(uint8_t channel, FAN_STATUS state); // 指定风扇(1=PG0/2=PG1)
void fan_test(void);
    
#endif

/******************************************  (END OF FILE) **********************************************/

