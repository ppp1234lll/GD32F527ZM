/*
*********************************************************************************************************
*    函 数 名: ML307R ECM拨号初始化模块
*    功能说明: GPRS_ECM.c
*    形    参: V1.1
*    返 回 值: 参考 GPRS.c 完成 4G 模块上电/串口初始化, 通过 AT+MDIALUPCFG 开启 ECM 模式并发起拨号
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-11-27   zb/zh    正式发布
*        V1.1    2026-11-27   zb/zh    拨号模式判断提前，已是ECM时跳过全部配置直接拨号
*        V1.2    2026-11-27   zb/zh    SIM未插入时自动切换到贴片卡并复位重检
*        V1.3    2026-11-27   zb/zh    初始化阶段网络故障切卡，新增卡类型与网络模式标识
*        V1.4    2026-11-27   zb/zh    管脚初始化对齐GPRS.c：CTRL初始电平改为H，选卡不再强制覆盖
*        V1.5    2026-11-27   zb/zh    补齐初始化步骤：CFUN/CCLK时间同步/ICCID/型号/IMEI/CSQ
*        V1.6    2026-11-27   zb/zh    增加 GPRS_ECM.h, 本文件改为引用自有头文件
*        V1.7    2026-11-27   zb/zh    增加重启/CCID/CSQ 接口, 初始化成功后同步模块信息到 GPRS.c 状态缓存
*        V1.8    2026-12-07   zb/zh    增加初始化阶段描述与失败原因(SIM/注网/APN/模式/拨号), 供网页显示具体进度
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/

#include "./Driver/inc/GPRS_ECM.h"
#include "./Driver/inc/GPRS.h"
#include "main.h"
#include "appconfig.h"
#include "Task/inc/gprs_rx.h"
#include <stdio.h>
#include <stdarg.h>

/* 说明: 本模块与 GPRS.c 的 AT Socket 方案二选一, 不可同时初始化。
 * USART0 的 DMA 接收 ISR -> gprs_rx_notify_from_isr() -> gprs_rx_task ->
 * gprs_get_receive_data_function() 固定把 AT 应答写入 GPRS.c 的 gprs_at_buff,
 * 因此本模块复用 GPRS.c 的 gprs_send_cmd() 完成 AT 往返, 不另建接收链路。 */

/* 控制IO（雅江改进板 LQFP144, 与 GPRS.c 一致） */
#define ECM_NRST_GPIO_CLK               RCU_GPIOD
#define ECM_NRST_GPIO                   GPIOD
#define ECM_NRST_PIN                    GPIO_PIN_13

#define ECM_PWRK_GPIO_CLK               RCU_GPIOD
#define ECM_PWRK_GPIO                   GPIOD
#define ECM_PWRK_PIN                    GPIO_PIN_14

#define ECM_CTRL_GPIO_CLK               RCU_GPIOD
#define ECM_CTRL_GPIO                   GPIOD
#define ECM_CTRL_PIN                    GPIO_PIN_10

#define ECM_Sel_GPIO_CLK                RCU_GPIOD
#define ECM_Sel_GPIO                    GPIOD
#define ECM_Sel_PIN                     GPIO_PIN_11

#if (configUSE_EXT_SIM == 1)
#define ECM_DET_GPIO_CLK                RCU_GPIOE
#define ECM_DET_GPIO                    GPIOE
#define ECM_DET_PIN                     GPIO_PIN_1
#define ECM_DET_READ                    gpio_input_bit_get(ECM_DET_GPIO, ECM_DET_PIN)
#endif

#define ECM_NRST_H  gpio_bit_set(ECM_NRST_GPIO, ECM_NRST_PIN)
#define ECM_NRST_L  gpio_bit_reset(ECM_NRST_GPIO, ECM_NRST_PIN)
#define ECM_PWRK_H  gpio_bit_set(ECM_PWRK_GPIO, ECM_PWRK_PIN)
#define ECM_PWRK_L  gpio_bit_reset(ECM_PWRK_GPIO, ECM_PWRK_PIN)
#define ECM_CTRL_H  gpio_bit_set(ECM_CTRL_GPIO, ECM_CTRL_PIN)
#define ECM_CTRL_L  gpio_bit_reset(ECM_CTRL_GPIO, ECM_CTRL_PIN)
#define ECM_Sel_H   gpio_bit_set(ECM_Sel_GPIO, ECM_Sel_PIN)     /* 选择SIM1(外部卡) */
#define ECM_Sel_L   gpio_bit_reset(ECM_Sel_GPIO, ECM_Sel_PIN)   /* 选择SIM2(贴片卡) */

#define ECM_BAUDRATE                    (115200)
#define ECM_DELAY_MS(ms)                vTaskDelay(ms)
#define ECM_UART_INIT(baud)             bsp_InitUsart0(baud)
#define ECM_STR_SEND(data, len)         usart0_send_str((uint8_t *)(data), (uint16_t)(len))

/* PDP 上下文: 物联网卡用 CMIOT; 普通移动卡改为 CMNET (参见手册 3.3.3/5.2) */
#define ECM_APN                         "CMIOT"

/* GPRS.c 的 AT 底座 */
extern uint8_t gprs_at_buff[GPRS_AT_BUFF_SIZE];
extern SemaphoreHandle_t g_gprs_at_mutex;

