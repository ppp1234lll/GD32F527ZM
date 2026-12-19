/*
*********************************************************************************************************
*    函 数 名: 报警与保护处理
*    功能说明: alarm.c
*    形    参: V1.9
*    返 回 值: 电压/电流/漏电等报警判断与断电保护
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-11-21   zb/zh     删除箱门报警与 12V 断电报警（对应按键已取消）
*        V1.1    2026-11-23   zb/zh     恢复箱门开报警，由 configUSE_DOOR 宏控制
*        V1.2    2026-11-23   zb/zh     恢复 12V 断电(PWR_KEY)判断及恢复正常后的清故障分支，由 configUSE_KEY_PWR 宏控制
*        V1.3    2026-11-23   zb/zh     直流输入(断电/过压/欠压)报警整段纳入 configUSE_DC_IN 宏
*        V1.4    2026-11-23   zb/zh     直流状态拆成独立状态位(dc_off/dc_over/dc_under)，修复共用状态位导致故障位清不掉
*        V1.5    2026-11-23   zb/zh     漏电预警(报警+继电器保护)纳入 configUSE_MIU 宏控制，与 MIU 字段上报共用同一开关
*        V1.6    2026-11-23   zb/zh     电源告警按判据拆开：KEY_PWR 整段受控；KEY_PWR=0 时由 VOLT/COUPLING 供应断电判据(光耦优先)，并加 3s 上电抑制
*        V1.7    2026-11-23   zb/zh     补箱体倾斜报警(SENSOR_BOX_TILT)，受 configUSE_TILT 控制，带 2° 恢复回差
*        V1.8    2026-11-23   zb/zh     过流判断纳入 configUSE_AC220V_VOLT 总开关，恢复时补 Error_Clear(ELEC_AC_OVER_C)
*        V1.9    2026-11-23   zb/zh     直流断电阈值未写入时的兜底值由 1V 改为 DCIN_VALID_MIN_V(6V)，修复 24V 供电残余电压 1~3V 时不报断电
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/
#include "main.h"
#include "./Task/inc/alarm.h"
#include "appconfig.h"

#define ALARM_LOW_VOLTAGE  50

typedef struct
{
	uint8_t current; 
	uint8_t volt;	   
	uint8_t miu;	  
	uint8_t dc_off;       /* 直流输入断电状态：0=正常 1=断电 */
	uint8_t dc_over;      /* 直流输入过压状态：0=正常 1=过压 */
	uint8_t dc_under;     /* 直流输入欠压状态：0=正常 1=欠压 */
	uint8_t mcb;          /* 空开状态：0=正常 2=跳闸 */
}alarm_code_t;

__attribute__((section (".RAM_D1")))  alarm_code_t sg_alarm_code_t	= {0}; 
struct threshold_params  *sg_alarm_threshold_t; 
data_collection_t *sg_alarm_data_t;

#define ALARM_AC_STARTUP_CNT	300U	/* 报警任务 10ms 周期 × 300 = 上电 3s 内不做市电判断 */
/*
*********************************************************************************************************
*    函 数 名: alarm_task_function
*    功能说明: 告警
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void alarm_task_function(void)
{
	sg_alarm_threshold_t = app_get_threshold_param_function();
	sg_alarm_data_t = det_get_collect_data();
	for(;;)
	{
		alarm_elec_collection_param();  
		alarm_net_collection_param();  
		alarm_sensor_collection_param();  
		FeedFwdgt();	
		vTaskDelay(10);
	}
}

/*
*********************************************************************************************************
*    函 数 名: alarm_elec_collection_param
*    功能说明: 电源判断
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void alarm_elec_collection_param(void)
{
	static uint32_t elec_error  = 0;  // 故障上报状态
	static uint32_t elec_normal	= 0;  // 正常上报状态：
#if (configUSE_DC_IN == 1)
	float    dc_off_v = 0;            // 直流断电阈值(参数为0时按1V处理)
#endif

#if (configUSE_KEY_PWR == 1) || (configUSE_AC220V_VOLT == 1) || (configUSE_AC220V_COUPLING == 1)
	/* 适配器、断电上报：三个判据各由自己的功能宏控制，宏关掉对应代码整段不参与编译 */
