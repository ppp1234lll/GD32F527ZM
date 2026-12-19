/*
*********************************************************************************************************
*    函 数 名: 4G无线通信任务
*    功能说明: gsm.c
*    形    参: V1.6
*    返 回 值: AT Socket 业务主循环；configUSE_ECM_TEST=1 时改为 ECM 配置/拨号验证
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-11-27   zb/zh    新增 ECM 拨号配置验证任务(configUSE_ECM_TEST)
*        V1.1    2026-11-27   zb/zh    改用 GPRS_ECM.h, ECM 验证任务先初始化 USB 主机(ECM 网卡)
*        V1.2    2026-11-27   zb/zh    usb_host.h 随驱动迁至 CherryUSB/app/net, 改用中间件包含路径
*        V1.3    2026-11-27   zb/zh    驱动文件改名为 usb_ecm.c/usb_ecm.h, 包含路径同步
*        V1.4    2026-11-27   zb/zh    整文件按 configUSE_ECM_COMM 条件编译, ECM 模式由 gsm_ecm.c 接管
*        V1.5    2026-11-27   zb/zh    注释同步: ECM 实现文件改名 gsm_ecm.c
*        V1.6    2026-11-28   zb/zh    模块发送成功后上报 SR_SENT(原来发送失败才通知), 供发送任务判定报文已完成
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/
#include "appconfig.h"      /* 先取 configUSE_ECM_COMM, 决定本文件是否参与编译 */

#if (configUSE_ECM_COMM == 0)   /* AT 指令 Socket 方案: 与 gsm_ecm.c 二选一 */

#include "main.h"
#include "./Driver/inc/GPRS.h"

#if (configUSE_ECM_TEST == 1)
#include "./Driver/inc/GPRS_ECM.h"
#include "usb_ecm.h"
#endif

#define GSM_GET_GPS_TIME (90*1000) // 90s
#define GSM_DET_STATUS_TIME (60*100) // 60s
#define GSM_START_RUN_TIME (60*60*100) // 1h

typedef struct
{
    #ifdef WIRED_PRIORITY_CONNECTION
    uint8_t tcp_cmd;        // 1-允许TCP连接 0-禁止tcp连接
    #endif
    uint8_t tcp_status;     // tcp连接状态
    uint8_t tcp_error_cnt;  // 连接错误计数
    struct {
        uint8_t module;     // 模块重启
        uint8_t network;    // 连接重启
    } reset;   
} gsm_operate_t;

gsm_operate_t sg_gsmoperate_t;
uint8_t  *sg_gsm_buff;
uint16_t sg_gsm_flag   = 0;
uint8_t sg_gsm_log[128];
uint16_t sg_gsm_log_len = 0;;

/* 统一回收所有已完成的无线(GSM)后台任务: 在 gsm 任务(外部)上下文删除, 立即释放栈/TCB,
 * 避免任务自删除延迟回收造成的堆积/碎片与重建失败 */
static void gsm_reap_stopped_tasks(void)
{
    update_gsm_delete();
    upload_gsm_delete();
}
/*
*********************************************************************************************************
*    函 数 名: gsm_task_function
*    功能说明: gsm功能函数
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
void gsm_task_function(void)
{
    uint32_t status_count = 0;
    
    #ifdef WIRELESS_PRIORITY_CONNECTION
    /* 判断网络模式 */
    if(app_get_network_mode() == SERVER_MODE_LWIP) {
        eth_set_tcp_cmd(1);
    }
    #endif
    
  /* 检测函数 */
    gprs_init_function();

