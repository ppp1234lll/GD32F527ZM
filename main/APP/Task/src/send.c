/*
*********************************************************************************************************
*    函 数 名: 发送任务模块
*    功能说明: send.c
*    形    参: V1.14
*    返 回 值: 优先级队列 + 消息池 + 发送任务，负责报文发送与失败重试
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-11-23   zb/zh    建立文件头；新增 SEND_DEBUG_FRAME 开关，发送时把 ASCII 上报帧打印到调试串口
*        V1.1    2026-11-23   zb/zh    抓包完成，SEND_DEBUG_FRAME 由 1 改为 0，关闭发送帧的调试串口打印
*        V1.2    2026-11-28   zb/zh    新增 SEND_DEBUG_TRACE：打印每条报文的发送开始/平台应答/超时重试/重试耗尽复位链路
*        V1.3    2026-11-28   zb/zh    修复重试不重发(重入队后未清 g_sending)；wait_ack=0 的报文超时视为完成，不再断链重连
*        V1.4    2026-11-28   zb/zh    通信逻辑对齐参考工程: 仅心跳/上报等平台回复, 其余收到链路层 SR_SENT 即完成;
*                                      平台回错误/链路发送失败时重发到上限后丢弃不断链; 发送前清除遗留的结果通知
*        V1.5    2026-12-02   zb/zh    重新打开 SEND_DEBUG_FRAME(1)，打印 ASCII 上报帧，核对平台侧收到的 TID/VER/DEVTYPE 与数据体
*        V1.6    2026-12-02   zb/zh    发送前调用 crypto_wrap_frame()：加密->Base64->'\n'，仅作用于平台上行报文
*        V1.7    2026-12-02   zb/zh    加密失败时丢弃本帧，绝不回退明文发送
*        V1.8    2026-12-03   zb/zh    加密失败丢帧后立即释放 g_sending，不再干等超时重试与触发断链重连
*        V1.9    2026-12-04   zb/zh    新增消息池耗尽/入队失败诊断计数与打印; 修复入队失败导致消息槽永久泄漏(所有权已转交给
*                                       send_msg_enqueue, 失败时由它归还 in_use; 原来所有调用者都不检查返回值, 池会被逐个吃光)
*        V1.10   2026-12-05   zb/zh    平台报文打印: 只打印走 4G 通道的加密前原始帧(全可打印字符出文本, 否则出 HEX),
*                                       由 configUSE_PLATFORM_TX_DUMP 控制; 取代原 SEND_DEBUG_FRAME 的 '#' 帧打印
*        V1.11   2026-12-05   zb/zh    SEND_DEBUG_TRACE 置 0: [send] >>/<< sent/timeout/no-ack/重试耗尽打印全部关闭,
*                                       消息池耗尽与入队失败打印也纳入该开关; 串口只留 [4G TX] 原文与 [4G RX] 指令
*        V1.12   2026-12-08   zb/zh    加密开启时打印实际发送字节([CRYPTO TX])，由 configUSE_CRYPTO_TX_DUMP 控制
*        V1.13   2026-12-08   zb/zh    同步加密帧格式注释：外层 ##...## 定界，后跟 \n
*        V1.14   2026-12-08   zb/zh    同步加密帧格式注释：删除尾部 \n，固定为 ##<Base64>##
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/
#include "main.h"
#include "./Task/inc/send.h"

/* TX 帧调试打印：1=把发出的 ASCII 报文打印到调试串口(USART5, 115200)；抓包结束后置 0 */
#define SEND_DEBUG_FRAME    1

/* 发送结果跟踪打印：1=打印每条报文的发送开始/平台应答结果/超时重试(定位"反复重连平台")
   串口只留平台收发报文时设为 0 */
#define SEND_DEBUG_TRACE    0

/* ============================================================
 * 内部类型与常量
 * ============================================================ */

/* 发送任务通知值 */
#define SEND_NOTIFY_RESULT_MASK  0x0F  /* 结果通知（低4位存 send_result_e） */

/* 发送任务优先级（介于 APP=16 和 ETH=13 之间） */
#define SEND_TASK_PRIO  15
#define SEND_STK_SIZE   1024

/* ============================================================
 * 模块内部变量
 * ============================================================ */

static TaskHandle_t       g_send_task_handle = NULL;
static QueueHandle_t      g_high_q   = NULL;
static QueueHandle_t      g_normal_q = NULL;
static QueueSetHandle_t   g_qset     = NULL;
static send_msg_t         g_msg_pool[SEND_MSG_POOL_NUM];
static send_msg_t        *g_sending  = NULL;    /* 当前正在发送的消息 */

