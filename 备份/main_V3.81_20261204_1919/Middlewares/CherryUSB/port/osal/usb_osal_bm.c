/*
 * CherryUSB 裸机(Bare Metal) OSAL 实现 —— 极简抢占式调度器
 *
 * 说明:
 *   1) CherryUSB 的 USB 主机栈需要一个 OSAL(线程/信号量/消息队列/软件定时器),
 *      本工程没有 RTOS, 这里实现一个最小调度器:
 *        - main() 继续跑在 MSP 上, 相当于最低优先级的 idle 上下文
 *        - USB 线程跑在 PSP 上, 由 PendSV 做上下文切换
 *        - 1ms 节拍用 TIMER6(不占用 SysTick, 不影响已有的 delay_us/delay_ms)
 *   2) 软件定时器回调(hub 的中断传输重发)会调用 usbh_submit_urb, 可能阻塞,
 *      因此定时器回调放在专门的线程里执行, 不在中断里执行。
 */
#include <stdint.h>
#include <string.h>
#include <stdbool.h>
#include <stdio.h>
#include "usb_osal.h"
#include "gd32f4xx.h"
#include "MALLOC/malloc.h"
#include "./SYSTEM/delay/delay.h"

#ifndef USB_OSAL_BM_MAX_THREADS
#define USB_OSAL_BM_MAX_THREADS 6
#endif

#ifndef USB_OSAL_BM_STACK_WORDS
#define USB_OSAL_BM_STACK_WORDS 640   /* 2560 字节/线程 */
#endif

#define USB_OSAL_BM_MAX_TIMERS 4
#define USB_OSAL_WAIT_FOREVER  0xFFFFFFFFU

/* 线程等待类型 */
#define WAIT_NONE 0
#define WAIT_SEM  1
#define WAIT_MQ   2

/* 线程状态 */
#define TH_FREE    0
#define TH_READY   1
#define TH_BLOCKED 2
#define TH_DELETED 3

struct osal_thread {
    uint32_t   *sp;          /* 保存的栈顶(PSP) */
    uint32_t   *stack;       /* 栈底 */
    uint32_t    prio;
    uint32_t    delay;       /* msleep 剩余节拍 */
    uint32_t    timeout;     /* 等待对象超时剩余节拍 */
    uint8_t     state;
    uint8_t     wait_type;
    void       *wait_obj;
    uintptr_t  *wait_out;
    int         wait_ret;
    const char *name;
};

struct osal_sem {
    volatile int count;
    int          max;
};

struct osal_mutex {
    volatile int locked;
};

struct osal_mq {
    uintptr_t   *pool;
    int          max;
    volatile int head;
    volatile int tail;
    volatile int used;
};

struct osal_timer_priv {
    uint8_t   in_use;
    uint8_t   active;
    uint8_t   is_period;
    uint8_t   expired;
    uint32_t  remain;
};

static struct osal_thread g_threads[USB_OSAL_BM_MAX_THREADS];
static uint32_t g_stacks[USB_OSAL_BM_MAX_THREADS][USB_OSAL_BM_STACK_WORDS];

/* PendSV 使用的全局量(汇编里引用) */
struct osal_thread *g_osal_cur  = NULL;   /* NULL: 当前是 main(MSP) 上下文 */
struct osal_thread *g_osal_next = NULL;
volatile uint32_t   g_osal_in_thread = 0; /* 1: 当前在线程上下文(PSP) */
uint32_t           *g_osal_main_sp = NULL;

static uint8_t   g_rr = 0;                /* 轮转起点 */
static uint8_t   g_osal_inited = 0;

static struct usb_osal_timer  g_timers[USB_OSAL_BM_MAX_TIMERS];
static struct osal_timer_priv g_timer_priv[USB_OSAL_BM_MAX_TIMERS];
static struct osal_sem        g_timer_sem;

/************************* 调度器 *************************/

/* 选取下一个就绪线程(优先级数值小的优先), 没有就绪线程则返回NULL(回到main) */
static struct osal_thread *osal_pick_next(void)
{
    struct osal_thread *best = NULL;
    int best_idx = 0;