__RESET:
    led_control_function(LD_GPRS,LD_OFF);

    memset(&sg_gsmoperate_t,0,sizeof(gsm_operate_t));
    gprs_deinit_function(); // 清除数据再进行初始化
    static uint32_t s_log_tick = 0;

    s_log_tick = HAL_GetTick();

    while(gprs_status_check_function() == 1) 
    {
        FeedFwdgt();    
        vTaskDelay(100);

        if(HAL_GetTick() - s_log_tick >= 1800000)  /* 30分钟保存一次 */
        {
            s_log_tick = HAL_GetTick();
            gsm_get_log_function();
            log_device_write(sg_gsm_log, sg_gsm_log_len);
        }
    }
    /* 模块状态检测 */
    if( gprs_get_module_status_function() != 1) 
    {
        /* 模块初始化失败 */
        #ifdef WIRELESS_PRIORITY_CONNECTION
        eth_set_tcp_cmd(1); // 启动有线网
        #endif
        goto __RESET;
    }
    /* 初始化成功 - 指示灯亮 */
    led_control_function(LD_GPRS,LD_ON);
    
    /* 执行主功能函数 */
    while(1)
    {
        gsm_reap_stopped_tasks();   // 同步回收已完成的无线后台任务(立即释放栈/TCB)
        gprs_sim_status_monitoring_function();
        gprs_csq_status_monitoring_function();
        /* 查看是否允许无线网络连接 */
        if( (app_get_network_mode() != SERVER_MODE_LWIP ))    
        {
            /* DATA 业务始终运行, OTA/Upload 不阻塞主链路:
             * 驱动层 g_gprs_at_mutex 递归锁串行化每条 AT 往返, rtcp URC 按 client_id 优先分发,
             * per-link disconn 独立标记, 三链路可在单 UART 上安全时分并行 */
            gsm_tcp_control_function();    // tcp连接
            gsm_reset_task_function();     // 重启软件

            if(sg_gsmoperate_t.tcp_status == 1 && (sg_gsm_flag&0x8000))        /* 数据发送 */
            {
                uint8_t send_ret;

                send_ret = gprs_network_data_send_function(sg_gsm_buff,(sg_gsm_flag&0x7fff));
                sg_gsm_flag = 0;
                if(send_ret == GPRS_SEND_DISCONN)
                {
                    /* 550(TCP发送失败)通常是模块意外重启,程序仍以为连接正常;
                     * 断开链路、置 tcp_status=0, 由 gsm_tcp_control_function() 接管:
                     *   其内部有 CEREG 检测 → 网络异常则触发模块重启;
                     *               CEREG 正常则直接重连。 */
                    gprs_network_disconnect_function(GPRS_LINK_DATA);
                    sg_gsmoperate_t.tcp_status = 0;
                    app_set_send_result_function(SR_SEND_ERROR);
                }
                else if(send_ret == GPRS_SEND_OK)
                {
                    /* 已交给模块发出: 不等平台回复的报文(设备对平台指令的应答)到此完成 */
                    app_set_send_result_function(SR_SENT);
                }
                else
                {
                    app_set_send_result_function(SR_SEND_ERROR);
                }
            }


            if(update_get_mode_function() == UPDATE_MODE_GPRS)
            {
                update_gsm_task_create();
            }
            else if(upload_get_mode_function() == UPLOAD_MODE_GPRS)
            {
                upload_gsm_task_create();
            }
        }
        /* 模块状态监测-只有在tcp功能未启动时监测 */
        #ifdef WIRED_PRIORITY_CONNECTION
        if((++status_count) > GSM_DET_STATUS_TIME && sg_gsmoperate_t.tcp_cmd == 0)
        #else
        if((++status_count) > GSM_DET_STATUS_TIME && sg_gsmoperate_t.tcp_status == 0) 
        #endif
        {  
            status_count = 0;

            if(gprs_network_status_monitoring_function() != 0) 
            {
                /* 网络注册有问题,需要重启模块*/
                gprs_module_restart_function();
                gsm_set_module_reset_function();
            }
        } 
        else 
        {
            status_count = 0;
        }
        
        /* 需要重新挂载 */
        if( gprs_get_module_status_function() != 1 || sg_gsmoperate_t.reset.module != 0 )
        {
            #ifdef WIRELESS_PRIORITY_CONNECTION
            eth_set_tcp_cmd(1);
            #endif
            gprs_module_restart_function();
            sg_gsmoperate_t.reset.module = 0;
            goto __RESET;
        }

        FeedFwdgt();
        vTaskDelay(10);  // 延时10ms
    }
}