/* 发送侧诊断计数(由 gsm_ecm.c/tcp_client.c 的链路状态汇总打印读取) */
volatile uint32_t g_send_stat_alloc_fail = 0;    /* 消息池耗尽, 组包被丢弃的次数 */
volatile uint32_t g_send_stat_enq_fail  = 0;     /* 消息入队失败的次数 */

/* ============================================================
 * 内部函数声明
 * ============================================================ */
static void send_task(void *pv);
static void send_msg_free(send_msg_t *msg);
static int  send_network_available(send_msg_t *msg);
static void send_handle_fail(send_msg_t *msg, uint8_t link_reset);
static int  send_data_task_function(send_msg_t *msg);
static uint8_t send_msg_channel(const send_msg_t *msg);
/*
*********************************************************************************************************
*    函 数 名: send_task
*    功能说明: 发送任务主循环
*
*    工作流程：
*      1. 从队列集合中取出下一条消息（高优先出队）
*      2. 检查网络状态
*         - 网络不通：消息放回队首，等待 500ms 后重试
*      3. 调用底层发送（直接传递 msg->buf，零拷贝）
*      4. 阻塞等待发送结果通知（带超时）
*         - 成功：释放消息，处理下一条
*         - 失败/超时：handle_send_fail 决定重试或丢弃
*    形    参: pv       未使用
*    返 回 值: 无
*********************************************************************************************************
*/
static void send_task(void *pv)
{
    send_msg_t *msg = NULL;
    QueueSetMemberHandle_t active_q;
    uint32_t elapsed;
    uint32_t remain;
    TickType_t wait;
    uint32_t notify_val;

    (void)pv;

    for (;;) 
    {
        /* ---- 阶段1：取出下一条待发送消息 ---- */
        if (g_sending == NULL) 
        {
            msg = NULL;

            /* 通过队列集合选择：高优队列优先 */
            active_q = xQueueSelectFromSet(g_qset, pdMS_TO_TICKS(200));
            if (active_q != NULL) {
                xQueueReceive((QueueHandle_t)active_q, &msg, 0);
            }

            if (msg == NULL) continue;

            /* ---- 阶段2：检查网络 ---- */
            if (!send_network_available(msg)) 
            {
                /* 网络不通，放回队首 */
                QueueHandle_t q = (msg->prio == MSG_PRIO_HIGH) ? g_high_q : g_normal_q;
                /* 队列已满放不回去: 丢弃本条并归还消息槽。原来直接丢在半路, 消息槽永久占用 */
                if (xQueueSendToFront(q, &msg, 0) != pdPASS)
                {
                    msg->in_use = 0;
                }
                vTaskDelay(pdMS_TO_TICKS(500));
                continue;
            }

            /* 清掉上一条报文遗留的结果通知: 平台下发指令时各处理函数会调用
             * app_set_send_result_function(SR_OK), 若此刻没有报文在等结果, 这个通知会留到
             * 下一条报文, 让它"未发先成功" */
            (void)xTaskNotifyStateClear(NULL);

            /* ---- 阶段3：发送 ---- */
            g_sending       = msg;
            msg->send_tick  = HAL_GetTick();
#if (SEND_DEBUG_TRACE == 1)
            printf("[send] >> cmd=0x%02x len=%u ch=%u retry=%u\r\n",
                   (unsigned)msg->cmd, (unsigned)msg->size,
                   (unsigned)send_msg_channel(msg), (unsigned)msg->retries_left);
#endif
            if (send_data_task_function(msg) != 0)
            {
                /* 加密封装失败：已丢弃本帧，立即释放消息槽，避免白等超时并触发断链重连 */
                send_msg_free(g_sending);
                continue;
            }
        }

        /* ---- 阶段4：等待发送结果 ---- */
        elapsed    = HAL_GetTick() - g_sending->send_tick;
        remain     = (elapsed < SEND_TIMEOUT_MS) ? (SEND_TIMEOUT_MS - elapsed) : 1;
        wait       = pdMS_TO_TICKS(remain);
        notify_val = 0;

        if (xTaskNotifyWait(0, 0xFFFFFFFF, &notify_val, wait) == pdTRUE) {
            /* 收到结果通知 */
#if (SEND_DEBUG_TRACE == 1)
            printf("[send] << cmd=0x%02x result=%u cost=%ums retry=%u\r\n",
                   (unsigned)g_sending->cmd, (unsigned)notify_val,
                   (unsigned)(HAL_GetTick() - g_sending->send_tick),
                   (unsigned)g_sending->retries_left);
#endif
            if ((send_result_e)notify_val == SR_SENT) {
                /* 链路层: 报文已写出 */
                if (g_sending->wait_ack == 0) {
                    send_msg_free(g_sending);         /* 不等平台回复的报文到此完成 */
                } else if (SEND_DEBUG_TRACE == 1) {
                    printf("[send] cmd=0x%02x sent, wait platform reply\r\n", (unsigned)g_sending->cmd);
                }
                /* 等平台回复的报文: 继续等, 剩余时间不变 */
            } else if ((send_result_e)notify_val == SR_OK) {
                send_msg_free(g_sending);
            } else {
                /* SR_ERROR: 平台回复错误; SR_SEND_ERROR: 链路发送失败。
                 * 与参考工程一致: 重发到上限后丢弃报文, 不断链(断链由链路层按自身错误处理) */
                send_handle_fail(g_sending, 0);
            }
        } else {
            /* 超时 */
#if (SEND_DEBUG_TRACE == 1)
            printf("[send] << cmd=0x%02x timeout cost=%ums retry=%u\r\n",
                   (unsigned)g_sending->cmd,
                   (unsigned)(HAL_GetTick() - g_sending->send_tick),
                   (unsigned)g_sending->retries_left);
#endif
            if (g_sending->wait_ack == 0) {
                /* 不需要平台回复的报文: 链路层未报写出(异常), 超时后释放, 不能因无应答而断链重连 */
#if (SEND_DEBUG_TRACE == 1)
                printf("[send] cmd=0x%02x no-ack needed, done\r\n", (unsigned)g_sending->cmd);
#endif
                send_msg_free(g_sending);
            } else {
                /* 设备数据等不到平台回复: 重发, 用尽后断链重连 */
                send_handle_fail(g_sending, 1);
            }
        }
    }
}

