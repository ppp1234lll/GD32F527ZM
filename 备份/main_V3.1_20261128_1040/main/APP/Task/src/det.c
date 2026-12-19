/*
*********************************************************************************************************
*    函 数 名: 数据采集与检测线程
*    功能说明: det.c
*    形    参: V1.1
*    返 回 值: 完成按键检测、数据采集与输出接口参数获取
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-11-21   zb/zh    删除 BL0972/GPS 周期调用，支路电压不再按继电器状态判断
*        V1.1    2026-11-21   zb/zh    箱门状态固定返回 0(无)，删除 DOOR_KEY 引用
*        V1.2    2026-11-23   zb/zh    恢复 ATGM336H 北斗 NMEA 周期解析调用
*        V1.3    2026-11-23   zb/zh    箱门状态改由 configUSE_DOOR 控制，宏为1时返回门磁实际状态
*        V1.4    2026-11-23   zb/zh    直流输入的采集/档位阈值自动设置纳入 configUSE_DC_IN 宏
*        V1.5    2026-11-23   zb/zh    直流档位改为首次识别后锁存，输入消失 3s 才解锁，避免电压波动反复改档
*        V1.6    2026-11-23   zb/zh    补 det_task_function 中 det_get_attitude_state_value() 漏写的分号
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/
#include "main.h"
#include "./Task/inc/det.h"
#include "appconfig.h"

__attribute__((section (".RAM_D1"))) data_collection_t sg_datacollec_t;

#if (configUSE_DC_IN == 1)
static uint8_t  sg_dcin_class   = DCIN_CLASS_NONE;  /* 已锁存的直流档位，输入消失前不再改动 */
static uint8_t  sg_dcin_pending = DCIN_CLASS_NONE;  /* 待确认的候选档位 */
static uint16_t sg_dcin_cnt     = 0;                /* 候选档位持续计数(10ms/次) */
static uint16_t sg_dcin_lost    = 0;                /* 直流输入消失持续计数(10ms/次) */
#endif

/*
*********************************************************************************************************
*    函 数 名: det_task_function
*    功能说明: 检测线程
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void det_task_function(void)
{
    while(1)
    {
        ebtn_APP_Process();             // 定期处理按键事件（建议5-20ms）
        det_get_key_status_function();  // 按键检测函数
        det_get_attitude_state_value(); // 获取姿态状态值
        det_get_temphumi_function();    // 温湿度检测(AHT20)
        bl0910_work_process_function();
#if (configUSE_EXT_GPS == 1)
        atgm336h_decode_nmea_xxgga();   // 获取GPS数据
#endif 
#if (configUSE_DC_IN == 1)
        det_get_dc_in_voltage_function();   // 直流输入电压采集
#endif        
        FeedFwdgt();                    // 喂狗            
        vTaskDelay(10);  // 延时10ms
    }
}

/*
*********************************************************************************************************
*    函 数 名: det_get_key_status_function
*    功能说明: 处理按键值
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void det_get_key_status_function(void)
{
    if(sg_datacollec_t.key_s[RESET_KEY] == KEY_EVNT)     // 恢复出厂化
    {
        det_set_key_value(RESET_KEY,KEY_NONE);
        led_control_function(LD_GPRS,LD_ON); 
        app_set_reset_function();/* 将系统设置参数恢复为默认值，需要重启生效 */
    }
    else if(sg_datacollec_t.key_s[RESET_KEY] == KEY_ERASE)     // 擦除FLASH
    {
        det_set_key_value(RESET_KEY,KEY_NONE);
        led_control_function(LD_GPRS,LD_ON); 
        app_set_reset_function();/* 将系统设置参数恢复为默认值，需要重启生效 */
    }
            
}

