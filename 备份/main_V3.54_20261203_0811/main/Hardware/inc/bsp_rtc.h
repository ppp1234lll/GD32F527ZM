/*
*********************************************************************************************************
*    函 数 名: RTC实时时钟头文件
*    功能说明: bsp_rtc.h
*    形    参: V1.0
*    返 回 值: 提供RTC时间结构体与读写接口声明
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-11-21   zb/zh    新建文件头；注释未实现的RTC_Set_AlarmA/RTC_Set_WakeUp声明
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/
#ifndef __BSP_RTC_H
#define __BSP_RTC_H

#include "./SYSTEM/sys/sys.h"

typedef struct
{
    uint16_t year;
    uint8_t  month;
    uint8_t  data;
    uint8_t  week;
    uint8_t  hour;
    uint8_t  min;
    uint8_t  sec;
} rtc_time_t;

uint8_t bsp_InitRTC(void);                                        // RTC初始化
ErrStatus RTC_Set_Time(rtc_time_t rtc);    // RTC时间设置    

/*  以下两个接口当前未实现（工程中无实现、也无调用），需要时参考官方例程补充：
    周期唤醒 -> Examples\RTC\Auto_wakeup（rtc_wakeup_clock_set / rtc_wakeup_timer_set / rtc_wakeup_enable）
    按星期闹铃 -> Examples\RTC\Calendar_alarm（RTC_ALARM_WEEKDAY_SELECTED + RTC_ALARM_DATE_MASK）
    保留声明会造成"有定义可用但实际链接失败"的隐患，故暂时注释 */
//void RTC_Set_AlarmA(uint8_t week,uint8_t hour,uint8_t min,uint8_t sec);            // 设置闹钟时间(按星期闹铃,24小时制)
//void RTC_Set_WakeUp(uint32_t wksel,uint16_t cnt);                        // 周期性唤醒定时器设置
void RTC_Get_Time(rtc_time_t *rtc);
void RTC_set_Time(rtc_time_t rtc);
void TimeBySecond(uint32_t second);
void RTC_AlarmSet(void);
uint8_t DecToBcd(uint8_t dec);
void local_to_utc_time(rtc_time_t *utc_time, int8_t timezone, rtc_time_t local_time);

void rtc_test(void);

#endif

/******************************************  (END OF FILE) **********************************************/



