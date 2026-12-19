/*
*********************************************************************************************************
*    函 数 名: 网页SSI数据刷新
*    功能说明: httpd_ssi.c
*    形    参: V1.23
*    返 回 值: 向前端页面推送实时数据
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-11-21   zb/zh    开关状态固定0、BD数据固定0，删除 relay/gps 调用
*        V1.1    2026-11-21   zb/zh    箱门状态固定显示"不检测"
*        V1.2    2026-11-23   zb/zh    恢复 BD(北斗) 页面数据上报，不再固定 0
*        V1.3    2026-11-23   zb/zh    箱门状态改由 configUSE_DOOR 控制，宏为1时显示实际开关
*        V1.4    2026-11-23   zb/zh    温度/湿度/姿态/漏电/直流电压按各自功能宏显示，宏为0显示"不支持"
*        V1.5    2026-11-23   zb/zh    电能页总电压/电流/功率/电量按 configUSE_AC220V_VOLT、支路按 configUSE_BRANCH_PARAM 显示，宏为0显示"不支持"
*        V1.6    2026-11-23   zb/zh    BD 页面按 configUSE_EXT_GPS 控制，修复宏为0时 atgm336h_get_gnss_data 未定义的链接错误
*        V1.7    2026-11-23   zb/zh    箱门/防雷器/水浸状态在功能宏为0时由"不检测"改为"不支持"，与其它不支持项统一
*        V1.8    2026-11-27   zb/zh    新增 httpd_ssi_sd_storage_function()，返回 SD 卡状态/FATFS 容量信息 JSON
*        V1.9    2026-11-28   zb/zh    无线网络页增加通信模式/USB链路/ECM IP/网关/MAC/USB速率/平台连接与地址
*        V1.10   2026-11-28   zb/zh    新增 httpd_ssi_tunnel_setting_function()，返回 4G 隧道参数与运行状态 JSON
*        V1.11   2026-11-28   zb/zh    隧道 JSON 增加转发模式(mode)字段，位置在令牌之后、摄像机地址之前
*        V1.12   2026-11-30   zb/zh    隧道 JSON 改为 使能/服务器地址/端口/令牌/转发目标(自动: 本机web+已配置摄像机)/状态/拦截/字节；
*                                      有摄像机连不上时状态追加原因"摄像机IP不通"(多台时带编号)
*        V1.13   2026-11-30   zb/zh    转发目标改用 app 层现成的 app_get_camera_param_function()/app_get_camera_port_function()/
*                                      app_get_camera_function(), 不再直接访问 carema_t 结构体
*        V1.14   2026-11-30   zb/zh    隧道 JSON 第 5 项改为转发目标序号(0-本机web 1~6-摄像机N, 下拉可写)、末尾增加远程切换地址；
*                                      新增 httpd_ssi_controller_param_function(): "控制器参数"页 25 项固定返回"不支持"
*                                      (原先 show 函数无此分支, 回的是上一页签的残留数据, 刷新内容每次不同)
*        V1.15   2026-11-30   zb/zh    删除 V1.14 末尾自行加入的"远程切换地址"项(远程切换页已按最终方案删除), JSON 恢复 8 项
*        V1.16   2026-12-01   zb/zh    新增 httpd_ssi_camera_photo_function()，返回拍照状态与 JPEG 字节数
*        V1.17   2026-12-01   zb/zh    拍照页 JSON 增加最新照片的 SD 卡路径
*        V1.18   2026-12-02   zb/zh    传感器页 JSON 末尾增加电磁锁状态（第 9 项）
*        V1.19   2026-12-02   zb/zh    新增 httpd_ssi_crypto_setting_function()：加密参数与芯片状态 JSON
*        V1.20   2026-12-03   zb/zh    加密 JSON 删除 RSA N/E/D，仅保留 使能/算法/模式/密钥/IV/芯片状态/算法名 7 项
*        V1.21   2026-12-03   zb/zh    无线网络页通信模式按 configUSE_4G_RNDIS 显示 USB RNDIS/USB ECM
*        V1.22   2026-12-04   zb/zh    无线网络页改显实际枚举的网卡(未枚举/DHCP中/已连接/ECM回退), 显示缓冲扩到 32 字节
*        V1.23   2026-12-04   zb/zh    USB连接 字段改显 RNDIS 枚举阶段诊断, USB速率 加 "V3.68" 固件水印便于确认烧录版本
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/
#include "./web_server/httpd_cgi_ssi.h"
#include "httpd.h"           /* LWIP_HTTPD_MAX_TAG_INSERT_LEN */
#include "main.h"
#include "appconfig.h"
#include "sd_fs.h"
#include "usb_ecm.h"
#include "./Task/inc/cam_tunnel.h"
#include "./Driver/inc/ov5640_photo.h"

// 状态图标
const char cg_ssi_open[]   = {0xe5,0xbc,0x80,0x00};                  // 开启
const char cg_ssi_close[]  = {0xe5,0x85,0xb3,0x00};                  // 关闭
const char cg_ssi_normal[] = {0xe6,0xad,0xa3,0xe5,0xb8,0xb8,0x00}; // 正常
const char cg_ssi_error[]  = {0xe6,0x95,0x85,0xe9,0x9a,0x9c,0x00}; // 故障

const char cg_ssi_none[]   = {0xE4,0xB8,0x8D,0xE6,0xA3,0x80,0xE6,0xB5,0x8B,0x00}; // 不检测

const char ssi_unsupport[]  = {0xE4,0xB8,0x8D,0xE6,0x94,0xAF,0xE6,0x8C,0x81,0x00}; // 不支持

const char spd_ssi_none[]   = {0xE4,0xB8,0x8D,0xE6,0xA3,0x80,0xE6,0xB5,0x8B,0x00}; // 不检测
const char spd_ssi_error[]  = {0xE5,0xB7,0xB2,0xE5,0xA4,0xB1,0xE6,0x95,0x88,0x00}; // 已失效
const char spd_ssi_ok[]     = {0xe6,0xad,0xa3,0xe5,0xb8,0xb8,0x00};                // 正常