#if (configUSE_DC_IN == 1)
/*
*********************************************************************************************************
*    函 数 名: det_dcin_classify_function
*    功能说明: 按电压判定直流系统档位(12/24/48V)，只在首次识别档位时调用
*    形    参: volt - 当前直流输入电压(V)
*    返 回 值: DCIN_CLASS_12V / DCIN_CLASS_24V / DCIN_CLASS_48V
*********************************************************************************************************
*/
static uint8_t det_dcin_classify_function(float volt)
{
    /* 12V 系统最高约 14.4V、24V 系统最高约 28.8V，用 18V/36V 分档留足余量 */
    if(volt < DCIN_CLASS_SPLIT_12_24)
    {
        return DCIN_CLASS_12V;
    }
    if(volt < DCIN_CLASS_SPLIT_24_48)
    {
        return DCIN_CLASS_24V;
    }
    return DCIN_CLASS_48V;
}

/*
*********************************************************************************************************
*    函 数 名: det_dcin_threshold_set_function
*    功能说明: 按已识别到的档位(12/24/48V)设置过压/欠压/断电阈值并锁存档位
*              过压 = 额定 × 1.25 (2.5V/单体)：15/30/60V
*              欠压 = 额定 × 0.875(1.75V/单体)：10.5/21/42V
*              断电 = 额定 × 0.5：6/12/24V
*              结果写入 sg_sysparam_t.threshold.dc_volt_max / dc_volt_min / dc_volt_off
*    形    参: cls - 已判定的档位(DCIN_CLASS_12V / 24V / 48V)
*    返 回 值: 无
*********************************************************************************************************
*/
static void det_dcin_threshold_set_function(uint8_t cls)
{
    struct threshold_params *thr = (struct threshold_params *)app_get_threshold_param_function();

    if(thr == NULL)
    {
        return;
    }

    if(cls != sg_dcin_class)        /* 档位变化才重设阈值 */
    {
        uint16_t over  = (uint16_t)(cls * DCIN_OVER_RATIO  + 0.5f);
        uint16_t under = (uint16_t)(cls * DCIN_UNDER_RATIO + 0.5f);
        uint16_t off   = (uint16_t)(cls * DCIN_OFF_RATIO   + 0.5f);   /* 断电=额定×50%：6/12/24V */

        sg_dcin_class = cls;

        /* 值确实变了才写 flash，避免每次上电重复擦写 */
        if((thr->dc_volt_max != over) || (thr->dc_volt_min != under) || (thr->dc_volt_off != off))
        {
            thr->dc_volt_max = over;
            thr->dc_volt_min = under;
            thr->dc_volt_off = off;
            app_set_save_infor_function(SAVE_FLAG_THRESHOLD);   /* 置保存标志，由保存任务写 flash */
        }
    }
}

#endif  /* configUSE_DC_IN */

