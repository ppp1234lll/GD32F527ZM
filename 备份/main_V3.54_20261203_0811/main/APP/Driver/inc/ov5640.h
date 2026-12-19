/*
*********************************************************************************************************
*    函 数 名: OV5640 摄像头驱动模块
*    功能说明: ov5640.h
*    形    参: V1.0
*    返 回 值: 提供 OV5640 初始化、模式切换、图像参数与自动对焦接口
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-01   zb/zh    新建，引脚适配雅江通用板(PB9/PD0)
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/

#ifndef _OV5640_H
#define _OV5640_H

#include "./SYSTEM/sys/sys.h"

/*
*********************************************************************************************************
*                                           RESET/PWDN 引脚定义
*********************************************************************************************************
*/
#define OV_RESET_GPIO_CLK                RCU_GPIOB
#define OV_RESET_GPIO_PORT               GPIOB
#define OV_RESET_GPIO_PIN                GPIO_PIN_9      /* OV_RESET : PB9 */

#define OV_PWDN_GPIO_CLK                 RCU_GPIOD
#define OV_PWDN_GPIO_PORT                GPIOD
#define OV_PWDN_GPIO_PIN                 GPIO_PIN_0      /* OV_PWDN  : PD0 */

#define OV_LED_GPIO_CLK                  RCU_GPIOD
#define OV_LED_GPIO_PORT                 GPIOD
#define OV_LED_GPIO_PIN                  GPIO_PIN_1      /* OV_LED   : PD1 */

/* IO控制函数 */
#define OV5640_RST(x)        do{ x ? \
                                 gpio_bit_write(OV_RESET_GPIO_PORT, OV_RESET_GPIO_PIN, SET) : \
                                 gpio_bit_write(OV_RESET_GPIO_PORT, OV_RESET_GPIO_PIN, RESET); \
                             }while(0)         /* 复位控制信号 */ 

#define OV5640_PWDN(x)       do{ x ? \
                                 gpio_bit_write(OV_PWDN_GPIO_PORT, OV_PWDN_GPIO_PIN, SET) : \
                                 gpio_bit_write(OV_PWDN_GPIO_PORT, OV_PWDN_GPIO_PIN, RESET); \
                             }while(0)         /* POWER DOWN控制信号 */ 

/* OV5640的ID和访问地址 */
#define OV5640_ID           0X5640      /* OV5640的芯片ID */
#define OV5640_ADDR         0X78        /* OV5640的IIC地址 */
 
/* OV5640相关寄存器定义 */
#define OV5640_CHIPIDH      0X300A      /* OV5640芯片ID高字节 */
#define OV5640_CHIPIDL      0X300B      /* OV5640芯片ID低字节 */
 
/******************************************************************************************/

/* 对外接口函数 */
uint8_t ov5640_read_reg(uint16_t reg);
uint8_t ov5640_write_reg(uint16_t reg, uint8_t data);

uint8_t ov5640_init(void);
void ov5640_power_down(uint8_t enable);
void ov5640_jpeg_mode(void);
void ov5640_rgb565_mode(void);

uint8_t ov5640_focus_init(void);
uint8_t ov5640_focus_single(void);
uint8_t ov5640_focus_constant(void);

void ov5640_exposure(uint8_t exposure);
void ov5640_light_mode(uint8_t mode);
void ov5640_color_saturation(uint8_t sat);
void ov5640_brightness(uint8_t bright);
void ov5640_contrast(uint8_t contrast);
void ov5640_sharpness(uint8_t sharp);
void ov5640_special_effects(uint8_t eft);

void ov5640_test_pattern(uint8_t mode);
void ov5640_flash_ctrl(uint8_t sw);

uint8_t ov5640_outsize_set(uint16_t offx, uint16_t offy, uint16_t width, uint16_t height);
uint8_t ov5640_image_window_set(uint16_t offx, uint16_t offy, uint16_t width, uint16_t height); 

#endif