/* GPRS.c 的模块状态缓存: ECM 模式下由本模块把 IMEI/CCID/CSQ/IP 写入,
 * 保证 com.c/print.c 等处直接调用 gprs_get_* 时也能取到真实值 */
extern struct gprs_status_t sg_gprs_status_t;

/* ECM 初始化步骤 */
typedef enum
{
    ECM_ST_BOOT = 0,        /* 模块开机 */
    ECM_ST_COMM_CHECK,      /* AT 通信检测 */
    ECM_ST_SIM,             /* SIM 卡就绪 */
    ECM_ST_CFUN,            /* 协议栈状态 */
    ECM_ST_NET,             /* 网络注册 */
    ECM_ST_CCLK,            /* 同步时间 */
    ECM_ST_APN,             /* PDP 上下文/APN */
    ECM_ST_MODE_QUERY,      /* 查询当前拨号模式 */
    ECM_ST_MODE_SET,        /* 设置为 ECM */
    ECM_ST_REBOOT,          /* 重启使配置生效 */
    ECM_ST_MODE_VERIFY,     /* 回读确认 ECM 已生效 */
    ECM_ST_DIALUP,          /* 发起 ECM 拨号 */
    ECM_ST_DIAL_CHECK,      /* 查询拨号结果 */
    ECM_ST_CGMR,            /* 模块型号 */
    ECM_ST_IMEI,            /* IMEI */
    ECM_ST_CSQ,             /* 信号强度 */
    ECM_ST_RESET,           /* 异常热复位 */
    ECM_ST_SUCCESS,
    ECM_ST_FAILED
} GPRS_ECM_STATE_E;

/* SIM 卡类型: 默认外部插卡, 初始化阶段检测到插卡故障时可切到贴片卡 */
typedef enum
{
    ECM_SIM_EXTERNAL = 0,   /* 外部插卡(默认) */
    ECM_SIM_EMBEDDED = 1,   /* 贴片卡 */
} GPRS_ECM_SIM_E;

/* 4G 网络模式: AT Socket(GPRS.c 方案) 或 ECM 网卡(本模块) */
typedef enum
{
    ECM_NETMODE_AT  = 0,    /* AT 指令 Socket 方式 */
    ECM_NETMODE_ECM = 1,    /* ECM USB 网卡方式 */
} GPRS_ECM_NET_MODE_E;

typedef struct
{
    uint8_t  state;                 /* 当前步骤 GPRS_ECM_STATE_E */
    uint8_t  result;                /* 0-进行中 1-成功 2-失败 */
    uint8_t  mode;                  /* 模块拨号模式 0-RNDIS 1-ECM */
    uint8_t  net_mode;              /* 网络模式 GPRS_ECM_NET_MODE_E */
    uint8_t  dialup;                /* 1-PDP 已激活 */
    uint8_t  sim_type;              /* 当前卡类型 GPRS_ECM_SIM_E */
    uint8_t  sim_switch_cnt;        /* 初始化阶段切卡次数: 0-默认插卡 1-贴片卡 2-已切回插卡(不再切) */
    uint16_t retry;                 /* 当前步骤重试次数 */
    uint8_t  csq;                   /* 信号强度(参考 GPRS.c 初始化值: rssi+1) */
    uint8_t  ccid[21];              /* SIM 卡号 */
    uint8_t  imei[16];              /* 模块 IMEI */
    uint8_t  model[40];             /* 模块型号/版本 */
    char     ipv4[16];              /* 从 +MDIALUP 解析出的 IPv4 */
    char     dns1[16];
    char     dns2[16];
    char     fail_reason[64];       /* 初始化失败原因(网页显示, 进行中/成功时为空串) */
} gprs_ecm_status_t;

static gprs_ecm_status_t s_gprs_ecm = {0};

/* 各初始化步骤对应的中文阶段描述(网页显示具体进度) */
static const char * const s_gprs_ecm_stage_desc[] =
{
    "模块开机",             /* ECM_ST_BOOT */
    "AT通信检测",           /* ECM_ST_COMM_CHECK */
    "SIM卡检测",            /* ECM_ST_SIM */
    "协议栈状态检测",       /* ECM_ST_CFUN */
    "注网中",               /* ECM_ST_NET */
    "同步模块时间",         /* ECM_ST_CCLK */
    "APN配置",              /* ECM_ST_APN */
    "读拨号模式",           /* ECM_ST_MODE_QUERY */
    "设置ECM拨号模式",      /* ECM_ST_MODE_SET */
    "模块重启生效",         /* ECM_ST_REBOOT */
    "确认拨号模式",         /* ECM_ST_MODE_VERIFY */
    "发起拨号",             /* ECM_ST_DIALUP */
    "拨号结果确认",         /* ECM_ST_DIAL_CHECK */
    "读模块型号",           /* ECM_ST_CGMR */
    "读IMEI",               /* ECM_ST_IMEI */
    "读信号强度",           /* ECM_ST_CSQ */
    "模块复位",             /* ECM_ST_RESET */
    "已激活网络",           /* ECM_ST_SUCCESS */
    "初始化失败"            /* ECM_ST_FAILED */
};

/* 写失败原因(只在进入失败态时调用一次, 保留最先触发的具体原因) */
static void gprs_ecm_set_fail_reason(const char *fmt, ...)
{
    va_list ap;

    if (s_gprs_ecm.fail_reason[0] != '\0')
    {
        return;   /* 已记录原因, 不再覆盖 */
    }
    va_start(ap, fmt);
    (void)vsnprintf(s_gprs_ecm.fail_reason, sizeof(s_gprs_ecm.fail_reason), fmt, ap);
    va_end(ap);
}