const char water_ssi_none[]  = {0xE4,0xB8,0x8D,0xE6,0xA3,0x80,0xE6,0xB5,0x8B,0x00}; // 不检测
const char water_ssi_error[] = {0xe6,0xbc,0x8f,0xe6,0xb0,0xb4,0x00};                // 漏水
const char water_ssi_ok[]    = {0xe6,0xad,0xa3,0xe5,0xb8,0xb8,0x00};                // 正常

const char cg_network_no[] = {0xe6,0x97,0xa0,0xe8,0xbf,0x9e,0xe6,0x8e,0xa5,0x00};                                    // 未连接
const char cg_network_lan[] = {0xe6,0x9c,0x89,0xe7,0xba,0xbf,0xe5,0xb7,0xb2,0xe8,0xbf,0x9e,0xe6,0x8e,0xa5,0x00};    // 有线已连接
const char cg_netwokr_gprs[] = {0xe6,0x97,0xa0,0xe7,0xba,0xbf,0xe5,0xb7,0xb2 ,0xe8,0xbf,0x9e,0xe6,0x8e,0xa5,0x00};    // 无线已连接


/*
*********************************************************************************************************
*    函 数 名: Get_Total_Energy_Handler
*    功能说明: 获取总能量参数
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
void Get_Total_Energy_Handler(char *pcInsert, uint8_t num)
{
    float temp =  det_get_total_energy_handler(num);
    uint32_t data[2] = {0};
    
    data[0] = (uint32_t)temp;
    temp    = temp - data[0];  
    data[1] = temp*100;
    
    sprintf(pcInsert,"%d.%02d",data[0],data[1]);
}
/*
*********************************************************************************************************
*    函 数 名: Get_Output_Energy_Handler
*    功能说明: 获取输出能量参数
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
void Get_Output_Energy_Handler(char *pcInsert, uint8_t channel, uint8_t num)
{
    float temp = det_get_output_energy_handler(channel,num);
    uint32_t data[2] = {0};
    
    data[0] = (uint32_t)temp;
    temp    = temp - data[0];  
    data[1] = temp*100;
    
    sprintf(pcInsert,"%d.%02d",data[0],data[1]);
}
/*
*********************************************************************************************************
*    函 数 名: open_door_status_Handler
*    功能说明: 箱门状态
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
static void open_door_status_Handler(char *pcInsert)
{
#if (configUSE_DOOR == 1)
    uint8_t data = det_get_key_value(DOOR_KEY);

    if(data == KEY_EVNT)
    {
        sprintf(pcInsert,"%s",cg_ssi_open);
    }
    else
    {
        sprintf(pcInsert,"%s",cg_ssi_close);
    }
#else
    /* 本机无箱门检测，网页固定显示"不支持" */
    sprintf(pcInsert,"%s",ssi_unsupport);
#endif
}

/*
*********************************************************************************************************
*    函 数 名: spd_status_Handler
*    功能说明: SPD状态
*    形    参:
*    返 回 值:
*********************************************************************************************************
*/
static void spd_status_Handler(char *pcInsert)
{
#if (configUSE_KEY_SPD == 1)
    uint8_t data = det_get_key_value(SPD_KEY);
    switch(data)
    {
        case KEY_NONE: sprintf(pcInsert,"%s",spd_ssi_ok);    break;
        case KEY_EVNT: sprintf(pcInsert,"%s",spd_ssi_error); break;
        default:break;
    }
#else
    sprintf(pcInsert,"%s",ssi_unsupport);
#endif
}

/*
*********************************************************************************************************
*    函 数 名: water_status_Handler
*    功能说明: 浸水状态
*    形    参:
*    返 回 值:
*********************************************************************************************************
*/
static void water_status_Handler(char *pcInsert)
{
#if (configUSE_KEY_WATER == 1)
    uint8_t data = det_get_key_value(WATER_KEY);
    switch(data)
    {
        case KEY_NONE: sprintf(pcInsert,"%s",water_ssi_ok);    break;
        case KEY_EVNT: sprintf(pcInsert,"%s",water_ssi_error); break;
        default:break;
    }
#else
    sprintf(pcInsert,"%s",ssi_unsupport);
#endif
}

/*
*********************************************************************************************************
*    函 数 名: get_network_connect_status
*    功能说明: 获取网络连接状态
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
static void get_network_connect_status(char *buff)
{
    if(eth_get_tcp_status() == 2 ) 
    {
        sprintf(buff,"%s",cg_network_lan);
    } 
    else if( gsm_get_network_connect_status_function() == 1 ) {
        sprintf(buff,"%s",cg_netwokr_gprs);
    }
    else {
        sprintf(buff,"%s",cg_network_no);
    }
}

/*
*********************************************************************************************************
*    函 数 名: httpd_ssi_system_status_functions
*    功能说明: 系统参数
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
void httpd_ssi_system_status_function(char *pcInsert)
{
    char buff[3][35] = {0}; // 增加数组长度以防溢出 (24字节的UID + '\0' 需要至少25字节)
    uint32_t data[3]= {0};

    sprintf(buff[0],"%s",HARD_NO_STR);
    sprintf(buff[1],"%s",SOFT_NO_STR);

    data[0] = *(__I uint32_t *)(0X1FFF7A10 + 0x00);
    data[1] = *(__I uint32_t *)(0X1FFF7A10 + 0x04);
    data[2] = *(__I uint32_t *)(0X1FFF7A10 + 0x08);
    sprintf(buff[2],"%08X%08X%08X",data[0],data[1],data[2]);

    sprintf(pcInsert,"[\"%s\",\"%s\",\"%s\"]",buff[0],buff[1],buff[2]);
}
/*
*********************************************************************************************************
*    函 数 名: httpd_ssi_volt_cur_data_collection_function
*    功能说明: 电能界面更新
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
void httpd_ssi_volt_cur_data_collection_function(char *pcInsert)
{
    uint16_t item_index = 0;
    uint16_t item_count = 4 + RELAY_NUM * 4;
    char buff[4 + RELAY_NUM * 4][16] = {0};
    char *insert_ptr = pcInsert;
    
#if (configUSE_AC220V_VOLT == 1)
    Get_Total_Energy_Handler(buff[0],0);        // 总电压
    Get_Total_Energy_Handler(buff[1],1);        // 总电流
    Get_Total_Energy_Handler(buff[2],2);        // 功率
    Get_Total_Energy_Handler(buff[3],3);        // 用电量
#else
    /* 未启用市电电气量检测，页面显示"不支持" */
    for (item_index = 0; item_index < 4; item_index++)
    {
        strcpy(buff[item_index], ssi_unsupport);
    }
