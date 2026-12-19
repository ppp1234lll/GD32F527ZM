/*
*********************************************************************************************************
*    函 数 名: 网页CGI参数处理
*    功能说明: httpd_cgi.c
*    形    参: V1.13
*    返 回 值: 解析网页提交参数并下发配置
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-11-21   zb/zh    删除网页开关的 relay_control 调用
*        V1.1    2026-11-27   zb/zh    增加 sdStorage 分支，返回 SD 卡与 FATFS 信息供 SD 存储页面显示
*        V1.2    2026-11-28   zb/zh    新增 httpd_cgi_tunnel_function()(4G 隧道参数保存与校验)，show 函数增加 tunnelSetting/tunnel_refresh 分支
*        V1.3    2026-11-28   zb/zh    隧道参数校验增加"转发目标不能是隧道服务器自身 IP"(防止绕回服务器)，0.x.x.x 目标判为非法
*        V1.4    2026-11-28   zb/zh    增加 tun_mode(本机 web / 摄像机)参数，同一时间只转发一个目标
*        V1.5    2026-11-30   zb/zh    隧道页去掉转发模式/摄像机地址/端口(转发目标自动 = 本机 web + 已配置摄像机)，保存只校验
*                                      使能/服务器地址/端口/令牌四项；删除不再使用的 tunnel_ip_ok()
*        V1.6    2026-11-30   zb/zh    隧道保存增加 tun_target(转发目标 0-本机web 1~6-摄像机N, 摄像机须已配置 IP), 存入
*                                      tunnel_param_t.mode; show 函数增加 controllerData 分支(固定回"不支持",
*                                      原先无此分支导致"控制器参数"页回上一页签残留数据、刷新内容每次不同)
*        V1.7    2026-12-01   zb/zh    新增 httpd_cgi_photo_function()(OV5640 拍照)，show 函数增加 cameraPhoto/photo_refresh 分支
*        V1.8    2026-12-01   zb/zh    拍照失败按错误码返回具体提示，便于 WEB 端定位
*        V1.9    2026-12-01   zb/zh    拍照增加 SD 卡未挂载/写卡失败错误码提示
*        V1.10   2026-12-01   zb/zh    增加 photo_probe 调试动作，采样候选 DVP 引脚电平
*        V1.11   2026-12-01   zb/zh    按参考例程修正后删除 photo_probe 调试动作
*        V1.12   2026-12-02   zb/zh    新增 httpd_cgi_crypto_function()(加密参数保存)，show 函数增加 cryptoSetting/crypto_refresh 分支
*        V1.13   2026-12-03   zb/zh    新增 httpd_cgi_elock_function()(电磁锁点动开锁测试)
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/
#include "./web_server/httpd_cgi_ssi.h"
#include "main.h"
#include "./Task/inc/cam_tunnel.h"    /* CAM_TUNNEL_CAM_MAX: 隧道转发目标序号上限 */
#include "./Driver/inc/ov5640_photo.h"

static uint8_t tran_changed = 0;

static void setting_switch_status_function(char *pcParam[], char *pcValue[], uint8_t i);
static void setting_threshold_time(char *buff, uint8_t mode);
static int8_t setting_threshold_parameter_function(char *pcParam[], char *pcValue[], uint8_t i);
static void urldecode(char url[], char *buff);
static int8_t setting_device_parameter_function(char *pcParam[], char *pcValue[], uint8_t i);
static int8_t setting_local_network_parameter_function(char *pcParam[], char *pcValue[], uint8_t i);
static int8_t setting_camera_function(char *pcParam[], char *pcValue[], uint8_t i);
static int8_t setting_remote_network_function(char *pcParam[], char *pcValue[], uint8_t i);
static int8_t setting_update_addr_function(char *pcParam[], char *pcValue[], uint8_t i);
static int8_t setting_snmp_function(char *pcParam[], char *pcValue[], uint8_t i);
static int8_t setting_snmp_test_function(char *pcParam[], char *pcValue[], uint8_t i);

/*
*********************************************************************************************************
*    函 数 名: httpd_cgi_login_function
*    功能说明: 登录页面
*    形    参: 
*    返 回 值: 无
*********************************************************************************************************
*/
int8_t httpd_cgi_login_function(int iNumParams, char *pcParam[], char *pcValue[])
{
    uint8_t login_cnt = 0;
    
    if (strcmp(pcValue[0], "login")==0)
    {
        for (uint8_t i=1; i< (iNumParams); i++)
        {
            /* 监测名称 */
            if (strcmp(pcParam[i], "username")==0)
            {
                if(strcmp(pcValue[i], "root")==0)
                {
                    login_cnt++;
                }
            }
            /* 监测密码 */
            if (strcmp(pcParam[i], "password")==0)
            {
                if(app_match_password_function(pcValue[i]) == 0)
                {
                    login_cnt++;
                }
            }
        }
        /* 监测状态 */
        if(login_cnt == 2)
        {
            if( app_match_set_code_function() == 1 ) 
            {
                set_return_status_function(0,(uint8_t*)"\"SUCCESS!\",\"1\"");
            } 
            else 
            {
                set_return_status_function(0,(uint8_t*)"\"SUCCESS!\",\"0\"");
            }
        }
        else
        {
            set_return_status_function( INCORRECT_ACCOUNT_OR_PASSWORD_NUM,\
                                        (uint8_t*)INCORRECT_ACCOUNT_OR_PASSWORD_STR);
        }
        return 0;
    }
    return -1;
}
/*
*********************************************************************************************************
*    函 数 名: httpd_cgi_login_mod_function
*    功能说明: 密码修改页面
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
int8_t httpd_cgi_login_mod_function(int iNumParams, char *pcParam[], char *pcValue[])
{
    static struct device_param param = {0};
    uint8_t i  = 0;
    uint8_t size = 0;
    
    /* 修改密码 */
    if (strcmp(pcValue[0], "changePassword")==0) {
        
        for (i=1; i< (iNumParams); i++){
            /* 监测密码 */
            if (strcmp(pcParam[i], "password")==0)
            {
                memset(param.password,0,sizeof(param.password));
                size = strlen(pcValue[i]);
                if(size > CODE_MAX_NUM) {
                    size = 12;
                }
                memcpy(param.password,pcValue[i],size);
                
                set_return_status_function(0,(uint8_t*)"\"SUCCESS!\"");
                /* 存储密码 */
                app_set_code_function(param);
            }
        }
        
        return 0;
    }
    
    return -1;
}
/*
*********************************************************************************************************
*    函 数 名: httpd_cgi_select_function
*    功能说明: 下拉框
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
int8_t httpd_cgi_select_function(char *pcValue[])
{
    if (strcmp(pcValue[0] , "select")==0 ) {    
        set_return_status_function(0,(uint8_t*)"\"\"");
        return 0;
    }
    return -1;
}    

/*
*********************************************************************************************************
*    函 数 名: setting_switch_status_function
*    功能说明: 设置开关状态
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
static void setting_switch_status_function(char *pcParam[], char *pcValue[],uint8_t i)
{
    RELAY_DEV relay_index = RELAY_1;
    char relay_name[16] = {0};

    for (relay_index = RELAY_1; relay_index < RELAY_NUM; relay_index++)
    {
        sprintf(relay_name, "sw%d_switch", relay_index + 1);
        if (strcmp(pcParam[i], relay_name) == 0)
        {
            /* 继电器功能已停用 */
        }
    }
}

