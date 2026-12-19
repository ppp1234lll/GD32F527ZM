/*
*********************************************************************************************************
*    函 数 名: 继电器驱动头文件
*    功能说明: bsp_relay.h
*    形    参: V1.1
*    返 回 值: 继电器编号与初始化/控制接口
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.1    2026-11-24   zb/zh    适配雅江改进板(LQFP144)，继电器由3路扩为8路
*********************************************************************************************************
*/
#ifndef _BSP_RELAY_H_
#define _BSP_RELAY_H_

#include "./SYSTEM/sys/sys.h"

typedef enum
{
    RELAY_1 = 0 , // 继电器 1 (PE3)
    RELAY_2     , // 继电器 2 (PE2)
    RELAY_3     , // 继电器 3 (PF2)
    RELAY_4     , // 继电器 4 (PF3)
    RELAY_5     , // 继电器 5 (PF4)
    RELAY_6     , // 继电器 6 (PF5)
    RELAY_7     , // 继电器 7 (PF6)
    RELAY_8     , // 继电器 8 (PF10)
    RELAY_NUM
} RELAY_DEV;

typedef enum
{
    RELAY_OFF = 0, // 关闭
    RELAY_ON  = 1, // 打开
} RELAY_STATUS;

/* 供外部调用的函数声明 */
void bsp_InitRelay(void); // 初始化函数
void relay_control(RELAY_DEV dev, RELAY_STATUS state);
uint8_t relay_get_status(RELAY_DEV dev);
void relay_test(void);
    
#endif
/******************************************  (END OF FILE) **********************************************/