    for (int k = 0; k < USB_OSAL_BM_MAX_THREADS; k++) {
        int i = (int)(g_rr + k) % USB_OSAL_BM_MAX_THREADS;
        struct osal_thread *t = &g_threads[i];

        if (t->state == TH_READY) {
            if ((best == NULL) || (t->prio < best->prio)) {
                best = t;
                best_idx = i;
            }
        }
    }

    if (best) {
        g_rr = (uint8_t)((best_idx + 1) % USB_OSAL_BM_MAX_THREADS);
    }

    return best;
}

static void osal_switch_request(void)
{
    g_osal_next = osal_pick_next();

    if (g_osal_next == g_osal_cur) {
        return;
    }

    SCB->ICSR = SCB_ICSR_PENDSVSET_Msk;
}

/* 阻塞当前线程并切换(只能在线程上下文调用) */
static void osal_block(uint8_t wait_type, void *obj, uintptr_t *out, uint32_t timeout)
{
    struct osal_thread *t = g_osal_cur;

    if (t == NULL) {    /* main 上下文不允许阻塞 */
        return;
    }

    t->wait_type = wait_type;
    t->wait_obj  = obj;
    t->wait_out  = out;
    t->wait_ret  = -1;
    t->timeout   = timeout;
    t->delay     = 0;
    t->state     = TH_BLOCKED;

    osal_switch_request();
}

/* 唤醒线程: ret=0 正常, ret=-1 超时 */
static void osal_wake(struct osal_thread *t, int ret)
{
    if ((t == NULL) || (t->state != TH_BLOCKED)) {
        return;
    }

    t->wait_type = WAIT_NONE;
    t->wait_obj  = NULL;
    t->wait_ret  = ret;
    t->state     = TH_READY;
}

/* 唤醒等待某个对象的第一个线程 */
static struct osal_thread *osal_wake_waiter(void *obj, uint8_t wait_type, int ret)
{
    for (int i = 0; i < USB_OSAL_BM_MAX_THREADS; i++) {
        struct osal_thread *t = &g_threads[i];

        if ((t->state == TH_BLOCKED) && (t->wait_type == wait_type) && (t->wait_obj == obj)) {
            osal_wake(t, ret);
            return t;
        }
    }
    return NULL;
}

/************************* 临界区 *************************/

size_t usb_osal_enter_critical_section(void)
{
    size_t flag = __get_PRIMASK();

    __disable_irq();
    return flag;
}

void usb_osal_leave_critical_section(size_t flag)
{
    __set_PRIMASK(flag);
}

/************************* 线程 *************************/

static void osal_thread_exit(void)
{
    usb_osal_thread_delete(NULL);

    while (1) {         /* 不应返回 */
    }
}

usb_osal_thread_t usb_osal_thread_create(const char *name, uint32_t stack_size, uint32_t prio, usb_thread_entry_t entry, void *args)
{
    size_t flag;
    struct osal_thread *t = NULL;

    (void)stack_size;
    (void)name;

    if (entry == NULL) {
        return NULL;
    }

    flag = usb_osal_enter_critical_section();

    for (int i = 0; i < USB_OSAL_BM_MAX_THREADS; i++) {
        if (g_threads[i].state == TH_FREE) {
            t = &g_threads[i];
            break;
        }
    }

    if (t == NULL) {
        usb_osal_leave_critical_section(flag);
        return NULL;
    }

    memset(t, 0, sizeof(struct osal_thread));
    t->stack = g_stacks[t - g_threads];
    t->name  = name;
    t->prio  = prio;

    /* 构造初始栈帧: [r4-r11](PendSV保存) + 硬件栈帧[r0,r1,r2,r3,r12,LR,PC,xPSR] */
    uint32_t *sp = t->stack + USB_OSAL_BM_STACK_WORDS - 16;

    memset(sp, 0, 16 * sizeof(uint32_t));
    sp[8 + 0] = (uint32_t)args;                      /* r0 */
    sp[8 + 5] = (uint32_t)osal_thread_exit;          /* LR */
    sp[8 + 6] = ((uint32_t)entry) & ~1UL;            /* PC */
    sp[8 + 7] = 0x01000000U;                         /* xPSR: Thumb 状态 */

    t->sp     = sp;
    t->state  = TH_READY;

    osal_switch_request();
    usb_osal_leave_critical_section(flag);

    return t;
}