/*
*********************************************************************************************************
*    函 数 名: httpd_cgi_switch_function
*    功能说明: 开关量
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
int8_t httpd_cgi_switch_function(int iNumParams, char *pcParam[], char *pcValue[])
{
    uint8_t i = 0;
    
    if (strcmp(pcValue[0] , "switch")==0 ) {
        for (i=1; i< (iNumParams); i++) {
            setting_switch_status_function(pcParam,pcValue,i);
            if(i == (iNumParams-1)) {
                set_return_status_function(0,(uint8_t*)"\"SUCCESS!\"");
            }
        }
        return 0;
    }
    return -1;
}

/*
*********************************************************************************************************
*    函 数 名: setting_threshold_time
*    功能说明: 配置时间段
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
static void setting_threshold_time(char *buff,uint8_t mode)
{
    int time[4]      = {0};
    uint16_t temp[2] = {0};
    
    sscanf((char*)buff,"%d:%d-%d:%d",&time[0],&time[1],&time[2],&time[3]);
    
    for(uint8_t i=0;i<4;i++)
    {
        if(time[i] < 0)
            time[i] = 0;    
    }
    if(time[0] > 23)
        time[0] = 23;

    if(time[2] > 23)
        time[2] = 23;
    
    if(time[1] > 59)
        time[1] = 59;

    if(time[3] > 59)
        time[3] = 59;
    
    temp[0] = time[0]*60+time[1];
    temp[1] = time[2]*60+time[3];
    
    if(mode == 0)
        app_set_door_time_function(temp);
    else
        app_set_fill_light_function(temp);
}
/*
*********************************************************************************************************
*    函 数 名: setting_threshold_parameter_function
*    功能说明: 阈值
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
static int8_t setting_threshold_parameter_function(char *pcParam[], char *pcValue[],uint8_t i)
{
    static struct threshold_params param = {0};
    int8_t  ret  = 0;
    
    /* 系统设置 */
    if (strcmp(pcParam[i] , "aa")==0) // 电压
    {
        param.volt_max = atoi(pcValue[i]); return ret;
    }
    if (strcmp(pcParam[i] , "ab")==0) // 电压
    {
        param.volt_min = atoi(pcValue[i]); return ret;
    }    
    if (strcmp(pcParam[i] , "ac")==0) // 电流
    {
        param.current = atoi(pcValue[i]); return ret;        
    }
    if (strcmp(pcParam[i] , "ad")==0) // 角度
    {
        param.angle = atoi(pcValue[i]); return ret;
    }
    if (strcmp(pcParam[i] , "ae")==0) // 高温
    {
        param.temp_high = atoi(pcValue[i]); return ret;
    }    
    if (strcmp(pcParam[i] , "af")==0) // 低温
    {
        param.temp_low = atoi(pcValue[i]); return ret;
    }        
    if (strcmp(pcParam[i] , "ag")==0) // 高湿
    {
        param.humi_high = atoi(pcValue[i]); return ret; 
    }        
    if (strcmp(pcParam[i] , "ah")==0) // 低湿度
    {
        param.humi_low = atoi(pcValue[i]);  return ret; 
    }
    if (strcmp(pcParam[i] , "ak")==0) // 箱门时间
    {
        setting_threshold_time(pcValue[i],0);  return ret;
    }
    if (strcmp(pcParam[i] , "am")==0) // 漏电
    {
        param.miu = atoi(pcValue[i]); return ret;
    }    
    if (strcmp(pcParam[i] , "bc")==0) // 重启次数
    {
        param.net_reload = atoi(pcValue[i]); return ret;
    }    
    if (strcmp(pcParam[i] , "bd")==0) // 重启时间间隔
    {
        param.net_retime = atoi(pcValue[i]); return ret;
    }  
    if (strcmp(pcParam[i] , "N")==0) // 网络延时时间
    {
		param.net_delay_time = atoi(pcValue[i]);
		app_set_threshold_param_function(param);
    }   
    if (strcmp(pcParam[i] , "bi")==0) // 直流高压
    {
        param.dc_volt_max = atoi(pcValue[i]); return ret;
    }
    if (strcmp(pcParam[i] , "bj")==0) // 直流低压
    {
        param.dc_volt_min = atoi(pcValue[i]); return ret;
    }
    if (strcmp(pcParam[i] , "bk")==0) // 直流断电
    {
        param.dc_volt_off = atoi(pcValue[i]);
        app_set_threshold_param_function(param);   /* 页面最后一项，提交完成后统一保存 */
    }
    return ret;
}

/*
*********************************************************************************************************
*    函 数 名: httpd_cgi_set_threshold_function
*    功能说明: 阈值设置
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
int8_t httpd_cgi_set_threshold_function(int iNumParams, char *pcParam[], char *pcValue[])
{
    int8_t  ret = 0;
    uint8_t i   = 0;
        
    if (strcmp(pcValue[0] , "threshold_save")==0)
    {
        for (i=1; i<iNumParams; i++)
        {
            ret = setting_threshold_parameter_function(pcParam,pcValue,i);
            if(ret != 0)
            {
                set_return_status_function(PARAMETER_ERROR_NUM,(uint8_t*)PARAMETER_ERROR_STR);
                break;
            }
            else
            {
                if(i == (iNumParams-1)) {
                    set_return_status_function(0,(uint8_t*)"\"SUCCESS!\"");
                }
            }
        }
        return 0;
    }
    return -1;
}

/*
*********************************************************************************************************
*    函 数 名: urldecode
*    功能说明: 解码url
*    形    参: buff - 2字节字符串（如"2F"→0x2F）
*    返 回 值: 转换后的十六进制值
*********************************************************************************************************
*/
static void urldecode(char url[],char* buff)
{
    int i = 0;
    int len = strlen(url);
    int res_len = 0;
    for (i = 0; i < len; ++i) 
    {
        char c = url[i];
        if (c != '%') 
        {
            buff[res_len++] = c;
        }
        else 
        {
            char c1 = url[++i];
            char c0 = url[++i];
            int num = 0;
            num = hex_to_dec(c1) * 16 + hex_to_dec(c0);
            buff[res_len++] = num;
        }
    }
    buff[res_len] = '\0';
//    strcpy(url, res);
}

/*
*********************************************************************************************************
*    函 数 名: setting_device_parameter_function
*    功能说明: 设置设备参数
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
static int8_t setting_device_parameter_function(char *pcParam[], char *pcValue[],uint8_t i)
{
    static struct device_param param = {0};
    int8_t        ret      = 0;
    uint8_t       time     = 0;
    uint8_t       mode     = 0;
    /* 系统设置 */
    if (strcmp(pcParam[i] , "a")==0) // 同步时间
    {
    }
    else if (strcmp(pcParam[i] , "b")==0) // 本地ID - 存数字
    {
        param.id.i = 0;
        sscanf(pcValue[i],"%X",&param.id.i);
    }
    else if (strcmp(pcParam[i] , "c")==0) // 设备名称
    {
        memset(param.name,0,sizeof(param.name));
        urldecode(pcValue[i],(char*)param.name);
    }
    else if (strcmp(pcParam[i] , "d")==0) // 登录密码
    {
        memset(param.password,0,sizeof(param.password));
        memcpy(param.password,pcValue[i],strlen(pcValue[i]));
    }
    else if (strcmp(pcParam[i] , "tran") == 0)  // 传输模式
    {
        mode = atoi(pcValue[i]);
        tran_changed = app_set_transfer_mode_function(mode);
    }
	else if (strcmp(pcParam[i] , "J")==0) // 上报时间间隔
	{
		time = atoi(pcValue[i]); 	

		app_set_report_time_function(time);
		app_set_device_param_function(param);
    }
    return ret;
}

/*
*********************************************************************************************************
*    函 数 名: httpd_cgi_set_system_function
*    功能说明: 系统设置
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
int8_t httpd_cgi_set_system_function(int iNumParams, char *pcParam[], char *pcValue[])
{
    int8_t  ret = 0;
    uint8_t i   = 0;
    
    if (strcmp(pcValue[0] , "set_save")==0)
    {
        tran_changed = 0;
        for (i=1; i< (iNumParams); i++)
        {
            ret = setting_device_parameter_function(pcParam,pcValue,i);
            if(ret != 0)
            {
                set_return_status_function(PARAMETER_ERROR_NUM,(uint8_t*)PARAMETER_ERROR_STR);
                break;
            }
            else
            {
                if(i == (iNumParams-1)) 
                {
                    set_return_status_function(0,(uint8_t*)"\"SUCCESS!\"");
                    vTaskDelay(100);
                    if (tran_changed)
                    {
                        tran_changed = 0;
                        eth_set_tcp_connect_reset();            /* 重启TCP连接 */
                        gsm_set_module_reset_function();        /* 重启无线连接 */
                    }
                }
            }
        }
        return 0;
    }
    return -1;
}

