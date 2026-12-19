/*
*********************************************************************************************************
*    函 数 名: 有线 TCP 客户端(连接平台/收发)
*    功能说明: tcp_client.c
*    形    参: V1.2
*    返 回 值: 提供有线 TCP 客户端任务、发送缓冲接口与连接状态
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-11-28   zb/zh    建立文件头修改记录
*        V1.1    2026-11-28   zb/zh    报文写入 TCP 成功后上报 SR_SENT, 供发送任务判定"不等平台回复"的报文已完成
*        V1.2    2026-12-04   zb/zh    链路诊断(与 gsm_ecm.c V1.7 对应): 收包轮询间隔/写入阻塞超过 1s 立即打印;
*                                      每 60s 打印 [TCPSTAT] 汇总(收发窗口、帧队列丢弃、消息池失败)。收发逻辑未改
*********************************************************************************************************
*/
#include "./tcp_client/tcp_client.h"
#include "main.h"
#include "lwip/tcpip.h"           /* LOCK_TCPIP_CORE(): 诊断打印读取 TCP 状态 */
#include "lwip/priv/tcp_priv.h"   /* struct tcp_pcb 窗口字段 */

#define TCP_DIAG_REPORT_MS   60000U    /* [TCPSTAT] 汇总打印周期 */
#define TCP_DIAG_STALL_MS    1000U     /* 收包轮询间隔/写入阻塞告警阈值 */

/* 其它模块的链路诊断计数(定义处见各文件) */
extern volatile uint32_t g_com_rx_frames;
extern volatile uint32_t g_com_rx_qfull;
extern volatile uint32_t g_com_rx_oversize;
extern volatile uint32_t g_com_rx_resync;
extern volatile uint32_t g_com_rx_stale;
extern volatile uint32_t g_send_stat_alloc_fail;
extern volatile uint32_t g_send_stat_enq_fail;

static uint32_t sg_diag_poll_last   = 0U;   /* 上次收包轮询时刻; 0=未连接 */
static uint32_t sg_diag_report_tick = 0U;

struct netconn *tcp_clientconn = NULL;    // TCP CLIENT网络连接结构体
uint16_t tcp_client_flag;                 // TCP客户端数据发送标志位
uint8_t *tcp_client_send_buff;
struct netbuf *sg_recvbuf = NULL;

/* START_TASK 任务 配置
 * 包括: 任务句柄 任务优先级 堆栈大小 创建任务
 */
#define TCPCLIENT_TASK_PRIO            11        
#define TCPCLIENT_STK_SIZE             512       /* 静态栈深 512B，2KB 留 4 倍余量 */
TaskHandle_t TcpClient_Task_Handler;          
/* 告警原因：函数定义是 static，原型也必须为 static，
   否则会出现 "static declaration follows non-static declaration" 编译错误 */
static void tcp_client_task(void *pvParameters);

/* 任务退出请求标志: 任务不再自删除, 而是停到安全点置1,
 * 由 eth 任务在其上下文中调用 tcp_client_reap() 同步删除, 立即回收栈/TCB */
static volatile uint8_t sg_tcp_client_exit_req = 0;