/*
*********************************************************************************************************
*	函 数 名: gprs_ecm_send_at
*	功能说明: 发送 AT 指令并等待回馈(复用 GPRS.c 的 gprs_send_cmd)
*	形    参: cmd : AT 指令, ack : 期望回馈(NULL 则不等待), waittime : 超时 ms
*	返 回 值: GPRS_SEND_OK 成功
*********************************************************************************************************
*/
static int gprs_ecm_send_at(const char *cmd, const char *ack, uint16_t waittime)
{
    if(ack)
    {
        struct GPRS_FEEDBACK fb = {(uint8_t *)ack, (uint16_t)strlen(ack)};
        return gprs_send_cmd((uint8_t *)cmd, (int)strlen(cmd), &fb, 1, (int)waittime);
    }
    return gprs_send_cmd((uint8_t *)cmd, (int)strlen(cmd), NULL, 0, 0);
}

/*
*********************************************************************************************************
*	函 数 名: gprs_ecm_switch_sim
*	功能说明: 初始化阶段切换 SIM 卡(仅由初始化状态机调用, 运行时不切)
*	形    参: reason: 触发原因, 仅用于打印
*	返 回 值: 1-已切换并进入复位流程 0-两卡均已尝试过, 不再切换
*	策略    : 默认外部插卡 -> 贴片卡 -> 外部插卡(默认) -> 不再切换
*********************************************************************************************************
*/
static uint8_t gprs_ecm_switch_sim(const char *reason)
{
    if(s_gprs_ecm.sim_switch_cnt >= 2)
    {
        printf("ECM: both SIMs failed (%s), keep external SIM(default)\r\n", reason);
        return 0;
    }

    if(s_gprs_ecm.sim_switch_cnt == 0)
    {
        ECM_Sel_L;                          /* 外部插卡 -> 贴片卡 */
        s_gprs_ecm.sim_type = ECM_SIM_EMBEDDED;
    }
    else
    {
        ECM_Sel_H;                          /* 贴片卡 -> 外部插卡(默认) */
        s_gprs_ecm.sim_type = ECM_SIM_EXTERNAL;
    }

    s_gprs_ecm.sim_switch_cnt++;
    s_gprs_ecm.retry = 0;
    s_gprs_ecm.state = ECM_ST_RESET;        /* 复位后重新走完整初始化 */
    printf("ECM: %s, switch to %s SIM (cnt=%d)\r\n", reason,
           (s_gprs_ecm.sim_type == ECM_SIM_EMBEDDED) ? "embedded" : "external",
           s_gprs_ecm.sim_switch_cnt);
    return 1;
}

/*
*********************************************************************************************************
*	函 数 名: gprs_ecm_gpio_init
*	功能说明: 4G 模块控制引脚初始化（参考 GPRS.c）
*	形    参: 无
*	返 回 值: 无
*********************************************************************************************************
*/
static void gprs_ecm_gpio_init(void)
{
    rcu_periph_clock_enable(ECM_NRST_GPIO_CLK);
    rcu_periph_clock_enable(ECM_PWRK_GPIO_CLK);
    rcu_periph_clock_enable(ECM_CTRL_GPIO_CLK);
    rcu_periph_clock_enable(ECM_Sel_GPIO_CLK);

    gpio_mode_set(ECM_NRST_GPIO, GPIO_MODE_OUTPUT, GPIO_PUPD_NONE, ECM_NRST_PIN);
    gpio_output_options_set(ECM_NRST_GPIO, GPIO_OTYPE_PP, GPIO_OSPEED_50MHZ, ECM_NRST_PIN);

    gpio_mode_set(ECM_PWRK_GPIO, GPIO_MODE_OUTPUT, GPIO_PUPD_NONE, ECM_PWRK_PIN);
    gpio_output_options_set(ECM_PWRK_GPIO, GPIO_OTYPE_PP, GPIO_OSPEED_50MHZ, ECM_PWRK_PIN);

    /* 4G_CTRL: PD10 驱动 AO3401A P 沟道 MOS, 栅极低电平导通 */
    gpio_mode_set(ECM_CTRL_GPIO, GPIO_MODE_OUTPUT, GPIO_PUPD_NONE, ECM_CTRL_PIN);
    gpio_output_options_set(ECM_CTRL_GPIO, GPIO_OTYPE_PP, GPIO_OSPEED_50MHZ, ECM_CTRL_PIN);

    gpio_mode_set(ECM_Sel_GPIO, GPIO_MODE_OUTPUT, GPIO_PUPD_NONE, ECM_Sel_PIN);
    gpio_output_options_set(ECM_Sel_GPIO, GPIO_OTYPE_PP, GPIO_OSPEED_50MHZ, ECM_Sel_PIN);

    ECM_CTRL_H;    /* 与 GPRS.c 一致: GPRS_CTRL_H */
    ECM_NRST_L;    /* Q9 反相: MCU 低 -> 模块 RESET_N 高, 不复位 */
    ECM_PWRK_L;    /* Q5 反相: MCU 低 -> 模块 PWRKEY 高, 未按键 */

#if (configUSE_EXT_SIM == 1)
    /* SIM 卡检测脚 PE1 配置为输入 */
    rcu_periph_clock_enable(ECM_DET_GPIO_CLK);
    gpio_mode_set(ECM_DET_GPIO, GPIO_MODE_INPUT, GPIO_PUPD_NONE, ECM_DET_PIN);

    if(ECM_DET_READ == 0)
    {
        s_gprs_ecm.sim_type = ECM_SIM_EMBEDDED;
        s_gprs_ecm.sim_switch_cnt = 1;   /* 初始即贴片卡, 切卡时切回外部卡 */
        ECM_Sel_L;
    }
    else
    {
        s_gprs_ecm.sim_type = ECM_SIM_EXTERNAL;
        ECM_Sel_H;
    }
#else
    s_gprs_ecm.sim_type = ECM_SIM_EXTERNAL;
    ECM_Sel_H;
#endif
}