#if (configUSE_DC_IN == 1)
/*
*********************************************************************************************************
*    函 数 名: det_get_dc_in_voltage_function
*    功能说明: 计算直流输入电压(DC_IN)
*              分压网络：R3=24.9K 对 (240K+240K)
*              K = (240+240+24.9)/24.9 = 504.9/24.9 = DC_IN_DIV_NUM/DC_IN_DIV_DEN ≈ 20.2771
*              V_in(mV) = V_adc(mV) × DC_IN_DIV_NUM / DC_IN_DIV_DEN
*    形    参: 无
*    返 回 值: 无（结果存入 sg_datacollec_t.dcin_voltage，单位 V，保留 2 位小数，
*              满量程 3300×20.2771 ≈ 66.91 V）
*********************************************************************************************************
*/
void det_get_dc_in_voltage_function(void)
{
    uint32_t     adc_mv  = Get_Adc_Values(ADC_DCIN);  /* PC0 引脚电压(mV)，内部已做 10 次平均 */

    /* 先在整数域换算成 0.01V 单位(四舍五入)，再除 100 得到 V，保证两位小数准确 */
    uint32_t centi_v = (adc_mv * DC_IN_DIV_NUM + (DC_IN_DIV_DEN * 10U) / 2U) / (DC_IN_DIV_DEN * 10U);

    sg_datacollec_t.dcin_voltage = centi_v / 100.0f + 1; /* 去掉 0.6 的偏差 */

    /* 档位只在首次识别时确定一次并锁存：
       1) 已锁存：不再按实时电压重算，避免电池充电/深放电越过 18V/36V 分界时档位来回跳、
          阈值被改成自相矛盾的值(例如 24V 系统掉到 17V 被判成 12V，过压阈值 15V 立刻误报过压)；
       2) 未锁存：候选档位需连续 2s 不变才生效，滤掉上电冲击与充电尖峰；
       3) 输入消失(低于 DCIN_VALID_MIN_V)持续 3s 才解锁，换电池/换档后重新识别。 */
    if(sg_datacollec_t.dcin_voltage >= DCIN_VALID_MIN_V)
    {
        uint8_t cls;

        sg_dcin_lost = 0;

        if(sg_dcin_class != DCIN_CLASS_NONE)   /* 档位已锁存，不再按实时电压重算 */
        {
            return;
        }

        cls = det_dcin_classify_function(sg_datacollec_t.dcin_voltage);
        if(cls != sg_dcin_pending)             /* 候选档位变化，重新计时 */
        {
            sg_dcin_pending = cls;
            sg_dcin_cnt     = 0;
            return;
        }

        if(sg_dcin_cnt < DCIN_DETECT_DELAY_CNT)
        {
            sg_dcin_cnt++;
            return;
        }

        det_dcin_threshold_set_function(cls);  /* 锁存档位并按档位写阈值 */
    }
    else
    {
        sg_dcin_cnt     = 0;
        sg_dcin_pending = DCIN_CLASS_NONE;

        /* 输入消失并持续 3s 才解除锁存，短暂跌落不重新识别 */
        if(sg_dcin_class != DCIN_CLASS_NONE)
        {
            if(sg_dcin_lost < DCIN_LOST_RESET_CNT)
            {
                sg_dcin_lost++;
            }
            else
            {
                sg_dcin_lost  = 0;
                sg_dcin_class = DCIN_CLASS_NONE;
            }
        }
    }
}
#endif  /* configUSE_DC_IN */

/*
*********************************************************************************************************
*    函 数 名: det_main_network_and_camera_network
*    功能说明: 主网络与摄像头网络状态检查
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
uint8_t det_main_network_and_camera_network(void)
{
    static uint8_t main_ip[2] = {0};
    static uint8_t camera[6]  = {0};
    uint8_t i = 0;
    uint8_t cur, prev;
    uint8_t changed = 0;
    uint8_t reload_main = 0;
    uint8_t reload_carema = 0;
    
    /* 检测主网络 */
    for (i = 0; i < 2; i++)
    {
        cur  = (i == 0) ? sg_datacollec_t.main_ip : sg_datacollec_t.main_sub_ip;
        prev = main_ip[i];
        if (prev != cur)
        {
            changed = 1;
            if (prev == NET_STATUS_NORMAL && cur == NET_STATUS_FAULT)
            {
                reload_main = 1;
            }
        }
    }
    main_ip[0] = sg_datacollec_t.main_ip;
    main_ip[1] = sg_datacollec_t.main_sub_ip;
    
    if (reload_main)
        app_set_net_reload_num(RELAY_1);
    
    /* 检测摄像头 */
    for (i = 0; i < 6; i++)
    {
        cur  = sg_datacollec_t.camera[i];
        prev = camera[i];
        if (prev != cur)
        {
            changed = 1;
            if (prev == NET_STATUS_NORMAL && cur == NET_STATUS_FAULT)
            {
                reload_carema = 1;
            }
        }
    }
    camera[0] = sg_datacollec_t.camera[0];
    camera[1] = sg_datacollec_t.camera[1];
    camera[2] = sg_datacollec_t.camera[2];
    camera[3] = sg_datacollec_t.camera[3];
    camera[4] = sg_datacollec_t.camera[4];
    camera[5] = sg_datacollec_t.camera[5];
    
    if (reload_carema)
    {
        app_set_net_reload_num(RELAY_2);
        app_set_net_reload_num(RELAY_3);
    }
    
    return changed;
}

