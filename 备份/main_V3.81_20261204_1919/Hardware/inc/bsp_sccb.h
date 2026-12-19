/*
*********************************************************************************************************
*    函 数 名: OV5640 SCCB 接口模块
*    功能说明: bsp_sccb.h
*    形    参: V1.2
*    返 回 值: 提供 OV5640 寄存器读写所需的软件 SCCB 接口
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-01   zb/zh    新建，适配雅江通用板 PB6/PB7
*        V1.1    2026-12-01   zb/zh    按参考例程改为 PA7(SCL)/PC4(SDA)，与 DVP 引脚解耦
*        V1.2    2026-12-01   zb/zh    现场 ID 读取失败，回退本板实际 SCCB 引脚 PB6/PB7
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/
#ifndef __BSP_SCCB_H
#define __BSP_SCCB_H

#include "./SYSTEM/sys/sys.h"

/*
*********************************************************************************************************
*                                           引脚定义
*********************************************************************************************************
*/
#define SCCB_SCL_GPIO_CLK               RCU_GPIOB
#define SCCB_SCL_GPIO_PORT              GPIOB
#define SCCB_SCL_GPIO_PIN               GPIO_PIN_6

#define SCCB_SDA_GPIO_CLK               RCU_GPIOB
#define SCCB_SDA_GPIO_PORT              GPIOB
#define SCCB_SDA_GPIO_PIN               GPIO_PIN_7

#define SCCB_SCL(x)     do { x ? gpio_bit_set(SCCB_SCL_GPIO_PORT, SCCB_SCL_GPIO_PIN) : \
                                 gpio_bit_reset(SCCB_SCL_GPIO_PORT, SCCB_SCL_GPIO_PIN); \
                        } while (0)

#define SCCB_SDA(x)     do { x ? gpio_bit_set(SCCB_SDA_GPIO_PORT, SCCB_SDA_GPIO_PIN) : \
                                 gpio_bit_reset(SCCB_SDA_GPIO_PORT, SCCB_SDA_GPIO_PIN); \
                        } while (0)

#define SCCB_READ_SDA   gpio_input_bit_get(SCCB_SDA_GPIO_PORT, SCCB_SDA_GPIO_PIN)

/*
*********************************************************************************************************
*                                         对外接口函数
*********************************************************************************************************
*/
void bsp_InitSCCB(void);
void sccb_start(void);
void sccb_stop(void);
void sccb_nack(void);
uint8_t sccb_send_byte(uint8_t data);
uint8_t sccb_read_byte(void);

#endif
/*****************************************  (END OF FILE) *********************************************/