#endif
    
#if (configUSE_BRANCH_PARAM == 1)
    for (uint8_t channel = 0; channel < RELAY_NUM; channel++)
    {
        for (uint8_t energy_type = 0; energy_type < 4; energy_type++)
        {
            Get_Output_Energy_Handler(buff[4 + channel * 4 + energy_type], channel, energy_type);
        }
    }
#else
    /* 未启用支路参数上报，页面显示"不支持" */
    for (item_index = 4; item_index < item_count; item_index++)
    {
        strcpy(buff[item_index], ssi_unsupport);
    }
#endif

    insert_ptr += sprintf(insert_ptr, "[");
    for (item_index = 0; item_index < item_count; item_index++)
    {
        insert_ptr += sprintf(insert_ptr, "\"%s\"", buff[item_index]);
        if (item_index < (item_count - 1))
        {
            insert_ptr += sprintf(insert_ptr, ",");
        }
    }
    sprintf(insert_ptr, "]");
}
/*
*********************************************************************************************************
*    函 数 名: httpd_ssi_switch_status_function
*    功能说明: 开关状态
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
void httpd_ssi_switch_status_function(char *pcInsert)
{
    uint8_t relay_index = 0;
    char buff[8][3] = {0};

    for (relay_index = 0; relay_index < RELAY_NUM; relay_index++)
    {
        /* 继电器功能已停用，状态固定上报 0 */
        sprintf(buff[relay_index], "%d", 0);
    }

    sprintf(pcInsert,"[\"%s\",\"%s\",\"%s\",\"%s\",\"%s\",\"%s\",\"%s\",\"%s\"]",
            buff[0],buff[1],buff[2],buff[3],buff[4],buff[5],buff[6],buff[7]);
}

/*
*********************************************************************************************************
*    函 数 名: httpd_ssi_sensor_data_collection_function
*    功能说明: 传感器数据界面更新
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
void httpd_ssi_sensor_data_collection_function(char *pcInsert)
{
    char  buff[9][24] = {0};      /* 每项最终显示内容，"不支持" 占 9 字节，留足空间 */
    char  status_buff[3][30] = {0};

#if (configUSE_AHT20 == 1)
    float temp = 0;
    temp = det_get_inside_temp();
    float_to_str(temp, 2,(uint8_t*)buff[0],sizeof(buff[0]));
    strcat(buff[0], "℃");                                        // 温度
    temp = det_get_inside_humi();
    float_to_str(temp, 2,(uint8_t*)buff[1],sizeof(buff[1]));
    strcat(buff[1], "%");                                        // 湿度
#else
    /* 本机无温湿度采集，显示"不支持" */
    strcpy(buff[0], ssi_unsupport);
    strcpy(buff[1], ssi_unsupport);
#endif

#if (configUSE_TILT == 1)
    sprintf(buff[2],"%d",det_get_cabinet_posture());             // 箱体姿态
#else
    strcpy(buff[2], ssi_unsupport);
#endif

    open_door_status_Handler(status_buff[0]);                    // 箱门状态
    spd_status_Handler(status_buff[1]);                          // 防雷状态
    water_status_Handler(status_buff[2]);                        // 水浸状态
    strcpy(buff[3], status_buff[0]);
    strcpy(buff[4], status_buff[1]);
    strcpy(buff[5], status_buff[2]);

#if (configUSE_MIU == 1)
    sprintf(buff[6],"%d",det_get_miu_value());                   // 漏电
#else
    strcpy(buff[6], ssi_unsupport);
#endif

#if (configUSE_DC_IN == 1)
    float_to_str(sg_datacollec_t.dcin_voltage, 2,(uint8_t*)buff[7],sizeof(buff[7]));  // 直流电压(V)
#else
    strcpy(buff[7], ssi_unsupport);
#endif

    strcpy(buff[8], elock_is_locked() ? "已锁定" : "已开锁");                  // 电磁锁

    /* 新增的项必须加在数组末尾，前端按位置 s[i] -> nodes[i][1] 对应 */
    sprintf(pcInsert,"[\"%s\",\"%s\",\"%s\",\"%s\",\"%s\",\"%s\",\"%s\",\"%s\",\"%s\"]",
            buff[0],buff[1],buff[2],buff[3],buff[4],buff[5],buff[6],buff[7],buff[8]);
}