void usb_osal_thread_delete(usb_osal_thread_t thread)
{
    size_t flag = usb_osal_enter_critical_section();
    struct osal_thread *t = (struct osal_thread *)thread;

    if (t == NULL) {
        t = g_osal_cur;
    }

    if (t != NULL) {
        t->state = TH_FREE;
        t->sp    = NULL;
    }

    osal_switch_request();
    usb_osal_leave_critical_section(flag);

    while (1) {         /* 等待被切换走 */
    }
}

void usb_osal_thread_schedule_other(void)
{
    size_t flag = usb_osal_enter_critical_section();

    osal_switch_request();
    usb_osal_leave_critical_section(flag);
}

void usb_osal_msleep(uint32_t delay)
{
    if (delay == 0) {
        return;
    }

    if (g_osal_cur == NULL) {   /* main 上下文: 直接忙等 */
        delay_ms((uint16_t)delay);
        return;
    }

    size_t flag = usb_osal_enter_critical_section();
    g_osal_cur->wait_type = WAIT_NONE;
    g_osal_cur->wait_obj  = NULL;
    g_osal_cur->delay     = delay;
    g_osal_cur->timeout   = 0;
    g_osal_cur->state     = TH_BLOCKED;

    osal_switch_request();
    usb_osal_leave_critical_section(flag);
}

/************************* 信号量 *************************/

/* dwc2 主机每个通道 1 个 waitsem(8个) + hub_sem + 每个串口类 1 个 rx_complete_sem, 留足余量 */
static struct osal_sem g_sem_pool[24];

usb_osal_sem_t usb_osal_sem_create(uint32_t initial_count)
{
    for (int i = 0; i < 24; i++) {
        if (g_sem_pool[i].max == 0) {
            g_sem_pool[i].max   = 1;
            g_sem_pool[i].count = (int)initial_count;
            return &g_sem_pool[i];
        }
    }
    return NULL;
}

usb_osal_sem_t usb_osal_sem_create_counting(uint32_t max_count)
{
    for (int i = 0; i < 24; i++) {
        if (g_sem_pool[i].max == 0) {
            g_sem_pool[i].max   = (max_count == 0) ? 1 : (int)max_count;
            g_sem_pool[i].count = 0;
            return &g_sem_pool[i];
        }
    }
    return NULL;
}

void usb_osal_sem_delete(usb_osal_sem_t sem)
{
    struct osal_sem *s = (struct osal_sem *)sem;

    if (s && (s != &g_timer_sem)) {
        s->max   = 0;
        s->count = 0;
    }
}

void usb_osal_sem_reset(usb_osal_sem_t sem)
{
    struct osal_sem *s = (struct osal_sem *)sem;

    if (s) {
        size_t flag = usb_osal_enter_critical_section();
        s->count = 0;
        usb_osal_leave_critical_section(flag);
    }
}

int usb_osal_sem_take(usb_osal_sem_t sem, uint32_t timeout)
{
    struct osal_sem *s = (struct osal_sem *)sem;
    size_t flag;

    if (s == NULL) {
        return -1;
    }

    flag = usb_osal_enter_critical_section();

    if (s->count > 0) {
        s->count--;
        usb_osal_leave_critical_section(flag);
        return 0;
    }

    if (timeout == 0) {
        usb_osal_leave_critical_section(flag);
        return -1;
    }

    osal_block(WAIT_SEM, s, NULL, timeout);
    usb_osal_leave_critical_section(flag);

    return g_osal_cur->wait_ret;
}

int usb_osal_sem_give(usb_osal_sem_t sem)
{
    struct osal_sem *s = (struct osal_sem *)sem;
    size_t flag;
    struct osal_thread *woken;

    if (s == NULL) {
        return -1;
    }

    flag = usb_osal_enter_critical_section();

    woken = osal_wake_waiter(s, WAIT_SEM, 0);

    if (woken == NULL) {
        if (s->count < s->max) {
            s->count++;
        }
    }

    osal_switch_request();
    usb_osal_leave_critical_section(flag);

    return 0;
}