/* 有线通道的收包诊断(V1.2): 本任务同样既写又读, 被写入阻塞期间平台下行无人读取 */
static void tcp_client_diag_poll(void)
{
    uint32_t now = HAL_GetTick();

    if((sg_diag_poll_last != 0U) && ((now - sg_diag_poll_last) >= TCP_DIAG_STALL_MS))
    {
        printf("[TCP] recv poll stalled %u ms t=%us\r\n", (unsigned)(now - sg_diag_poll_last), (unsigned)(now / 1000U));
    }
    sg_diag_poll_last = now;

    if((now - sg_diag_report_tick) >= TCP_DIAG_REPORT_MS)
    {
        struct tcp_pcb *pcb;
        unsigned state = 0U, rcv_wnd = 0U, ann_wnd = 0U, snd_buf = 0U, snd_wnd = 0U;

        sg_diag_report_tick = now;
        /* 连接状态归 tcpip 线程所有: 拿核心锁做快照, 打印放在锁外 */
        LOCK_TCPIP_CORE();
        pcb = (tcp_clientconn != NULL) ? tcp_clientconn->pcb.tcp : NULL;
        if(pcb != NULL)
        {
            state   = (unsigned)pcb->state;
            rcv_wnd = (unsigned)pcb->rcv_wnd;
            ann_wnd = (unsigned)pcb->rcv_ann_wnd;
            snd_buf = (unsigned)pcb->snd_buf;
            snd_wnd = (unsigned)pcb->snd_wnd;
        }
        UNLOCK_TCPIP_CORE();
        if(pcb != NULL)
        {
            printf("[TCPSTAT] t=%us state=%u rcv_wnd=%u ann_wnd=%u snd_buf=%u snd_wnd=%u"
                   " | rx frames=%u qfull=%u oversize=%u resync=%u stale=%u | alloc_fail=%u enq_fail=%u\r\n",
                   (unsigned)(now / 1000U), state, rcv_wnd, ann_wnd, snd_buf, snd_wnd,
                   (unsigned)g_com_rx_frames, (unsigned)g_com_rx_qfull, (unsigned)g_com_rx_oversize,
                   (unsigned)g_com_rx_resync, (unsigned)g_com_rx_stale,
                   (unsigned)g_send_stat_alloc_fail, (unsigned)g_send_stat_enq_fail);
        }
    }
}