/*
*********************************************************************************************************
*    函 数 名: httpd_ssi_threshold_seting_function
*    功能说明: 阈值信息更新
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
void httpd_ssi_threshold_seting_function(char *pcInsert)
{
    struct threshold_params *param = app_get_threshold_param_function();
    char buff[15][5]  = {0};
    char times[2][15] = {0};
    
    sprintf(buff[0],"%d",param->volt_max);
    sprintf(buff[1],"%d",param->volt_min);
    sprintf(buff[2],"%d",param->current);
    sprintf(buff[3],"%d",param->angle);
    sprintf(buff[4],"%d",param->temp_high);
    sprintf(buff[5],"%d",param->temp_low);
    sprintf(buff[6],"%d",param->humi_high);
    sprintf(buff[7],"%d",param->humi_low);
    sprintf(buff[8],"%d",param->miu);
    sprintf(buff[9],"%d",param->net_reload);
    sprintf(buff[10],"%d",param->net_retime);
    sprintf(buff[11],"%d",param->net_delay_time);
    sprintf(buff[12],"%d",param->dc_volt_max);      // 直流高压
    sprintf(buff[13],"%d",param->dc_volt_min);      // 直流低压
    sprintf(buff[14],"%d",param->dc_volt_off);      // 直流断电
    sprintf(times[0],"%02d:%02d-%02d:%02d",
            param->door_open_time/60,param->door_open_time%60,\
            param->door_close_time/60,param->door_close_time%60);
    
    sprintf(pcInsert,"[\"%s\",\"%s\",\"%s\",\"%s\",\"%s\",\"%s\",\"%s\",\"%s\",\"%s\",\"%s\",\"%s\",\"%s\",\"%s\",\"%s\",\"%s\",\"%s\"]",
            buff[0],buff[1],buff[2],buff[3],buff[4],buff[5],buff[6],buff[7],times[0],buff[8],buff[9],buff[10],buff[11],\
            buff[12],buff[13],buff[14]);

}
/*
*********************************************************************************************************
*    函 数 名: httpd_ssi_bd_data_collection_function
*    功能说明: BD数据更新
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
void httpd_ssi_bd_data_collection_function(char *pcInsert)
{
#if (configUSE_EXT_GPS == 1)
    char buff[6][16] = {0};
    atgm336h_data_t *param = atgm336h_get_gnss_data();
    float    temp    = 0;
    uint32_t data[2] = {0};

    temp = param->altitude;
    data[0] = (uint16_t)temp;
    temp    = temp - data[0];
    data[1] = temp*100;
    sprintf(buff[2],"%d.%02d",data[0],data[1]);

    sprintf(buff[0],"%d",param->num_satellites);
    sprintf(buff[1],"%d",param->num_satellites);

    // 处理 latitude
    int lat_int = (int)param->latitude;
    int lat_dec = (int)((param->latitude - lat_int) * 1000000);
    if(lat_dec < 0) lat_dec = -lat_dec;
    if(param->latitude < 0 && lat_int == 0)
        sprintf(buff[3],"-%d.%06d", lat_int, lat_dec);
    else
        sprintf(buff[3],"%d.%06d", lat_int, lat_dec);

    // 处理 longitude
    int lon_int = (int)param->longitude;
    int lon_dec = (int)((param->longitude - lon_int) * 1000000);
    if(lon_dec < 0) lon_dec = -lon_dec;
    if(param->longitude < 0 && lon_int == 0)
        sprintf(buff[4],"-%d.%06d", lon_int, lon_dec);
    else
        sprintf(buff[4],"%d.%06d", lon_int, lon_dec);

    sprintf(buff[5],"%d",param->fix_status);

    sprintf(pcInsert,"[\"%s\",\"%s\",\"%s\",\"%s\",\"%s\",\"%s\"]",
                    buff[0],buff[1],buff[2],buff[3],buff[4],buff[5]);
#else
    /* 未启用北斗定位：6 项固定显示"不支持" */
    sprintf(pcInsert,"[\"%s\",\"%s\",\"%s\",\"%s\",\"%s\",\"%s\"]",
                    ssi_unsupport,ssi_unsupport,ssi_unsupport,ssi_unsupport,ssi_unsupport,ssi_unsupport);
#endif  /* configUSE_EXT_GPS */
}

/*
*********************************************************************************************************
*    函 数 名: device_parameter_handler
*    功能说明: 获取设备参数
*    形    参: @pcInsert    :
*    返 回 值: 0:ID 1:name 2:password
*********************************************************************************************************
*/
static void device_parameter_handler(char *pcInsert,uint8_t num)
{
    struct device_param *param;
    param = app_get_device_param_function();
    
    switch(num)
    {
        case 0:
//            sprintf(pcInsert,"%08d",param->id);
            sprintf(pcInsert,"%06X",param->id.i);
            break;
        case 1:
            sprintf(pcInsert,"%s",param->name);
            break;
        case 2:
            sprintf(pcInsert,"%s",param->password);
            break;
    }
}

/*
*********************************************************************************************************
*    函 数 名: local_network_Handler
*    功能说明: 本地网络信息
*    形    参: @pcInsert    :
*    返 回 值: 0：IP 1：网关 2：掩码 3：DNS 4: 升级地址 5：升级端口 6：传输模式 7: 主网检测地址 8:主网检测地址2
*********************************************************************************************************
*/
static void local_network_Handler(char *pcInsert, uint8_t mode)
{
    struct local_ip_t *local = app_get_local_network_function();
    
    switch(mode)
    {
        case 0:
            sprintf(pcInsert,"%d.%d.%d.%d",local->ip[0],local->ip[1],local->ip[2],local->ip[3]);
            break;
        case 1:
            sprintf(pcInsert,"%d.%d.%d.%d",local->gateway[0],local->gateway[1],local->gateway[2],local->gateway[3]);
            break;
        case 2:
            sprintf(pcInsert,"%d.%d.%d.%d",local->netmask[0],local->netmask[1],local->netmask[2],local->netmask[3]);
            break;
        case 3:
            sprintf(pcInsert,"%d.%d.%d.%d",local->dns[0],local->dns[1],local->dns[2],local->dns[3]);
            break;
        case 4:
            sprintf(pcInsert,"%s","0.0.0.0");
            break;
        case 5:
            sprintf(pcInsert,"%d",0);
            break;
        case 6:
            switch(local->server_mode) {
                case SERVER_MODE_LWIP:
                    sprintf(pcInsert,"%d",0);
                    break;
                case SERVER_MODE_GPRS:
                    sprintf(pcInsert,"%d",1);
                    break;
                case SERVER_MODE_AUTO:
                    sprintf(pcInsert,"%d",2);
                    break;
            }
            break;
        case 7:
            sprintf(pcInsert,"%d.%d.%d.%d",local->ping_ip[0],local->ping_ip[1],local->ping_ip[2],local->ping_ip[3]);
            break;
        case 8:
            sprintf(pcInsert,"%d.%d.%d.%d",local->ping_sub_ip[0],local->ping_sub_ip[1],local->ping_sub_ip[2],local->ping_sub_ip[3]);
            break;
        case 9:
            sprintf(pcInsert,"%02x-%02x-%02x-%02x-%02x-%02x",local->mac[0],local->mac[1],local->mac[2],local->mac[3],local->mac[4],local->mac[5]);
            break;
        case 10:
            sprintf(pcInsert,"%d.%d.%d.%d",local->multicast_ip[0],local->multicast_ip[1],local->multicast_ip[2],local->multicast_ip[3]);
            break;
        case 11:
            sprintf(pcInsert,"%d",local->multicast_port);
            break;
        case 12:
            sprintf(pcInsert,"%d",local->search_mode - 1);
            break;
    }
}