/************************* 互斥量 *************************/

static struct osal_mutex g_mutex_pool[8];

usb_osal_mutex_t usb_osal_mutex_create(void)
{
    for (int i = 0; i < 8; i++) {
        if (g_mutex_pool[i].locked < 0) {
            g_mutex_pool[i].locked = 0;
            return &g_mutex_pool[i];
        }
    }
    return NULL;
}

void usb_osal_mutex_delete(usb_osal_mutex_t mutex)
{
    struct osal_mutex *m = (struct osal_mutex *)mutex;

    if (m) {
        m->locked = -1;
    }
}

int usb_osal_mutex_take(usb_osal_mutex_t mutex)
{
    struct osal_mutex *m = (struct osal_mutex *)mutex;
    size_t flag;

    if (m == NULL) {
        return -1;
    }

    flag = usb_osal_enter_critical_section();

    if (m->locked == 0) {
        m->locked = 1;
        usb_osal_leave_critical_section(flag);
        return 0;
    }

    osal_block(WAIT_SEM, m, NULL, 0);   /* 不支持超时等待 */
    usb_osal_leave_critical_section(flag);

    return g_osal_cur->wait_ret;
}

int usb_osal_mutex_give(usb_osal_mutex_t mutex)
{
    struct osal_mutex *m = (struct osal_mutex *)mutex;
    size_t flag;

    if (m == NULL) {
        return -1;
    }

    flag = usb_osal_enter_critical_section();

    if (osal_wake_waiter(m, WAIT_SEM, 0) == NULL) {
        m->locked = 0;
    }

    osal_switch_request();
    usb_osal_leave_critical_section(flag);

    return 0;
}

/************************* 消息队列 *************************/

static uintptr_t g_mq_pool[6][8];
static struct osal_mq g_mq_obj[6];

usb_osal_mq_t usb_osal_mq_create(uint32_t max_msgs)
{
    if (max_msgs > 8) {
        max_msgs = 8;
    }

    for (int i = 0; i < 6; i++) {
        if (g_mq_obj[i].pool == NULL) {
            g_mq_obj[i].pool = g_mq_pool[i];
            g_mq_obj[i].max  = (int)max_msgs;
            g_mq_obj[i].head = 0;
            g_mq_obj[i].tail = 0;
            g_mq_obj[i].used = 0;
            return &g_mq_obj[i];
        }
    }
    return NULL;
}

void usb_osal_mq_delete(usb_osal_mq_t mq)
{
    struct osal_mq *q = (struct osal_mq *)mq;

    if (q) {
        q->pool = NULL;
        q->used = 0;
    }
}

int usb_osal_mq_send(usb_osal_mq_t mq, uintptr_t addr)
{
    struct osal_mq *q = (struct osal_mq *)mq;
    size_t flag;
    int ret = 0;

    if (q == NULL) {
        return -1;
    }

    flag = usb_osal_enter_critical_section();

    if (q->used >= q->max) {
        ret = -1;
    } else {
        q->pool[q->tail] = addr;
        q->tail = (q->tail + 1) % q->max;
        q->used++;
        osal_wake_waiter(q, WAIT_MQ, 0);
        osal_switch_request();
    }

    usb_osal_leave_critical_section(flag);

    return ret;
}

int usb_osal_mq_recv(usb_osal_mq_t mq, uintptr_t *addr, uint32_t timeout)
{
    struct osal_mq *q = (struct osal_mq *)mq;
    size_t flag;

    if ((q == NULL) || (addr == NULL)) {
        return -1;
    }

    flag = usb_osal_enter_critical_section();

    if (q->used > 0) {
        *addr = q->pool[q->head];
        q->head = (q->head + 1) % q->max;
        q->used--;
        usb_osal_leave_critical_section(flag);
        return 0;
    }

    if (timeout == 0) {
        usb_osal_leave_critical_section(flag);
        return -1;
    }

    osal_block(WAIT_MQ, q, addr, timeout);
    usb_osal_leave_critical_section(flag);

    /* 被唤醒: 数据已被放入 addr */
    if (g_osal_cur->wait_ret == 0) {
        if (q->used > 0) {
            *addr = q->pool[q->head];
            q->head = (q->head + 1) % q->max;
            q->used--;
            return 0;
        }
    }

    return -1;
}