/*
*********************************************************************************************************
*	函 数 名: gprs_ecm_init
*	功能说明: 初始化 4G 模块底层(GPIO/接收队列/AT互斥锁/USART0)
*	形    参: 无
*	返 回 值: 无
*	注    意: 调用本函数后不要再调用 gprs_init_function(), 避免重复创建队列/任务
*********************************************************************************************************
*/
void gprs_ecm_init(void)
{
    memset(&s_gprs_ecm, 0, sizeof(s_gprs_ecm));

    gprs_ecm_gpio_init();                     /* 内部按 configUSE_EXT_SIM 选卡并记录 sim_type */
    s_gprs_ecm.net_mode = ECM_NETMODE_ECM;    /* 本模块运行在 ECM 网络模式 */
    gprs_rx_queue_init_function();   /* 须在使能串口接收前调用 */

    if(g_gprs_at_mutex == NULL)
    {
        g_gprs_at_mutex = xSemaphoreCreateRecursiveMutex();
        configASSERT(g_gprs_at_mutex);
    }

    ECM_UART_INIT(ECM_BAUDRATE);    /* USART0(PA9/PA10) 由 4G 独占 */
}

/*
*********************************************************************************************************
*	函 数 名: gprs_ecm_power_on
*	功能说明: PWRKEY 开机脉冲(ML307R 需拉低 2s~3.5s)
*	形    参: 无
*	返 回 值: 无
*********************************************************************************************************
*/
static void gprs_ecm_power_on(void)
{
    ECM_PWRK_H;
    ECM_DELAY_MS(2010);
    ECM_PWRK_L;
    ECM_DELAY_MS(100);
}

/*
*********************************************************************************************************
*	函 数 名: gprs_ecm_reset
*	功能说明: 硬件复位(RESET_N 拉低 500ms), 用于拨号模式配置后重启生效
*	形    参: 无
*	返 回 值: 无
*********************************************************************************************************
*/
static void gprs_ecm_reset(void)
{
    ECM_NRST_H;
    ECM_DELAY_MS(500);
    ECM_NRST_L;
    ECM_DELAY_MS(100);
}

/*
*********************************************************************************************************
*	函 数 名: gprs_ecm_parse_mode
*	功能说明: 从 +MDIALUPCFG: "mode",<n> 中解析拨号模式
*	形    参: 无
*	返 回 值: 0-RNDIS 1-ECM 0xFF-解析失败
*********************************************************************************************************
*/
static uint8_t gprs_ecm_parse_mode(void)
{
    char *p = strstr((char *)gprs_at_buff, "+MDIALUPCFG:");
    if(p == NULL){ return 0xFF; }

    p = strchr(p, ',');
    if(p == NULL){ return 0xFF; }

    return (uint8_t)atoi(p + 1);
}

/*
*********************************************************************************************************
*	函 数 名: gprs_ecm_sync_status
*	功能说明: 把 ECM 读到的模块信息同步到 GPRS.c 的全局状态缓存
*	形    参: 无
*	返 回 值: 无
*	注    意: com.c/print.c 直接调用 gprs_get_imei/csq 时不区分 AT/ECM, 必须保持数据有效
*********************************************************************************************************
*/
static void gprs_ecm_sync_status(void)
{
    memset(&sg_gprs_status_t.status, 0, sizeof(sg_gprs_status_t.status));
    memset(sg_gprs_status_t.ccid, 0, sizeof(sg_gprs_status_t.ccid));
    memset(sg_gprs_status_t.imei, 0, sizeof(sg_gprs_status_t.imei));
    memset(sg_gprs_status_t.model, 0, sizeof(sg_gprs_status_t.model));

    memcpy(sg_gprs_status_t.ccid, s_gprs_ecm.ccid, sizeof(s_gprs_ecm.ccid) - 1U);
    memcpy(sg_gprs_status_t.imei, s_gprs_ecm.imei, sizeof(s_gprs_ecm.imei) - 1U);
    memcpy(sg_gprs_status_t.model, s_gprs_ecm.model, sizeof(s_gprs_ecm.model) - 1U);
    memcpy(sg_gprs_status_t.status.ip, s_gprs_ecm.ipv4, sizeof(s_gprs_ecm.ipv4) - 1U);

    sg_gprs_status_t.status.csq = s_gprs_ecm.csq;
    sg_gprs_status_t.status.com = 1;    /* AT 通信正常 */
    sg_gprs_status_t.status.sim = 1;    /* SIM 就绪 */
    sg_gprs_status_t.status.net = 1;    /* 已注网/已拨号 */
    sg_gprs_status_t.mount = 1;         /* 模块挂载成功 */
}