/*
*********************************************************************************************************
*    函 数 名: httpd_ssi_system_seting_function
*    功能说明: 系统设置信息更新
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
void httpd_ssi_system_seting_function(char *pcInsert)
{
    char buff[4][20] = {0};
    char time[30]    = {0};
    char buff2[3]    = {0};
    
    app_get_current_time(time);
    device_parameter_handler(buff[0],0);
    device_parameter_handler(buff[1],1);
    device_parameter_handler(buff[2],2);
    get_network_connect_status(buff[3]);
    local_network_Handler(buff2,6);
    
    sprintf(pcInsert,"[\"%s\",\"%s\",\"%s\",\"%s\",\"%s\",\"%s\",\"%ds\"]", 
            time,buff[0],buff[1],buff[2],buff[3],buff2,app_get_report_time()/1000);
}

/*
*********************************************************************************************************
*    函 数 名: httpd_ssi_nework_gprs_show_function
*    功能说明: 无线网络设置更新
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
void httpd_ssi_nework_gprs_show_function(char *pcInsert)
{
    char buff1[8] = {0};
    char buff2[48] = {0};
    char buff3[3][30] = {0};
    char mode[32] = {0};
    char usb_link[32] = {0};
    char ecm_ip[16] = {0};
    char ecm_gw[16] = {0};
    char ecm_mac[24] = {0};
    char server[20] = {0};
    char server_addr[80] = {0};
    struct remote_ip *remote = app_get_remote_network_function();

    gsm_gst_run_status_function(buff1,0);
    gsm_gst_run_status_function(buff2,1);
    sprintf(buff3[0],"%s",gsm_get_sim_ccid_function());
    sprintf(buff3[1],"%s",gprs_get_model_soft_function());
    sprintf(buff3[2],"%s",gprs_get_imei_function());

#if (configUSE_ECM_COMM == 1)
    /* 显示实际枚举出来的网卡, 而不是编译宏: RNDIS 驱动没起来时原来仍显示 "USB RNDIS", 会误导定位 */
    {
        uint8_t active = usb_4g_active_mode();
        if(active == 2)
        {
            sprintf(mode,"%s",(usb_ecm_link_ready() != 0) ? "USB RNDIS" : "USB RNDIS(DHCP中)");
        }
        else if(active == 1)
        {
            sprintf(mode,"%s",(usb_ecm_link_ready() != 0) ? "USB ECM(回退)" : "USB ECM(DHCP中)");
        }
        else
        {
        #if (configUSE_4G_RNDIS == 1)
            sprintf(mode,"%s","USB RNDIS(未枚举)");
        #else
            sprintf(mode,"%s","USB ECM(未枚举)");
        #endif
        }
    }
#else
    sprintf(mode,"%s","AT指令");
#endif

    if(usb_ecm_link_ready() != 0)
    {
        usb_ecm_get_ip(ecm_ip,sizeof(ecm_ip));
        usb_ecm_get_gateway(ecm_gw,sizeof(ecm_gw));
        usb_ecm_get_mac(ecm_mac,sizeof(ecm_mac));
        sprintf(usb_link,"%s","已连接");
    }
    else
    {
        sprintf(ecm_ip,"%s","--");
        sprintf(ecm_gw,"%s","--");
        sprintf(ecm_mac,"%s","--");
    #if (configUSE_ECM_COMM == 1)
        if(usb_4g_active_mode() == 1)
        {
            sprintf(usb_link,"%s","ECM回退");
        }
        else
        {
            /* 未就绪时直接把 RNDIS 枚举诊断显示出来, 现场没有串口也能定位 */
            char diag[24] = {0};
            usb_4g_get_diag(diag,sizeof(diag));
            sprintf(usb_link,"%s",diag);
        }
    #else
        sprintf(usb_link,"%s","未就绪");
    #endif
    }

    if(gsm_get_network_connect_status_function() == 1)
    {
        sprintf(server,"%s","已连接平台");
    }
    else
    {
        sprintf(server,"%s","未连接");
    }

    if((remote != NULL) && (remote->outside_iporname[0] != 0))
    {
        sprintf(server_addr,"%s:%u",(char *)remote->outside_iporname,(unsigned)remote->outside_port);
    }
    else
    {
        sprintf(server_addr,"%s","--");
    }

    sprintf(pcInsert,
            "[\"%s\",\"%s\",\"%s\",\"%s\",\"%s\",\"%s\",\"%s\",\"%s\",\"%s\",\"%s\",\"%s\",\"%s\",\"%s\"]",
            buff1,buff2,mode,usb_link,ecm_ip,ecm_gw,ecm_mac,"全速12Mbps V3.68",server,server_addr,buff3[0],buff3[1],buff3[2]);
}

/*
*********************************************************************************************************
*    函 数 名: snmp_parameter_handler
*    功能说明: 获取SNMP IP参数
*    形    参: @pcInsert    :
*    返 回 值: 0:ID 1:name 2:password
*********************************************************************************************************
*/
static void snmp_parameter_handler(char *pcInsert,uint8_t num)
{
    snmp_oid_t *param;
    param = app_get_snmp_oid_function();
    
    switch(num)
    {
        case 0:
            sprintf(pcInsert,"%d.%d.%d.%d",param->switch_ip[0],param->switch_ip[1],param->switch_ip[2],param->switch_ip[3]);
            break;
        case 1:
            sprintf(pcInsert,"%d.%d.%d.%d",param->onv_ip[0],param->onv_ip[1],param->onv_ip[2],param->onv_ip[3]);
            break;
        default:
            sprintf(pcInsert,"");
            break;
    }
}

