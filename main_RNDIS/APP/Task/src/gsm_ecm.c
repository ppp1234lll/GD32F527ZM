/*
*********************************************************************************************************
*    函 数 名: 4G ECM(USB网卡)通信任务
*    功能说明: gsm_ecm.c
*    形    参: V1.7
*    返 回 值: 基于 lwIP netconn 的 4G 业务链路(连接服务器/收发/重连/模块复位)
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-11-27   zb/zh    新增, configUSE_ECM_COMM=1 时替代 gsm.c 的 AT 业务链路
*        V1.1    2026-11-27   zb/zh    文件名由 ecm_comm 改为 gsm_ecm, 与 gsm.c 对应
*        V1.2    2026-11-28   zb/zh    DHCP 无 DNS 时公共 DNS 兜底; 连接失败打印地址/错误码;
*                                      地址未配置不再重启模块; 网页状态区分是否已连平台
*        V1.3    2026-11-28   zb/zh    增加服务器地址与发送请求打印, 定位"TCP已连但平台无数据"
*        V1.4    2026-11-28   zb/zh    精简打印: 去掉逐帧 tx 调试, 保留链路/连接/错误信息
*        V1.5    2026-11-28   zb/zh    发送重试耗尽触发重连时打印原因, 便于区分断线重连与应答超时重连
*        V1.6    2026-11-28   zb/zh    报文写入 TCP 成功后上报 SR_SENT, 供发送任务判定"不等平台回复"的报文已完成
*        V1.7    2026-12-04   zb/zh    RNDIS 网卡超时未就绪时自动把模块切回 ECM 并重启, 避免反复重启模块死循环
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/
#include "appconfig.h"      /* 先取 configUSE_ECM_COMM, 决定本文件是否参与编译 */

#if (configUSE_ECM_COMM == 1)   /* USB ECM 方案: 与 gsm.c 二选一 */

#include "main.h"
#include "./Task/inc/gsm_ecm.h"
#include "./Driver/inc/GPRS_ECM.h"
#include "usb_ecm.h"
#include "lwip/api.h"
#include "lwip/netif.h"
#include "lwip/ip_addr.h"
#include "lwip/dns.h"

#define ECM_COMM_TASK_DELAY_MS        10        /* 业务循环周期 */
#define ECM_COMM_RECV_TIMEOUT_MS      10        /* netconn 接收超时 */
#define ECM_COMM_RETRY_DELAY_MS       500       /* 连接失败后的重试间隔 */
#define ECM_COMM_CONNECT_FAIL_MAX     3         /* 连续失败次数, 达到后重启模块(与 gsm.c 一致) */
#define ECM_COMM_LINK_WAIT_MS         60000     /* 等待 ECM 网卡就绪的超时 */

/* ECM 业务链路状态 */
typedef struct
{
    volatile uint8_t  tcp_cmd;          /* 1-允许连接 0-禁止(有线优先模式由 eth 任务控制) */
    volatile uint8_t  tcp_status;       /* 1-已连接服务器 */
    volatile uint8_t  reset_network;    /* 请求断开重连 */
    volatile uint8_t  reset_module;     /* 请求重启模块 */
    volatile uint8_t  send_pending;     /* 有数据待发送 */
    uint8_t           * volatile send_buff; /* 待发送数据(由 send 任务保证生命周期) */
    volatile uint16_t send_len;
    uint8_t           connect_fail;     /* 连续连接失败次数 */
} ecm_comm_operate_t;

static ecm_comm_operate_t s_ecm_comm;
static struct netconn *s_ecm_conn = NULL;
static TickType_t s_retry_tick = 0;
static uint32_t s_cfg_log_tick = 0;

/*
*********************************************************************************************************
*	函 数 名: ecm_comm_link_close
*	功能说明: 关闭服务器连接并清状态(仅任务上下文调用)
*	形    参: 无
*	返 回 值: 无
*********************************************************************************************************
*/
static void ecm_comm_link_close(void)
{
    if(s_ecm_conn != NULL)
    {
        netconn_close(s_ecm_conn);
        netconn_delete(s_ecm_conn);
        s_ecm_conn = NULL;
    }
    s_ecm_comm.tcp_status = 0;
    s_ecm_comm.send_pending = 0;
    s_ecm_comm.send_len = 0;
}