#if (configUSE_KEY_PWR == 1)
	if(det_get_key_value(PWR_KEY) == KEY_EVNT) // 12V断电
	{
		if(det_get_total_energy_handler(ENERGY_VOLTAGE) < ALARM_LOW_VOLTAGE)  // 电压 < ALARM_LOW_VOLTAGE，说明断电
		{
			if( (elec_error & 0x01) == 0) 
			{
				elec_error |= 0x01;
				elec_normal &=~0x01;
				app_power_fail_protection_function();  // 关闭继电器
				Error_Set(ELEC_MAIN_AC);
				app_report_information_immediately(1);
			}						
		}
		else 					   // 电压 > ALARM_LOW_VOLTAGE，说明适配器故障
		{
			if((elec_error & 0x02) == 0) 
			{
				elec_error  |= 0x02;
				elec_normal &=~0x02;
				Error_Set(ELEC_ACDC_MODULE);
				app_report_information_immediately(1);
			}
		}
	}		
	else            // 12V有电，220V存在：供电恢复，清故障并重开保护
	{
		if(((elec_normal & 0x01) == 0) || ((elec_normal & 0x02) == 0))
		{
			if((elec_error & 0x01) || (elec_error & 0x02))// 适配器故障、220断电
			{
				/* 适配器重新上电 - 重启设备*/
				lfs_unmount(&g_lfs_t);
				vTaskDelay(100);
				app_system_softreset();
			}
			vTaskDelay(100);
			elec_normal |= 0x01;
			elec_error  &=~0x01;
			Error_Clear(ELEC_MAIN_AC);
			elec_normal |= 0x02;
			elec_error  &=~0x02;
			Error_Clear(ELEC_ACDC_MODULE);
			app_report_information_immediately(0);
			vTaskDelay(2000);
			app_power_open_protection_function();  // 打开继电器

			sg_alarm_code_t.current = 0;
			sg_alarm_code_t.volt = 0;
			Error_Clear(ELEC_AC_OVER_V);
			Error_Clear(ELEC_AC_LOW_V);
			Error_Clear(ELEC_AC_OVER_C);
		}
	}
#else  /* 无 12V 适配器检测：只用市电判据报断电 */
	{
		static uint16_t ac_startup_cnt = 0;
		uint8_t ac_present;

		/* 报警任务 10ms 周期，上电后 3s 内判据未就绪，先不判断，避免上电瞬间误报断电 */
		if(ac_startup_cnt < ALARM_AC_STARTUP_CNT)
		{
			ac_startup_cnt++;
			ac_present = 1;
		}
		else
		{
#if (configUSE_AC220V_COUPLING == 1)
			/* 光耦数字量：有市电时 AC220V_KEY 处于按下状态(二者同时打开时光耦优先) */
			ac_present = (det_get_key_value(AC220V_KEY) == KEY_EVNT) ? 1 : 0;
#else
			/* 计量芯片市电电压：低于 ALARM_LOW_VOLTAGE 判为断电 */
			ac_present = (det_get_total_energy_handler(ENERGY_VOLTAGE) >= ALARM_LOW_VOLTAGE) ? 1 : 0;
#endif
		}

		if(ac_present == 0)
		{
			if((elec_error & 0x01) == 0)
			{
				elec_error  |= 0x01;
				elec_normal &=~0x01;
				app_power_fail_protection_function();  // 关闭继电器
				Error_Set(ELEC_MAIN_AC);
				app_report_information_immediately(1);
			}
		}
		else
		{
			if((elec_normal & 0x01) == 0)
			{
				elec_normal |= 0x01;
				elec_error  &=~0x01;
				Error_Clear(ELEC_MAIN_AC);
				app_report_information_immediately(0);
				app_power_open_protection_function();  // 打开继电器
			}
		}
	}
#endif  /* configUSE_KEY_PWR */
#endif  /* 电源判据 */