/************************* 软件定时器 *************************/

/* 定时器线程: 回调里可能 usbh_submit_urb(会阻塞), 因此不能在中断里执行 */
static void osal_timer_thread(CONFIG_USB_OSAL_THREAD_SET_ARGV)
{
    (void)CONFIG_USB_OSAL_THREAD_GET_ARGV;

    printf("osal: timer thread running (context switch OK)\r\n");

    while (1) {
        usb_osal_sem_take(&g_timer_sem, USB_OSAL_WAIT_FOREVER);

        for (int i = 0; i < USB_OSAL_BM_MAX_TIMERS; i++) {
            struct osal_timer_priv *p = &g_timer_priv[i];

            if (p->in_use && p->expired) {
                size_t flag = usb_osal_enter_critical_section();
                p->expired = 0;
                usb_osal_leave_critical_section(flag);

                if (g_timers[i].handler) {
                    g_timers[i].handler(g_timers[i].argument);
                }
            }
        }
    }
}

struct usb_osal_timer *usb_osal_timer_create(const char *name, uint32_t timeout_ms, usb_timer_handler_t handler, void *argument, bool is_period)
{
    (void)name;

    if (handler == NULL) {
        return NULL;
    }

    size_t flag = usb_osal_enter_critical_section();

    for (int i = 0; i < USB_OSAL_BM_MAX_TIMERS; i++) {
        struct osal_timer_priv *p = &g_timer_priv[i];

        if (!p->in_use) {
            p->in_use    = 1;
            p->active    = 0;
            p->is_period = is_period ? 1 : 0;
            p->expired   = 0;
            p->remain    = timeout_ms;

            g_timers[i].handler   = handler;
            g_timers[i].argument  = argument;
            g_timers[i].is_period = is_period;
            g_timers[i].timeout_ms = timeout_ms;
            g_timers[i].timer     = p;

            usb_osal_leave_critical_section(flag);
            return &g_timers[i];
        }
    }

    usb_osal_leave_critical_section(flag);
    return NULL;
}

void usb_osal_timer_delete(struct usb_osal_timer *timer)
{
    if (timer == NULL) {
        return;
    }

    size_t flag = usb_osal_enter_critical_section();

    for (int i = 0; i < USB_OSAL_BM_MAX_TIMERS; i++) {
        if (&g_timers[i] == timer) {
            memset(&g_timer_priv[i], 0, sizeof(struct osal_timer_priv));
            memset(&g_timers[i], 0, sizeof(struct usb_osal_timer));
            break;
        }
    }

    usb_osal_leave_critical_section(flag);
}

void usb_osal_timer_start(struct usb_osal_timer *timer)
{
    if (timer == NULL) {
        return;
    }

    size_t flag = usb_osal_enter_critical_section();
    struct osal_timer_priv *p = (struct osal_timer_priv *)timer->timer;

    if (p) {
        p->remain  = (timer->timeout_ms == 0) ? 1 : timer->timeout_ms;
        p->expired = 0;
        p->active  = 1;
    }

    usb_osal_leave_critical_section(flag);
}

void usb_osal_timer_stop(struct usb_osal_timer *timer)
{
    if (timer == NULL) {
        return;
    }

    size_t flag = usb_osal_enter_critical_section();
    struct osal_timer_priv *p = (struct osal_timer_priv *)timer->timer;

    if (p) {
        p->active  = 0;
        p->expired = 0;
    }

    usb_osal_leave_critical_section(flag);
}

/************************* 内存 *************************/

void *usb_osal_malloc(size_t size)
{
    return mymalloc((uint8_t)SRAMIN, (uint32_t)size);
}

void usb_osal_free(void *ptr)
{
    if (ptr) {
        myfree((uint8_t)SRAMIN, ptr);
    }
}