/*
*********************************************************************************************************
*	函 数 名: ecm_comm_wait_module
*	功能说明: 等待模块初始化/拨号完成, 失败则自动重启后重试
*	形    参: 无
*	返 回 值: 无
*********************************************************************************************************
*/
static void ecm_comm_wait_module(void)
{
    for(;;)
    {
        while(gprs_ecm_status_check() == 1)
        {
            FeedFwdgt();
            vTaskDelay(100);
        }
        if(gprs_ecm_get_result() == GPRS_ECM_RESULT_OK)
        {
            return;
        }
        printf("[ECM] module init failed, restart...\r\n");
        gprs_ecm_restart();
    }
}

/*
*********************************************************************************************************
*	函 数 名: ecm_comm_wait_link
*	功能说明: 等待 ECM 网卡枚举并完成 DHCP; 超时则重启模块
*	形    参: 无
*	返 回 值: 无
*********************************************************************************************************
*/
static void ecm_comm_wait_link(void)
{
    uint32_t tick = HAL_GetTick();

    while(usb_ecm_link_ready() == 0)
    {
        FeedFwdgt();
        vTaskDelay(100);
        if((HAL_GetTick() - tick) >= ECM_COMM_LINK_WAIT_MS)
        {
            tick = HAL_GetTick();
        #if (configUSE_4G_RNDIS == 1)
            /* 模块已切成 RNDIS 却始终拿不到 IP: 反复重启模块不会改变 USB 模式, 只会死循环。
             * 首次超时就把模块切回 ECM 并重启, 由已验证过的 ECM 网卡继续承载业务。 */
            if(gprs_ecm_is_ecm_fallback() == 0)
            {
                printf("[4G] RNDIS netif not ready in %u ms, fallback to ECM\r\n",
                       (unsigned)ECM_COMM_LINK_WAIT_MS);
                gprs_ecm_fallback_to_ecm();
                ecm_comm_wait_module();
                continue;
            }
        #endif
            printf("[4G] netif not ready in %u ms, restart module\r\n", (unsigned)ECM_COMM_LINK_WAIT_MS);
            gprs_ecm_restart();
            ecm_comm_wait_module();
        }
    }
}

/*
*********************************************************************************************************
*	函 数 名: ecm_comm_dns_init
*	功能说明: 确保 lwIP 有可用 DNS(ECM 的 DHCP 未下发 DNS 时用公共 DNS 兜底)
*	形    参: 无
*	返 回 值: 无
*********************************************************************************************************
*/
static void ecm_comm_dns_init(void)
{
    ip_addr_t fallback;
    char d0[16] = {0};
    char d1[16] = {0};

    if(ip_addr_isany(dns_getserver(0)) != 0)
    {
        IP4_ADDR(&fallback, 223, 5, 5, 5);          /* 阿里 DNS */
        dns_setserver(0, &fallback);
        IP4_ADDR(&fallback, 114, 114, 114, 114);    /* 114 DNS */
        dns_setserver(1, &fallback);
        printf("[ECM] no DNS from DHCP, use 223.5.5.5/114.114.114.114\r\n");
    }

    ipaddr_ntoa_r(dns_getserver(0), d0, sizeof(d0));
    ipaddr_ntoa_r(dns_getserver(1), d1, sizeof(d1));
    printf("[ECM] dns0=%s dns1=%s\r\n", d0, d1);
}

/*
*********************************************************************************************************
*	函 数 名: ecm_comm_connect
*	功能说明: 连接远端服务器(绑定 ECM 网卡, 支持 IP 或域名)
*	形    参: 无
*	返 回 值: 0-成功 负数-失败
*********************************************************************************************************
*/
static int8_t ecm_comm_connect(void)
{
    struct remote_ip *remote = app_get_remote_network_function();
    ip_addr_t addr = {0};
    err_t err;
    uint8_t ifidx;

    if(remote == NULL)
    {
        return -1;
    }
    if((remote->outside_port == 0) || (remote->outside_iporname[0] == 0) ||
       (strcmp((char *)remote->outside_iporname, "0.0.0.0") == 0))
    {
        return -1;
    }

    if(ip4addr_aton((const char *)remote->outside_iporname, &addr) == 0)
    {
        err = netconn_gethostbyname((const char *)remote->outside_iporname, &addr);
        if(err != ERR_OK)
        {
            printf("[ECM] resolve %s failed(%d)\r\n", (char *)remote->outside_iporname, (int)err);
            return -2;
        }
    }

    s_ecm_conn = netconn_new(NETCONN_TCP);
    if(s_ecm_conn == NULL)
    {
        printf("[ECM] netconn_new failed\r\n");
        return -3;
    }

    /* 明确绑定 ECM 网卡: 有线优先模式下默认路由可能还指向 eth */
    ifidx = usb_ecm_get_netif_index();
    if(ifidx != 0)
    {
        (void)netconn_bind_if(s_ecm_conn, ifidx);
    }

    err = netconn_connect(s_ecm_conn, &addr, (u16_t)remote->outside_port);
    if(err != ERR_OK)
    {
        printf("[ECM] connect %s:%u failed(%d)\r\n",
               (char *)remote->outside_iporname, (unsigned)remote->outside_port, (int)err);
        netconn_delete(s_ecm_conn);
        s_ecm_conn = NULL;
        return -4;
    }

    netconn_set_recvtimeout(s_ecm_conn, ECM_COMM_RECV_TIMEOUT_MS);
    return 0;
}