#if (configUSE_AC220V_VOLT == 1)
	// 高压报警
	if( sg_alarm_threshold_t->volt_max == 0 )  // 阈值为0，不作处理
	{
		if((elec_normal & 0x04) == 0)  // 正常上报标志位是0
		{
			elec_normal |= 0x04;  // 标志位置1，表示已上报
			elec_error &=~ 0x04; // 故障上报标志位清0
			if(sg_alarm_code_t.volt == 1)
			{
				sg_alarm_code_t.volt = 0;
				Error_Clear(ELEC_AC_OVER_V);
				app_report_information_immediately(1);
				vTaskDelay(2000);
				app_power_open_protection_function();  // 打开继电器
			}
		}
	}
	else
	{
		if(det_get_total_energy_handler(0) >= sg_alarm_threshold_t->volt_max) 
		{	
			if((elec_error & 0x04) == 0)  // 故障上报标志位是0
			{
				elec_error |= 0x04;        // 标志位置1，表示已上报
				elec_normal &=~ 0x04;      // 正常上报标志位清0
				app_power_fail_protection_function(); // 关闭继电器		
				sg_alarm_code_t.volt = 1;
				Error_Set(ELEC_AC_OVER_V);
				app_report_information_immediately(1);	
			}
		}
		else 
		{
			if((elec_normal & 0x04) == 0)  // 正常上报标志位是0
			{
				elec_normal |= 0x04;  // 标志位置1，表示已上报
				elec_error &=~ 0x04; // 故障上报标志位清0
				if(sg_alarm_code_t.volt == 1)
				{
					sg_alarm_code_t.volt = 0;
					Error_Clear(ELEC_AC_OVER_V);
					app_report_information_immediately(0);
					vTaskDelay(2000);
					app_power_open_protection_function();  // 打开继电器
				}
			}	
		}
	}

	// 低压报警
	if( sg_alarm_threshold_t->volt_min == 0 )  // 阈值为0，不作处理
	{	
		if((elec_normal & 0x08) == 0)  // 正常上报标志位是0
		{
			elec_normal |= 0x08;  // 标志位置1，表示已上报
			elec_error &=~ 0x08; // 故障上报标志位清0
			if(sg_alarm_code_t.volt == 2)
			{
					Error_Clear(ELEC_AC_LOW_V);
					sg_alarm_code_t.volt = 0;
					app_report_information_immediately(1);
					app_power_open_protection_function();  // 打开继电器
			}
		}	
	}
	else
	{
		if(det_get_total_energy_handler(0) <= sg_alarm_threshold_t->volt_min)
		{	
			if((elec_error & 0x08) == 0)  // 故障上报标志位是0
			{
				elec_error |= 0x08;        // 标志位置1，表示已上报
				elec_normal &=~ 0x08;      // 正常上报标志位清0		
				
				app_power_fail_protection_function();  // 关闭继电器
				Error_Set(ELEC_AC_LOW_V);
				sg_alarm_code_t.volt = 2;
				app_report_information_immediately(1);
			}
		}
		else if(det_get_total_energy_handler(0) >= sg_alarm_threshold_t->volt_min) // 市电有电情况下	
		{
			if((elec_normal & 0x08) == 0)  // 正常上报标志位是0
			{
				elec_normal |= 0x08;  // 标志位置1，表示已上报
				elec_error &=~ 0x08; // 故障上报标志位清0
				if(sg_alarm_code_t.volt == 2)
				{
					Error_Clear(ELEC_AC_LOW_V);
					sg_alarm_code_t.volt = 0;
					app_report_information_immediately(0);
					app_power_open_protection_function();  // 打开继电器
				}
			}
		}
	}
#endif  /* configUSE_AC220V_VOLT */

#if (configUSE_AC220V_VOLT == 1)
	/* 检测市电电流使用情况 */
	if( sg_alarm_threshold_t->current == 0 )  // 阈值为0，不作处理
	{	}
	else
	{
		if(det_get_total_energy_handler(1) >= sg_alarm_threshold_t->current)
		{
			/* 电流过大 , 关闭所有外设，并报警 */
			app_power_fail_protection_function(); // 关闭继电器
			if( (elec_error & 0x10) == 0) 
			{
				elec_error |= 0x10;
				elec_normal &=~ 0x10;
				sg_alarm_code_t.current = 1;
				Error_Set(ELEC_AC_OVER_C);
				app_report_information_immediately(1);
			}
		} 
		else  if(det_get_total_energy_handler(1) >= 20)
		{
			if( (elec_normal & 0x10) == 0)
			{
				elec_normal |= 0x10;
				elec_error &=~ 0x10;
				sg_alarm_code_t.current = 0;
				Error_Clear(ELEC_AC_OVER_C);
				app_report_information_immediately(0);
			}
		}
	}
#endif  /* configUSE_AC220V_VOLT */