/*
*********************************************************************************************************
*    函 数 名: setting_local_network_parameter_function
*    功能说明: 设置网络参数
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
static int8_t setting_local_network_parameter_function(char *pcParam[], char *pcValue[],uint8_t i)
{
    static struct local_ip_t param  = {0};
    int8_t  ret      =  0;
    int     temp[6]  = {0};

    if (strcmp(pcParam[i] , "e")==0)  // IP
    {
        ret = sscanf(pcValue[i],"%d.%d.%d.%d",&temp[0],&temp[1],&temp[2],&temp[3]);
        if(ret == 4) 
        {
            param.ip[0] = temp[0];
            param.ip[1] = temp[1];
            param.ip[2] = temp[2];
            param.ip[3] = temp[3];
            ret = 0;
        }
    }
    else if (strcmp(pcParam[i] , "g")==0) // 网关
    {
        ret = sscanf(pcValue[i],"%d.%d.%d.%d",&temp[0],&temp[1],&temp[2],&temp[3]);
        if(ret == 4) {
            param.gateway[0] = temp[0];
            param.gateway[1] = temp[1];
            param.gateway[2] = temp[2];
            param.gateway[3] = temp[3];
            ret = 0;
        }
    }
    else if (strcmp(pcParam[i] , "f")==0) // 子网掩码
    {
        ret = sscanf(pcValue[i],"%d.%d.%d.%d",&temp[0],&temp[1],&temp[2],&temp[3]);
        if(ret == 4) {
            param.netmask[0] = temp[0];
            param.netmask[1] = temp[1];
            param.netmask[2] = temp[2];
            param.netmask[3] = temp[3];
            ret = 0;
        }
    }
    else if (strcmp(pcParam[i] , "h")==0) // DNS
    {
        ret = sscanf(pcValue[i],"%d.%d.%d.%d",&temp[0],&temp[1],&temp[2],&temp[3]);
        if(ret == 4) {
            param.dns[0] = temp[0];
            param.dns[1] = temp[1];
            param.dns[2] = temp[2];
            param.dns[3] = temp[3];
            ret = 0;
        }
    }    
    else if (strcmp(pcParam[i] , "L")==0) // MAC 
    {
        ret = sscanf(pcValue[i],"%x-%x-%x-%x-%x-%x",&temp[0],&temp[1],&temp[2],&temp[3],&temp[4],&temp[5]);
        if(ret == 6) {
            param.mac[0] = temp[0];
            param.mac[1] = temp[1];
            param.mac[2] = temp[2];
            param.mac[3] = temp[3];
            param.mac[4] = temp[4];
            param.mac[5] = temp[5];
            ret = 0;
        }
    }
    else if (strcmp(pcParam[i] , "i")==0) { // 主网ping地址1
        ret = sscanf(pcValue[i],"%d.%d.%d.%d",&temp[0],&temp[1],&temp[2],&temp[3]);
        if(ret == 4) {
            param.ping_ip[0] = temp[0];
            param.ping_ip[1] = temp[1];
            param.ping_ip[2] = temp[2];
            param.ping_ip[3] = temp[3];
            ret = 0;
        }
    }

    else if (strcmp(pcParam[i] , "K")==0) { // 主网ping地址1
        ret = sscanf(pcValue[i],"%d.%d.%d.%d",&temp[0],&temp[1],&temp[2],&temp[3]);
        if(ret == 4) {
            ret = 0;
            param.ping_sub_ip[0] = temp[0];
            param.ping_sub_ip[1] = temp[1];
            param.ping_sub_ip[2] = temp[2];
            param.ping_sub_ip[3] = temp[3];
        }
    }
    else if (strcmp(pcParam[i] , "O")==0)  // IP
    {
        ret = sscanf(pcValue[i],"%d.%d.%d.%d",&temp[0],&temp[1],&temp[2],&temp[3]);
        if(ret == 4) 
        {
            param.multicast_ip[0] = temp[0];
            param.multicast_ip[1] = temp[1];
            param.multicast_ip[2] = temp[2];
            param.multicast_ip[3] = temp[3];
            ret = 0;
        }
    }
    else if (strcmp(pcParam[i] , "P")==0) // 内外端口
    {
        param.multicast_port = atoi(pcValue[i]);
    }
    else if (strcmp(pcParam[i] , "bf")==0) // 交换机IP
    {
        ret = sscanf(pcValue[i],"%d.%d.%d.%d",&temp[0],&temp[1],&temp[2],&temp[3]);
        if(ret == 4) 
        {
            uint8_t ip_buf[4];
            ip_buf[0] = temp[0];
            ip_buf[1] = temp[1];
            ip_buf[2] = temp[2];
            ip_buf[3] = temp[3];
            app_set_snmp_ip_function(ip_buf);
            ret = 0;
        }
        app_set_local_network_function(param);
    }    
    return ret;
}

/*
*********************************************************************************************************
*    函 数 名: httpd_cgi_set_network_function
*    功能说明: 网络设置
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
int8_t httpd_cgi_set_network_function(int iNumParams, char *pcParam[], char *pcValue[])
{
    int8_t ret;
    uint8_t i;
    
    if (strcmp(pcValue[0] , "local_save")==0)
    {
        for (i=1; i< (iNumParams); i++)
        {
            ret = setting_local_network_parameter_function(pcParam,pcValue,i);
            if(ret != 0)
            {
                set_return_status_function(PARAMETER_ERROR_NUM,(uint8_t*)PARAMETER_ERROR_STR);
                break;
            }
            else
            {
                if(i == (iNumParams-1)) {
                    set_return_status_function(0,(uint8_t*)"\"SUCCESS!\"");
                }
            }
        }
        return 0;
    }
    return -1;
}

/*
*********************************************************************************************************
*    函 数 名: Setting_camera_function
*    功能说明: 设置相机参数
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
static int8_t setting_camera_function(char *pcParam[], char *pcValue[],uint8_t i)
{
    static uint8_t  ip[6][4]    = {0};
    static uint8_t  brand[6]    = {0};
    int8_t          ret         = 0;
    int             temp[4]     = {0};
    uint8_t          mode       = 0;

    if (strcmp(pcParam[i] , "m")==0) // 摄像头1
    {
        sscanf(pcValue[i],"%d.%d.%d.%d",&temp[0],&temp[1],&temp[2],&temp[3]);
        ip[0][0] = temp[0];
        ip[0][1] = temp[1];
        ip[0][2] = temp[2];
        ip[0][3] = temp[3];
    }
    else if (strcmp(pcParam[i] , "a_b")==0) // 摄像头1品牌
    {
        brand[0] = atoi(pcValue[i]);
    }    
    else if (strcmp(pcParam[i] , "n")==0) // 摄像头2
    {
        sscanf(pcValue[i],"%d.%d.%d.%d",&temp[0],&temp[1],&temp[2],&temp[3]);
        ip[1][0] = temp[0];
        ip[1][1] = temp[1];
        ip[1][2] = temp[2];
        ip[1][3] = temp[3];
    }
    else if (strcmp(pcParam[i] , "b_b")==0) // 摄像头2品牌
    {
        brand[1] = atoi(pcValue[i]);
    }        
    else if (strcmp(pcParam[i] , "o")==0) // 摄像头3
    {
        sscanf(pcValue[i],"%d.%d.%d.%d",&temp[0],&temp[1],&temp[2],&temp[3]);
        ip[2][0] = temp[0];
        ip[2][1] = temp[1];
        ip[2][2] = temp[2];
        ip[2][3] = temp[3];
        
    }
    else if (strcmp(pcParam[i] , "c_b")==0) // 摄像头3品牌
    {
        brand[2] = atoi(pcValue[i]);
    }        
    else if (strcmp(pcParam[i] , "p")==0) // 摄像头4
    {
        sscanf(pcValue[i],"%d.%d.%d.%d",&temp[0],&temp[1],&temp[2],&temp[3]);
        ip[3][0] = temp[0];
        ip[3][1] = temp[1];
        ip[3][2] = temp[2];
        ip[3][3] = temp[3];
    }
    else if (strcmp(pcParam[i] , "d_b")==0) // 摄像头4品牌
    {
        brand[3] = atoi(pcValue[i]);
    }        
    else if (strcmp(pcParam[i] , "q")==0) // 摄像头5
    {
        sscanf(pcValue[i],"%d.%d.%d.%d",&temp[0],&temp[1],&temp[2],&temp[3]);
        ip[4][0] = temp[0];
        ip[4][1] = temp[1];
        ip[4][2] = temp[2];
        ip[4][3] = temp[3];
    }
    else if (strcmp(pcParam[i] , "e_b")==0) // 摄像头5品牌
    {
        brand[4] = atoi(pcValue[i]);
    }        
    else if (strcmp(pcParam[i] , "r")==0) // 摄像头6
    {
        sscanf(pcValue[i],"%d.%d.%d.%d",&temp[0],&temp[1],&temp[2],&temp[3]);
        ip[5][0] = temp[0];
        ip[5][1] = temp[1];
        ip[5][2] = temp[2];
        ip[5][3] = temp[3];
    }
    else if (strcmp(pcParam[i] , "f_b")==0) // 摄像头6品牌
    {
        brand[5] = atoi(pcValue[i]);
    }        
    /* 摄像机检测方式 */
	if (strcmp(pcParam[i] , "camera_tran") == 0) { // 搜索模式
	
		mode = atoi(pcValue[i]);
    
        app_set_carema_search_mode_function(mode,0);
        app_set_camera_function((uint8_t*)ip);
        app_set_camera_brand_function(brand);
    }
    
    return ret;
}