/*
*********************************************************************************************************
*    函 数 名: det_set_camera_status
*    功能说明: 设置摄像机网络状态，并按状态设置对应故障码
*    形    参: num-摄像机编号(0~5) status-网络状态(NET_STATUS_E)
*    返 回 值: 无
*********************************************************************************************************
*/
void det_set_camera_status(uint8_t num,uint8_t status)
{
    uint32_t code_fault, code_delay, code_loss;

    if(num >= 6)
    {
        return;
    }

    sg_datacollec_t.camera[num] = status;

    /* 摄像机编号编码在故障码 bit16~19，逐路相差 (1<<16)，由摄像机1的码加 num 偏移得到 */
    code_fault = NET_CAREMA1_FAULT + ((uint32_t)num << 16);
    code_delay = NET_CAREMA1_DELAY + ((uint32_t)num << 16);
    code_loss  = NET_CAREMA1_LOSS  + ((uint32_t)num << 16);
    /* 非正常状态置对应故障码；正常/无IP 时清除全部(摄像机无"无IP"码) */
    switch(status)
    {
        case NET_STATUS_FAULT: Error_Set(code_fault); break;   // 2 故障
        case NET_STATUS_DELAY: Error_Set(code_delay); break;   // 4 延时
        case NET_STATUS_LOSS:  break;                          // 5 丢包: 只检测不上报，不置故障码
        default:                                               // 1 正常 / 0 无IP: 清除全部故障码
            Error_Clear(code_fault);
            Error_Clear(code_delay);
            Error_Clear(code_loss);
            break;
    }
}