/*
*********************************************************************************************************
*	函 数 名: ecm_comm_recv_poll
*	功能说明: 收取服务器下行数据并喂给业务组帧状态机(与 AT 方案同一入口)
*	形    参: 无
*	返 回 值: 无
*********************************************************************************************************
*/
static void ecm_comm_recv_poll(void)
{
    struct netbuf *recvbuf = NULL;
    struct pbuf *q;
    err_t err;

    if(s_ecm_conn == NULL)
    {
        return;
    }

    err = netconn_recv(s_ecm_conn, &recvbuf);
    if(err == ERR_OK)
    {
        for(q = recvbuf->p; q != NULL; q = q->next)
        {
            if(q->len > 0)
            {
                com_rx_feed(COM_CH_GSM, q->payload, q->len);
            }
        }
        netbuf_delete(recvbuf);
    }
    else if((err == ERR_CLSD) || (err == ERR_RST) || (err == ERR_ABRT))
    {
        printf("[ECM] server disconnected(%d)\r\n", (int)err);
        ecm_comm_link_close();
    }
    /* ERR_TIMEOUT: 本轮无数据, 正常 */
}

/*
*********************************************************************************************************
*	函 数 名: ecm_comm_link_allowed
*	功能说明: 是否允许建立 4G 连接(与原 gsm.c 的 tcp_cmd/网络模式判断一致)
*	形    参: 无
*	返 回 值: 1-允许 0-禁止
*********************************************************************************************************
*/
static uint8_t ecm_comm_link_allowed(void)
{
#ifdef WIRED_PRIORITY_CONNECTION
    if(app_get_network_mode() == SERVER_MODE_LWIP)
    {
        return 0;       /* 服务器配置为只走有线 */
    }
    return (uint8_t)(s_ecm_comm.tcp_cmd == 1);
#else
    return 1;           /* 无线优先: 始终允许 */
#endif
}