/*
*********************************************************************************************************
*    函 数 名: httpd_cgi_set_camera_ip_function
*    功能说明: 摄像头ip设置
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
int8_t httpd_cgi_set_camera_ip_function(int iNumParams, char *pcParam[], char *pcValue[])
{
    int8_t ret;
    uint8_t i;
    
    if (strcmp(pcValue[0] , "camera_save")==0)
    {
        for (i=1; i< (iNumParams); i++)
        {
            ret = setting_camera_function(pcParam,pcValue,i);
            if(ret != 0)
            {
                set_return_status_function(PARAMETER_ERROR_NUM,(uint8_t*)PARAMETER_ERROR_STR);
                break;
            }
            else
            {
                if(i == iNumParams-1) {
                    set_return_status_function(0,(uint8_t*)"\"SUCCESS!\"");
                }
            }
        }
        return 0;
    }
    return -1;
}

/*
*********************************************************************************************************
*    函 数 名: setting_camera_user_function
*    功能说明: 设置相机账号
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
static int8_t setting_camera_user_function(char *pcParam[], char *pcValue[],uint8_t i)
{
	carema_t *param = app_get_carema_param_function();
	uint8_t index;
	char decode_buff[64] = {0};

	if ((pcParam[i][0] < 'a') || (pcParam[i][0] > 'c') ||
		(pcParam[i][1] < '1') || (pcParam[i][1] > '6') ||
		(pcParam[i][2] != '\0'))
	{
		return 0;
	}

	index = pcParam[i][1] - '1';
	if (pcParam[i][0] == 'a')
	{
		memset(param->name[index],0,sizeof(param->name[index]));
		urldecode(pcValue[i],decode_buff);
		snprintf(param->name[index],sizeof(param->name[index]),"%s",decode_buff);
	}
	else if (pcParam[i][0] == 'b')
	{
		memset(param->pwd[index],0,sizeof(param->pwd[index]));
		urldecode(pcValue[i],decode_buff);
		snprintf(param->pwd[index],sizeof(param->pwd[index]),"%s",decode_buff);
	}
	else
	{
		param->port[index] = atoi(pcValue[i]);
		app_set_camera_login_function(param->name[index],param->pwd[index],param->port[index],index);
	}
	return 0;
}

/*
*********************************************************************************************************
*    函 数 名: httpd_cgi_set_camera_account_function
*    功能说明: 设置相机账号
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
int8_t httpd_cgi_set_camera_user_function(int iNumParams, char *pcParam[], char *pcValue[])
{
	int8_t ret;
	uint8_t i;
	
	if (strcmp(pcValue[0] , "caremapwd_save")==0)
	{
		for (i=1; i< (iNumParams); i++)
		{
			ret = setting_camera_user_function(pcParam,pcValue,i);
			if(ret != 0)
			{
				set_return_status_function(PARAMETER_ERROR_NUM,(uint8_t*)PARAMETER_ERROR_STR);
				break;
			}
			else
			{
				if(i == iNumParams-1) {
					set_return_status_function(0,(uint8_t*)"\"SUCCESS!\"");
				}
			}
		}
		return 0;
	}
	return -1;
}

/*
*********************************************************************************************************
*    函 数 名: setting_remote_network_function
*    功能说明: 设置服务器参数
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
static int8_t setting_remote_network_function(char *pcParam[], char *pcValue[],uint8_t i)
{
    static struct remote_ip param = {0};
    int8_t          ret  = 0;
    
    if (strcmp(pcParam[i] , "D")==0) // 内外IP
    {
        memset(param.inside_iporname,0,sizeof(param.inside_iporname));
        memcpy(param.inside_iporname,pcValue[i],strlen((const char*)pcValue[i]));
    }
    
    if (strcmp(pcParam[i] , "E")==0) // 内外端口
    {
        param.inside_port = atoi(pcValue[i]);
    }
    
    if (strcmp(pcParam[i] , "F")==0) // 外网Ip
    {
        memset(param.outside_iporname,0,sizeof(param.outside_iporname));
        memcpy(param.outside_iporname,pcValue[i],strlen((const char*)pcValue[i]));
        return ret;
    }
    
    if (strcmp(pcParam[i] , "G")==0) // 外网端口
    {
        param.outside_port = atoi(pcValue[i]);         
        app_set_remote_network_function(param);
    }
    return ret;
}

/*
*********************************************************************************************************
*    函 数 名: httpd_cgi_set_remote_ip_function
*    功能说明: 远端网络设置
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
int8_t httpd_cgi_set_remote_ip_function(int iNumParams, char *pcParam[], char *pcValue[])
{
    uint8_t i   = 0;
    int8_t  ret = 0;
    
    if (strcmp(pcValue[0] , "remote_save")==0)
    {
        for (i=1; i< (iNumParams); i++)
        {
            ret = setting_remote_network_function(pcParam,pcValue,i);
            if(ret != 0)
            {
                set_return_status_function(PARAMETER_ERROR_NUM,(uint8_t*)PARAMETER_ERROR_STR);
                break;
            }
            else
            {
                if(i == iNumParams-1) {
                    set_return_status_function(0,(uint8_t*)"\"SUCCESS!\"");
                    vTaskDelay(100);    
                }
            }
        }
        return 0;
    }
    return -1;
}

/*
*********************************************************************************************************
*    函 数 名: setting_update_addr_function
*    功能说明: 设置更新地址
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
static int8_t setting_update_addr_function(char *pcParam[], char *pcValue[],uint8_t i)
{
    static struct update_addr ota_param = {0};
    static struct upload_addr upload_param = {0};
    int temp[4]     = {0};    
    if (strcmp(pcParam[i] , "ba")==0) // 内外IP
    {
//        memset(param.update_url,0,sizeof(param.update_url));
//        memcpy(param.update_url,pcValue[i],strlen((const char*)pcValue[i]));
        sscanf(pcValue[i],"%d.%d.%d.%d",&temp[0],&temp[1],&temp[2],&temp[3]);
        ota_param.ip[0] = temp[0];
        ota_param.ip[1] = temp[1];
        ota_param.ip[2] = temp[2];
        ota_param.ip[3] = temp[3];    
    }
    else if (strcmp(pcParam[i] , "bb")==0) // 内外端口
    {
        ota_param.port = atoi(pcValue[i]);
    }
    else if (strcmp(pcParam[i] , "bg")==0) // 内外IP
    {
//        memset(param.update_url,0,sizeof(param.update_url));
//        memcpy(param.update_url,pcValue[i],strlen((const char*)pcValue[i]));
        sscanf(pcValue[i],"%d.%d.%d.%d",&temp[0],&temp[1],&temp[2],&temp[3]);
        upload_param.ip[0] = temp[0];
        upload_param.ip[1] = temp[1];
        upload_param.ip[2] = temp[2];
        upload_param.ip[3] = temp[3];    
    }
    else if (strcmp(pcParam[i] , "bh")==0) // 内外端口
    {
        upload_param.port = atoi(pcValue[i]);

        app_set_http_ota_function(ota_param);
        app_set_http_upload_function(upload_param);
    }
    return 0;
}

/*
*********************************************************************************************************
*    函 数 名: httpd_cgi_set_update_addr_function
*    功能说明: 更新地址设置
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
int8_t httpd_cgi_set_update_addr_function(int iNumParams, char *pcParam[], char *pcValue[])
{
    uint8_t i   = 0;
    int8_t  ret = 0;
    
    if (strcmp(pcValue[0] , "update_save")==0)
    {
        for (i=1; i< (iNumParams); i++)
        {
            ret = setting_update_addr_function(pcParam,pcValue,i);
            if(ret != 0)
            {
                set_return_status_function(PARAMETER_ERROR_NUM,(uint8_t*)PARAMETER_ERROR_STR);
                break;
            }
            else
            {
                if(i == iNumParams-1) {
                    set_return_status_function(0,(uint8_t*)"\"SUCCESS!\"");
                    vTaskDelay(100);    
                }
            }
        }
        return 0;
    }
    return -1;
}

/*
*********************************************************************************************************
*    函 数 名: tunnel_text_ok
*    功能说明: 检查隧道服务器地址/令牌字符串: 非空、不超长、只含字母数字和 . - _
*    形    参: s - 字符串  max - 最大长度
*    返 回 值: 1-合法 0-非法(空格/引号/中文等一律拒绝, 保证能安全放进 JSON 与 URL)
*********************************************************************************************************
*/
static uint8_t tunnel_text_ok(const char *s, uint8_t max)
{
    uint8_t n = 0;

    while(s[n] != '\0')
    {
        char c = s[n];
        uint8_t ok = (uint8_t)((((c >= '0') && (c <= '9')) || ((c >= 'a') && (c <= 'z')) ||
                                ((c >= 'A') && (c <= 'Z')) || (c == '.') || (c == '-') || (c == '_')) ? 1 : 0);
        if((ok == 0) || (n >= max))
        {
            return 0;
        }
        n++;
    }
    return (uint8_t)((n > 0) ? 1 : 0);
}

