/*
*********************************************************************************************************
*    函 数 名: 系统支持包
*    功能说明: sys.h
*    形    参: V1.1
*    返 回 值: 系统时钟/中断/GPIO相关宏与函数声明
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2022-04-20   ALIENTEK 原始版本(正点原子F429)
*        V1.1    2026-11-21   zb/zh    改引用gd32f527.h，删除位带宏与core_cm4.h
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/

#ifndef _SYS_H
#define _SYS_H

#include "gd32f527.h"

/**
 * SYS_SUPPORT_OS用于定义系统文件夹是否支持OS
 * 0,不支持OS
 * 1,支持OS
 */
#define SYS_SUPPORT_OS         1


/* 常用参数 */

typedef float  fp32;
typedef double fp64;

union i_c{
    unsigned int  i;
    unsigned char c[4];
    };

#define FAILED  ((TestStatus)0)
#define PASSED  ((TestStatus)1)
typedef uint32_t TestStatus;

/*函数声明*******************************************************************************************/

void sys_nvic_set_vector_table(uint32_t baseaddr, uint32_t offset);                         /* 设置中断偏移量 */
void sys_standby(void);                                                                     /* 进入待机模式 */
void sys_soft_reset(void);                                                                  /* 系统软复位 */


/* 以下为汇编函数 */
void sys_wfi_set(void);             /* 执行WFI指令 */
void sys_intx_disable(void);        /* 关闭所有中断 */
void sys_intx_enable(void);         /* 开启所有中断 */
void sys_msr_msp(uint32_t addr);    /* 设置栈顶地址 */


void Error_Handler(char *file, uint32_t line);
#endif