/*
*********************************************************************************************************
*    函 数 名: httpd_ssi_network_setting_function
*    功能说明: 网络参数信息更新
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
void httpd_ssi_network_setting_function(char* pcInsert)
{
    char buff[10][20] = {0};

    local_network_Handler(buff[0],0);    // IP
    local_network_Handler(buff[1],2);    // 子网掩码
    local_network_Handler(buff[2],1);    // 网关
    local_network_Handler(buff[3],3);    // DNS
    local_network_Handler(buff[6],9);    // MAC
    local_network_Handler(buff[4],7);   // 主网检测地址
    local_network_Handler(buff[5],8);   // 主网检测地址
    local_network_Handler(buff[7],10);    // IP
    local_network_Handler(buff[8],11);    // 组播
    snmp_parameter_handler(buff[9],0);    // 交换机IP
    
    sprintf(pcInsert,"[\"%s\",\"%s\",\"%s\",\"%s\",\"%s\",\"%s\",\"%s\",\"%s\",\"%s\",\"%s\"]",
            buff[0],buff[1],buff[2],buff[3],buff[6],buff[4],buff[5],buff[7],buff[8],buff[9]);

}

/*
*********************************************************************************************************
*    函 数 名: camera_ip_get_Handler
*    功能说明: 获取摄像机IP信息
*    形    参: @pcInsert    : 数据指针
*    返 回 值: 摄像机编号0-2
*********************************************************************************************************
*/
static void camera_ip_get_Handler(char *pcInsert, uint8_t num)
{
    uint8_t ip[4] = {0};
    app_get_camera_function(ip,num);
    sprintf(pcInsert,"%d.%d.%d.%d",ip[0],ip[1],ip[2],ip[3]);
}
/*
*********************************************************************************************************
*    函 数 名: camera_brand_get_Handler
*    功能说明: 获取摄像机品牌信息
*    形    参: @pcInsert    : 数据指针
*    返 回 值: 摄像机编号0-2
*********************************************************************************************************
*/
static void camera_brand_get_Handler(char *pcInsert, uint8_t num)
{
    char ip[20] = {0};
    uint8_t brand = 0;
    app_get_camera_param_function(ip,&brand,num);
    sprintf(pcInsert,"%d",brand);
}

/*
*********************************************************************************************************
*    函 数 名: httpd_ssi_carema_setting_function
*    功能说明: 摄像头
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
void httpd_ssi_carema_setting_function(char *pcInsert)
{
    char buff[6][20] = {0};
    char brand[6][5] = {0};
    char buff2[3]    = {0};

    /* 摄像头1-6 */
    camera_ip_get_Handler(buff[0],0);
    camera_brand_get_Handler(brand[0],0);
    camera_ip_get_Handler(buff[1],1);
    camera_brand_get_Handler(brand[1],1);
    camera_ip_get_Handler(buff[2],2);
    camera_brand_get_Handler(brand[2],2);
    camera_ip_get_Handler(buff[3],3);
    camera_brand_get_Handler(brand[3],3);
    camera_ip_get_Handler(buff[4],4);
    camera_brand_get_Handler(brand[4],4);
    camera_ip_get_Handler(buff[5],5);
    camera_brand_get_Handler(brand[5],5);    

    local_network_Handler(buff2,12);

    // 这里不再在占位符中写 "s"，以防前端解析 JSON 数组时遇到包含 "s" 的字符串而失败
    sprintf(pcInsert,"[\"%s\",\"%s\",\"%s\",\"%s\",\"%s\",\"%s\",\"%s\",\"%s\",\"%s\",\"%s\",\"%s\",\"%s\",\"%s\"]",
            buff[0],brand[0],buff[1],brand[1],buff[2],brand[2],
            buff[3],brand[3],buff[4],brand[4],buff[5],brand[5],
            buff2);
}

/*
*********************************************************************************************************
*    函 数 名: httpd_ssi_carema_user_function
*    功能说明: 摄像机账号
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
void httpd_ssi_carema_user_function(char *pcInsert)
{
    carema_t *user_param = app_get_carema_param_function();
    
    sprintf(pcInsert,"[\"%s\",\"%s\",\"%d\",\"%s\",\"%s\",\"%d\",\"%s\",\"%s\",\"%d\",\
                    \"%s\",\"%s\",\"%d\",\"%s\",\"%s\",\"%d\",\"%s\",\"%s\",\"%d\"    ]",
            user_param->name[0],user_param->pwd[0],user_param->port[0],\
            user_param->name[1],user_param->pwd[1],user_param->port[1],\
            user_param->name[2],user_param->pwd[2],user_param->port[2],\
            user_param->name[3],user_param->pwd[3],user_param->port[3],\
            user_param->name[4],user_param->pwd[4],user_param->port[4],\
            user_param->name[5],user_param->pwd[5],user_param->port[5]);
}

/*
*********************************************************************************************************
*    函 数 名: http_ssi_server_setting_function
*    功能说明: 服务器设置更新函数
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
void http_ssi_server_setting_function(char *pcInsert)
{
    struct remote_ip *remote = app_get_remote_network_function();
    struct remote_ip *p_back = app_get_backups_function();    
    
    char ip[20]  = {0};
    char port[6] = {0};

    local_network_Handler(ip,4);
    local_network_Handler(port,5);
    
    sprintf(pcInsert,"[\"%s\",\"%d\",\"%s\",\"%d\",\"%s\",\"%d\",\"%s\",\"%d\"]",\
            remote->inside_iporname,remote->inside_port,\
            remote->outside_iporname,remote->outside_port,
            p_back->inside_iporname,p_back->inside_port,\
            p_back->outside_iporname,p_back->outside_port);
}

/*
*********************************************************************************************************
*    函 数 名: httpd_ssi_snmp_oid_function
*    功能说明: SNMP OID 配置 - 返回所有设备类型的 OID 数组
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
void httpd_ssi_snmp_oid_function(char *pcInsert)
{
    snmp_oid_t *param = app_get_snmp_oid_function();
    int type, cmd;
    char *p = pcInsert;
    
    p += sprintf(p, "[");
    
    /* IPC 海康(0), 大华(1), 宇视(2) */
    for (type = 0; type < 3; type++) {
        for (cmd = 0; cmd < IPC_OID_MAX; cmd++) {
            if (type != 0 || cmd != 0)
                p += sprintf(p, ",");
            p += sprintf(p, "\"%s\"", param->ipc_oid[type][cmd]);
        }
    }
    
    /* 光猫 (ONV) */
    for (cmd = 0; cmd < ONV_OID_MAX; cmd++) {
        p += sprintf(p, ",\"%s\"", param->onv_oid[0][cmd]);
    }
    
    /* 交换机 */
    for (cmd = 0; cmd < SW_OID_MAX; cmd++) {
        p += sprintf(p, ",\"%s\"", param->switch_oid[0][cmd]);
    }
    
    sprintf(p, "]");
}