/*
*********************************************************************************************************
*    函 数 名: tunnel_port_ok
*    功能说明: 解析端口(1~65535)
*    形    参: s - 字符串  port - 解析结果
*    返 回 值: 1-合法 0-非法
*********************************************************************************************************
*/
static uint8_t tunnel_port_ok(const char *s, uint16_t *port)
{
    const char *p = s;
    uint32_t v = 0;
    uint8_t d = 0;

    while((*p >= '0') && (*p <= '9'))
    {
        v = v * 10u + (uint32_t)(*p - '0');
        p++;
        d++;
        if(v > 65535u)
        {
            return 0;
        }
    }
    if((d == 0) || (*p != '\0') || (v == 0))
    {
        return 0;
    }
    *port = (uint16_t)v;
    return 1;
}

/*
*********************************************************************************************************
*    函 数 名: httpd_cgi_tunnel_function
*    功能说明: 4G 隧道参数保存(btntype=tunnel_save): 校验五项参数后下发, 由 app 层保存并通知隧道任务重连
*    形    参: pcParam/pcValue - 网页提交的参数名/值
*    返 回 值: 0-已处理  -1-不是本函数的请求
*    说    明: 参数名与 index.shtml 中 tunnelSetting 的节点 key 一致: tun_en / tun_host / tun_port / tun_token / tun_target。
*              tun_target = 转发目标序号(0-本机web, 1~6-摄像机 1~6), 存入 tunnel_param_t.mode; 选摄像机时该位置必须
*              已在"摄像头参数"页配置 IP, 否则按参数错误处理。旧页面若仍带上 tun_camip/tun_camport 一律忽略
*********************************************************************************************************
*/
int8_t httpd_cgi_tunnel_function(int iNumParams, char *pcParam[], char *pcValue[])
{
    tunnel_param_t param;
    uint8_t got[5] = {0};
    uint8_t i;
    uint8_t ok = 1;

    if (strcmp(pcValue[0] , "tunnel_save") != 0)
    {
        return -1;
    }

    memcpy(&param, app_get_tunnel_param_function(), sizeof(param));
    for (i = 1; i < iNumParams; i++)
    {
        if (strcmp(pcParam[i] , "tun_en")==0)
        {
            if((strcmp(pcValue[i] , "0")==0) || (strcmp(pcValue[i] , "1")==0)) {
                param.enable = (uint8_t)(pcValue[i][0] - '0');
                got[0] = 1;
            } else {
                ok = 0;
            }
        }
        else if (strcmp(pcParam[i] , "tun_host")==0)
        {
            if(tunnel_text_ok(pcValue[i], (uint8_t)(sizeof(param.host) - 1))) {
                memset(param.host, 0, sizeof(param.host));
                memcpy(param.host, pcValue[i], strlen(pcValue[i]));
                got[1] = 1;
            } else {
                ok = 0;
            }
        }
        else if (strcmp(pcParam[i] , "tun_port")==0)
        {
            if(tunnel_port_ok(pcValue[i], &param.port)) {
                got[2] = 1;
            } else {
                ok = 0;
            }
        }
        else if (strcmp(pcParam[i] , "tun_token")==0)
        {
            if(tunnel_text_ok(pcValue[i], (uint8_t)(sizeof(param.token) - 1))) {
                memset(param.token, 0, sizeof(param.token));
                memcpy(param.token, pcValue[i], strlen(pcValue[i]));
                got[3] = 1;
            } else {
                ok = 0;
            }
        }
        else if (strcmp(pcParam[i] , "tun_target")==0)
        {
            /* 转发目标: 0-本机web, 1~6-摄像机 1~6; 是否已配置摄像机走 app 层现成的 app_get_camera_function()(未配置返回非 0) */
            if((strlen(pcValue[i]) == 1) && (pcValue[i][0] >= '0') && (pcValue[i][0] <= (char)('0' + CAM_TUNNEL_CAM_MAX)))
            {
                uint8_t t = (uint8_t)(pcValue[i][0] - '0');
                uint8_t tip[4] = {0};

                if((t == 0) || (app_get_camera_function(tip, (uint8_t)(t - 1)) == 0))
                {
                    param.mode = t;
                    got[4] = 1;
                }
                else
                {
                    ok = 0;          /* 选了未配置摄像机的位置 */
                }
            }
            else
            {
                ok = 0;
            }
        }
    }

    for(i = 0; i < 5; i++)
    {
        if(got[i] == 0)
        {
            ok = 0;         /* 五项必须齐全 */
        }
    }

    if(ok != 0)
    {
        app_set_tunnel_param_function(param);
        set_return_status_function(0,(uint8_t*)"\"SUCCESS!\"");
    }
    else
    {
        set_return_status_function(PARAMETER_ERROR_NUM,(uint8_t*)PARAMETER_ERROR_STR);
    }
    return 0;
}

