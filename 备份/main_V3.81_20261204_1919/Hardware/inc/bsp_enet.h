/*
 * @Description: 以太网模块头文件
 * @Version: v1.0.0
 * @Autor: gxf
 * @Date: 2022-02-05 22:07:32
 * @LastEditors: gxf
 * @LastEditTime: 2022-02-06 16:43:03
 * 修改记录 :
 *    版本号   日期          作者     说明
 *    V1.1    2026-11-30   zb/zh    enet_hard_reset() 改为返回初始化结果(1-成功 0-失败), 补充 g_enet_cable_skipped 含义说明
 */

#ifndef __BSP_ENET_H
#define __BSP_ENET_H

#include <stdint.h>

/**************************************************/
extern volatile uint8_t g_enet_cable_skipped;     /* 1: 网口硬件尚未初始化成功, 检测到网线后需补做 enet_hard_reset() */
uint8_t enet_system_setup(void);
uint8_t enet_hard_reset(void);                   /* 硬复位 PHY 并重新初始化, 返回 1-成功 0-失败 */
void enet_hard_reinit(void);

#endif /* __BSP_ENET_H */