/*
*********************************************************************************************************
*	函 数 名: gprs_ecm_status_check
*	功能说明: ECM 初始化状态机, 由主循环周期调用(建议 100ms)
*	形    参: 无
*	返 回 值: 1-初始化进行中(继续调用) 0-已完成(成功或失败, 查 gprs_ecm_get_result)
*********************************************************************************************************
*/
int8_t gprs_ecm_status_check(void)
{
    int ret;
    char *p;
    int cid = 0;
    int up = 0;
    char gw[16] = {0};
    uint8_t  index = 0;
    int time[6] = {0};

    switch(s_gprs_ecm.state)
    {
        case ECM_ST_BOOT:
            gprs_ecm_power_on();
            ECM_DELAY_MS(3000);     /* ML307R 开机到串口可用约 3~5s */
            s_gprs_ecm.retry = 0;
            s_gprs_ecm.state = ECM_ST_COMM_CHECK;
            break;

        case ECM_ST_COMM_CHECK:
            if(gprs_ecm_send_at("AT\r\n", "\r\nOK\r\n", 100) == GPRS_SEND_OK)
            {
                gprs_ecm_send_at("ATE0\r\n", NULL, 0);   /* 关闭回显, 避免 AT 口循环输出 */
                s_gprs_ecm.retry = 0;
                s_gprs_ecm.state = ECM_ST_MODE_QUERY;   /* 先判模式: 已是 ECM 则跳过全部配置 */
            }
            else if(++s_gprs_ecm.retry >= 30)
            {
                s_gprs_ecm.state = ECM_ST_RESET;
            }
            break;

        case ECM_ST_SIM:
            if(gprs_ecm_send_at("AT+CPIN?\r\n", "+CPIN: READY", 100) == GPRS_SEND_OK)
            {
                /* 参考 GPRS.c: 关闭 SIM 热插拔并读取 ICCID(原文命令末尾多一个引号, 此处按正确语法) */
                gprs_ecm_send_at("AT+MCFG=\"simhot\",0\r\n", NULL, 0);
                ECM_DELAY_MS(20);
                for(index = 0; index < 3; index++)
                {
                    if(gprs_ecm_send_at("AT+ICCID\r\n", "+ICCID:", 100) == GPRS_SEND_OK)
                    {
                        p = strstr((char *)gprs_at_buff, "+ICCID: ");
                        if(p != NULL)
                        {
                            memcpy(s_gprs_ecm.ccid, p + 8, 20);
                        }
                        break;
                    }
                }
                s_gprs_ecm.retry = 0;
                s_gprs_ecm.state = ECM_ST_CFUN;
                break;
            }

            /* +CME ERROR: 10 = SIM 未插入(参考 GPRS.c), 初始化阶段切卡 */
            if(strstr((char *)gprs_at_buff, "+CME ERROR: 10") != NULL)
            {
                if(gprs_ecm_switch_sim("SIM not inserted")){ break; }
            }

            if(++s_gprs_ecm.retry >= 20)
            {
                printf("ECM: SIM not ready (type=%d)\r\n", s_gprs_ecm.sim_type);
                gprs_ecm_set_fail_reason("SIM卡未就绪(当前%s卡, 两张卡均失败)",
                                         s_gprs_ecm.sim_type ? "贴片" : "外插");
                s_gprs_ecm.state = ECM_ST_FAILED;
            }
            break;

        case ECM_ST_CFUN:
            /* 协议栈状态(参考 GPRS.c GPRS_CFUN) */
            if(gprs_ecm_send_at("AT+CFUN?\r\n", "+CFUN: 1", 25) == GPRS_SEND_OK)
            {
                s_gprs_ecm.retry = 0;
                s_gprs_ecm.state = ECM_ST_NET;
            }
            else if(++s_gprs_ecm.retry >= 10)
            {
                s_gprs_ecm.state = ECM_ST_RESET;
            }
            break;

        case ECM_ST_NET:
            if(gprs_ecm_send_at("AT+CEREG?\r\n", "+CEREG:", 1000) == GPRS_SEND_OK)
            {
                p = strstr((char *)gprs_at_buff, "+CEREG:");
                if(p && sscanf(p, "+CEREG: %d,%d", &cid, &up) == 2)
                {
                    if(cid == 0)                    /* 参考 GPRS.c: 打开主动上报 */
                    {
                        gprs_ecm_send_at("AT+CEREG=2\r\n", NULL, 0);
                    }
                    if(up == 1 || up == 5)          /* 已注册(本地/漫游) */
                    {
                        s_gprs_ecm.retry = 0;
                        s_gprs_ecm.state = ECM_ST_CCLK;     /* 同步时间后再拨号 */
                        break;
                    }
                    if(up == 3)                     /* 注册被拒: 网络故障, 切卡 */
                    {
                        if(gprs_ecm_switch_sim("network registration denied")){ break; }
                    }
                }
            }
            if(++s_gprs_ecm.retry >= 50)            /* 连续注册失败/超时: 网络故障, 切卡 */
            {
                if(gprs_ecm_switch_sim("network register failed")){ break; }
                printf("ECM: network register failed on both SIMs\r\n");
                gprs_ecm_set_fail_reason("网络注册失败(两张卡均超时或被拒)");
                s_gprs_ecm.state = ECM_ST_FAILED;
            }
            ECM_DELAY_MS(260);
            break;

        case ECM_ST_CCLK:
            /* 同步时间(参考 GPRS.c GPRS_CCLK) */
            if(gprs_ecm_send_at("AT+CCLK?\r\n", "+CCLK: ", 25) == GPRS_SEND_OK)
            {
                p = strstr((char *)gprs_at_buff, "+CCLK: ");
                if(p != NULL && sscanf(p + 8, "%d/%d/%d,%d:%d:%d",
                                       &time[0], &time[1], &time[2],
                                       &time[3], &time[4], &time[5]) == 6)
                {
                    time[0] += 2000;
                    app_set_current_time(time, 1);
                    s_gprs_ecm.retry = 0;
                    s_gprs_ecm.state = ECM_ST_DIALUP;
                    break;
                }
            }
            if(++s_gprs_ecm.retry >= 20)
            {
                s_gprs_ecm.state = ECM_ST_RESET;
            }
            ECM_DELAY_MS(200);
            break;

        case ECM_ST_APN:
            if(gprs_ecm_send_at("AT+CGDCONT=1,\"IP\",\"" ECM_APN "\"\r\n", "\r\nOK\r\n", 200) == GPRS_SEND_OK)
            {
                s_gprs_ecm.retry = 0;
                s_gprs_ecm.state = ECM_ST_SIM;   /* 配置完成后再检查 SIM/网络 */
            }
            else if(++s_gprs_ecm.retry >= 10)
            {
                gprs_ecm_set_fail_reason("APN配置失败(CGDCONT无应答, APN=%s)", ECM_APN);
                s_gprs_ecm.state = ECM_ST_FAILED;
            }
            break;

        case ECM_ST_MODE_QUERY:
            ret = gprs_ecm_send_at("AT+MDIALUPCFG=\"mode\"\r\n", "+MDIALUPCFG:", 200);
            if(ret == GPRS_SEND_OK)
            {
                s_gprs_ecm.mode = gprs_ecm_parse_mode();
                printf("ECM: current dial mode = %d (0=RNDIS, 1=ECM)\r\n", s_gprs_ecm.mode);
                s_gprs_ecm.retry = 0;
                if(s_gprs_ecm.mode == 1)
                {
                    /* 已是 ECM: 不再下发 APN/模式配置, 也不重启, 直接检查 SIM/网络后拨号 */
                    printf("ECM: already ECM mode, skip configuration\r\n");
                    s_gprs_ecm.state = ECM_ST_SIM;
                }
                else
                {
                    s_gprs_ecm.state = ECM_ST_MODE_SET;
                }
            }
            else if(++s_gprs_ecm.retry >= 10)
            {
                gprs_ecm_set_fail_reason("读拨号模式失败(MDIALUPCFG查询无应答)");
                s_gprs_ecm.state = ECM_ST_FAILED;
            }
            break;

        case ECM_ST_MODE_SET:
            /* 手册 3.3.2: mode=1 为 ECM; 重启生效且掉电保存 */
            if(gprs_ecm_send_at("AT+MDIALUPCFG=\"mode\",1\r\n", "\r\nOK\r\n", 500) == GPRS_SEND_OK)
            {
                printf("ECM: set MDIALUPCFG mode=1 OK, reboot module...\r\n");
                s_gprs_ecm.retry = 0;
                s_gprs_ecm.state = ECM_ST_REBOOT;
            }
            else if(++s_gprs_ecm.retry >= 10)
            {
                gprs_ecm_set_fail_reason("设置ECM拨号模式失败(MDIALUPCFG写入无应答)");
                s_gprs_ecm.state = ECM_ST_FAILED;
            }
            break;

        case ECM_ST_REBOOT:
            gprs_ecm_reset();
            ECM_DELAY_MS(5000);     /* 等待模块重启并重新驻网 */
            s_gprs_ecm.retry = 0;
            s_gprs_ecm.state = ECM_ST_MODE_VERIFY;
            break;

        case ECM_ST_MODE_VERIFY:
            if(gprs_ecm_send_at("AT\r\n", "\r\nOK\r\n", 200) == GPRS_SEND_OK)
            {
                gprs_ecm_send_at("ATE0\r\n", NULL, 0);
                if(gprs_ecm_send_at("AT+MDIALUPCFG=\"mode\"\r\n", "+MDIALUPCFG:", 200) == GPRS_SEND_OK)
                {
                    s_gprs_ecm.mode = gprs_ecm_parse_mode();
                }
                if(s_gprs_ecm.mode == 1)
                {
                    printf("ECM: mode verified = 1\r\n");
                    s_gprs_ecm.retry = 0;
                    s_gprs_ecm.state = ECM_ST_APN;   /* 重启后重新下发 APN */
                    break;
                }
            }
            if(++s_gprs_ecm.retry >= 20)
            {
                printf("ECM: verify mode failed\r\n");
                gprs_ecm_set_fail_reason("拨号模式确认失败(回读mode=%d, 期望1=ECM)", s_gprs_ecm.mode);
                s_gprs_ecm.state = ECM_ST_FAILED;
            }
            break;

        case ECM_ST_DIALUP:
            /* 手册 3.3.3: 拨号命令, 成功后主机侧通过 DHCP 获取 USB 网卡地址 */
            if(gprs_ecm_send_at("AT+MDIALUP=1,1\r\n", "\r\nOK\r\n", 3000) == GPRS_SEND_OK)
            {
                s_gprs_ecm.retry = 0;
                s_gprs_ecm.state = ECM_ST_DIAL_CHECK;
            }
            else if(++s_gprs_ecm.retry >= 10)       /* 拨号命令连续失败: 网络故障, 切卡 */
            {
                if(gprs_ecm_switch_sim("dialup command failed")){ break; }
                gprs_ecm_set_fail_reason("拨号命令失败(两张卡均无应答)");
                s_gprs_ecm.state = ECM_ST_FAILED;
            }
            break;

        case ECM_ST_DIAL_CHECK:
            if(gprs_ecm_send_at("AT+MDIALUP?\r\n", "+MDIALUP:", 500) == GPRS_SEND_OK)
            {
                p = strstr((char *)gprs_at_buff, "+MDIALUP:");
                /* +MDIALUP: 1,1,"IPv4","网关","DNS1","DNS2"; ECM 下网关字段为空 */
                if(p && sscanf(p, "+MDIALUP: %d,%d,\"%15[^\"]\",\"%15[^\"]\",\"%15[^\"]\",\"%15[^\"]\"",
                               &cid, &up, s_gprs_ecm.ipv4, gw, s_gprs_ecm.dns1, s_gprs_ecm.dns2) >= 3 && up == 1)
                {
                    s_gprs_ecm.dialup = 1;
                    printf("ECM: dialup OK, IPv4=%s DNS=%s/%s\r\n",
                           s_gprs_ecm.ipv4, s_gprs_ecm.dns1, s_gprs_ecm.dns2);
                    s_gprs_ecm.state = ECM_ST_CGMR;     /* 继续读取模块信息 */
                    break;
                }
            }
            if(++s_gprs_ecm.retry >= 20)            /* 拨号结果连续失败: 网络故障, 切卡 */
            {
                if(gprs_ecm_switch_sim("dialup failed")){ break; }
                printf("ECM: dialup failed on both SIMs\r\n");
                gprs_ecm_set_fail_reason("拨号失败(两张卡均未激活PDP)");
                s_gprs_ecm.state = ECM_ST_FAILED;
            }
            ECM_DELAY_MS(1000);
            break;

        case ECM_ST_CGMR:
            /* 查询模块版本(参考 GPRS.c GPRS_CGMR) */
            if(gprs_ecm_send_at("AT+CGMR\r\n", "\r\nOK\r\n", 100) == GPRS_SEND_OK)
            {
                p = strstr((char *)gprs_at_buff, "OK");
                if(p != NULL)
                {
                    int addr_len = (int)(p - (char *)gprs_at_buff) - 6;
                    if(addr_len > 0 && addr_len < (int)sizeof(s_gprs_ecm.model))
                    {
                        memset(s_gprs_ecm.model, 0, sizeof(s_gprs_ecm.model));
                        memcpy(s_gprs_ecm.model, gprs_at_buff + 2, addr_len);
                    }
                }
            }
            s_gprs_ecm.state = ECM_ST_IMEI;     /* 与 GPRS.c 一致: 失败也继续 */
            break;

        case ECM_ST_IMEI:
            /* 查询模块 IMEI(参考 GPRS.c GPRS_IMEI) */
            if(gprs_ecm_send_at("AT+CGSN=1\r\n", "+CGSN: ", 50) == GPRS_SEND_OK)
            {
                p = strstr((char *)gprs_at_buff, "+CGSN: ");
                if(p != NULL)
                {
                    memset(s_gprs_ecm.imei, 0, sizeof(s_gprs_ecm.imei));
                    memcpy(s_gprs_ecm.imei, p + 7, 15);
                }
            }
            s_gprs_ecm.state = ECM_ST_CSQ;
            break;

        case ECM_ST_CSQ:
            /* 信号强度(参考 GPRS.c GPRS_CSQ) */
            if(gprs_ecm_send_at("AT+CSQ\r\n", "+CSQ: ", 25) == GPRS_SEND_OK)
            {
                p = strstr((char *)gprs_at_buff, "+CSQ: ");
                if(p != NULL && sscanf(p, "+CSQ: %d,%d", &cid, &up) == 2 && cid != 99)
                {
                    s_gprs_ecm.csq = (uint8_t)(cid + 1);
                    printf("ECM: CCID=%s IMEI=%s MODEL=%s CSQ=%d\r\n",
                           (char *)s_gprs_ecm.ccid, (char *)s_gprs_ecm.imei,
                           (char *)s_gprs_ecm.model, s_gprs_ecm.csq);
                    s_gprs_ecm.retry = 0;
                    s_gprs_ecm.state = ECM_ST_SUCCESS;
                    break;
                }
            }
            if(++s_gprs_ecm.retry >= 10)
            {
                s_gprs_ecm.csq = 0;
                printf("ECM: CCID=%s IMEI=%s MODEL=%s CSQ=0\r\n",
                       (char *)s_gprs_ecm.ccid, (char *)s_gprs_ecm.imei,
                       (char *)s_gprs_ecm.model);
                s_gprs_ecm.state = ECM_ST_SUCCESS;
            }
            ECM_DELAY_MS(200);
            break;

        case ECM_ST_RESET:
            gprs_ecm_reset();
            ECM_DELAY_MS(3000);
            s_gprs_ecm.retry = 0;
            s_gprs_ecm.state = ECM_ST_COMM_CHECK;
            break;

        case ECM_ST_SUCCESS:
            gprs_ecm_sync_status();     /* 同步 IMEI/CCID/CSQ/IP 到 GPRS.c 缓存 */
            s_gprs_ecm.result = 1;
            return 0;

        case ECM_ST_FAILED:
        default:
            s_gprs_ecm.result = 2;
            return 0;
    }

    return 1;
}

