/*
*********************************************************************************************************
*    函 数 名: SDIO 总线底层驱动
*    功能说明: bsp_sdio.h
*    形    参: V1.0
*    返 回 值: 提供 SDIO 引脚、时钟、SDIO 外设、DMA 及卡检测的底层配置接口，不含 SD 卡协议
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-11-26   zb/zh    参考 GD32F527 官方 SDIO 例程新建，按雅江改进板管脚分配
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/

#ifndef _BSP_SDIO_H
#define _BSP_SDIO_H

#include "gd32f527.h"

/*
    TF 卡(SDIO 总线) 引脚分配，见 Doc/03.硬件资源.txt 第 8 节：
        SDIO_CLK  : PC12
        SDIO_CMD  : PD2
        SDIO_DAT0 : PB4
        SDIO_DAT1 : PA8
        SDIO_DAT2 : PC10
        SDIO_DAT3 : PC11
        SDIO_CD   : PA15（低电平 = 卡已插入）
*/

/* SDIO 时钟分频：SDIO_CK = CK48M(PLLQ=44.4MHz) / (div + 2) */
#define BSP_SDIO_CLK_DIV_INIT       ((uint16_t)0x0076)  /* 初始化阶段约 370kHz，必须 <= 400kHz */
#define BSP_SDIO_CLK_DIV_TRANS      ((uint16_t)0x0002)  /* 传输阶段约 11.1MHz，可改 0 提升到 22.2MHz */

/* 卡检测引脚电平：CD 经 10K 上拉，卡插入时被卡座接地 */
#define BSP_SDIO_CD_INSERT_LEVEL    ((uint8_t)0x00)

/* SDIO 底层初始化：RCU + GPIO + SDIO 复位，之后才能开卡电源 */
void bsp_InitSDIO(void);

/* 开卡电源：初始化时钟 + 1 线模式 + 上电 + 输出 SDIO_CLK */
void bsp_SDIO_PowerOn(void);
/* 关卡电源 */
void bsp_SDIO_PowerOff(void);
/* 查询卡电源是否已打开：1=已上电 */
uint8_t bsp_SDIO_IsPowerOn(void);

/* 设置 SDIO_CK 分频（参数见 BSP_SDIO_CLK_DIV_xxx） */
void bsp_SDIO_ClockDivSet(uint16_t div);
/* 设置总线宽度，参数用 SDIO_BUSMODE_1BIT / SDIO_BUSMODE_4BIT */
void bsp_SDIO_BusModeSet(uint32_t busmode);

/* 卡检测：1=卡已插入 */
uint8_t bsp_SDIO_CardInserted(void);

/* 使能 SDIO 中断（DMA 方式传输时使用） */
void bsp_SDIO_IrqEnable(void);

/* 配置 DMA1 通道 3 为 SDIO 接收（SDIO -> 内存），buf 需 4 字节对齐 */
void bsp_SDIO_DmaRxConfig(uint32_t *dstbuf);
/* 配置 DMA1 通道 3 为 SDIO 发送（内存 -> SDIO），buf 需 4 字节对齐 */
void bsp_SDIO_DmaTxConfig(uint32_t *srcbuf);
/* 停止 DMA 并清标志 */
void bsp_SDIO_DmaStop(void);
/* DMA 传输完成标志：1=已完成 */
uint8_t bsp_SDIO_DmaComplete(void);

#endif

/***************************** 蜂鸟 www.flybee.com (END OF FILE) *********************************/