/*
*********************************************************************************************************
*    函 数 名: http_ssi_update_addr_function
*    功能说明: 更新地址
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
void http_ssi_update_addr_function(char *pcInsert)
{
    char ip[2][20]  = {0};
    struct update_addr *ota_param = app_get_http_ota_function();
    struct upload_addr *upload_param = app_get_http_upload_function();

    sprintf(ip[0],"%d.%d.%d.%d",ota_param->ip[0],ota_param->ip[1],ota_param->ip[2],ota_param->ip[3]);
    sprintf(ip[1],"%d.%d.%d.%d",upload_param->ip[0],upload_param->ip[1],upload_param->ip[2],upload_param->ip[3]);
    
    sprintf(pcInsert,"[\"%s\",\"%d\",\"%s\",\"%d\"]",ip[0],ota_param->port,ip[1],upload_param->port);
}

/*
*********************************************************************************************************
*    函 数 名: httpd_ssi_sd_storage_function
*    功能说明: SD 存储页面数据：CD 状态、挂载状态、卡参数、文件系统容量与根目录项数
*    形    参: pcInsert - 输出缓冲(JSON 数组，长度需控制在 LWIP_HTTPD_MAX_TAG_INSERT_LEN 以内)
*    返 回 值: 无
*    说    明: 数据来源为 sd_fs.c 的缓存，由 sd_task 周期刷新，本函数只读不访问 SD 卡
*********************************************************************************************************
*/
void httpd_ssi_sd_storage_function(char *pcInsert)
{
    sd_fs_info_t info;
    char buff[13][24] = {0};
    char *p = pcInsert;
    uint8_t i;

    /* 页面显示用中文必须是 UTF-8，与 index.shtml 编码一致 */
    const char sd_inserted[]   = {0xE5,0xB7,0xB2,0xE6,0x8F,0x92,0xE5,0x85,0xA5,0x00};              /* 已插入 */
    const char sd_removed[]    = {0xE6,0x9C,0xAA,0xE6,0x8F,0x92,0xE5,0x85,0xA5,0x00};              /* 未插入 */
    const char sd_mounted[]    = {0xE5,0xB7,0xB2,0xE6,0x8C,0x82,0xE8,0xBD,0xBD,0x00};              /* 已挂载 */
    const char sd_unmounted[]  = {0xE6,0x9C,0xAA,0xE6,0x8C,0x82,0xE8,0xBD,0xBD,0x00};              /* 未挂载 */
    const char sd_no_fs[]      = {0xE6,0x97,0xA0,0xE6,0x96,0x87,0xE4,0xBB,0xB6,0xE7,0xB3,0xBB,
                                  0xE7,0xBB,0x9F,0x00};                                             /* 无文件系统 */

    sd_fs_get_info(&info);

    /* 0：CD 引脚状态 */
    sprintf(buff[0], "%s", (0u != info.cd_inserted) ? sd_inserted : sd_removed);

    /* 1：挂载状态 */
    if(0u == info.cd_inserted) {
        sprintf(buff[1], "%s", sd_removed);
    } else if(0u != info.mounted) {
        sprintf(buff[1], "%s", sd_mounted);
    } else if(0u != info.card_ready) {
        sprintf(buff[1], "%s", sd_no_fs);
    } else {
        sprintf(buff[1], "%s", sd_unmounted);
    }

    /* 2：卡类型 */
    sprintf(buff[2], "%s", sd_fs_card_type_str(info.card_type));
    /* 3：卡物理容量 */
    sprintf(buff[3], "%u MB", (unsigned int)(info.capacity_kb / 1024u));
    /* 4：RCA */
    sprintf(buff[4], "0x%04X", (unsigned int)info.rca);
    /* 5：CID 摘要 */
    sprintf(buff[5], "MID%02X/PSN%08X", (unsigned int)info.mid, (unsigned int)info.psn);
    /* 6：文件系统类型 */
    sprintf(buff[6], "%s", sd_fs_type_str(info.fs_type));
    /* 7：簇大小 */
    sprintf(buff[7], "%u KB", (unsigned int)info.cluster_kb);
    /* 8：文件系统总空间 */
    sprintf(buff[8], "%u MB", (unsigned int)(info.total_kb / 1024u));
    /* 9：已用空间 */
    sprintf(buff[9], "%u MB", (unsigned int)(info.used_kb / 1024u));
    /* 10：剩余空间 */
    sprintf(buff[10], "%u MB", (unsigned int)(info.free_kb / 1024u));
    /* 11：根目录项数 */
    sprintf(buff[11], "%u", (unsigned int)info.item_count);
    /* 12：CD 引脚与电平 */
    sprintf(buff[12], "PA15 %s", (0u != info.cd_inserted) ? "LOW" : "HIGH");

    p += sprintf(p, "[");
    for(i = 0u; i < 13u; i++) {
        p += sprintf(p, "\"%s\"", buff[i]);
        if(i < 12u) {
            p += sprintf(p, ",");
        }
    }
    sprintf(p, "]");
}