//tcp客户端任务函数
static void tcp_client_task(void *pvParameters)
{
    struct pbuf *q;
    err_t err,recv_err;
    
    static ip_addr_t server_ipaddr,loca_ipaddr;
    static uint16_t  server_port,loca_port;
    uint8_t tcp_connect_cnt = 0;

    while (1) 
    {
        if(g_lwipdev.tcp_status == LWIP_TCP_INIT_CONNECT) // TCP连接中
        {
            /* 获取IP地址 */
            server_port = g_lwipdev.remoteport;
            IP4_ADDR(&server_ipaddr, g_lwipdev.remoteip[0],g_lwipdev.remoteip[1], g_lwipdev.remoteip[2],g_lwipdev.remoteip[3]);
            /* 尝试连接TCP */
            tcp_clientconn = netconn_new(NETCONN_TCP);                          // 创建一个TCP链接
            if(tcp_clientconn == NULL)
            {
                g_lwipdev.tcp_status = LWIP_TCP_NO_CONNECT;
                vTaskDelay(100);
                continue;
            }
            err = netconn_connect(tcp_clientconn,&server_ipaddr,server_port);    // 连接服务器
            if(err != ERR_OK)                                                    // 连接失败
            {
                netconn_delete(tcp_clientconn);  // 返回值不等于ERR_OK,删除tcp_clientconn连接
                tcp_clientconn = NULL;

                tcp_connect_cnt++;
                if(tcp_connect_cnt > LWIP_TCP_CONNECT_NUM)
                {
                    /* 一定次数过后还未成功连接上服务器 */
                    tcp_connect_cnt = 0;
                    /* 关闭TCP连接 */
                    #ifdef WIRED_PRIORITY_CONNECTION
                        /* 开启GPRS */
                        gsm_set_tcp_cmd(1);
                    #endif
                    /* 达重试上限: 复位状态并跳出主循环到安全点, 交由 eth 任务同步删除。
                     * 不用 vTaskDelete(NULL) 自删除: 自删除的栈/TCB 要推迟到空闲任务才
                     * 回收, 频繁重连时来不及回收会堆积/碎片, 最终 xTaskCreate 返回
                     * 0xFFFFFFFF(内存不足) */
                    g_lwipdev.tcp_status = LWIP_TCP_NO_CONNECT;
                    break;
                }
            }
            else                                                                // 连接成功
            {
                g_lwipdev.tcp_status = LWIP_TCP_CONNECT;                            // 服务器连接成功
                sg_diag_poll_last = 0U;                                           // 新连接: 轮询间隔重新计时
                
                #ifdef WIRED_PRIORITY_CONNECTION
                gsm_set_tcp_cmd(0);
                #endif
                led_control_function(LD_LAN,LD_FLICKER);
        
                tcp_clientconn->recv_timeout = 10;
                netconn_getaddr(tcp_clientconn,&loca_ipaddr,&loca_port,1);         // 获取本地IP主机IP地址和端口号
                app_send_once_heart_infor();                                      // 发送一次心跳
                update_status_detection();  // 更新状态检测
            }
        }
        else if(g_lwipdev.tcp_status == LWIP_TCP_CONNECT) // TCP连接成功
        {
            if((tcp_client_flag & LWIP_SEND_DATA) == LWIP_SEND_DATA) // 有数据要发送
            {
                uint32_t wr_tick = HAL_GetTick();

                err = netconn_write( tcp_clientconn ,tcp_client_send_buff,(tcp_client_flag & 0x3fff),NETCONN_COPY); 
                if((HAL_GetTick() - wr_tick) >= TCP_DIAG_STALL_MS)
                {
                    /* 写入期间不轮询收包: 写阻塞多久, 平台下行就延迟多久 */
                    printf("[TCP] netconn_write blocked %u ms t=%us\r\n",
                           (unsigned)(HAL_GetTick() - wr_tick), (unsigned)(HAL_GetTick() / 1000U));
                }
                if(err != ERR_OK)
                {
                    /* 发送失败 */
                    app_set_send_result_function(SR_SEND_ERROR);
                }
                else
                {
                    /* 已交给 TCP 发出: 不等平台回复的报文(设备对平台指令的应答)到此完成 */
                    app_set_send_result_function(SR_SENT);
                }
                tcp_client_flag &= ~LWIP_SEND_DATA;
            }
                
            tcp_client_diag_poll();
            if((recv_err = netconn_recv(tcp_clientconn,&sg_recvbuf)) == ERR_OK)  //接收到数据
            {    
                for(q=sg_recvbuf->p;q!=NULL;q=q->next)  //遍历完整个pbuf链表
                {
                    if(q->len > 0) {
                        com_rx_feed(COM_CH_TCP, q->payload, q->len);
                    }                    
                }

                netbuf_delete(sg_recvbuf);
                sg_recvbuf = NULL;
            }
            else if(recv_err == ERR_CLSD)  //关闭连接
            {
                netconn_close(tcp_clientconn);
                netconn_delete(tcp_clientconn);
                tcp_clientconn = NULL;
                g_lwipdev.tcp_status = LWIP_TCP_NO_CONNECT;        // 服务器断开
                tcp_connect_cnt = 0;
                sg_diag_poll_last = 0U;
            }
        }
        
        /* 停止tcp: 复位连接后跳出到安全点, 由 eth 任务同步删除本任务 */
        if(g_lwipdev.tcp_reset == 1)                      // 重启tcp连接
        {
            g_lwipdev.tcp_reset = 0;
            tcp_client_stop_function();   // 仅关闭连接并复位状态, 不删除任务
            break;
        }
        
        vTaskDelay(10);
    }

    /* 到达安全点(重试超限或收到停止请求): 置退出请求并挂起自身,
     * 由 eth 任务调用 tcp_client_delete() 在其上下文中同步删除本任务,
     * 立即回收栈/TCB, 从根本上避免重建时 xTaskCreate 返回 0xFFFFFFFF */
    sg_tcp_client_exit_req = 1;
    for(;;)
    {
        vTaskSuspend(NULL);
    }
}

//创建TCP客户端线程
//返回值:pdPASS TCP客户端创建成功
//        其他 TCP客户端创建失败
int tcp_client_init(void)
{
    BaseType_t res;

    /* 有任务正等待删除(已停在安全点): 本轮先不创建, 待 tcp_client_reap() 回收后再建,
     * 避免与待删除任务并存或被误判为"已在运行" */
    if(sg_tcp_client_exit_req != 0)
    {
        return pdFAIL;
    }

    /* 任务已存在则不再重复创建, 避免产生重复任务和句柄泄漏 */
    if(TcpClient_Task_Handler != NULL)
    {
        return pdPASS;
    }

    taskENTER_CRITICAL();    /*进入临界区*/

    res = xTaskCreate((TaskFunction_t )tcp_client_task,
                    (const char *   )"tcp_client_task",
                    (uint16_t   )TCPCLIENT_STK_SIZE,
                    (void *   )NULL,
                    (UBaseType_t    )TCPCLIENT_TASK_PRIO,
                    (TaskHandle_t * )&TcpClient_Task_Handler);

    taskEXIT_CRITICAL();    /*退出临界区*/

    if(res != pdPASS)
    {
        /* 创建失败(通常为堆不足), 复位句柄, 避免残留无效句柄 */
        TcpClient_Task_Handler = NULL;
    }

    return res;
}