/*
*********************************************************************************************************
*	函 数 名: ecm_comm_task_function
*	功能说明: ECM 业务任务入口
*	形    参: 无
*	返 回 值: 无
*********************************************************************************************************
*/
void ecm_comm_task_function(void)
{
    char ip[16] = {0};
    err_t err;

    printf("\r\n===== ECM comm task start =====\r\n");

    /* USB 主机必须先于模块上电初始化, 模块重启/插拔由 USB 线程重新枚举 */
    usb_host_init();
    gprs_ecm_init();

    ecm_comm_wait_module();
    ecm_comm_wait_link();
    usb_ecm_get_ip(ip, sizeof(ip));
    printf("[ECM] ecm link ready, ip=%s\r\n", ip);
    ecm_comm_dns_init();
    led_control_function(LD_GPRS, LD_ON);

    for(;;)
    {
        /* ---- 模块重启请求(网络命令/心跳异常) ---- */
        if(s_ecm_comm.reset_module != 0)
        {
            s_ecm_comm.reset_module = 0;
            printf("[ECM] module restart requested\r\n");
            ecm_comm_link_close();
            led_control_function(LD_GPRS, LD_OFF);
            gprs_ecm_restart();
            ecm_comm_wait_module();
            ecm_comm_wait_link();
            led_control_function(LD_GPRS, LD_ON);
        }

        /* ---- 链路重连请求(发送失败重试耗尽) ---- */
        if(s_ecm_comm.reset_network != 0)
        {
            s_ecm_comm.reset_network = 0;
            printf("[ECM] link reset: send retries exhausted, reconnect\r\n");
            ecm_comm_link_close();
            s_ecm_comm.connect_fail = 0;
            led_control_function(LD_GPRS, LD_ON);
        }

        if(usb_ecm_link_ready() == 0)
        {
            /* 模块重启/拔出: 网卡消失, 等重新枚举和 DHCP */
            if(s_ecm_comm.tcp_status != 0)
            {
                ecm_comm_link_close();
                led_control_function(LD_GPRS, LD_ON);
            }
            ecm_comm_wait_link();
        }
        else if(s_ecm_comm.tcp_status == 0)
        {
            /* ---- 未连接: 按允许条件重试 ---- */
            if((ecm_comm_link_allowed() != 0) &&
               ((HAL_GetTick() - s_retry_tick) >= ECM_COMM_RETRY_DELAY_MS))
            {
                int8_t ret = ecm_comm_connect();

                if(ret == 0)
                {
                    struct remote_ip *remote = app_get_remote_network_function();

                    printf("[ECM] server connected %s:%u\r\n",
                           (char *)remote->outside_iporname, (unsigned)remote->outside_port);
                    s_ecm_comm.tcp_status = 1;
                    s_ecm_comm.connect_fail = 0;
                    led_control_function(LD_GPRS, LD_FLICKER);
                    app_send_once_heart_infor();    /* 连接成功先发一次心跳(与参考工程/gsm.c 一致) */
                    update_status_detection();
                }
                else if(ret == -1)
                {
                    /* 服务器地址/端口未配置或为 0.0.0.0: 属配置问题, 不计入模块故障 */
                    s_retry_tick = HAL_GetTick();
                    if((HAL_GetTick() - s_cfg_log_tick) >= 10000)
                    {
                        s_cfg_log_tick = HAL_GetTick();
                        printf("[ECM] server address invalid, check remote IP/port\r\n");
                    }
                }
                else
                {
                    s_retry_tick = HAL_GetTick();
                    if(++s_ecm_comm.connect_fail >= ECM_COMM_CONNECT_FAIL_MAX)
                    {
                        s_ecm_comm.connect_fail = 0;
                        printf("[ECM] connect failed %u times, restart module\r\n",
                               (unsigned)ECM_COMM_CONNECT_FAIL_MAX);
                        ecm_comm_link_close();
                        led_control_function(LD_GPRS, LD_OFF);
                        gprs_ecm_restart();
                        ecm_comm_wait_module();
                        ecm_comm_wait_link();
                        led_control_function(LD_GPRS, LD_ON);
                    }
                }
            }
        }
        else
        {
            /* ---- 已连接: 收发 ---- */
#ifdef WIRED_PRIORITY_CONNECTION
            if(s_ecm_comm.tcp_cmd == 0)
            {
                ecm_comm_link_close();
                led_control_function(LD_GPRS, LD_ON);
            }
#endif
            if(s_ecm_comm.tcp_status != 0)
            {
                if(s_ecm_comm.send_pending != 0)
                {
                    uint8_t *buf = s_ecm_comm.send_buff;
                    uint16_t len = s_ecm_comm.send_len;

                    s_ecm_comm.send_pending = 0;
                    err = netconn_write(s_ecm_conn, buf, len, NETCONN_COPY);
                    if(err != ERR_OK)
                    {
                        /* 与 gsm.c 处理 GPRS_SEND_DISCONN 一致: 断链并通知发送失败 */
                        printf("[ECM] send failed(%d)\r\n", (int)err);
                        app_set_send_result_function(SR_SEND_ERROR);
                        ecm_comm_link_close();
                        led_control_function(LD_GPRS, LD_ON);
                    }
                    else
                    {
                        /* 已交给 TCP 发出: 不等平台回复的报文(设备对平台指令的应答)到此完成 */
                        app_set_send_result_function(SR_SENT);
                    }
                }
                if(s_ecm_comm.tcp_status != 0)
                {
                    ecm_comm_recv_poll();
                }
            }
        }

        FeedFwdgt();
        vTaskDelay(ECM_COMM_TASK_DELAY_MS);
    }
}

/*
*********************************************************************************************************
*	函 数 名: ecm_comm_send_tcp_data
*	功能说明: 提交一帧待发送数据(与 gsm_send_tcp_data 等价, 异步发出)
*	形    参: data : 数据指针(生命周期由发送任务保证); size : 长度
*	返 回 值: 无
*********************************************************************************************************
*/
void ecm_comm_send_tcp_data(uint8_t *data, uint16_t size)
{
    if((data == NULL) || (size == 0))
    {
        return;
    }
    s_ecm_comm.send_buff = data;
    s_ecm_comm.send_len = size;
    s_ecm_comm.send_pending = 1;
}