/*
*********************************************************************************************************
*    函 数 名: setting_snmp_function
*    功能说明: 设置SNMP参数
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
static int8_t setting_snmp_function(char *pcParam[], char *pcValue[],uint8_t i)
{
    snmp_oid_t *param = app_get_snmp_oid_function();
    uint8_t len = 0;
    uint8_t ber_buf[40] = {0};
    int snmp_type = 0;
    int snmp_cmd = 0;
    uint8_t modified = 0;

    /* 解析参数名格式: s{type}_{cmd}，例如 s0_0, s1_5, s3_2, s4_4 */
    if (sscanf(pcParam[i], "s%d_%d", &snmp_type, &snmp_cmd) != 2) {
        return 0;  /* 不是新格式，跳过 */
    }

    uint32_t val_len = strlen((const char*)pcValue[i]);

    if (snmp_type <= 2)  /* IPC: 海康(0), 大华(1), 宇视(2) */
    {
        if (snmp_cmd < IPC_OID_MAX) 
        {
            memset(param->ipc_oid[snmp_type][snmp_cmd],0,sizeof(param->ipc_oid[snmp_type][snmp_cmd]));
            memcpy(param->ipc_oid[snmp_type][snmp_cmd],pcValue[i], val_len < 40 ? val_len : 39);
            len = snmp_oid_str_to_ber(param->ipc_oid[snmp_type][snmp_cmd],ber_buf,40);
            if(len > 0) 
            {
                memset(param->ipc_oid_ber[snmp_type][snmp_cmd],0,sizeof(param->ipc_oid_ber[snmp_type][snmp_cmd]));
                memcpy(param->ipc_oid_ber[snmp_type][snmp_cmd],ber_buf,len);
                param->ipc_ber_len[snmp_type][snmp_cmd] = len;
            }
            modified = 1;
        }
    }
    else if(snmp_type == 3)  /* 光猫 */
    {
        if(snmp_cmd < ONV_OID_MAX) 
        {
            memset(param->onv_oid[0][snmp_cmd],0,sizeof(param->onv_oid[0][snmp_cmd]));
            memcpy(param->onv_oid[0][snmp_cmd],pcValue[i], val_len < 40 ? val_len : 39);
            len = snmp_oid_str_to_ber(param->onv_oid[0][snmp_cmd],ber_buf,40);
            if(len > 0) 
            {
                memset(param->onv_oid_ber[0][snmp_cmd],0,sizeof(param->onv_oid_ber[0][snmp_cmd]));
                memcpy(param->onv_oid_ber[0][snmp_cmd],ber_buf,len);
                param->onv_ber_len[0][snmp_cmd] = len;
            }
            modified = 1;
        }
    }
    else if(snmp_type == 4)  /* 交换机 */
    {
        if(snmp_cmd < SW_OID_MAX) 
        {
            memset(param->switch_oid[0][snmp_cmd],0,sizeof(param->switch_oid[0][snmp_cmd]));
            memcpy(param->switch_oid[0][snmp_cmd],pcValue[i], val_len < 40 ? val_len : 39);
            len = snmp_oid_str_to_ber(param->switch_oid[0][snmp_cmd],ber_buf,40);
            if(len > 0) 
            {
                memset(param->switch_oid_ber[0][snmp_cmd],0,sizeof(param->switch_oid_ber[0][snmp_cmd]));
                memcpy(param->switch_oid_ber[0][snmp_cmd],ber_buf,len);
                param->switch_ber_len[0][snmp_cmd] = len;
            }
            modified = 1;
        }
    }
    if(modified) {
        app_set_save_infor_function(SAVE_FLAG_SNMP_OID);
    }
    return 0;
}
/*
*********************************************************************************************************
*    函 数 名: httpd_cgi_snmp_function
*    功能说明: SNMP设置
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
int8_t httpd_cgi_snmp_function(int iNumParams, char *pcParam[], char *pcValue[])
{
    uint8_t i   = 0;
    int8_t  ret = 0;
    
    if (strcmp(pcValue[0] , "snmp_save")==0)
    {
        for (i=1; i< (iNumParams); i++)
        {
            // // 打印pcParam[i]
            // printf("pcParam[%d] = %s\n",i,pcParam[i]);
            // // 打印pcValue[i]
            // printf("pcValue[%d] = %s\n",i,pcValue[i]);
            ret = setting_snmp_function(pcParam,pcValue,i);
            if(ret != 0)
            {
                set_return_status_function(PARAMETER_ERROR_NUM,(uint8_t*)PARAMETER_ERROR_STR);
                break;
            }
            else
            {
                if(i == iNumParams-1) {
                    set_return_status_function(0,(uint8_t*)"\"SUCCESS!\"");
                    vTaskDelay(100);    
                }
            }
        }
        return 0;
    }
    return -1;
}
/*
*********************************************************************************************************
*    函 数 名: setting_snmp_test_function
*    功能说明: 测试SNMP
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
static int8_t setting_snmp_test_function(char *pcParam[], char *pcValue[],uint8_t i)
{
    static int snmp_type = 0;
    
    if (strcmp(pcParam[i] , "dev_type")==0) // SNMP类型
    {
        snmp_type = atoi(pcValue[i]);
        app_set_com_send_flag_function(CR_QUERY_SNMP_INFO,snmp_type);
    }
    return 0;
}
/*
*********************************************************************************************************
*    函 数 名: httpd_cgi_snmp_test_function
*    功能说明: SNMP测试
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
int8_t httpd_cgi_snmp_test_function(int iNumParams, char *pcParam[], char *pcValue[])
{
    uint8_t i   = 0;
    int8_t  ret = 0;
    
    if (strcmp(pcValue[0] , "snmp_send")==0)
    {
        for (i=1; i< (iNumParams); i++)
        {
            ret = setting_snmp_test_function(pcParam,pcValue,i);
            if(ret != 0)
            {
                set_return_status_function(PARAMETER_ERROR_NUM,(uint8_t*)PARAMETER_ERROR_STR);
                break;
            }
            else
            {
                if(i == iNumParams-1) {
                    set_return_status_function(0,(uint8_t*)"\"SUCCESS!\"");
                    vTaskDelay(100);    
                }
            }
        }
        return 0;
    }
    return -1;
}
/*
*********************************************************************************************************
*    函 数 名: httpd_cgi_update_function
*    功能说明: 更新函数
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
int8_t httpd_cgi_update_function(int iNumParams, char *pcParam[], char *pcValue[])
{
    if (strcmp(pcValue[0] , "updatelwip")==0) {
        if( update_get_mode_function() != UPDATE_MODE_NULL) {
            set_return_status_function(0,(uint8_t*)"\"UPDATING!\"");
        } else {
            update_set_update_mode(UPDATE_MODE_LWIP);
            set_return_status_function(0,(uint8_t*)"\"SUCCESS!\"");
        }
        return 0;
    }
    
    if (strcmp(pcValue[0] , "updategprs")==0) {
        if( update_get_mode_function() != UPDATE_MODE_NULL) {
            set_return_status_function(0,(uint8_t*)"\"UPDATING!\"");
        } else {
            update_set_update_mode(UPDATE_MODE_GPRS);
            set_return_status_function(0,(uint8_t*)"\"SUCCESS!\"");
        }
        return 0;
    }
    if (strcmp(pcValue[0] , "update_ota")==0) 
    {
        if( update_get_mode_function() != UPDATE_MODE_NULL) {
            set_return_status_function(0,(uint8_t*)"\"UPDATING!\"");
        } 
        else 
        {
            /* 自动选择可用网口: 优先有线 */
            if(eth_get_tcp_status() == 2)  // 有线在线
            {
                update_set_update_mode(UPDATE_MODE_LWIP);
                set_return_status_function(0,(uint8_t*)"\"SUCCESS!\"");
            }
            else if(gsm_get_network_connect_status_function() == 1)  // 无线在线
            {
                update_set_update_mode(UPDATE_MODE_GPRS);
                set_return_status_function(0,(uint8_t*)"\"SUCCESS!\"");
            }
            else
            {
                set_return_status_function(0,(uint8_t*)"\"NO NETWORK!\"");
            }
        }
        return 0;
    }    
    return -1;
}