/*
*********************************************************************************************************
*	函 数 名: gprs_ecm_get_result
*	功能说明: 获取 ECM 初始化结果
*	形    参: 无
*	返 回 值: 0-进行中 1-成功 2-失败
*********************************************************************************************************
*/
uint8_t gprs_ecm_get_result(void)
{
    return s_gprs_ecm.result;
}

/*
*********************************************************************************************************
*	函 数 名: gprs_ecm_get_stage_desc
*	功能说明: 获取当前初始化阶段描述(网页显示具体进度)
*	形    参: 无
*	返 回 值: 阶段描述字符串
*********************************************************************************************************
*/
const char *gprs_ecm_get_stage_desc(void)
{
    uint8_t stage = s_gprs_ecm.state;

    if (stage >= (uint8_t)(sizeof(s_gprs_ecm_stage_desc) / sizeof(s_gprs_ecm_stage_desc[0])))
    {
        stage = ECM_ST_BOOT;
    }
    return s_gprs_ecm_stage_desc[stage];
}

/*
*********************************************************************************************************
*	函 数 名: gprs_ecm_get_fail_reason
*	功能说明: 获取初始化失败原因
*	形    参: 无
*	返 回 值: 失败原因字符串(成功/进行中为空串)
*********************************************************************************************************
*/
const char *gprs_ecm_get_fail_reason(void)
{
    return s_gprs_ecm.fail_reason;
}