/*
*********************************************************************************************************
*    函 数 名: tcp_client_start_function
*    功能说明: tcp客户端启动函数
*    形    参: 
*    返 回 值: pdPASS 创建成功, 其他 创建失败
*********************************************************************************************************
*/
int tcp_client_start_function(void)
{
    /* 创建TCP客户端 */
    g_lwipdev.tcp_reset = 0;
    return tcp_client_init();
}

/*
*********************************************************************************************************
*    函 数 名: tcp_client_task_is_running
*    功能说明: 查询TCP客户端任务是否存在(供重连看门狗判断任务是否已被删除)
*    形    参: 无
*    返 回 值: 1-任务存在  0-任务不存在
*********************************************************************************************************
*/
uint8_t tcp_client_task_is_running(void)
{
    /* 停在安全点等待删除的任务视为"不在运行" */
    return (TcpClient_Task_Handler != NULL && sg_tcp_client_exit_req == 0) ? 1 : 0;
}

/*
*********************************************************************************************************
*    函 数 名: tcp_client_stop_function
*    功能说明: tcp客户端停止函数
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
void tcp_client_stop_function(void)
{
    g_lwipdev.tcp_reset = 0;
    led_control_function(LD_LAN,LD_ON);
    /* 关闭tcp服务器 */
    if(g_lwipdev.tcp_status == LWIP_TCP_CONNECT)
    {
        netconn_close(tcp_clientconn);
    }
    netconn_delete(tcp_clientconn);
    tcp_clientconn = NULL;
    g_lwipdev.tcp_status = LWIP_TCP_NO_CONNECT;
    /* 不在此删除任务: 本函数在 tcp_client_task 自身上下文中被调用(tcp_reset),
     * 自删除会推迟回收; 调用方随后 break 到安全点, 由 eth 任务同步删除 */
}

/*
*********************************************************************************************************
*    函 数 名: tcp_client_delete
*    功能说明: 回收已停到安全点的TCP客户端任务; 必须由 eth 任务等"其它任务"上下文周期调用。
*              在其它任务上下文调用 vTaskDelete 会立即释放栈/TCB, 避免自删除延迟回收
*              造成的堆积/碎片, 从而杜绝重建时 xTaskCreate 返回 0xFFFFFFFF(内存不足)。
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void tcp_client_delete(void)
{
    TaskHandle_t handle;

    if(sg_tcp_client_exit_req == 0)
    {
        return;
    }

    taskENTER_CRITICAL();    /*进入临界区*/
    handle = TcpClient_Task_Handler;
    TcpClient_Task_Handler = NULL;      // 先置空, 防止重复删除或期间被重建
    sg_tcp_client_exit_req = 0;
    taskEXIT_CRITICAL();    /*退出临界区*/

    if(handle != NULL)
    {
        vTaskDelete(handle);            // 其它任务上下文删除 -> 立即回收栈/TCB
    }
}


/*
*********************************************************************************************************
*    函 数 名: tcp_send_data_immediately
*    功能说明: 立刻发送tcp数据
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
int8_t tcp_send_data_immediately(uint8_t *str, uint16_t len)
{
    err_t err;
    if(g_lwipdev.tcp_status != LWIP_TCP_CONNECT) {
        return 0;
    }    
    err = netconn_write(tcp_clientconn ,(const void *)str,len,NETCONN_COPY);
    if(err != ERR_OK)
    {
        return -1;
    }
    return 0;
}

/*
*********************************************************************************************************
*    函 数 名: tcp_set_send_buff
*    功能说明: tcp发送数据
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
void tcp_set_send_buff(uint8_t *buff, uint16_t len)
{
    tcp_client_send_buff = buff;
    tcp_client_flag      = len + LWIP_SEND_DATA;
}

/*
*********************************************************************************************************
*    函 数 名: tcp_get_send_status
*    功能说明: tcp发送状态
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
uint8_t tcp_get_send_status(void)
{
    return tcp_client_flag;
}


