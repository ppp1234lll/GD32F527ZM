/*
*********************************************************************************************************
*    函 数 名: 4G无线通信接口(AT/ECM 双方案)
*    功能说明: gsm.h
*    形    参: V1.0
*    返 回 值: 声明 4G 业务链路对外接口; ECM 模式下重定向到 ecm_comm_*
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-11-27   zb/zh    增加 configUSE_ECM_COMM 下的接口重定向(gsm_* -> ecm_comm_*)
*        V1.1    2026-11-27   zb/zh    ECM 实现文件改名 gsm_ecm.c/gsm_ecm.h, 包含路径同步
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/
#ifndef _GSM_H_
#define _GSM_H_
#include "./SYSTEM/sys/sys.h"
#include "appconfig.h"

/* 参数 */
#define GSM_TCP_CONNECT_TIME (3)


/* 函数声明 */
void gsm_task_function(void);
void ecm_test_task_function(void); // ECM 拨号配置验证任务(configUSE_ECM_TEST=1)
void gsm_task_timer_function(void);

void gsm_tcp_control_function(void);
void gsm_reset_task_function(void);
void gsm_send_tcp_data(uint8_t *data, uint16_t size);
uint8_t  gsm_gst_init_status_function(uint8_t sel);
void gsm_gst_run_status_function(char *buff, uint8_t sel);
uint8_t gsm_data_send_function(uint8_t *buff, uint16_t len);

uint8_t *gsm_get_sim_ccid_function(void);
uint8_t gsm_get_network_connect_status_function(void);

void gsm_set_tcp_cmd(uint8_t cmd);
void gsm_set_network_reset_function(void);
void gsm_set_module_reset_function(void);

int8_t gsm_network_status_check(void);
void gsm_get_log_function(void);

/*
 * ECM 模式: 业务层仍按 gsm_* 调用, 编译期重定向到 gsm_ecm.c 的 USB 网卡实现,
 * 原 AT 实现(gsm.c)由 configUSE_ECM_COMM 条件编译屏蔽, 两套逻辑互不干扰。
 */
#if (configUSE_ECM_COMM == 1)
#include "./Task/inc/gsm_ecm.h"

#define gsm_send_tcp_data                       ecm_comm_send_tcp_data
#define gsm_get_network_connect_status_function ecm_comm_get_network_connect_status
#define gsm_set_network_reset_function          ecm_comm_set_network_reset
#define gsm_set_module_reset_function           ecm_comm_set_module_reset
#define gsm_set_tcp_cmd                         ecm_comm_set_tcp_cmd
#define gsm_gst_init_status_function            ecm_comm_gst_init_status
#define gsm_gst_run_status_function             ecm_comm_gst_run_status
#define gsm_get_sim_ccid_function               ecm_comm_get_sim_ccid
#endif

#endif