/*
*********************************************************************************************************
*	函 数 名: ecm_comm_get_network_connect_status
*	功能说明: 获取 4G 业务链路连接状态
*	形    参: 无
*	返 回 值: 1-已连接服务器 0-未连接
*********************************************************************************************************
*/
uint8_t ecm_comm_get_network_connect_status(void)
{
    return s_ecm_comm.tcp_status;
}

/*
*********************************************************************************************************
*	函 数 名: ecm_comm_set_network_reset
*	功能说明: 请求断开并重连(发送重试耗尽时由 send.c 调用)
*	形    参: 无
*	返 回 值: 无
*********************************************************************************************************
*/
void ecm_comm_set_network_reset(void)
{
    s_ecm_comm.reset_network = 1;
}

/*
*********************************************************************************************************
*	函 数 名: ecm_comm_set_module_reset
*	功能说明: 请求重启 4G 模块
*	形    参: 无
*	返 回 值: 无
*********************************************************************************************************
*/
void ecm_comm_set_module_reset(void)
{
    s_ecm_comm.reset_module = 1;
}

/*
*********************************************************************************************************
*	函 数 名: ecm_comm_set_tcp_cmd
*	功能说明: 使能/禁止 4G 链路(有线优先模式下由 eth 任务调用)
*	形    参: cmd : 0-停止 1-启动
*	返 回 值: 无
*********************************************************************************************************
*/
void ecm_comm_set_tcp_cmd(uint8_t cmd)
{
    s_ecm_comm.tcp_cmd = cmd;
}

/*
*********************************************************************************************************
*	函 数 名: ecm_comm_gst_init_status
*	功能说明: 模块初始化状态(网页/上报显示)
*	形    参: sel : 0-信号强度 1-初始化步骤
*	返 回 值: sel=0 返回 CSQ; sel=1 返回步骤码(0-初始化 5-已激活网络)
*********************************************************************************************************
*/
uint8_t ecm_comm_gst_init_status(uint8_t sel)
{
    if(sel == 0)
    {
        return gprs_ecm_get_csq();
    }
    if(gprs_ecm_get_result() == GPRS_ECM_RESULT_OK)
    {
        return 5;       /* 激活网络(与 gsm.c 的步骤码一致) */
    }
    return 0;           /* 模块初始化 */
}

/*
*********************************************************************************************************
*	函 数 名: ecm_comm_gst_run_status
*	功能说明: 模块状态字符串(网页显示)
*	形    参: sel : 0-CSQ 1-初始化步骤 2-入网IP
*	返 回 值: 无
*********************************************************************************************************
*/
void ecm_comm_gst_run_status(char *buff, uint8_t sel)
{
    if(buff == NULL)
    {
        return;
    }

    switch(sel)
    {
        case 0:
            sprintf(buff, "%d", gprs_ecm_get_csq());
            break;

        case 1:
            if(s_ecm_comm.tcp_status != 0)
            {
                sprintf(buff, "%s", "已连接平台");
            }
            else if(gprs_ecm_get_result() == GPRS_ECM_RESULT_OK)
            {
                sprintf(buff, "%s", "4G已连接(未连平台)");
            }
            else if(gprs_ecm_get_result() == GPRS_ECM_RESULT_FAILED)
            {
                sprintf(buff, "%s", "未挂载");
            }
            else
            {
                sprintf(buff, "%s", "ECM初始化");
            }
            break;

        case 2:
            if(gprs_ecm_get_info(NULL, buff) == 0)
            {
                buff[0] = '\0';
            }
            break;

        default:
            break;
    }
}

/*
*********************************************************************************************************
*	函 数 名: ecm_comm_get_sim_ccid
*	功能说明: 获取 SIM 卡号(ICCID)
*	形    参: 无
*	返 回 值: 字符串指针
*********************************************************************************************************
*/
uint8_t *ecm_comm_get_sim_ccid(void)
{
    return gprs_ecm_get_ccid();
}

#else
/* AT 模式: ECM 方案整体屏蔽, 保留占位声明避免空翻译单元告警 */
typedef int ecm_comm_module_disabled_t;
#endif /* configUSE_ECM_COMM == 1 */