/************************* 1ms 节拍(TIMER6) *************************/

void TIMER6_IRQHandler(void)
{
    if (timer_interrupt_flag_get(TIMER6, TIMER_INT_FLAG_UP) != RESET) {
        timer_interrupt_flag_clear(TIMER6, TIMER_INT_FLAG_UP);
        /* 线程延时 / 等待超时 */
        for (int i = 0; i < USB_OSAL_BM_MAX_THREADS; i++) {
            struct osal_thread *t = &g_threads[i];

            if (t->state != TH_BLOCKED) {
                continue;
            }

            if ((t->wait_type == WAIT_NONE) && (t->delay > 0)) {
                if (--t->delay == 0) {
                    osal_wake(t, 0);
                }
            } else if (t->timeout != USB_OSAL_WAIT_FOREVER) {
                if (t->timeout > 0) {
                    if (--t->timeout == 0) {
                        osal_wake(t, -1);
                    }
                }
            }
        }

        /* 软件定时器 */
        for (int i = 0; i < USB_OSAL_BM_MAX_TIMERS; i++) {
            struct osal_timer_priv *p = &g_timer_priv[i];

            if (!p->in_use || !p->active) {
                continue;
            }

            if (p->remain > 0) {
                p->remain--;
            }

            if (p->remain == 0) {
                if (!p->expired) {
                    p->expired = 1;
                    usb_osal_sem_give(&g_timer_sem);
                }

                if (p->is_period) {
                    p->remain = (g_timers[i].timeout_ms == 0) ? 1 : g_timers[i].timeout_ms;
                } else {
                    p->active = 0;
                }
            }
        }

        osal_switch_request();
    }
}

static void osal_tick_init(void)
{
    uint32_t ahb  = rcu_clock_freq_get(CK_AHB);
    uint32_t apb1 = rcu_clock_freq_get(CK_APB1);
    uint32_t tclk = (ahb == apb1) ? apb1 : (apb1 * 2U);   /* APB1 分频不为1时, 定时器时钟 x2 */
    timer_parameter_struct tps;

    rcu_periph_clock_enable(RCU_TIMER6);
    timer_deinit(TIMER6);

    timer_struct_para_init(&tps);
    tps.prescaler     = (uint16_t)(tclk / 1000000U - 1U);  /* 1MHz */
    tps.alignedmode   = TIMER_COUNTER_EDGE;
    tps.counterdirection = TIMER_COUNTER_UP;
    tps.period        = 1000U - 1U;                        /* 1ms */
    tps.clockdivision = TIMER_CKDIV_DIV1;
    tps.repetitioncounter = 0U;
    timer_init(TIMER6, &tps);

    /* timer_init 会产生一次更新事件, 必须先清掉, 否则使能中断后立刻进入中断风暴 */
    timer_interrupt_flag_clear(TIMER6, TIMER_INT_FLAG_UP);
    timer_interrupt_enable(TIMER6, TIMER_INT_UP);
    nvic_irq_enable((uint8_t)TIMER6_IRQn, 1U, 0U);
    timer_enable(TIMER6);
}

/**
 * @brief       裸机 OSAL 初始化(必须在 usbh_initialize 之前调用)
 * @param       无
 * @retval      无
 */
void usb_osal_bm_init(void)
{
    if (g_osal_inited) {
        return;
    }

    g_osal_inited = 1;

    memset(g_threads, 0, sizeof(g_threads));

    /* 互斥量池初始化为"空闲"(locked<0 表示未使用) */
    for (int i = 0; i < 8; i++) {
        g_mutex_pool[i].locked = -1;
    }

    g_timer_sem.max   = USB_OSAL_BM_MAX_TIMERS;
    g_timer_sem.count = 0;

    printf("osal: bm osal init (PendSV + TIMER6 1ms tick)\r\n");

    NVIC_SetPriority(PendSV_IRQn, 15U);   /* PendSV 最低优先级 */

    osal_tick_init();
    printf("osal: tick started\r\n");

    /* 定时器线程(优先级高于 USB 线程, 保证定时回调及时执行) */
    if (usb_osal_thread_create("osal_timer", 512, 1, osal_timer_thread, NULL) == NULL) {
        printf("osal: create timer thread failed!\r\n");
        return;
    }

    printf("osal: timer thread created\r\n");
}