/*
*********************************************************************************************************
*	函 数 名: gprs_ecm_get_sim_type
*	功能说明: 获取当前 SIM 卡类型
*	形    参: 无
*	返 回 值: 0-外部插卡 1-贴片卡
*********************************************************************************************************
*/
uint8_t gprs_ecm_get_sim_type(void)
{
    return s_gprs_ecm.sim_type;
}

/*
*********************************************************************************************************
*	函 数 名: gprs_ecm_get_net_mode
*	功能说明: 获取当前 4G 网络模式
*	形    参: 无
*	返 回 值: 0-AT Socket 模式 1-ECM 网卡模式
*********************************************************************************************************
*/
uint8_t gprs_ecm_get_net_mode(void)
{
    return s_gprs_ecm.net_mode;
}

/*
*********************************************************************************************************
*	函 数 名: gprs_ecm_get_info
*	功能说明: 获取拨号模式与拨号结果(供调试打印)
*	形    参: mode: 拨号模式输出, ip: IPv4 输出
*	返 回 值: 1-PDP 已激活 0-未激活
*********************************************************************************************************
*/
uint8_t gprs_ecm_get_info(uint8_t *mode, char *ip)
{
    if(mode){ *mode = s_gprs_ecm.mode; }
    if(ip){ strcpy(ip, s_gprs_ecm.ipv4); }
    return s_gprs_ecm.dialup;
}

