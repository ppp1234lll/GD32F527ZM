/*
*********************************************************************************************************
*    函 数 名: 数据采集与检测线程
*    功能说明: det.h
*    形    参: V1.0
*    返 回 值: 检测模块的枚举、数据结构与对外接口声明
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-11-23   zb/zh    建立文件头；新增直流档位分界与解锁时间宏
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/
#ifndef _DET_H_
#define _DET_H_

#include "./SYSTEM/sys/sys.h"
#include "ebtn_APP_Keys.h"
#include "bsp_relay.h"

/* ---------------------------- 直流输入电压检测参数 ---------------------------- */
/* 分压系数：R3=24.9K 对 (240K+240K)，V_in = V_adc × (480+24.9)/24.9 */
#define DC_IN_DIV_NUM               5049U       /* 分子：(240+240+24.9)×10 */
#define DC_IN_DIV_DEN               249U        /* 分母：24.9×10 */

/* 直流输入档位（按额定电压区分）与铅酸电池阈值系数 */
#define DCIN_CLASS_NONE             0
#define DCIN_CLASS_12V              12
#define DCIN_CLASS_24V              24
#define DCIN_CLASS_48V              48

#define DCIN_VALID_MIN_V            6.0f        /* 低于 6V 视为无直流输入 */
#define DCIN_DETECT_DELAY_CNT       200U        /* 10ms × 200 = 2s，确认后再定阈值 */
#define DCIN_OVER_RATIO             1.25f       /* 铅酸过压 2.5V/单体 = 额定×1.25 */
#define DCIN_UNDER_RATIO            0.875f      /* 铅酸欠压 1.75V/单体 = 额定×0.875 */
#define DCIN_OFF_RATIO              0.5f        /* 断电 = 额定×50% */

/* 档位分界：12V 系统最高约 14.4V、24V 系统最高约 28.8V，取 18V/36V 留足充电余量 */
#define DCIN_CLASS_SPLIT_12_24      18.0f       /* < 18V 判为 12V 系统 */
#define DCIN_CLASS_SPLIT_24_48      36.0f       /* < 36V 判为 24V 系统，否则判 48V */

/* 档位锁存解除时间：输入低于 DCIN_VALID_MIN_V 持续该计数后才重新识别(10ms/次) */
#define DCIN_LOST_RESET_CNT         300U        /* 10ms × 300 = 3s */

/* 按键事件 */
typedef enum
{
    KEY_NONE  = 0,     // 无事件
    KEY_EVNT,          // 事件触发
    KEY_ERASE,         // 擦除
}KEY_VALUE_E;

/* 电量 */
typedef enum
{
    ENERGY_VOLTAGE  = 0,     // 电压
    ENERGY_CURRENT,          // 电流
    ENERGY_POWER,            // 功率
    ENERGY_ENERGY,           // 用电量
}ENERGY_VALUE_E;

/* 网络状态编码(主网、主网2、摄像机通用) */
typedef enum
{
    NET_STATUS_NO_IP  = 0,   // 无IP
    NET_STATUS_NORMAL = 1,   // 网络正常
    NET_STATUS_FAULT  = 2,   // 网络故障
    NET_STATUS_DELAY  = 4,   // 网络延时
    NET_STATUS_LOSS   = 5,   // 丢包
}NET_STATUS_E;

// 电量参数
typedef struct {
    float voltage;        // 220V电压检测
    float current;         // 总电流检测
    float power;          // 总功率1
} energy_t;

typedef struct {
    float total; // 总用电量
    float port[RELAY_NUM];
} electricity_t;

typedef struct
{
    float temp_inside;            // 内部温度值
    float humi_inside;            // 内部湿度值
    uint16_t attitude_acc;        // 加速度
    uint16_t mcb_voltage;         // 空气开关前电压值
    uint8_t key_s[KEYS_COUNT];    // 按键数量定义

    uint8_t camera[6];       // 摄像机网络状态：0-无IP 1-正常 2-故障 4-延时 5-丢包
    uint8_t main_ip;         // 主网络状态：   0-无IP 1-正常 2-故障 4-延时 5-丢包
    uint8_t main_sub_ip;     // 主网络2状态：  0-无IP 1-正常 2-故障 4-延时 5-丢包
    
    uint8_t residual_c;    // 剩余电流
    energy_t total_energy; // 总用电量
    energy_t acport_energy[RELAY_NUM]; // 输出端口用电量
    float    dcin_voltage;   // 直流输入电压
    
    electricity_t electricity_current; // 当前用电量
    electricity_t electricity_all; // 总用电量（保存+当前）
} data_collection_t;

extern data_collection_t sg_datacollec_t;

/* 供外部调用 */
void det_task_function(void);

void det_get_key_status_function(void);
void det_get_dc_in_voltage_function(void);   /* 计算直流输入电压，结果存 sg_datacollec_t.dcin_voltage(V) */
uint8_t det_main_network_and_camera_network(void);

void det_set_camera_status(uint8_t num,uint8_t status);     // 设置摄像机状态
uint8_t det_get_camera_status(uint8_t num);                 // 获取摄像机状态
void det_set_main_network_status(uint8_t status);           // 设置主网络状态
uint8_t det_get_main_network_status(void);                  // 获取主网络状态
void det_set_main_network_sub_status(uint8_t status);       // 设置主网络状态 - 2
uint8_t det_get_main_network_sub_status(void);              // 获取主网络状态 - 2

// 电能计量芯片
void det_set_total_energy_bl0910(uint8_t num,uint32_t data);
void det_set_total_energy_bl0906(uint8_t num,float data);
void det_set_total_energy_bl0942(uint8_t num,float data);
void det_set_total_energy_bl0939(uint8_t num,float data);
void det_set_total_energy_bl0972(uint8_t num,float data);

void *det_get_collect_data(void);
float det_get_total_energy_handler(uint8_t num);            // 获取总电量参数
float det_get_output_energy_handler(uint8_t channel,uint8_t num); // 获取通道电量参数
float det_get_inside_temp(void);                            // 获取内部温度
float det_get_inside_humi(void);                            // 获取内部湿度

void det_set_key_value(uint8_t key_id,uint8_t key_value);
uint8_t det_get_key_value(uint8_t key_id);
uint8_t det_get_miu_value(void);
uint16_t det_get_cabinet_posture(void);                      // 获取箱体姿态
uint8_t det_get_cabinet_door_status(void);                   // 获取箱门状态: 0=无 1=开 2=关
uint8_t det_get_water_status(void);                          // 获取水浸状态: 0=正常 1=水浸
void det_get_attitude_state_value(void);                     // 检测陀螺仪姿态值
void det_get_temphumi_function(void);                        // 读取 AHT20 温湿度

#endif