/*
*********************************************************************************************************
*    函 数 名: httpd_ssi_tunnel_setting_function
*    功能说明: 4G 隧道页面数据：使能、服务器地址/端口、令牌、转发目标(下拉)、运行状态(只读)、累计拦截次数、
*              转发字节数
*    形    参: pcInsert - 输出缓冲(JSON 数组，长度需控制在 LWIP_HTTPD_MAX_TAG_INSERT_LEN 以内)
*    返 回 值: 无
*    说    明: 数组顺序与 index.shtml 中 btntype=tunnelSetting 的 nodes 一一对应，增减字段两边要同步。
*              转发目标 = tunnel_param_t.mode(0-本机web, 1~6-摄像机 1~6), 隧道(只走 8080 一个端口)的访问按它转发;
*              转发目标是摄像机且该摄像机网络故障时, 状态后追加"摄像机IP不通"
*********************************************************************************************************
*/
void httpd_ssi_tunnel_setting_function(char *pcInsert)
{
    tunnel_param_t param;
    uint32_t blocked = 0;
    uint32_t bytes = 0;
    const char *state;
    const char *note = "";
    uint8_t tgt;

    /* 页面显示用中文必须是 UTF-8，与 index.shtml 编码一致 */
    const char tun_off[]        = {0xE6,0x9C,0xAA,0xE5,0x90,0xAF,0xE7,0x94,0xA8,0x00};              /* 未启用 */
    const char tun_wait_net[]   = {0xE7,0xAD,0x89,0xE5,0xBE,0x85,'4','G',0xE7,0xBD,0x91,0xE5,0x8D,
                                   0xA1,0x00};                                                       /* 等待4G网卡 */
    const char tun_connecting[] = {0xE8,0xBF,0x9E,0xE6,0x8E,0xA5,0xE4,0xB8,0xAD,0x00};              /* 连接中 */
    const char tun_connected[]  = {0xE5,0xB7,0xB2,0xE8,0xBF,0x9E,0xE6,0x8E,0xA5,0x00};              /* 已连接 */
    const char tun_auth_fail[]  = {0xE4,0xBB,0xA4,0xE7,0x89,0x8C,0xE9,0x94,0x99,0xE8,0xAF,0xAF,0x00};/* 令牌错误 */
    const char tun_retry[]      = {0xE9,0x87,0x8D,0xE8,0xAF,0x95,0xE4,0xB8,0xAD,0x00};              /* 重试中 */
    const char cam_ip_unreach[] = {0xEF,0xBC,0x8C,0xE6,0x91,0x84,0xE5,0x83,0x8F,0xE6,0x9C,0xBA,' ','I','P',
                                   0xE4,0xB8,0x8D,0xE9,0x80,0x9A,0x00};                              /* ，摄像机IP不通 */

    memcpy(&param, app_get_tunnel_param_function(), sizeof(param));
    param.host[sizeof(param.host) - 1] = '\0';
    param.token[sizeof(param.token) - 1] = '\0';
    tgt = (uint8_t)((param.mode <= CAM_TUNNEL_CAM_MAX) ? param.mode : 0);

    switch(cam_tunnel_get_state())
    {
        case CAM_TUNNEL_ST_WAIT_NET:   state = tun_wait_net;   break;
        case CAM_TUNNEL_ST_CONNECTING: state = tun_connecting; break;
        case CAM_TUNNEL_ST_CONNECTED:  state = tun_connected;  break;
        case CAM_TUNNEL_ST_AUTH_FAIL:  state = tun_auth_fail;  break;
        case CAM_TUNNEL_ST_RETRY:      state = tun_retry;      break;
        default:                       state = tun_off;        break;
    }
    cam_tunnel_get_stat(&blocked, &bytes, NULL);

    /* 转发目标是摄像机且网络故障(取程序已有的检测结果, 见 cam_tunnel.c cam_net_state): 状态后提示; 隧道未启用时不提示 */
    if((param.enable != 0) && (tgt != 0) && (cam_tunnel_get_cam_state((uint8_t)(tgt - 1)) == CAM_TUNNEL_CAM_FAIL))
    {
        note = cam_ip_unreach;
    }

    snprintf(pcInsert, LWIP_HTTPD_MAX_TAG_INSERT_LEN,
             "[\"%d\",\"%s\",\"%u\",\"%s\",\"%u\",\"%s%s\",\"%lu\",\"%lu\"]",
             (int)param.enable, param.host, (unsigned int)param.port, param.token, (unsigned)tgt,
             state, note, (unsigned long)blocked, (unsigned long)bytes);
}

/*
*********************************************************************************************************
*    函 数 名: httpd_ssi_controller_param_function
*    功能说明: "控制器参数"页面数据：本机 485 为透传方式(见 configUSE_RS485_TRANSPARENT), 程序不采集控制器数据,
*              25 项全部返回"不支持"
*    形    参: pcInsert - 输出缓冲(JSON 数组)
*    返 回 值: 无
*    说    明: 数组顺序与 index.shtml 中 btntype=controllerData 的 nodes(25 项)一一对应。
*              原先 httpd_cgi_show_function 没有这个分支, 回给页面的是上一个页签残留在 g_return_t 里的数据,
*              所以"控制器参数"页每次刷新内容都不一样
*********************************************************************************************************
*/
#define CTRL_PARAM_NUM        25    /* "控制器参数"页的显示项数, 与 index.shtml 的 nodes 一致 */

void httpd_ssi_controller_param_function(char *pcInsert)
{
    uint8_t i;
    char *p = pcInsert;

    *p++ = '[';
    for(i = 0; i < CTRL_PARAM_NUM; i++)
    {
        p += sprintf(p, "%s\"%s\"", (i != 0) ? "," : "", ssi_unsupport);
    }
    *p++ = ']';
    *p = '\0';
}

/*
*********************************************************************************************************
*    函 数 名: httpd_ssi_camera_photo_function
*    功能说明: OV5640 拍照测试页数据：拍照状态、JPEG 字节数
*    形    参: pcInsert - 输出缓冲(JSON 数组)
*    返 回 值: 无
*    说    明: 数组顺序与 index.shtml 中 btntype=cameraPhoto 的 nodes 一一对应
*********************************************************************************************************
*/
void httpd_ssi_camera_photo_function(char *pcInsert)
{
    snprintf(pcInsert, LWIP_HTTPD_MAX_TAG_INSERT_LEN,
             "[\"%s\",\"%u\",\"%s\"]",
             ov5640_photo_is_ready() ? "READY" : "NONE",
             (unsigned int)ov5640_photo_get_size(),
             ov5640_photo_get_path());
}

/*
*********************************************************************************************************
*    函 数 名: httpd_ssi_crypto_setting_function
*    功能说明: 加密配置页数据：使能/算法/模式/密钥/IV 与芯片状态
*    形    参: pcInsert - 输出缓冲(JSON 数组)
*    返 回 值: 无
*    说    明: 数组顺序与 index.shtml 中 btntype=cryptoSetting 的 nodes 一一对应
*********************************************************************************************************
*/
void httpd_ssi_crypto_setting_function(char *pcInsert)
{
    crypto_param_t *param = crypto_get_param();

    snprintf(pcInsert, LWIP_HTTPD_MAX_TAG_INSERT_LEN,
             "[\"%d\",\"%d\",\"%d\",\"%s\",\"%s\",\"%s\",\"%s\"]",
             param->enable,
             param->alg,
             param->mode,
             param->key_hex,
             param->iv_hex,
             crypto_chip_ok() ? "在线" : "离线",
             crypto_alg_name());
}

