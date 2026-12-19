/*
*********************************************************************************************************
*    函 数 名: LKT4305 软件 IIC 底层驱动头文件
*    功能说明: bsp_lkt_iic.h
*    形    参: V1.0
*    返 回 值: 声明 LKT4305 软件 IIC 引脚初始化、写帧、读帧与总线恢复接口
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-08   zb/zh    新建：从 lkt4305.c 移入软件 IIC 底层时序与总线恢复
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/
#ifndef _BSP_LKT_IIC_H_
#define _BSP_LKT_IIC_H_

#include "./SYSTEM/sys/sys.h"

/* 8 位从机地址：0x50 写 / 0x51 读；响应帧最大长度含 2 字节长度域 */
#define BSP_LKT_IIC_ADDR_W          0x50U
#define BSP_LKT_IIC_ADDR_R          0x51U
#define BSP_LKT_IIC_RESP_MAX        300U

void bsp_lkt_iic_init(void);
int8_t bsp_lkt_iic_write_frame(const uint8_t *data, uint16_t len);
int8_t bsp_lkt_iic_read_frame(uint8_t *buf, uint16_t buf_size, uint16_t *frame_len);
void bsp_lkt_iic_recover(void);

#endif
/******************************************  (END OF FILE) **********************************************/