#if (configUSE_MIU == 1)
	/* 漏电预警 */
	if(det_get_miu_value() > sg_alarm_threshold_t->miu)
	{
		if((elec_error & 0x20) == 0) 
		{
			elec_error  |= 0x20;
			elec_normal &=~0x20;
			app_power_fail_protection_function();  // 关闭继电器
			Error_Set(ELEC_AC_LEAKAGE);
			sg_alarm_code_t.miu = 2;
			app_report_information_immediately(1);
		}
	} 
	else 
	{
		if((elec_normal & 0x20) == 0) 
		{
			elec_normal |= 0x20;
			elec_error  &=~0x20;
			if(sg_alarm_code_t.miu == 2)
			{
				// Error_Clear(ELEC_AC_LEAKAGE);
				sg_alarm_code_t.miu = 0;
				app_report_information_immediately(0);
//				app_power_open_protection_function();  // 打开继电器
			}
		}	
	}
		
#endif  /* configUSE_MIU */

#if (configUSE_KEY_MCB == 1)
#if (configUSE_KEY_MCB_METRIC_CHIP == 1)
	/* 空开前电压正常、空开后电压低 → 空开跳闸；否则正常 */
	if((sg_alarm_data_t->mcb_voltage >= 50) &&
	   (det_get_total_energy_handler(ENERGY_VOLTAGE) < 50))
	{
		if((elec_error & 0x0200) == 0)
		{
			elec_error  |= 0x0200;
			elec_normal &=~0x0200;
			sg_alarm_code_t.mcb = 2;
			Error_Set(ELEC_AC_MCB);
			app_report_information_immediately(1);
		}
	}
	else
	{
		if((elec_normal & 0x0200) == 0)
		{
			elec_normal |= 0x0200;
			elec_error  &=~0x0200;
			sg_alarm_code_t.mcb = 0;
			Error_Clear(ELEC_AC_MCB);
			app_report_information_immediately(0);
		}
	}
#elif (configUSE_KEY_MCB_COUPLING == 1)
	if(det_get_key_value(MCB_KEY) == KEY_EVNT)
	{
		if((elec_error & 0x0200) == 0)
		{
			elec_error  |= 0x0200;
			elec_normal &=~0x0200;
			sg_alarm_code_t.mcb = 2;
			Error_Set(ELEC_AC_MCB);
			app_report_information_immediately(1);
		}
	}
	else
	{
		if((elec_normal & 0x0200) == 0)
		{
			elec_normal |= 0x0200;
			elec_error  &=~0x0200;
			sg_alarm_code_t.mcb = 0;
			Error_Clear(ELEC_AC_MCB);
			app_report_information_immediately(0);
		}
	}
#endif
#endif

#if (configUSE_DC_IN == 1)
	// 直流输入断电报警（断电阈值为0时按 DCIN_VALID_MIN_V(6V) 处理：
	// 低于6V在 det.c 中即视为无直流输入，避免 24V 档阈值未写入时残余电压(1~3V)越过 1V 兜底值而不报断电）
	dc_off_v = (sg_alarm_threshold_t->dc_volt_off == 0) ? DCIN_VALID_MIN_V : (float)sg_alarm_threshold_t->dc_volt_off;
	if(sg_alarm_data_t->dcin_voltage < dc_off_v)
	{
		if((elec_error & 0x0100) == 0)
		{
			elec_error  |= 0x0100;
			elec_normal &=~0x0100;
			sg_alarm_code_t.dc_off = 1;
			Error_Set(ELEC_DC_MAIN_POWER);
			app_report_information_immediately(1);
		}
	}
	else
	{
		if((elec_normal & 0x0100) == 0)
		{
			elec_normal |= 0x0100;
			elec_error  &=~0x0100;
			if(sg_alarm_code_t.dc_off == 1)
			{
				sg_alarm_code_t.dc_off = 0;
				Error_Clear(ELEC_DC_MAIN_POWER);
				app_report_information_immediately(0);
			}
		}
	}

	// 直流输入过压报警
	if( sg_alarm_threshold_t->dc_volt_max == 0 )  // 阈值为0，不作处理
	{
		if((elec_normal & 0x40) == 0)
		{
			elec_normal |= 0x40;
			elec_error  &=~0x40;
			if(sg_alarm_code_t.dc_over == 1)
			{
				sg_alarm_code_t.dc_over = 0;
				Error_Clear(ELEC_DC_OVER_V);
				app_report_information_immediately(1);
			}
		}
	}
	else
	{
		if(sg_alarm_data_t->dcin_voltage > (float)sg_alarm_threshold_t->dc_volt_max)
		{
			if((elec_error & 0x40) == 0)
			{
				elec_error  |= 0x40;
				elec_normal &=~0x40;
				sg_alarm_code_t.dc_over = 1;
				Error_Set(ELEC_DC_OVER_V);
				app_report_information_immediately(1);
			}
		}
		else
		{
			if((elec_normal & 0x40) == 0)
			{
				elec_normal |= 0x40;
				elec_error  &=~0x40;
				if(sg_alarm_code_t.dc_over == 1)
				{
					sg_alarm_code_t.dc_over = 0;
					Error_Clear(ELEC_DC_OVER_V);
					app_report_information_immediately(0);
				}
			}
		}
	}

	// 直流输入欠压报警（已判为断电的不重复报欠压）
	if( sg_alarm_threshold_t->dc_volt_min == 0 )  // 阈值为0，不作处理
	{
		if((elec_normal & 0x80) == 0)
		{
			elec_normal |= 0x80;
			elec_error  &=~0x80;
			if(sg_alarm_code_t.dc_under == 1)
			{
				sg_alarm_code_t.dc_under = 0;
				Error_Clear(ELEC_DC_LOW_V);
				app_report_information_immediately(1);
			}
		}
	}
	else
	{
		if((sg_alarm_data_t->dcin_voltage <= (float)sg_alarm_threshold_t->dc_volt_min) && \
		   (sg_alarm_data_t->dcin_voltage >= dc_off_v))
		{
			if((elec_error & 0x80) == 0)
			{
				elec_error  |= 0x80;
				elec_normal &=~0x80;
				sg_alarm_code_t.dc_under = 1;
				Error_Set(ELEC_DC_LOW_V);
				app_report_information_immediately(1);
			}
		}
		else
		{
			if((elec_normal & 0x80) == 0)
			{
				elec_normal |= 0x80;
				elec_error  &=~0x80;
				if(sg_alarm_code_t.dc_under == 1)
				{
					sg_alarm_code_t.dc_under = 0;
					Error_Clear(ELEC_DC_LOW_V);
					app_report_information_immediately(0);
				}
			}
		}
	}