/************************* PendSV 上下文切换 *************************/

/* 调试: 用 DWT 数据写监视点抓"是谁改写了 main 活动栈帧的 lr 槽位(函数返回地址)" */
volatile uint32_t g_osal_watch_hits = 0;

#define OSAL_DEMCR         (*(volatile uint32_t *)0xE000EDFCU)
#define OSAL_DWT_COMP0     (*(volatile uint32_t *)0xE0001020U)
#define OSAL_DWT_MASK0     (*(volatile uint32_t *)0xE0001028U)
#define OSAL_DWT_FUNCTION0 (*(volatile uint32_t *)0xE000102CU)

static void osal_watch_enable(uint32_t addr)
{
    OSAL_DWT_FUNCTION0 = 0;             /* 先关 */
    OSAL_DWT_COMP0 = addr;              /* 监视的地址 */
    OSAL_DWT_MASK0 = 0;                 /* 精确匹配 */
    OSAL_DWT_FUNCTION0 = 0x2;           /* 数据写匹配 */
    OSAL_DEMCR |= (1U << 16);           /* MON_EN: 命中时进 DebugMonitor 异常 */
}

static void osal_watch_disable(void)
{
    OSAL_DWT_FUNCTION0 = 0;
}

void osal_debugmon_c(uint32_t sp)
{
    uint32_t *stk = (uint32_t *)sp;

    g_osal_watch_hits++;

    if (g_osal_watch_hits <= 5U) {
        printf("WATCH#%u: main lr-slot written! writer PC=%08X\r\n",
               (unsigned int)g_osal_watch_hits, (unsigned int)stk[6]);
    }

    if (g_osal_watch_hits >= 5U) {
        osal_watch_disable();           /* 打5次就关掉, 避免刷屏 */
    }
}

__asm void DebugMon_Handler(void)
{
    IMPORT osal_debugmon_c
    PRESERVE8
    PUSH    {r3, LR}
    TST     LR, #4
    ITE     EQ
    MRSEQ   R0, MSP
    MRSNE   R0, PSP
    BL      osal_debugmon_c
    POP     {r3, PC}
}

/* main 上下文的保存状态: 1=已保存(main 未在运行, 不允许重复压栈)
 * 说明: 之前的实现每次进 PendSV 都会把 r4-r11 压到 MSP, 若 main 并没有真正运行过
 *       就会重复压栈, 导致 g_osal_main_sp 偏 32 字节, 恢复时弹错栈帧(INVSTATE 硬 fault)
 */
volatile uint32_t        g_osal_main_saved = 0;
static uint32_t          g_osal_switch_cnt = 0;

/**
 * @brief       PendSV 的 C 处理部分(保存/挑选/恢复)
 * @param       sp          : 已压入 r4-r11 后的栈顶(即"栈帧基址 - 32")
 * @param       from_thread : 1=被切走的是线程(PSP); 0=被切走的是 main(MSP)
 * @retval      待恢复的栈顶, 汇编里再弹出 r4-r11
 */