/* ============================================================
 * 公开 API
 * ============================================================ */

/*
*********************************************************************************************************
*    函 数 名: send_task_init
*    功能说明: 初始化发送模块（消息池、队列、发送任务）
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void send_task_init(void)
{
    BaseType_t res;
    /* 初始化消息池 */
    memset(g_msg_pool, 0, sizeof(g_msg_pool));

    /* 创建高优队列 */
    g_high_q = xQueueCreate(SEND_HIGH_Q_DEPTH, sizeof(send_msg_t *));
    configASSERT(g_high_q != NULL);

    /* 创建普通队列 */
    g_normal_q = xQueueCreate(SEND_NORMAL_Q_DEPTH, sizeof(send_msg_t *));
    configASSERT(g_normal_q != NULL);

    /* 创建队列集合（高优先被 select） */
    g_qset = xQueueCreateSet(SEND_HIGH_Q_DEPTH + SEND_NORMAL_Q_DEPTH);
    configASSERT(g_qset != NULL);

    xQueueAddToSet(g_high_q,   g_qset);
    xQueueAddToSet(g_normal_q, g_qset);

    /* 创建发送任务 */
    res = xTaskCreate((TaskFunction_t)send_task,
                (const char *)"send_task",
                (uint16_t)SEND_STK_SIZE,
                (void *)NULL,
                (UBaseType_t)SEND_TASK_PRIO,
                (TaskHandle_t *)&g_send_task_handle);
    if (res != pdPASS)
    {
        printf("send_task: xTaskCreate failed\n");
        g_send_task_handle = NULL;
    }
}

/*
*********************************************************************************************************
*    函 数 名: send_msg_alloc
*    功能说明: 从消息池分配一条消息
*    形    参: prio          优先级
*              cmd          命令字
*              retries      重试次数
*    返 回 值: 消息指针，NULL 表示池满
*********************************************************************************************************
*/
send_msg_t *send_msg_alloc(send_prio_t prio, uint8_t cmd,uint8_t retries)
{
    for (int i = 0; i < SEND_MSG_POOL_NUM; i++) {
        if (!g_msg_pool[i].in_use) {
            send_msg_t *m = &g_msg_pool[i];
            memset(m->buf, 0, SEND_MSG_BUF_SIZE);
            m->size         = 0;
            m->cmd          = cmd;
            m->prio         = prio;
            m->retries_left = retries;
            m->send_tick    = 0;
            m->dst          = SEND_DST_AUTO;
            m->wait_ack     = 0;      /* 默认: 设备对平台的回复, 发出即完成; 心跳/上报由 app.c 置 1 */
            m->in_use       = 1;
            return m;
        }
    }

    /* 消息池(SEND_MSG_POOL_NUM 个槽)耗尽: 本条报文(可能是平台指令的回复/ACK)直接组不了包, 必须留下痕迹 */
    g_send_stat_alloc_fail++;
#if (SEND_DEBUG_TRACE == 1)
    printf("[send] msg pool exhausted(%d slots), frame dropped: cmd=0x%02x prio=%u t=%us\r\n",
           (int)SEND_MSG_POOL_NUM, (unsigned)cmd, (unsigned)prio, (unsigned)(HAL_GetTick() / 1000U));
#endif
    return NULL;
}