/*
*********************************************************************************************************
*    函 数 名: httpd_cgi_system_function
*    功能说明: 系统相关设置
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
int8_t httpd_cgi_system_function(int iNumParams, char *pcParam[], char *pcValue[])
{
    /* 恢复出厂设置 */
    if (strcmp(pcValue[0] , "reset")==0)
    {
        app_set_reset_function();
        set_return_status_function(0,(uint8_t*)"\"SUCCESS!\"");
        vTaskDelay(100);
        return 0;
    }
    
    /* 系统重启 */
    if (strcmp(pcValue[0] , "reboot")==0)
    {
        set_return_status_function(0,(uint8_t*)"\"SUCCESS!\"");
//        set_reboot_time_function(1000);
        app_system_softreset();
        return 0;
    }
    
    /* 擦除W25Q128 */
    if (strcmp(pcValue[0] , "eacres")==0)
    {
        set_return_status_function(0,(uint8_t*)"\"SUCCESS!\"");
        sf_EraseChip();
//        set_reboot_time_function(1000);
        app_system_softreset();
        return 0;
    }

    /* 读取基站定位信息 */
    if (strcmp(pcValue[0] , "lbsgps")==0)
    {
        set_return_status_function(0,(uint8_t*)"\"SUCCESS!\"");
        return 0;
    }
    
    if ( strcmp(pcValue[0] , "loginInit")==0 ) {
        set_return_status_function(0,(uint8_t*)"[\"root\",\" \"]");
        return 0;
    }
    // 搜索摄像头
    if ( strcmp(pcValue[0] , "carema")==0 ) {
        set_return_status_function(0,(uint8_t*)"\"SUCCESS!\"");
        app_set_com_send_flag_function(CR_QUERY_IPC_IP,1);
        return 0;
    }
    // 获取SNMP参数
    if ( strcmp(pcValue[0] , "snmpcamera1")==0 ) {
        set_return_status_function(0,(uint8_t*)"\"SUCCESS!\"");
        app_set_com_send_flag_function(CR_QUERY_SNMP_INFO,1);
        return 0;
    }
    // 打印日志
    if(strcmp(pcValue[0] , "printlog")==0)
    {
        set_return_status_function(0,(uint8_t*)"\"SUCCESS!\"");
        log_print_all_function();
        return 0;
    }
    // 打印日志信息
    if ( strcmp(pcValue[0] , "printloginfo")==0 ) {
        set_return_status_function(0,(uint8_t*)"\"SUCCESS!\"");
        log_print_dir_function();
        return 0;
    }
    // 打印mib信息
    if ( strcmp(pcValue[0] , "printmib")==0 ) {
        set_return_status_function(0,(uint8_t*)"\"SUCCESS!\"");
        log_print_meta_function();
        return 0;
    }
    // 清除全部日志批次(current+pending)
    if ( strcmp(pcValue[0] , "clearcurrent")==0 ) {
        set_return_status_function(0,(uint8_t*)"\"SUCCESS!\"");
        log_clear_current_function();
        return 0;
    }
    // 文件上传
    if ( strcmp(pcValue[0] , "uploadfile")==0 ) {
        set_return_status_function(0,(uint8_t*)"\"SUCCESS!\"");
        if(gsm_get_network_connect_status_function() != 0)
            upload_set_upload_mode(UPLOAD_MODE_GPRS);
        else
            printf("gsm is not connect!!!\n");

        if(eth_get_tcp_status() == LWIP_TCP_CONNECT)
            upload_set_upload_mode(UPLOAD_MODE_LWIP);
        else
            printf("eth is not connect!!!\n");
        return 0;
    }
    return -1;
}

/*
*********************************************************************************************************
*    函 数 名: httpd_cgi_photo_function
*    功能说明: WEB 拍照测试页：收到 photo_take 后执行一次 OV5640 JPEG 拍照
*    形    参: iNumParams : 参数个数
*              pcParam    : 参数名数组
*              pcValue    : 参数值数组，pcValue[0] 为 btntype
*    返 回 值: 0=本函数已处理，-1=不是本模块的请求
*********************************************************************************************************
*/
int8_t httpd_cgi_photo_function(int iNumParams, char *pcParam[], char *pcValue[])
{
    uint8_t ret;

    (void)iNumParams;
    (void)pcParam;

    if (strcmp(pcValue[0], "photo_take") != 0)
    {
        return -1;
    }

    ret = ov5640_photo_capture();

    switch (ret)
    {
        case 0:
            set_return_status_function(0, (uint8_t *)"\"OK\"");
            break;
        case 1:
            set_return_status_function(PARAMETER_ERROR_NUM, (uint8_t *)"\"OV5640 init fail\"");
            break;
        case 2:
            set_return_status_function(PARAMETER_ERROR_NUM, (uint8_t *)"\"DCI frame timeout\"");
            break;
        case 3:
            set_return_status_function(PARAMETER_ERROR_NUM, (uint8_t *)"\"JPEG buffer overflow\"");
            break;
        case 4:
            set_return_status_function(PARAMETER_ERROR_NUM, (uint8_t *)"\"No JPEG SOI/EOI\"");
            break;
        case 5:
            set_return_status_function(PARAMETER_ERROR_NUM, (uint8_t *)"\"SD card not mounted\"");
            break;
        case 6:
            set_return_status_function(PARAMETER_ERROR_NUM, (uint8_t *)"\"SD write failed\"");
            break;
        default:
            set_return_status_function(PARAMETER_ERROR_NUM, (uint8_t *)"\"photo failed\"");
            break;
    }

    return 0;
}

/*
*********************************************************************************************************
*    函 数 名: httpd_cgi_elock_function
*    功能说明: WEB 传感器页：收到 elock_unlock 后执行一次电磁锁点动开锁(1s 后自动恢复)
*    形    参: iNumParams : 参数个数
*              pcParam    : 参数名数组
*              pcValue    : 参数值数组，pcValue[0] 为 btntype
*    返 回 值: 0=本函数已处理，-1=不是本模块的请求
*********************************************************************************************************
*/
int8_t httpd_cgi_elock_function(int iNumParams, char *pcParam[], char *pcValue[])
{
    (void)iNumParams;
    (void)pcParam;

    if (strcmp(pcValue[0], "elock_unlock") != 0)
    {
        return -1;
    }

    elock_unlock();
    set_return_status_function(0, (uint8_t *)"\"开锁指令已发送\"");
    return 0;
}

/* 十六进制串校验：允许空串；allow_odd=0 时要求偶数长度，只含 0-9a-fA-F */
static uint8_t crypto_hex_text_ok(const char *s, uint16_t max_len, uint8_t allow_odd)
{
    uint16_t i, n = (uint16_t)strlen(s);
    if (n > max_len) return 0;
    if ((allow_odd == 0U) && ((n % 2U) != 0U)) return 0;
    for (i = 0; i < n; i++)
    {
        char c = s[i];
        if (!(((c >= '0') && (c <= '9')) || ((c >= 'a') && (c <= 'f')) || ((c >= 'A') && (c <= 'F')))) return 0;
    }
    return 1;
}