/*
*********************************************************************************************************
*    函 数 名: det_get_camera_status
*    功能说明: 获取摄像机网络状态
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
uint8_t det_get_camera_status(uint8_t num)
{
    return sg_datacollec_t.camera[num];
}

/*
*********************************************************************************************************
*    函 数 名: det_set_main_network_status
*    功能说明: 主网1 状态设置
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void det_set_main_network_status(uint8_t status)
{
    sg_datacollec_t.main_ip = status;

    switch(status)
    {
        case NET_STATUS_FAULT: Error_Set(NET_MAIN_FAULT);        break;   // 2 故障
        case NET_STATUS_DELAY: Error_Set(NET_MAIN_DELAY);        break;   // 4 延时
        case NET_STATUS_LOSS:  break;                                     // 5 丢包: 只检测不上报，不置故障码
//        case NET_STATUS_NO_IP: Error_Set(NET_MAIN_IP_UNCONFIG);  break;   // 0 无IP
        default:                                                          // 1 正常: 清除全部故障码
            Error_Clear(NET_MAIN_FAULT);
            Error_Clear(NET_MAIN_DELAY);
            Error_Clear(NET_MAIN_LOSS);
            Error_Clear(NET_MAIN_IP_UNCONFIG);
            break;
    }
}

/*
*********************************************************************************************************
*    函 数 名: det_get_main_network_status
*    功能说明: 主网1 状态获取
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
uint8_t det_get_main_network_status(void)
{
    return sg_datacollec_t.main_ip;
}

/*
*********************************************************************************************************
*    函 数 名: det_set_main_network_sub_status
*    功能说明: 主网2 状态设置
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void det_set_main_network_sub_status(uint8_t status)
{
    sg_datacollec_t.main_sub_ip = status;

    switch(status)
    {
        case NET_STATUS_FAULT: Error_Set(NET_MAIN2_FAULT);        break;   // 2 故障
        case NET_STATUS_DELAY: Error_Set(NET_MAIN2_DELAY);        break;   // 4 延时
        case NET_STATUS_LOSS:  break;                                     // 5 丢包: 只检测不上报，不置故障码
//        case NET_STATUS_NO_IP: Error_Set(NET_MAIN2_IP_UNCONFIG);  break;   // 0 无IP
        default:                                                           // 1 正常: 清除全部故障码
            Error_Clear(NET_MAIN2_FAULT);
            Error_Clear(NET_MAIN2_DELAY);
            Error_Clear(NET_MAIN2_LOSS);
            Error_Clear(NET_MAIN2_IP_UNCONFIG);
            break;
    }
}

/*
*********************************************************************************************************
*    函 数 名: det_get_main_network_sub_status
*    功能说明: 主网2 状态获取
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
uint8_t det_get_main_network_sub_status(void)
{
    return sg_datacollec_t.main_sub_ip;
}

/*
*********************************************************************************************************
*    函 数 名: det_set_total_energy_bl0910
*    功能说明: 计算BL0910电量参数
*    形    参: 
*    返 回 值: 通道
*    @data   : 数据
*    返 回 值: 无
*********************************************************************************************************
*/
void det_set_total_energy_bl0910(uint8_t num,uint32_t data)
{
    switch(num)
    {
		case 0: sg_datacollec_t.total_energy.voltage = data / BL0910_VOLT_KP;            break;
		case 1: sg_datacollec_t.total_energy.current = data / BL0910_CURR_KP; 	    break;
		case 2: sg_datacollec_t.acport_energy[0].current = data / BL0910_CURR_KP; 		break;
		case 3: sg_datacollec_t.acport_energy[1].current = data / BL0910_CURR_KP; 		break;
		case 4: sg_datacollec_t.acport_energy[2].current = data / BL0910_CURR_KP; 		break;
		case 5: sg_datacollec_t.acport_energy[3].current = data / BL0910_CURR_KP; 		break;
		case 6: sg_datacollec_t.acport_energy[4].current = data / BL0910_CURR_KP; 		break;
		case 7: sg_datacollec_t.acport_energy[5].current = data / BL0910_CURR_KP; 		break;
		case 8: sg_datacollec_t.acport_energy[6].current = data / BL0910_CURR_KP; 		break;
		case 9: sg_datacollec_t.acport_energy[7].current = data / BL0910_CURR_KP; 		break;
		/* WATT1~WATT9: 芯片通道1接主回路(总)，通道2~9对应输出通道1~8(与电流映射一致) */
		case 10:sg_datacollec_t.total_energy.power = complement_to_original(data) / BL0910_POWER_KP;	break;
		case 11:sg_datacollec_t.acport_energy[0].power = complement_to_original(data) / BL0910_POWER_KP;	break;
		case 12:sg_datacollec_t.acport_energy[1].power = complement_to_original(data) / BL0910_POWER_KP;	break;
		case 13:sg_datacollec_t.acport_energy[2].power = complement_to_original(data) / BL0910_POWER_KP;	break;
		case 14:sg_datacollec_t.acport_energy[3].power = complement_to_original(data) / BL0910_POWER_KP;	break;
		case 15:sg_datacollec_t.acport_energy[4].power = complement_to_original(data) / BL0910_POWER_KP;	break;
		case 16:sg_datacollec_t.acport_energy[5].power = complement_to_original(data) / BL0910_POWER_KP;	break;
		case 17:sg_datacollec_t.acport_energy[6].power = complement_to_original(data) / BL0910_POWER_KP;	break;
		case 18:sg_datacollec_t.acport_energy[7].power = complement_to_original(data) / BL0910_POWER_KP;	break;
		/* CF1~CF9: 与功率映射一致，CF1接主回路(总)，CF2~CF9对应输出通道1~8 */
		case 19: sg_datacollec_t.electricity_current.total = data * BL0910_ELEC_Ke;
                sg_datacollec_t.electricity_current.total += sg_datacollec_t.electricity_all.total;		break;
		case 20: sg_datacollec_t.electricity_current.port[0] = data * BL0910_ELEC_Ke;		
                sg_datacollec_t.electricity_current.port[0] += sg_datacollec_t.electricity_all.port[0];		break;
		case 21: sg_datacollec_t.electricity_current.port[1] = data * BL0910_ELEC_Ke;		
                sg_datacollec_t.electricity_current.port[1] += sg_datacollec_t.electricity_all.port[1];		break;
		case 22: sg_datacollec_t.electricity_current.port[2] = data * BL0910_ELEC_Ke;		
                sg_datacollec_t.electricity_current.port[2] += sg_datacollec_t.electricity_all.port[2];		break;
		case 23: sg_datacollec_t.electricity_current.port[3] = data * BL0910_ELEC_Ke;		
                sg_datacollec_t.electricity_current.port[3] += sg_datacollec_t.electricity_all.port[3];		break;
		case 24: sg_datacollec_t.electricity_current.port[4] = data * BL0910_ELEC_Ke;		
                sg_datacollec_t.electricity_current.port[4] += sg_datacollec_t.electricity_all.port[4];		break;
		case 25: sg_datacollec_t.electricity_current.port[5] = data * BL0910_ELEC_Ke;		
                sg_datacollec_t.electricity_current.port[5] += sg_datacollec_t.electricity_all.port[5];		break;
		case 26: sg_datacollec_t.electricity_current.port[6] = data * BL0910_ELEC_Ke;		
                sg_datacollec_t.electricity_current.port[6] += sg_datacollec_t.electricity_all.port[6];		break;
		case 27: sg_datacollec_t.electricity_current.port[7] = data * BL0910_ELEC_Ke;		
                sg_datacollec_t.electricity_current.port[7] += sg_datacollec_t.electricity_all.port[7];		break;
        default:
            break;
    }
}
/*
*********************************************************************************************************
*    函 数 名: det_set_total_energy_bl0906
*    功能说明: 计算BL0906电量参数
*    形    参: 
*    返 回 值: 通道
*    @data        : 数据
*    返 回 值: 无
*********************************************************************************************************
*/
void det_set_total_energy_bl0906(uint8_t num,float data)
{

}
/*
*********************************************************************************************************
*    函 数 名: det_set_total_energy_bl0942
*    功能说明: 计算BL0942电量参数
*    形    参: 
*    返 回 值: 通道
*    @data        : 数据
*    返 回 值: 无
*********************************************************************************************************
*/
void det_set_total_energy_bl0942(uint8_t num,float data)
{

}