/*
*********************************************************************************************************
*	函 数 名: gprs_ecm_dial_down
*	功能说明: 断开 ECM 拨号(手册 5.2: AT+MDIALUP=1,0)
*	形    参: 无
*	返 回 值: 0-成功 非0-失败
*********************************************************************************************************
*/
int8_t gprs_ecm_dial_down(void)
{
    int ret = gprs_ecm_send_at("AT+MDIALUP=1,0\r\n", "\r\nOK\r\n", 2000);
    if(ret == GPRS_SEND_OK)
    {
        s_gprs_ecm.dialup = 0;
        return 0;
    }
    return -1;
}

/*
*********************************************************************************************************
*	函 数 名: gprs_ecm_restart
*	功能说明: 模块异常时重启(硬复位后重新走 AT 检查/拨号)
*	形    参: 无
*	返 回 值: 无
*	注    意: 不能重新调用 gprs_ecm_init(), 否则会重复创建接收队列和任务
*********************************************************************************************************
*/
void gprs_ecm_restart(void)
{
    s_gprs_ecm.result = GPRS_ECM_RESULT_RUNNING;
    s_gprs_ecm.dialup = 0;
    s_gprs_ecm.retry  = 0;
    s_gprs_ecm.fail_reason[0] = '\0';       /* 新一轮初始化清除上次失败原因 */
    s_gprs_ecm.state  = ECM_ST_RESET;       /* 下一轮状态机执行硬复位 */

    sg_gprs_status_t.mount = 0;
    sg_gprs_status_t.status.csq = 0;
}

/*
*********************************************************************************************************
*	函 数 名: gprs_ecm_get_ccid
*	功能说明: 获取 SIM 卡号(ICCID)
*	形    参: 无
*	返 回 值: 字符串指针
*********************************************************************************************************
*/
uint8_t *gprs_ecm_get_ccid(void)
{
    return s_gprs_ecm.ccid;
}

/*
*********************************************************************************************************
*	函 数 名: gprs_ecm_get_csq
*	功能说明: 获取信号强度(rssi+1, 与 GPRS.c 一致)
*	形    参: 无
*	返 回 值: 信号强度
*********************************************************************************************************
*/
uint8_t gprs_ecm_get_csq(void)
{
    return s_gprs_ecm.csq;
}
