/*
*********************************************************************************************************
*    函 数 名: 硬件SPI4驱动头文件
*    功能说明: bsp_hspi4.h
*    形    参: V1.1
*    返 回 值: 声明 SPI4 初始化、单字节收发、缓冲区发送、全双工传输函数
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-11-26   zb/zh    参考 bsp_hspi3.h 新建
*        V1.1    2026-11-26   zb/zh    增加 HSPI4_Transfer_Buffer() 声明（DMA/查询切换）
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/
#ifndef __BSP_HSPI4_H
#define __BSP_HSPI4_H

#include "./SYSTEM/sys/sys.h"

/* 提供给其他C文件调用的函数 */
void bsp_InitHSPI4(void);                        // 初始化SPI口
void bsp_InitHSPI4_DMA(void);                    // 初始化SPI4 DMA
uint8_t HSPI4_Transmit_Byte(uint8_t TxData);
void HSPI4_Send_Buffer(uint8_t *buff, uint16_t len);
void HSPI4_Transfer_Buffer(uint8_t *txbuf, uint8_t *rxbuf, uint16_t len);

#endif