/*
*********************************************************************************************************
*    函 数 名: gsm_tcp_control_function
*    功能说明: tcp控制函数
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
void gsm_tcp_control_function(void)
{
    struct  remote_ip *remote  = app_get_remote_network_function();
    static  uint8_t flag   = 0;
    uint8_t ret        = 0;
    
        
    /* 检测tcp状态:tcp未连接 且 tcp被允许连接 */
    #ifdef WIRED_PRIORITY_CONNECTION
    if(sg_gsmoperate_t.tcp_status == 0 && sg_gsmoperate_t.tcp_cmd == 1) 
    {
    #endif
    #ifdef WIRELESS_PRIORITY_CONNECTION
    if(sg_gsmoperate_t.tcp_status == 0) 
    {
    #endif
        if(flag == 0) {
            /* 进行状态监测 */
            if(gprs_network_status_monitoring_function() != 0) 
            {
                /* 网络注册有问题,需要重启模块*/
                gprs_module_restart_function();
                gsm_set_module_reset_function();
                led_control_function(LD_GPRS,LD_OFF);
                return;
            }
            flag = 1;
        }
        
        if(remote->outside_port == 0 || remote->outside_iporname[0] == 0 ||
            (strcmp((char*)remote->outside_iporname,"0.0.0.0")==0)) { 
            /* 地址不符合连接需求，不进行连接 */
            #ifdef WIRED_PRIORITY_CONNECTION
            sg_gsmoperate_t.tcp_cmd = 0;
            #else
            eth_set_tcp_cmd(1);
            led_control_function(LD_GPRS,LD_ON);
            #endif
        } 
        else 
        {
            /* 连接主线路 */
            gprs_network_disconnect_function(GPRS_LINK_DATA);
            ret = gprs_network_connect_server((uint8_t *)remote->outside_iporname, remote->outside_port, GPRS_LINK_DATA);

            if(ret == GPRS_SEND_OK)                       // 连接成功
            {
                #ifdef WIRELESS_PRIORITY_CONNECTION
                eth_set_tcp_cmd(0);
                #endif            
                led_control_function(LD_GPRS,LD_FLICKER);
                sg_gsmoperate_t.tcp_status = 1;
                app_send_once_heart_infor();  // 发送一次心跳
                update_status_detection();  // 更新状态检测
            }
            else                               // 连接失败
            {
                led_control_function(LD_GPRS,LD_ON);
                sg_gsmoperate_t.tcp_status = 0;
                sg_gsmoperate_t.tcp_error_cnt++;
                if(sg_gsmoperate_t.tcp_error_cnt > GSM_TCP_CONNECT_TIME)
                {
                    sg_gsmoperate_t.tcp_error_cnt = 0;
                    /* 需要对sim800c进行初始化 */
                    gprs_module_restart_function();
                    gsm_set_module_reset_function();
                }
            }
        }
    }
    #ifdef WIRED_PRIORITY_CONNECTION
    /* tcp连接被拒绝 */
    if(sg_gsmoperate_t.tcp_cmd == 0 && sg_gsmoperate_t.tcp_status == 1)
    {
        gprs_network_disconnect_function(GPRS_LINK_DATA);
    }
    #endif
    #ifdef WIRED_PRIORITY_CONNECTION
    if(sg_gsmoperate_t.tcp_cmd == 0) {
        flag = 0;
    }
    #else 
    if(sg_gsmoperate_t.tcp_status == 0) 
    {
        flag = 0;
    }
    #endif
}

/*
*********************************************************************************************************
*    函 数 名: gsm_reset_task_function
*    功能说明: 重启任务函数
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
void gsm_reset_task_function(void)
{
    if(sg_gsmoperate_t.reset.network != 0) 
    {
        sg_gsmoperate_t.reset.network = 0;
        /* 断开网络连接 */
        gprs_network_disconnect_function(GPRS_LINK_DATA);
        sg_gsmoperate_t.tcp_status = 0;
    }
}

#ifdef WIRED_PRIORITY_CONNECTION
/*
*********************************************************************************************************
*    函 数 名: gsm_set_tcp_cmd
*    功能说明: 设置tcp功能状态
*    形    参: @cmd        : 0：停止 1：启动
*    返 回 值: 
*********************************************************************************************************
*/
void gsm_set_tcp_cmd(uint8_t cmd)
{
    sg_gsmoperate_t.tcp_cmd = cmd;
}
#endif