/*
*********************************************************************************************************
*    函 数 名: send_msg_enqueue
*    功能说明: 将已组包的消息推入发送队列
*    形    参: msg      消息指针（所有权转移给发送任务）
*    返 回 值: 0=成功  -1=队列满(消息槽已由本函数归还)
*********************************************************************************************************
*/
int send_msg_enqueue(send_msg_t *msg)
{
    QueueHandle_t q;
    BaseType_t    ret;

    if (msg == NULL) return -1;

    q = (msg->prio == MSG_PRIO_HIGH) ? g_high_q : g_normal_q;
    ret = xQueueSend(q, &msg, 0);
    if (ret != pdPASS)
    {
        /* 所有权已转交给本函数: 入队失败由这里归还消息槽。原来直接返回 -1, 而所有调用者都不检查返回值,
         * 该消息既不在队列也不在 g_sending, in_use 永不复位 -> 池被逐个吃光(心跳/上报/指令回复全部组不了包) */
        g_send_stat_enq_fail++;
        msg->in_use = 0;
#if (SEND_DEBUG_TRACE == 1)
        printf("[send] enqueue fail, frame dropped: cmd=0x%02x prio=%u t=%us\r\n",
               (unsigned)msg->cmd, (unsigned)msg->prio, (unsigned)(HAL_GetTick() / 1000U));
#endif
    }

    return (ret == pdPASS) ? 0 : -1;
}

/*
*********************************************************************************************************
*    函 数 名: send_task_notify_result
*    功能说明: 发送结果通知（由 app_set_send_result_function 调用）
*    形    参: result    发送结果（send_result_e 的值）
*    返 回 值: 无
*********************************************************************************************************
*/
void send_task_notify_result(uint8_t result)
{
    if (g_send_task_handle != NULL) {
        xTaskNotify(g_send_task_handle,
                    (uint32_t)(result & SEND_NOTIFY_RESULT_MASK),
                    eSetValueWithOverwrite);
    }
}

/* ============================================================
 * 内部函数
 * ============================================================ */

/*
*********************************************************************************************************
*    函 数 名: send_network_available
*    功能说明: 检测当前通信通道的网络是否可用
*    形    参: 无
*    返 回 值: 1=可用  0=不可用
*********************************************************************************************************
*/
static uint8_t send_msg_channel(const send_msg_t *msg)
{
    /* dst 有效则原路返回(按收到指令的通道), 否则自动探测当前在线网口 */
    if (msg != NULL && msg->dst != SEND_DST_AUTO)
        return msg->dst;

    /* 优先有线, 无线在线时降级判断 */
#ifdef WIRED_PRIORITY_CONNECTION
    if (eth_get_tcp_status() == 2)
        return 0;
    if (gsm_get_network_connect_status_function() == 1)
        return 1;
#else
    if (gsm_get_network_connect_status_function() == 1)
        return 1;
    if (eth_get_tcp_status() == 2)
        return 0;
#endif
    return 0;   /* 都不在线, 默认有线(让下层去处理超时/重连) */
}

static int send_network_available(send_msg_t *msg)
{
    /* 通道: 0=LWIP/TCP, 非0=GPRS */
    if (send_msg_channel(msg) == 0) {
        return (eth_get_tcp_status() == 2);
    } else {
        return (gsm_get_network_connect_status_function() == 1);
    }
}

/*
*********************************************************************************************************
*    函 数 名: send_msg_free
*    功能说明: 释放消息回到消息池
*    形    参: msg      消息指针
*    返 回 值: 无
*********************************************************************************************************
*/
static void send_msg_free(send_msg_t *msg)
{
    if (msg != NULL) {
        msg->in_use = 0;
    }
    g_sending = NULL;
}

