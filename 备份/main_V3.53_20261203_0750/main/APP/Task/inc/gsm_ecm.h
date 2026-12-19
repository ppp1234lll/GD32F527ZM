/*
*********************************************************************************************************
*    函 数 名: 4G ECM(USB网卡)通信任务接口
*    功能说明: gsm_ecm.h
*    形    参: V1.1
*    返 回 值: 声明 ECM 业务链路接口, 与 gsm.h 的 AT 接口一一对应
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-11-27   zb/zh    新增, configUSE_ECM_COMM=1 时替代 gsm.c 的 AT 业务
*        V1.1    2026-11-27   zb/zh    文件名由 ecm_comm 改为 gsm_ecm, 与 gsm.h 对应
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/
#ifndef _GSM_ECM_H_
#define _GSM_ECM_H_

#include <stdint.h>

/*
*********************************************************************************************************
*	函 数 名: ecm_comm_task_function
*	功能说明: ECM 业务任务入口(USB 主机 + 模块拨号 + 服务器 TCP 连接/收发/重连)
*	形    参: 无
*	返 回 值: 无
*********************************************************************************************************
*/
void ecm_comm_task_function(void);

/* 发送数据(与 gsm_send_tcp_data 等价, 数据在任务上下文中异步发出) */
void ecm_comm_send_tcp_data(uint8_t *data, uint16_t size);

/* 4G 业务链路是否已连接服务器: 1-已连接 0-未连接 */
uint8_t ecm_comm_get_network_connect_status(void);

/* 请求断开并重连(发送失败重试耗尽时由 send.c 调用) */
void ecm_comm_set_network_reset(void);

/* 请求重启 4G 模块 */
void ecm_comm_set_module_reset(void);

/* 使能/禁止 ECM 链路(有线优先模式下由 eth 任务调用): 0-停止 1-启动 */
void ecm_comm_set_tcp_cmd(uint8_t cmd);

/* 模块初始化状态(网页/上报显示用, 与 gsm_gst_init_status_function 返回码一致) */
uint8_t ecm_comm_gst_init_status(uint8_t sel);

/* 模块状态字符串(网页显示用, sel: 0-CSQ 1-初始化步骤 2-入网IP) */
void ecm_comm_gst_run_status(char *buff, uint8_t sel);

/* SIM 卡号(ICCID) */
uint8_t *ecm_comm_get_sim_ccid(void);

#endif