/*
*********************************************************************************************************
*    函 数 名: gsm_send_tcp_data
*    功能说明: 数据发送函数
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
void gsm_send_tcp_data(uint8_t *data, uint16_t size)
{
    sg_gsm_buff = data;
    sg_gsm_flag = size + 0x8000;
}

const char gsm_moduble_init[]   = {0x20,0xe5,0xb7,0xb2,0xe6,0x8c,0x82,0xe8,0xbd,0xbd,0x20,0x00}; // 已挂在
const char gsm_moduble_uninit[] = {0x20,0xe6,0x9c,0xaa,0xe6,0x8c,0x82,0xe8,0xbd,0xbd,0x20,0x00}; // 未挂在
const char gsm_find_signal[]    = {0xe6,0x9f,0xa5,0xe6,0x89,0xbe,0xe4,0xbf,0xa1,0xe5,0x8f,0xb7,0x20,0x00}; // 查找信号
const char gsm_find_sim[]       = {0xe6,0x9f,0xa5,0xe6,0x89,0xbe,0x53,0x49,0x4d,0x20,0x00};      // 查找sim   
const char gsm_find_network[]   = {0xe6,0xb3,0xa8,0xe5,0x86,0x8c,0xe7,0xbd,0x91,0xe7,0xbb,0x9c,0x20,0x00};  // 注册网络
const char gsm_find_time[]      = {0xe5,0x90,0x8c,0xe6,0xad,0xa5,0xe6,0x97,0xb6,0xe9,0x97,0xb4,0x20,0x00};  // 同步时间
const char gsm_find_module[]    = {0xe6,0xa8,0xa1,0xe5,0x9d,0x97,0xe5,0x88,0x9d,0xe5,0xa7,0x8b,0xe5,0x8c,0x96,0x20,0x00};   // 模块初始化
const char gsm_start_network[]  = {0xe6,0xbf,0x80,0xe6,0xb4,0xbb,0xe7,0xbd,0x91,0xe7,0xbb,0x9c,0x00};    // 启动服务

const char gsm_find_cfun[]      = {0xe6,0x9f,0xa5,0xe8,0xaf,0xa2,0xe5,0x8d,0x8f,0xe8,0xae,0xae,0xe6,0xa0,0x88,0x00};// 查询协议栈 
const char gsm_find_mipcall[]   = {0xe6,0x9f,0xa5,0xe8,0xaf,0xa2,0xe6,0x8b,0xa8,0xe5,0x8f,0xb7,0xe7,0x8a,0xb6,0xe6,0x80,0x81,0x00};// 查询拨号状态               // 启动服务

/*
*********************************************************************************************************
*    函 数 名: gsm_gst_init_status_function
*    功能说明: 获取gsm工作状态:
*    形    参: @buff        : 数据指针
*    返 回 值: 0-信号强度 1-入网地址 2-拨号状态
*********************************************************************************************************
*/
uint8_t  gsm_gst_init_status_function(uint8_t sel)
{
    uint8_t ret = 0; /* 告警原因：switch 的 default 分支未给 ret 赋值，会导致返回未初始化值 */
    switch(sel)
    {
        case 0:
            ret = gprs_get_csq_function();
        break;
        case 1:                
            if(gprs_get_module_status_function() == 0)     
                ret =  gprs_get_module_init_state();
            else
                ret =  6;
            break;
        default: break;
        }
    return ret;
}

/*
*********************************************************************************************************
*    函 数 名: gsm_gst_run_status_function
*    功能说明: 获取gsm工作状态:
*    形    参: @buff        : 数据指针
*    返 回 值: 0-信号强度 1-入网地址 2-拨号状态
*********************************************************************************************************
*/
void gsm_gst_run_status_function(char *buff, uint8_t sel)
{
    uint8_t ret = 0;
    
    switch(sel) {
        case 0:
            sprintf(buff,"%d",gprs_get_csq_function());
        
            break;
        case 1:
            if(gprs_get_module_status_function() == 0) {

            ret = gprs_get_module_init_state();

            switch(ret) 
            {
                case 0: // 模块初始化
                    sprintf(buff,"%s",gsm_find_module);
                    break;
                case 1: // 查找SIM卡
                    sprintf(buff,"%s",gsm_find_sim);
                    break;
                case 6: // 查询协议栈
                    sprintf(buff,"%s",gsm_find_cfun);
                    break;
                case 2: // 查找信号
                    sprintf(buff,"%s",gsm_find_signal);
                    break;
                case 3: // 注册网络
                    sprintf(buff,"%s",gsm_find_network);
                    break;
                case 4: // 同步时间
                    sprintf(buff,"%s",gsm_find_time);
                    break;
                case 7: // 查询拨号状态
                    sprintf(buff,"%s",gsm_find_mipcall);
                    break;
                case 5: // 激活网络
                    sprintf(buff,"%s",gsm_start_network);
                    break;
                default: // 未挂载
                    sprintf(buff,"%s",gsm_moduble_uninit);
                    break;
            }
        } 
        else 
        {
            sprintf(buff,"%s",gsm_moduble_init);
        }
        break;
        case 2: // 入网IP
            sprintf(buff,"%s",(char *)gprs_get_ip_addr_function());
        break;
        default:
            break;
    }
}