/*
*********************************************************************************************************
*    函 数 名: httpd_cgi_crypto_function
*    功能说明: 加密参数保存(btntype=crypto_save)：校验后写入 crypto_param_t 并落盘
*    形    参: pcParam/pcValue - 网页提交的参数名/值
*    返 回 值: 0-已处理 -1-不是本函数的请求
*********************************************************************************************************
*/
int8_t httpd_cgi_crypto_function(int iNumParams, char *pcParam[], char *pcValue[])
{
    crypto_param_t param;
    uint8_t ok = 1, i;
    uint8_t got_en = 0, got_alg = 0, got_mode = 0;

    if (strcmp(pcValue[0], "crypto_save") != 0) return -1;

    memcpy(&param, crypto_get_param(), sizeof(param));
    for (i = 1; i < (uint8_t)iNumParams; i++)
    {
        if (strcmp(pcParam[i], "crypto_en") == 0)
        {
            if ((strcmp(pcValue[i], "0") == 0) || (strcmp(pcValue[i], "1") == 0))
            {
                param.enable = (uint8_t)(pcValue[i][0] - '0');
                got_en = 1;
            }
            else ok = 0;
        }
        else if (strcmp(pcParam[i], "crypto_alg") == 0)
        {
            if ((strlen(pcValue[i]) == 1) && (pcValue[i][0] >= '0') && (pcValue[i][0] <= '3'))
            {
                param.alg = (uint8_t)(pcValue[i][0] - '0');
                got_alg = 1;
            }
            else ok = 0;
        }
        else if (strcmp(pcParam[i], "crypto_mode") == 0)
        {
            if ((strcmp(pcValue[i], "0") == 0) || (strcmp(pcValue[i], "1") == 0))
            {
                param.mode = (uint8_t)(pcValue[i][0] - '0');
                got_mode = 1;
            }
            else ok = 0;
        }
        else if (strcmp(pcParam[i], "crypto_key") == 0)
        {
            if (crypto_hex_text_ok(pcValue[i], CRYPTO_KEY_HEX_LEN, 0))
            {
                memset(param.key_hex, 0, sizeof(param.key_hex));
                strcpy(param.key_hex, pcValue[i]);
            }
            else ok = 0;
        }
        else if (strcmp(pcParam[i], "crypto_iv") == 0)
        {
            if (crypto_hex_text_ok(pcValue[i], CRYPTO_KEY_HEX_LEN, 0))
            {
                memset(param.iv_hex, 0, sizeof(param.iv_hex));
                strcpy(param.iv_hex, pcValue[i]);
            }
            else ok = 0;
        }
        else if (strcmp(pcParam[i], "crypto_n") == 0)
        {
            if (crypto_hex_text_ok(pcValue[i], CRYPTO_RSA_HEX_LEN, 0))
            {
                memset(param.rsa_n_hex, 0, sizeof(param.rsa_n_hex));
                strcpy(param.rsa_n_hex, pcValue[i]);
            }
            else ok = 0;
        }
        else if (strcmp(pcParam[i], "crypto_e") == 0)
        {
            if (crypto_hex_text_ok(pcValue[i], CRYPTO_RSA_E_HEX_LEN, 1))
            {
                memset(param.rsa_e_hex, 0, sizeof(param.rsa_e_hex));
                strcpy(param.rsa_e_hex, pcValue[i]);
            }
            else ok = 0;
        }
        else if (strcmp(pcParam[i], "crypto_d") == 0)
        {
            if (crypto_hex_text_ok(pcValue[i], CRYPTO_RSA_HEX_LEN, 0))
            {
                memset(param.rsa_d_hex, 0, sizeof(param.rsa_d_hex));
                strcpy(param.rsa_d_hex, pcValue[i]);
            }
            else ok = 0;
        }
    }

    if ((ok == 0) || (got_en == 0) || (got_alg == 0) || (got_mode == 0))
    {
        set_return_status_function(PARAMETER_ERROR_NUM, (uint8_t *)"\"crypto param invalid\"");
        return 0;
    }
    if ((param.enable != 0) && ((param.alg == CRYPTO_ALG_AES) || (param.alg == CRYPTO_ALG_SM4)) &&
        (strlen(param.key_hex) != CRYPTO_KEY_HEX_LEN))
    {
        set_return_status_function(PARAMETER_ERROR_NUM, (uint8_t *)"\"key must be 32 hex chars\"");
        return 0;
    }
    if ((param.enable != 0) && ((param.alg == CRYPTO_ALG_AES) || (param.alg == CRYPTO_ALG_SM4)) &&
        (param.mode == CRYPTO_MODE_CBC) && (strlen(param.iv_hex) != CRYPTO_KEY_HEX_LEN))
    {
        set_return_status_function(PARAMETER_ERROR_NUM, (uint8_t *)"\"iv must be 32 hex chars\"");
        return 0;
    }
    if ((param.enable != 0) && (param.alg == CRYPTO_ALG_RSA) &&
        ((strlen(param.rsa_n_hex) < 128) || (strlen(param.rsa_e_hex) == 0)))
    {
        set_return_status_function(PARAMETER_ERROR_NUM, (uint8_t *)"\"RSA N/E required\"");
        return 0;
    }

    if (crypto_set_param(&param) != 0)
    {
        set_return_status_function(PARAMETER_ERROR_NUM, (uint8_t *)"\"crypto save failed\"");
        return 0;
    }
    set_return_status_function(0, (uint8_t *)"\"crypto saved\"");
    return 0;
}

/*
*********************************************************************************************************
*    函 数 名: httpd_cgi_show_function
*    功能说明: 显示内容
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
int8_t httpd_cgi_show_function(char *pcValue[], uint16_t *data, uint8_t *buff)
{
    if ( strcmp(pcValue[0] , "systemStatus")==0 ) {    /* 系统状态 */
        *data = 0;
        httpd_ssi_system_status_function((char*)buff);
        return 0;
    }

    if ( strcmp(pcValue[0] , "VACollection")==0 ) {  // 电压电流
        *data = 0;
        httpd_ssi_volt_cur_data_collection_function((char*)buff);
        return 0;
    }
    if ( strcmp(pcValue[0] , "switchStatus")==0 ) {    /* 更新开关状态 */
        *data = 0;
        httpd_ssi_switch_status_function((char*)buff);
        return 0;
    }    
    if ( strcmp(pcValue[0] , "sensorCollection")==0 ) {  // 传感器数据
        *data = 0;
        httpd_ssi_sensor_data_collection_function((char*)buff);
        return 0;
    }
    
    if ( strcmp(pcValue[0] , "ThresholdData")==0 ) {    // 阈值
        *data = 0;
        httpd_ssi_threshold_seting_function((char*)buff);
        return 0;
    }        
    /* 北斗数据更新 */
    if (strcmp(pcValue[0], "BeidouData") == 0) {  
        *data = 0;
        httpd_ssi_bd_data_collection_function((char*)buff);  // 收集北斗数据
        return 0;
    }
    if ( strcmp(pcValue[0] , "systemSetting")==0 ) {    /* 系统设置 */
        *data = 0;
        httpd_ssi_system_seting_function((char*)buff);
        return 0;
    }

    if ( strcmp(pcValue[0] , "gprsSetting")==0 ) {    /* 无线网络信息 */
        *data = 0;
        httpd_ssi_nework_gprs_show_function((char*)buff);
        return 0;
    }

    if ( strcmp(pcValue[0] , "networkSetting")==0 ) {    /* 网络信息 */
        *data = 0;
        httpd_ssi_network_setting_function((char*)buff);
        return 0;
    }

    if ( strcmp(pcValue[0] , "caremaSetting")==0 ) {    /* 摄像头IP */
        *data = 0;
        httpd_ssi_carema_setting_function((char*)buff);
        return 0;
    }

    if ( strcmp(pcValue[0] , "carema_user")==0 ) {    /* 摄像头账号 */
        *data = 0;
        httpd_ssi_carema_user_function((char*)buff);
        return 0;
    }

    if ( strcmp(pcValue[0] , "snmp_set")==0 ) {    /* SNMP OID 配置 */
        *data = 0;
        httpd_ssi_snmp_oid_function((char*)buff);
        return 0;
    }

    /* 服务器信息 */
    if ( strcmp(pcValue[0] , "serverset")==0 ) {
        *data = 0;
        http_ssi_server_setting_function((char*)buff);
        return 0;
    }
    /* 更新地址 */
    if ( strcmp(pcValue[0] , "update_addr")==0 ) {
        *data = 0;
        http_ssi_update_addr_function((char*)buff);
        return 0;
    }    
    /* SD 存储信息 */
    if ( strcmp(pcValue[0] , "sdStorage")==0 ) {
        *data = 0;
        httpd_ssi_sd_storage_function((char*)buff);
        return 0;
    }
    /* 控制器参数页: 本机不采集控制器数据, 固定回 25 项"不支持"(原先无此分支, 回的是上一页签残留的数据) */
    if ( strcmp(pcValue[0] , "controllerData")==0 ) {
        *data = 0;
        httpd_ssi_controller_param_function((char*)buff);
        return 0;
    }
    /* 4G 隧道参数与运行状态(打开页面 / 点击"刷新状态") */
    if ( (strcmp(pcValue[0] , "tunnelSetting")==0) || (strcmp(pcValue[0] , "tunnel_refresh")==0) ) {
        *data = 0;
        httpd_ssi_tunnel_setting_function((char*)buff);
        return 0;
    }
    /* OV5640 拍照测试页状态(打开页面 / 点击"刷新状态") */
    if ( (strcmp(pcValue[0] , "cameraPhoto")==0) || (strcmp(pcValue[0] , "photo_refresh")==0) ) {
        *data = 0;
        httpd_ssi_camera_photo_function((char*)buff);
        return 0;
    }
    /* 加密配置参数与芯片状态 */
    if ( (strcmp(pcValue[0] , "cryptoSetting")==0) || (strcmp(pcValue[0] , "crypto_refresh")==0) ) {
        *data = 0;
        httpd_ssi_crypto_setting_function((char*)buff);
        return 0;
    }
    return -1;
}