#endif  /* configUSE_DC_IN */
}

/*
*********************************************************************************************************
*    函 数 名: alarm_net_collection_param
*    功能说明: 网络判断
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void alarm_net_collection_param(void)
{
	static uint32_t net_error  = 0;   
	static uint32_t net_normal	= 0;  

	/* 运维网口 */
	if(eth_get_network_cable_status() == 0) 
	{
		if((net_error & 0x01) == 0) 
		{
			net_error  |= 0x01;
			net_normal &=~0x01;
			Error_Set(NET_LAN_PORT);
			app_report_information_immediately(1);
		}
	} 
	else
	{
		if((net_normal & 0x01) == 0) 
		{
			net_normal |= 0x01;
			net_error  &=~0x01;
			Error_Clear(NET_LAN_PORT);
			app_report_information_immediately(0);
		}	
	}		
	
	/* 检测主网与摄像头状态变化(含自愈重启); 主网/主网2故障码已在 det_set_*_network_status 中统一处理 */
	/* 检测主网与摄像头是否发送状态变化 */
	if(det_main_network_and_camera_network() == 1) 
	{
		app_report_information_immediately(1);
	}
}
/*
*********************************************************************************************************
*    函 数 名: alarm_sensor_collection_param
*    功能说明: 传感器判断
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void alarm_sensor_collection_param(void)
{
	static uint32_t sensor_error  = 0;  // 故障上报状态
	static uint32_t sensor_normal = 0;  // 正常上报状态

	/* 箱门 */
#if (configUSE_DOOR == 1)
	if(sg_alarm_data_t->key_s[DOOR_KEY] == KEY_EVNT)
	{
		if((sensor_error & 0x02) == 0)
		{
			sensor_error  |= 0x02;
			sensor_normal &=~0x02;
			Error_Set(SENSOR_DOOR_OPEN);
			app_report_information_immediately(1);
		}
	}
	else
	{
		if( (sensor_normal & 0x02) == 0)
		{
			sensor_normal |= 0x02;
			sensor_error  &=~0x02;
			Error_Clear(SENSOR_DOOR_OPEN);
			app_report_information_immediately(0);
		}
	}
#endif

	/* 浸水检测模块 */
#if (configUSE_KEY_WATER == 1)
	if(sg_alarm_data_t->key_s[ WATER_KEY] == KEY_EVNT)
	{
		if((sensor_error & 0x04) == 0)
		{
			sensor_error  |= 0x04;
			sensor_normal &=~0x04;
			Error_Set(SENSOR_WATER_LEAK);
			app_report_information_immediately(1);
		}
	}
	else
	{
		if((sensor_normal & 0x04) == 0)
		{
			sensor_normal |= 0x04;
			sensor_error  &=~0x04;
			Error_Clear(SENSOR_WATER_LEAK);
			app_report_information_immediately(0);
		}
	}