/*
*********************************************************************************************************
*    函 数 名: gsm_get_sim_ccid_function
*    功能说明: 获取sim卡的序列号
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
uint8_t *gsm_get_sim_ccid_function(void)
{
    return gprs_get_ccid_function();
}


/*
*********************************************************************************************************
*    函 数 名: gsm_get_network_connect_status_function
*    功能说明: 获取网络连接状态
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
uint8_t gsm_get_network_connect_status_function(void)
{
    return sg_gsmoperate_t.tcp_status;
}

/*
*********************************************************************************************************
*    函 数 名: gsm_set_network_reset_function
*    功能说明: 连接重置
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
void gsm_set_network_reset_function(void)
{
    sg_gsmoperate_t.reset.network = 1;
}

/*
*********************************************************************************************************
*    函 数 名: gsm_set_module_reset_function
*    功能说明: 通信模块重启设置
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
void gsm_set_module_reset_function(void)
{
    sg_gsmoperate_t.reset.module = 1;
}


/*
*********************************************************************************************************
*    函 数 名: gsm_get_log_function
*    功能说明: 获取模块日志数据
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
void gsm_get_log_function(void)
{
    gprs_log_t *log = NULL;

    log = (gprs_log_t *)gprs_get_log_function();

    sg_gsm_log_len = snprintf((char *)sg_gsm_log, sizeof(sg_gsm_log),
                    "INIT=%d;CEREG=%d;CSQ=%d;ERROR=%d",
                    log->init_step, log->cereg, log->csq, log->errors);
}

#if (configUSE_ECM_TEST == 1)
/*
*********************************************************************************************************
*    函 数 名: ecm_test_task_function
*    功能说明: ECM 拨号配置验证任务(不运行 AT Socket 业务)
*    形    参: 无
*    返 回 值: 无
*    说    明: 初始化模块 -> 判断/开启 ECM -> 拨号, 打印结果后常驻并周期打印状态
*********************************************************************************************************
*/
void ecm_test_task_function(void)
{
    uint8_t  dial_mode = 0;
    char     ip[16] = {0};
    uint32_t s_print_tick = 0;

    printf("\r\n===== ECM dial test start =====\r\n");

    /* 先启动 USB 主机: ECM 网卡枚举/注册 netif 由 USB 线程完成, 模块上电或重启后
     * USB 会重新枚举, 主机侧不需要重新初始化 */
    usb_host_init();

    gprs_ecm_init();

    while(gprs_ecm_status_check() == 1)
    {
        FeedFwdgt();
        vTaskDelay(100);
    }

    gprs_ecm_get_info(&dial_mode, ip);
    if(gprs_ecm_get_result() == 1)
    {
        printf("ECM test OK: net_mode=%d sim_type=%d dial_mode=%d ip=%s\r\n",
               gprs_ecm_get_net_mode(), gprs_ecm_get_sim_type(), dial_mode, ip);
        led_control_function(LD_GPRS, LD_ON);
    }
    else
    {
        printf("ECM test FAILED: net_mode=%d sim_type=%d dial_mode=%d ip=%s\r\n",
               gprs_ecm_get_net_mode(), gprs_ecm_get_sim_type(), dial_mode, ip);
        led_control_function(LD_GPRS, LD_OFF);
    }

    /* 验证任务常驻, 周期打印状态并喂狗 */
    while(1)
    {
        FeedFwdgt();
        if(HAL_GetTick() - s_print_tick >= 10000)
        {
            s_print_tick = HAL_GetTick();
            gprs_ecm_get_info(&dial_mode, ip);
            printf("ECM status: result=%d sim_type=%d dial_mode=%d ip=%s\r\n",
                   gprs_ecm_get_result(), gprs_ecm_get_sim_type(), dial_mode, ip);
        }
        vTaskDelay(1000);
    }
}
#endif

#else
/* ECM 模式: AT 方案整体屏蔽, 保留占位声明避免空翻译单元告警 */
typedef int gsm_at_module_disabled_t;
#endif /* configUSE_ECM_COMM == 0 */