/*
*********************************************************************************************************
*    函 数 名: det_set_total_energy_bl0939
*    功能说明: 计算BL0939电量参数
*    形    参: 
*    返 回 值: 通道
*    @data   : 数据
*    返 回 值: 无
*********************************************************************************************************
*/
void det_set_total_energy_bl0939(uint8_t num,float data)
{

}
/*
*********************************************************************************************************
*    函 数 名: det_set_total_energy_bl0972
*    功能说明: 计算BL0972电量参数
*    形    参: 
*    返 回 值: 通道
*    @data        : 数据
*    返 回 值: 无
*********************************************************************************************************
*/
void det_set_total_energy_bl0972(uint8_t num,float data)
{
    switch(num)
    {
		case 0: sg_datacollec_t.total_energy.voltage = data / BL0972_VOLT_KP;   break;
		case 1: sg_datacollec_t.total_energy.current = data / BL0972_CURR_KP;   break;
		case 2:sg_datacollec_t.total_energy.power = complement_to_original(data) / BL0972_POWER_KP;	break;
		case 3: sg_datacollec_t.electricity_current.total = data * BL0972_ELEC_Ke;
                sg_datacollec_t.electricity_current.total += sg_datacollec_t.electricity_all.total;		break;
        default:
            break;
    }
}
/*
*********************************************************************************************************
*    函 数 名: det_get_collect_data
*    功能说明: 获取数据信息
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void *det_get_collect_data(void)
{
    return (&sg_datacollec_t);
}

/*
*********************************************************************************************************
*    函 数 名: det_get_total_energy_handler
*    功能说明: 获取总能量参数
*    形    参: 
*    返 回 值: 0:220V电压 1:220电流 2:220功率 3:220用电量
*    返 回 值: 无
*********************************************************************************************************
*/
float det_get_total_energy_handler(uint8_t num)
{
    switch(num)
    {
        case ENERGY_VOLTAGE: return sg_datacollec_t.total_energy.voltage;
        case ENERGY_CURRENT: return sg_datacollec_t.total_energy.current; 
        case ENERGY_POWER: return sg_datacollec_t.total_energy.power;
        case ENERGY_ENERGY: return sg_datacollec_t.electricity_current.total;
    }
    return  0;
}
/*
*********************************************************************************************************
*    函 数 名: det_get_output_energy_handler
*    功能说明: 获取输出接口参数
*    形    参: channel 通道
*      num   : 参数
*    返 回 值: 无
*********************************************************************************************************
*/
float det_get_output_energy_handler(uint8_t channel,uint8_t num)
{
    if(channel >= RELAY_NUM)
    {
        return 0;
    }
    
    switch(num)
    {
        case ENERGY_VOLTAGE: return sg_datacollec_t.total_energy.voltage;
        case ENERGY_CURRENT: return sg_datacollec_t.acport_energy[channel].current;
        case ENERGY_POWER: return sg_datacollec_t.acport_energy[channel].power;
        case ENERGY_ENERGY: return sg_datacollec_t.electricity_current.port[channel];
    }
    return  0;
}
/*
*********************************************************************************************************
*    函 数 名: det_get_temphumi_function
*    功能说明: 读取 AHT20 温湿度（每 2s 一次）
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void det_get_temphumi_function(void)
{
#if (configUSE_AHT20 == 1)
    double det_temp = 0;
    double det_humi = 0;
    static uint8_t th_count_time = 0;

    th_count_time++;
    if(th_count_time >= 200)        // 10ms × 200 = 2s
    {
        th_count_time = 0;
        if(aht20_measure(&det_humi,&det_temp) == 0)
        {
            sg_datacollec_t.humi_inside = det_humi;
            sg_datacollec_t.temp_inside = det_temp;
        }
    }
#endif
}

/*
*********************************************************************************************************
*    函 数 名: det_get_inside_temp
*    功能说明: 获取温度
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
float det_get_inside_temp(void)
{
	return (sg_datacollec_t.temp_inside);
}

/*
*********************************************************************************************************
*    函 数 名: det_get_inside_humi
*    功能说明: 检测内部湿度
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
float det_get_inside_humi(void)
{
	return (sg_datacollec_t.humi_inside);
}
/*
*********************************************************************************************************
*    函 数 名: det_set_key_value
*    功能说明: 设置按键数值
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void det_set_key_value(uint8_t key_id,uint8_t key_value)
{
    sg_datacollec_t.key_s[key_id] = key_value;
}
/*
*********************************************************************************************************
*    函 数 名: det_get_key_value
*    功能说明: 获取按键数值
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
uint8_t det_get_key_value(uint8_t key_id)
{
    return sg_datacollec_t.key_s[key_id];
}
/*
*********************************************************************************************************
*    函 数 名: det_get_miu_value
*    功能说明: 获取漏电数值
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
uint8_t det_get_miu_value(void)
{
    return sg_datacollec_t.residual_c;
}
/*
*********************************************************************************************************
*    函 数 名: det_get_attitude_state_value
*    功能说明: 检测陀螺仪姿态值
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void det_get_attitude_state_value(void)
{
#if (configUSE_TILT == 1)
    uint16_t value = 0;
    value = LIS3DH_GetAngle();

    if(configUSE_CHIP_ORIENTATION == 1)
        value = 180-value;

    sg_datacollec_t.attitude_acc = value;
#endif
}

/*
*********************************************************************************************************
*    函 数 名: det_get_cabinet_posture
*    功能说明: 获取箱体姿态
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
uint16_t det_get_cabinet_posture(void)
{
    return sg_datacollec_t.attitude_acc;
}

/*
*********************************************************************************************************
*    函 数 名: det_get_cabinet_door_status
*    功能说明: 获取箱门状态(协议 DS: 0=无, 1=开, 2=关)
*    形    参: 无
*    返 回 值: 0=无, 1=开, 2=关
*********************************************************************************************************
*/
uint8_t det_get_cabinet_door_status(void)
{
#if (configUSE_DOOR == 1)
    if (det_get_key_value(DOOR_KEY) == KEY_EVNT)
    {
        return 1;   /* 开 */
    }
    return 2;       /* 关 */
#else
    /* 本机无箱门检测，固定上报 0(无) */
    return 0;
#endif
}

/*
*********************************************************************************************************
*    函 数 名: det_get_water_status
*    功能说明: 获取水浸状态 (协议 WATER: 0=正常, 1=水浸/漏水)
*    形    参: 无
*    返 回 值: 0=正常, 1=水浸
*********************************************************************************************************
*/
uint8_t det_get_water_status(void)
{
#if (configUSE_KEY_WATER == 1)
    if (det_get_key_value(WATER_KEY) == KEY_EVNT)
    {
        return 1;
    }
#endif
    return 0;
}

