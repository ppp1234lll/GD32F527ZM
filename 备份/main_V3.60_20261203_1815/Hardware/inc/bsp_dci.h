/*
*********************************************************************************************************
*    函 数 名: DCI 摄像头接口模块
*    功能说明: bsp_dci.h
*    形    参: V1.1
*    返 回 值: 提供 OV5640 DVP 并口采集所需的 DCI/DMA 底层接口
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-01   zb/zh    新建，适配雅江通用板 DVP 引脚与 DMA1_CH7
*        V1.1    2026-12-01   zb/zh    新增 bsp_DciDmaRestart()，供连续拍照时重启下一帧采集
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/
#ifndef __BSP_DCI_H
#define __BSP_DCI_H

#include "./SYSTEM/sys/sys.h"

/*
*********************************************************************************************************
*                                           宏定义
*********************************************************************************************************
*/
#define BSP_DCI_DATA_ADDRESS            ((uint32_t)&DCI_DATA)   /* DCI_DATA 基地址(0x50050028) */

/* DCI 固定使用 DMA1_Channel7 + DMA_SUBPERI1；注意不要同时开启 USART0 的 TX DMA */
#define BSP_DCI_DMA                     DMA1
#define BSP_DCI_DMA_CLK                 RCU_DMA1
#define BSP_DCI_DMA_CHANNEL             DMA_CH7
#define BSP_DCI_DMA_SUBPERI             DMA_SUBPERI1
#define BSP_DCI_DMA_IRQn                DMA1_Channel7_IRQn

/*
*********************************************************************************************************
*                                         对外接口函数
*********************************************************************************************************
*/
void bsp_InitDCI(void);
void bsp_DciDmaInit(uint32_t mem0addr, uint32_t mem1addr, uint16_t memsize, uint32_t memblen, uint32_t meminc);
void bsp_DciDmaRestart(uint16_t memsize);
void bsp_DciStart(void);
void bsp_DciStop(void);
uint32_t bsp_DciGetFrameCount(void);
void bsp_DciSetFrameCallback(void (*callback)(void));
void bsp_DciSetDmaCallback(void (*callback)(void));

#endif
/*****************************************  (END OF FILE) *********************************************/