/*
*********************************************************************************************************
*    函 数 名: handle_send_fail
*    功能说明: 处理发送失败（错误或超时）
*    形    参: msg      失败的消息
*              link_reset 1=重试用尽后断链重连(设备数据等不到平台回复) 0=用尽后仅丢弃(平台回错误/链路发送失败)
*    返 回 值: 无
*********************************************************************************************************
*/
static void send_handle_fail(send_msg_t *msg, uint8_t link_reset)
{
    if (msg == NULL) return;

    if (msg->retries_left > 0) {
        /* 还有重试次数：重新入队。必须清掉 g_sending, 否则主循环跳过取队列/重发阶段,
         * 只用剩余的 1tick 再等一次, 重试次数瞬间耗尽, 报文实际只发了一遍 */
        msg->retries_left--;
        g_sending = NULL;
        /* 入队失败时消息槽由 send_msg_enqueue 归还(见该函数), 这里不再额外处理 */
        (void)send_msg_enqueue(msg);
    } else {
        /* 重试耗尽 */
        if (link_reset == 0) {
#if (SEND_DEBUG_TRACE == 1)
            printf("[send] cmd=0x%02x retries exhausted, drop\r\n", (unsigned)msg->cmd);
#endif
        }
				else if (send_msg_channel(msg) == 0) 
				{
           eth_set_tcp_connect_reset();        // 有线：复位 TCP 连接
        } 
				else 
				{
#if (SEND_DEBUG_TRACE == 1)
           printf("[send] cmd=0x%02x retries exhausted, reset 4G link\r\n", (unsigned)msg->cmd);
#endif
           gsm_set_network_reset_function();   // 4G：触发网络复位
        }
        send_msg_free(msg);
    }
}
#if (configUSE_PLATFORM_TX_DUMP == 1) || (configUSE_CRYPTO_TX_DUMP == 1)
/*
*********************************************************************************************************
*    函 数 名: send_dump_frame
*    功能说明: 打印一帧原始字节(平台通信报文): 全是可打印字符就直接出文本, 否则出十六进制
*    形    参: tag-标识  buf/len-原始字节
*    返 回 值: 无
*********************************************************************************************************
*/
static void send_dump_frame(const char *tag, const uint8_t *buf, uint16_t len)
{
    uint16_t k;
    uint8_t  printable = 1U;

    for (k = 0; k < len; k++)
    {
        if ((buf[k] < 0x20U) || (buf[k] > 0x7EU))
        {
            printable = 0U;
            break;
        }
    }

    if (printable != 0U)
    {
        printf("[%s %u] %.*s\r\n", tag, (unsigned)len, (int)len, (const char *)buf);
    }
    else
    {
        printf("[%s %u] ", tag, (unsigned)len);
        for (k = 0; k < len; k++)
        {
            printf("%02X", (unsigned)buf[k]);
        }
        printf("\r\n");
    }
}
#endif

/*
*********************************************************************************************************
*    函 数 名: send_data_task_function
*    功能说明: 发送数据
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
static int send_data_task_function(send_msg_t *msg)
{
#if (configUSE_PLATFORM_TX_DUMP == 1)
    /* 只打印走 4G 的报文: 加密前的原始帧, 全可打印字符直接出文本, 否则出十六进制 */
    if ((send_msg_channel(msg) != 0) && (msg->size > 0))
    {
        send_dump_frame("4G TX", msg->buf, msg->size);
    }
#endif
    /* 平台上行报文统一走加密->Base64->'##...##'；未使能时原样发送 */
    {
        static uint8_t s_wrap_buf[4096];
        uint8_t *data = msg->buf;
        uint16_t size = msg->size;
        uint16_t wrapped;

        if (crypto_is_enabled() == 0)
        {
            /* 原样发送旧平台帧 */
            wrapped = 0;
        }
        else
        {
            wrapped = crypto_wrap_frame(msg->buf, msg->size, s_wrap_buf, sizeof(s_wrap_buf));
            if (wrapped == 0)
            {
                printf("[CRYPTO] wrap failed, drop frame (cmd=%d)\r\n", (int)msg->cmd);
                return -1;           /* 加密失败绝不回退明文，通知上层立即释放 */
            }
            data = s_wrap_buf;
            size = wrapped;
#if (configUSE_CRYPTO_TX_DUMP == 1)
            send_dump_frame("CRYPTO TX", data, size);
#endif
        }
        if(send_msg_channel(msg) == 0)
            tcp_set_send_buff(data, size);
        else
            gsm_send_tcp_data(data, size);
    }
    return 0;
}