uint32_t osal_pendsv_c(uint32_t sp, int from_thread)
{
    uint32_t r12slot;
    uint32_t lrslot;

    if (from_thread) {
        if (g_osal_cur != NULL) {
            g_osal_cur->sp = (uint32_t *)sp;
        }
    } else {
        if (!g_osal_main_saved) {
            g_osal_main_sp = (uint32_t *)sp;
            g_osal_main_saved = 1;

            /* 调试: 打印 main 活动栈帧的 r12/lr 槽位(即函数返回地址所在处),
             * 并对该 lr 槽位设置 DWT 数据写监视点, 抓"是谁改写了它" */
            r12slot = *(uint32_t *)(sp + 0x60);
            lrslot  = *(uint32_t *)(sp + 0x64);

            if (g_osal_switch_cnt <= 8U) {
                printf("save_main: sp=%08X r12slot=%08X lrslot=%08X\r\n",
                       (unsigned int)sp, (unsigned int)r12slot, (unsigned int)lrslot);
            }

            osal_watch_enable(sp + 0x64);
        }
    }

    g_osal_cur = g_osal_next;

    if (g_osal_cur != NULL) {
        g_osal_in_thread = 1;
        sp = (uint32_t)g_osal_cur->sp;
    } else {
        g_osal_in_thread = 0;
        g_osal_main_saved = 0;      /* main 即将恢复运行 */
        sp = (uint32_t)g_osal_main_sp;
    }

    g_osal_switch_cnt++;

    /* 校验即将恢复的栈帧: PC 必须在 Flash 内, xPSR 的 T 位必须为 1 */
    {
        uint32_t *f = (uint32_t *)(sp + 32U);
        uint32_t  bad = (((f[7] & 0x01000000U) == 0U) ||
                         (f[6] < 0x08000000U) ||
                         (f[6] > 0x08200000U));
        uint32_t  lrbad = 0;

        /* 切回 main 时, 顺带校验 main 活动栈帧里的函数返回地址(lr 槽位) */
        if (g_osal_cur == NULL) {
            lrslot = *(uint32_t *)(sp + 0x64);
            lrbad = ((lrslot < 0x08000000U) || (lrslot > 0x08200000U));

            if (lrbad || (g_osal_switch_cnt <= 8U)) {
                printf("to_main: sp=%08X r12slot=%08X lrslot=%08X%s\r\n",
                       (unsigned int)sp, (unsigned int)*(uint32_t *)(sp + 0x60),
                       (unsigned int)lrslot, lrbad ? "  <-- BAD!" : "");
            }
        }

        if (bad || (g_osal_switch_cnt <= 8U)) {
            printf("pendsv[%u]: ->%s sp=%08X pc=%08X xpsr=%08X\r\n",
                   (unsigned int)g_osal_switch_cnt,
                   g_osal_cur ? (g_osal_cur->name ? g_osal_cur->name : "?") : "main",
                   (unsigned int)sp, (unsigned int)f[6], (unsigned int)f[7]);
        }

        if (bad || lrbad) {
            printf("pendsv: bad stack frame, stop here\r\n");

            while (1) {
            }
        }
    }

    return sp;
}

__asm void PendSV_Handler(void)
{
    IMPORT osal_pendsv_c
    IMPORT g_osal_in_thread
    IMPORT g_osal_main_saved
    IMPORT g_osal_main_sp

    PRESERVE8
    CPSID   I

    LDR     r0, =g_osal_in_thread
    LDR     r0, [r0]
    CBZ     r0, pendsv_from_main

pendsv_from_thread
    MRS     r0, PSP
    STMDB   r0!, {r4-r11}
    MSR     PSP, r0
    MOV     r1, #1
    B       pendsv_call

pendsv_from_main
    LDR     r2, =g_osal_main_saved
    LDR     r2, [r2]
    CBNZ    r2, pendsv_main_saved        /* main 上下文已保存过, 不能再压栈 */

    MRS     r0, MSP
    STMDB   r0!, {r4-r11}
    MSR     MSP, r0
    MOV     r1, #0
    B       pendsv_call

pendsv_main_saved
    LDR     r0, =g_osal_main_sp
    LDR     r0, [r0]
    MOV     r1, #0

pendsv_call
    BL      osal_pendsv_c                /* r0=sp, r1=from_thread; 返回 r0=待恢复的sp */

    LDR     r1, =g_osal_in_thread
    LDR     r1, [r1]
    CBZ     r1, pendsv_to_main

pendsv_to_thread
    LDMIA   r0!, {r4-r11}
    MSR     PSP, r0
    CPSIE   I
    MVN     LR, #2                       /* 0xFFFFFFFD: 返回线程模式 + PSP */
    BX      LR

pendsv_to_main
    LDMIA   r0!, {r4-r11}
    MSR     MSP, r0
    CPSIE   I
    MVN     LR, #6                       /* 0xFFFFFFF9: 返回线程模式 + MSP */
    BX      LR
}