#endif

	/* 防雷检测 */
#if (configUSE_KEY_SPD == 1)
	if(sg_alarm_data_t->key_s[ SPD_KEY] == KEY_EVNT)
	{
		if((sensor_error & 0x08) == 0)
		{
			sensor_error  |= 0x08;
			sensor_normal &=~0x08;
			Error_Set(SENSOR_SPD_FAULT);
			app_report_information_immediately(1);
		}
	}
	else
	{
		if((sensor_normal & 0x08) == 0)
		{
			sensor_normal |= 0x08;
			sensor_error  &=~0x08;
			Error_Clear(SENSOR_SPD_FAULT);
			app_report_information_immediately(0);
		}
	}
#endif

	/* 箱体倾斜 */
#if (configUSE_TILT == 1)
	if( sg_alarm_data_t->attitude_acc >= sg_alarm_threshold_t->angle) 
	{
		if( (sensor_error & 0x01) == 0) 
		{
			sensor_error  |= 0x01;
			sensor_normal &=~0x01;
			Error_Set(SENSOR_BOX_TILT);
			app_report_information_immediately(1);
		}
	} 
	else 
	{
		if((sensor_normal&0x01) == 0) 
		{
			sensor_normal |= 0x01;
			sensor_error  &=~0x01;
			Error_Clear(SENSOR_BOX_TILT);
			app_report_information_immediately(0);
		}
	}
#endif  /* configUSE_TILT */

#if (configUSE_AHT20 == 1)
	/* 温度高 */
	if(sg_alarm_data_t->temp_inside >= sg_alarm_threshold_t->temp_high)
	{
		if((sensor_error & 0x0100) == 0)
		{
			sensor_error  |= 0x0100;
			sensor_normal &=~0x0100;
			Error_Set(SENSOR_TEMP_HIGH);
			app_report_information_immediately(1);
		}
	}
	else
	{
		if((sensor_normal & 0x0100) == 0)
		{
			sensor_normal |= 0x0100;
			sensor_error  &=~0x0100;
			Error_Clear(SENSOR_TEMP_HIGH);
			app_report_information_immediately(0);
		}
	}

	/* 温度低 */
	if(sg_alarm_data_t->temp_inside <= sg_alarm_threshold_t->temp_low)
	{
		if((sensor_error & 0x0200) == 0)
		{
			sensor_error  |= 0x0200;
			sensor_normal &=~0x0200;
			Error_Set(SENSOR_TEMP_LOW);
			app_report_information_immediately(1);
		}
	}
	else
	{
		if((sensor_normal & 0x0200) == 0)
		{
			sensor_normal |= 0x0200;
			sensor_error  &=~0x0200;
			Error_Clear(SENSOR_TEMP_LOW);
			app_report_information_immediately(0);
		}
	}

	/* 湿度高 */
	if(sg_alarm_data_t->humi_inside >= sg_alarm_threshold_t->humi_high)
	{
		if((sensor_error & 0x0400) == 0)
		{
			sensor_error  |= 0x0400;
			sensor_normal &=~0x0400;
			Error_Set(SENSOR_HUMI_HIGH);
			app_report_information_immediately(1);
		}
	}
	else
	{
		if((sensor_normal & 0x0400) == 0)
		{
			sensor_normal |= 0x0400;
			sensor_error  &=~0x0400;
			Error_Clear(SENSOR_HUMI_HIGH);
			app_report_information_immediately(0);
		}
	}
#endif
}

/*
*********************************************************************************************************
*    函 数 名: alarm_get_vlot_protec_status
*    功能说明: 
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
uint8_t alarm_get_vlot_protec_status(void)
{
	return sg_alarm_code_t.volt;
}
/*
*********************************************************************************************************
*    函 数 名: alarm_get_current_protec_status
*    功能说明: 
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
uint8_t alarm_get_current_protec_status(void)
{
	return sg_alarm_code_t.current;
}
/*
*********************************************************************************************************
*    函 数 名: alarm_get_miu_protec_status
*    功能说明: 
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
uint8_t alarm_get_miu_protec_status(void)
{
	return sg_alarm_code_t.miu;
}
