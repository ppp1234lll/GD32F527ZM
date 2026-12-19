/********************************************************************************
* @File name  : RTC实时时钟驱动文件
* @Description: 基于 GD32F527 官方 RTC 例程(V1.4.0) 校准的RTC驱动，支持时间/日期设置、读取、闹钟配置
* @Author     : ZHLE
*  Version Date        Modification Description
*  V1.1    2026-11-21  zb/zh    时钟源改外部LXTAL，抽出rtc_clock_source_config()，LSE起振失败回退IRC32K
*  V1.2    2026-11-21  zb/zh    LSE起振改带超时等待，逐级提升驱动能力重试，失败打印BDCTL值
*  V1.3    2026-11-21  zb/zh    起振前先关LXTALEN再写驱动位；RTCSRC锁死LXTAL时复位备份域解锁再切IRC32K
*  V1.4    2026-11-21  zb/zh    增加停走自检(读RTC_SS)与兜底恢复，初始化后打印RTC寄存器快照
*  V1.5    2026-11-21  zb/zh    精简LSE处理：只起振一次，失败直接切IRC32K；删除二级驱动重试与停走自检
********************************************************************************/
#include "bsp_rtc.h"
#include "bsp.h"
#include "time.h"
//#include "app.h"
//#include "gsm.h"

// 时钟源宏定义（外接 32.768kHz 晶振 X1: PC14/OSC32_IN、PC15/OSC32_OUT）
#define RTC_CLOCK_SOURCE_LXTAL
// #define RTC_CLOCK_SOURCE_IRC32K

// 分频因子 32768 = ASYNCHPREDIV *  SYNCHPREDIV
#ifdef RTC_CLOCK_SOURCE_IRC32K
#define ASYNCHPREDIV         0x63 // 异步分频因子
#define SYNCHPREDIV          0x13F // 同步分频因子
// 写入到备份寄存器的数据宏定义
#define RTC_BKP_DATA         0x3232
#else
#define ASYNCHPREDIV         0X7F
#define SYNCHPREDIV          0XFF
// 写入到备份寄存器的数据宏定义
#define RTC_BKP_DATA         0x32F0
#endif

// 闹钟相关宏定义
#define ALARM_HOURS               1   // 0~23
#define ALARM_MINUTES             00  // 0~59
#define ALARM_SECONDS             00  // 0~59


// 初始化默认时间
rtc_time_t default_rtc_time = {2023,12,25,2,11,48,0};

static rtc_parameter_struct rtc_initpara;
static rtc_alarm_struct  rtc_alarm;

// 声明内部函数：通过年月日计算星期
static uint8_t get_week_form_time(uint16_t year,uint8_t month,uint8_t day);
static uint8_t RTC_ByteToBcd2(uint8_t Value);
static uint8_t RTC_Bcd2ToByte(uint8_t Value);
/* RTC 时钟源对应的分频因子：LSE 为 32768Hz(0x7F/0xFF)，IRC32K 为 32000Hz(0x63/0x13F)。
   RTC_Set_Time() 直接引用这两个变量，保证"时间写入"与"实际时钟源"始终匹配 */
static uint16_t rtc_factor_asyn = ASYNCHPREDIV;
static uint16_t rtc_factor_syn  = SYNCHPREDIV;

/*
*********************************************************************************************************
*    函 数 名: lxtal_wait_stable
*    功能说明: 带超时的 LSE 起振等待
*    形    参: timeout_ms 超时时间(ms)
*    返 回 值: 0,已起振;1,超时
*    说    明: 不用库里的 rcu_osci_stab_wait()——它的超时是 0x0FFFFFFF 次循环，
*              晶振没焊或损坏时要卡住好几秒，明显拖慢启动
*********************************************************************************************************
*/
static uint8_t lxtal_wait_stable(uint16_t timeout_ms)
{
    while(timeout_ms--)
    {
        if(0U != (RCU_BDCTL & RCU_BDCTL_LXTALSTB))
        {
            return 0;
        }
        dwt_delay_ms(1);
    }
    return 1;
}

/*
*********************************************************************************************************
*    函 数 名: rtc_bkp_domain_reset
*    功能说明: 复位备份域，解锁只能写一次的 RTCSRC
*    形    参: 无
*    返 回 值: 无
*    说    明: 代价是 RTC 日历与 BKPx 备份寄存器全部清零，时间会回落到默认值，
*              由 bsp_InitRTC() 里的 RTC_BKP0 判断自动重写
*********************************************************************************************************
*/
static void rtc_bkp_domain_reset(void)
{
    rcu_periph_clock_enable(RCU_PMU);
    pmu_backup_write_enable();
    rcu_bkp_reset_enable();
    rcu_bkp_reset_disable();
    /* BKPRST 会把 PMU_CTL.BKPWEN 一起清掉，必须重新使能，否则后续写 BDCTL/BKP 全部无效 */
    pmu_backup_write_enable();
}

/*
*********************************************************************************************************
*    函 数 名: rtc_clock_source_config
*    功能说明: 配置RTC时钟源（对应官方例程 Calendar_alarm/rtc_pre_config() 的时钟部分）
*    形    参: 无
*    返 回 值: 0,成功;1,失败
*    说    明: 1) 常规流程不调用 rcu_bkp_reset_enable()/disable()，与官方 rtc_pre_config() 一致；
*              2) RCU_BDCTL.RTCSRC 在备份域复位后只能写入一次，重复写入会被硬件忽略，
*                 所以本函数每次上电调用是安全的（不会打断正在走时的RTC）；
*              3) 增加容错：LSE 起振失败时回退到内部 IRC32K，否则 RTC 将完全不走时
*                 （官方例程只有 rcu_osci_stab_wait 返回值未判断）；
*              4) 例外：RTCSRC 已被锁成 LXTAL 且 LSE 起不来时，RTC 会完全没有时钟，
*                 必须先复位备份域解锁 RTCSRC，才能切到 IRC32K。
*********************************************************************************************************
*/
static uint8_t rtc_clock_source_config(void)
{
#if defined (RTC_CLOCK_SOURCE_IRC32K)
    /* 使用IRC32K作为RTC时钟源会有误差 */
    rcu_osci_on(RCU_IRC32K);
    if(rcu_osci_stab_wait(RCU_IRC32K) == ERROR)
    {
        printf("IRC32K CLK INIT ERROR!!! \r\n");
        return 1;
    }
    /* 选择IRC32K做为RTC的时钟源 */
    rcu_rtc_clock_config(RCU_RTCSRC_IRC32K);
    rtc_factor_asyn = 0x63;
    rtc_factor_syn  = 0x13F;

#elif defined (RTC_CLOCK_SOURCE_LXTAL)

    /* 先试外部 32.768kHz 晶振。写驱动能力位前必须先关 LXTALEN，否则写不进去 */
    rcu_osci_off(RCU_LXTAL);
    rcu_lxtal_drive_capability_config(RCU_LXTALDRI_MED_HIGHER_DRIVE);
    rcu_osci_on(RCU_LXTAL);

    if(0 != lxtal_wait_stable(1000))
    {
        /* LSE 起不来，直接切内部 IRC32K */
        printf("LSE START FAIL, switch to IRC32K\r\n");

        /* RTCSRC 只能写一次。若已锁成 LXTAL，不先复位备份域就切不过去，
           RTC 会一直没时钟（时间永远停在 2000-01-01），代价是日历被清 */
        if(0x01U == (uint8_t)GET_BITS(RCU_BDCTL, 8, 9))
        {
            rtc_bkp_domain_reset();
        }

        rcu_osci_on(RCU_IRC32K);
        if(rcu_osci_stab_wait(RCU_IRC32K) == ERROR)
        {
            printf("IRC32K CLK INIT ERROR!!! \r\n");
            return 1;
        }
        rcu_rtc_clock_config(RCU_RTCSRC_IRC32K);
        rtc_factor_asyn = 0x63;
        rtc_factor_syn  = 0x13F;
    }
    else
    {
        /* 选择LSE做为RTC的时钟源 */
        rcu_rtc_clock_config(RCU_RTCSRC_LXTAL);
        rtc_factor_asyn = 0x7F;
        rtc_factor_syn  = 0xFF;
    }

#endif /* RTC_CLOCK_SOURCE_IRC32K */

    return 0;
}

/*
*********************************************************************************************************
*    函 数 名: bsp_InitRTC
*    功能说明: RTC初始化。
*    形    参: 无
*    返 回 值: 0,成功;1,失败
*********************************************************************************************************
*/
uint8_t bsp_InitRTC(void)
{
    uint8_t rtc_clk_source = 0;

    /* 使能 PMU 时钟 */
    rcu_periph_clock_enable(RCU_PMU);
    /* PMU_CTL:BKPWEN 置1，使能 RTC、RTC备份寄存器和备份SRAM 的访问 */
    pmu_backup_write_enable();

    /* 【正常流程不要】做 rcu_bkp_reset_enable()/rcu_bkp_reset_disable()：
       该操作会复位整个备份域（RTC 日历/计数器、BKPx 备份寄存器、BDCTL.RTCSRC 时钟源），
       导致每次复位后 RTC 时间清零、RTC_BKP0 恒为 0，RTC 完全失去"掉电走时"能力。
       只有在 RTCSRC 已锁成 LXTAL 而 LSE 又起振失败的死局里，
       才由 rtc_clock_source_config() 内部调用一次 rtc_bkp_domain_reset() 解锁。 */

    /* 配置 RTC 时钟源（LSE，失败则回退 IRC32K） */
    if(0 != rtc_clock_source_config())
    {
        return 1;
    }

    /* 使能RTC时钟 */
    rcu_periph_clock_enable(RCU_RTC);

    /* 等待 RTC APB 寄存器同步 */
    if(rtc_register_sync_wait() == ERROR)
    {
        printf("RTC SYNC ERROR!!!\r\n");
        return 1;
    }

    /* 与官方例程一致：同时判断备份数据标记 和 备份域时钟源选择位（RCU_BDCTL[9:8]）。
       只判断 RTC_BKP0 时，若出现"备份寄存器值还在、但 RTCSRC 已被清 0（无时钟源）"，
       RTC 会不配置时钟源而停止走时 */
    rtc_clk_source = (uint8_t)GET_BITS(RCU_BDCTL, 8, 9);

    /* check if RTC has aready been configured */
    if((RTC_BKP_DATA != RTC_BKP0) || (0x00 == rtc_clk_source))
    {
        /* 首次上电或备份域数据丢失：写入默认时间 */
        if(ERROR == RTC_Set_Time(default_rtc_time))
        {
            return 1;
        }
    }

    RTC_AlarmSet();  /* 每天 01:00:00 触发（见 ALARM_HOURS/ALARM_MINUTES/ALARM_SECONDS） */
    return 0;
}

/*
*********************************************************************************************************
*    函 数 名: RTC_Set_Time
*    功能说明: 设置RTC时间和日期（固定24小时制，星期由年月日自动推算后写入）
*    形    参: 
*    @rtc         : rtc_time_t结构体
*                   rtc.year：4位完整年份（2000~2099）
*                   rtc.month：月份（1-12）
*                   rtc.data：日期（1-31）
*                   rtc.hour：小时（0-23）
*                   rtc.min：分钟（0-59）
*                   rtc.sec：秒钟（0-59）
*                   （rtc.week 由本函数自动计算，入参可忽略）
*    返 回 值:     ErrStatus枚举值
*                SUCCESS(1)：设置成功
*                ERROR(0)：设置失败（如RTC未进入初始化模式）
*********************************************************************************************************
*/
ErrStatus RTC_Set_Time(rtc_time_t rtc)
{
    /* 写 RTC 寄存器前必须使能备份域写访问。官方例程在 main() 里统一调用
       pmu_backup_write_enable()，这里内聚到接口内部，避免单独调用本函数时写入被忽略 */
    rcu_periph_clock_enable(RCU_PMU);
    pmu_backup_write_enable();

    /* 参数合法性检查：日期/时间寄存器是 BCD 码，非法值会被硬件照收并显示成错误时间 */
    if((rtc.year < 2000) || (rtc.year > 2099) || (rtc.month < 1) || (rtc.month > 12) ||
       (rtc.data < 1) || (rtc.data > 31) || (rtc.hour > 23) || (rtc.min > 59) || (rtc.sec > 59))
    {
        printf("\n\r** RTC parameter invalid: %04d-%02d-%02d %02d:%02d:%02d **\n\r",
               rtc.year, rtc.month, rtc.data, rtc.hour, rtc.min, rtc.sec);
        return ERROR;
    }

    /* 分频因子跟随实际使用的时钟源(LSE/IRC32K)，不能写死 */
    rtc_initpara.factor_asyn = rtc_factor_asyn;  /* 设置异步预分频器的值 */
    rtc_initpara.factor_syn = rtc_factor_syn;    /* 设置同步预分频器的值 */
    // 设置日期
    rtc.week = get_week_form_time(rtc.year,rtc.month,rtc.data);
    rtc_initpara.year = RTC_ByteToBcd2(rtc.year - 2000);
    rtc_initpara.day_of_week = RTC_ByteToBcd2(rtc.week);
    rtc_initpara.month = RTC_ByteToBcd2(rtc.month);
    rtc_initpara.date = RTC_ByteToBcd2(rtc.data);

    // 设置时间
    rtc_initpara.display_format = RTC_24HOUR; // 24小时制
    // 24小时制下 am_pm 不参与计时，但按 >=12 判下午，避免 12:xx 被判成上午
    rtc_initpara.am_pm = (rtc.hour >= 12) ? RTC_PM : RTC_AM;
    rtc_initpara.hour    = RTC_ByteToBcd2(rtc.hour);
    rtc_initpara.minute    = RTC_ByteToBcd2(rtc.min);      
    rtc_initpara.second    = RTC_ByteToBcd2(rtc.sec);      
    /* RTC current time configuration */
    if(ERROR == rtc_init(&rtc_initpara))
    {
        printf("\n\r** RTC time configuration failed! **\n\r");
        return ERROR;
    }
    else
    {
        printf("\n\r** RTC time configuration success! **\n\r");
        RTC_BKP0 = RTC_BKP_DATA;
        return SUCCESS;
    }
}

/* 月份天数对照表（用于计算星期） */                                         
const uint8_t cg_table_week[12]={0,3,3,6,1,4,6,2,5,0,3,5};
/*
*********************************************************************************************************
*    函 数 名: get_week_form_time
*    功能说明: 通过年月日计算对应的星期几
*    形    参: 
*    @year        : 4位完整年份（如2024）
*    @month        : 月份（1-12）
*    @day        : 日期（1-31）
*    返 回 值: 星期标识（1=周一 ... 7=周日，与RTC硬件day_of_week取值范围一致）
*********************************************************************************************************
*/
static uint8_t get_week_form_time(uint16_t year,uint8_t month,uint8_t day)
{    
    uint16_t temp2;
    uint8_t yearH,yearL;
    
    yearH=year/100;    yearL=year%100; 
    // 若为21世纪（yearH>19），年份低位加100（适配计算公式）
    if (yearH>19)yearL+=100;
    // 计算核心逻辑（仅支持1900年以后）  
    temp2=yearL+yearL/4;
    temp2=temp2%7; 
    temp2=temp2+day+cg_table_week[month-1];
    // 若为闰年且月份小于3，需减1（修正闰年2月的影响）
    if (yearL%4==0&&month<3)temp2--;
    
    /* 本算法得到 0~6（0=周日），而 RTC 寄存器 day_of_week 的合法范围是 1~7，
       0 属于非法值（官方例程用 RTC_SUNDAY=7），故把 0 映射为 7 */
    temp2 = temp2 % 7;
    return (uint8_t)((0 == temp2) ? RTC_SUNDAY : temp2);
}    

/*
*********************************************************************************************************
*    函 数 名: RTC_set_Time
*    功能说明: 统一设置RTC时间和日期（自动计算星期）
*    形    参: 
*    @rtc        : rtc_time_t类型结构体，包含时间日期信息
*                  rtc.year：4位完整年份（如2024）
*                  rtc.month：月份（1-12）
*                  rtc.data：日期（1-31，变量名data实际为day）
*                  rtc.hour：小时（24小时制，0-23）
*                  rtc.min：分钟（0-59）
*                  rtc.sec：秒钟（0-59）
*    返 回 值: 无
*********************************************************************************************************
*/
void RTC_set_Time(rtc_time_t rtc)
{
    // 自动计算星期并赋值
    rtc.week = get_week_form_time(rtc.year,rtc.month,rtc.data);
    
    // 使能PWR时钟（RTC属于备份域，需先开启PWR时钟）
    rcu_periph_clock_enable(RCU_PMU);
    pmu_backup_write_enable();

    // 设置时间
    if(ERROR == RTC_Set_Time(rtc))
    {
        printf("\n\r** RTC time configuration failed! **\n\r");
        return;
    }
}

/*
*********************************************************************************************************
*    函 数 名: RTC_Get_Time
*    功能说明: 读取当前RTC时间和日期
*    形    参: 
*    @rtc        : 指向rtc_time_t类型的指针，用于存储读取到的时间日期
*                  rtc.year：4位完整年份（如2024，由硬件两位数年份+2000得到）
*                  rtc.month：月份（1-12）
*                  rtc.data：日期（1-31，变量名data实际为day）
*                  rtc.hour：小时（24小时制，0-23）
*                  rtc.min：分钟（0-59）
*                  rtc.sec：秒钟（0-59）
*                  rtc.week：星期（1-7，由硬件直接读取）
*    返 回 值: 无
*********************************************************************************************************
*/
void RTC_Get_Time(rtc_time_t *rtc)
{
    rtc_parameter_struct rtc_current_para;

    // 读取当前时间
    rtc_current_time_get(&rtc_current_para);
    rtc->hour = RTC_Bcd2ToByte(rtc_current_para.hour);
    rtc->min  = RTC_Bcd2ToByte(rtc_current_para.minute);
    rtc->sec  = RTC_Bcd2ToByte(rtc_current_para.second);

    rtc->year  = RTC_Bcd2ToByte(rtc_current_para.year)+2000;  // 转为4位完整年份
    rtc->month = RTC_Bcd2ToByte(rtc_current_para.month);
    rtc->data  = RTC_Bcd2ToByte(rtc_current_para.date);
    rtc->week  = RTC_Bcd2ToByte(rtc_current_para.day_of_week);
}

/*
*********************************************************************************************************
*    函 数 名: RTC_AlarmSet
*    功能说明: 使能 RTC 闹钟中断
*    形    参: 无
*    返 回 值: 无
*    要使能 RTC 闹钟中断，需按照以下顺序操作：
* 1. 将 EXTI 线 17 配置为中断模式并将其使能，然后选择上升沿有效。
* 2. 配置 NVIC 中的 RTC_Alarm IRQ 通道并将其使能。
* 3. 配置 RTC 以生成 RTC 闹钟（闹钟 A 或闹钟 B）。
*********************************************************************************************************
*/
void RTC_AlarmSet(void)
{
    rtc_flag_clear(RTC_FLAG_ALRM0);
    exti_flag_clear(EXTI_17);
    /*=============================第①步=============================*/
    /* RTC 闹钟中断配置 */
    /* EXTI 配置 */
    exti_init(EXTI_17,EXTI_INTERRUPT,EXTI_TRIG_RISING);

    /*=============================第②步=============================*/
    /* 使能RTC闹钟中断 */
    nvic_irq_enable(RTC_Alarm_IRQn,15,0);

    /*=============================第③步=============================*/
    /* 失能闹钟：设置闹钟时间前必须先失能，并等待 ALRM0WF 置位（允许写入），
       否则写 RTC_ALRM0TD 会被硬件忽略（官方例程同样先 disable 再 config） */
    if(ERROR == rtc_alarm_disable(RTC_ALARM0))
    {
        printf("RTC alarm0 disable failed! \r\n");
        return;
    }
    /* 闹钟掩码语义：被掩码(mask)的字段不参与比较。
       - 仅掩码 DATE：每天 HH:MM:SS 触发一次（本项目需要的"每天定时"）
       - 官方例程掩码 DATE|HOUR|MINUTE：只比较秒，每分钟触发一次，仅用于演示 */
    rtc_alarm.alarm_mask = RTC_ALARM_DATE_MASK;
    rtc_alarm.weekday_or_date = RTC_ALARM_DATE_SELECTED; // 选择日期模式
    rtc_alarm.alarm_day = 0x01;      /* 日期已被掩码，该值不参与比较 */
    rtc_alarm.alarm_hour = RTC_ByteToBcd2(ALARM_HOURS);
    rtc_alarm.alarm_minute = RTC_ByteToBcd2(ALARM_MINUTES);
    rtc_alarm.alarm_second = RTC_ByteToBcd2(ALARM_SECONDS);
    rtc_alarm.am_pm = RTC_AM;        /* 24小时制下该位无意义 */

    /* 配置RTC Alarm X（X=A或B） 寄存器 */
    rtc_alarm_config(RTC_ALARM0, &rtc_alarm);

    /* 使能 RTC Alarm X 中断 */
    rtc_interrupt_enable(RTC_INT_ALARM0);

    /* 使能闹钟 */
    rtc_alarm_enable(RTC_ALARM0);
}
/*
*********************************************************************************************************
*    函 数 名: RTC_Alarm_IRQHandler
*    功能说明: RTC闹钟中断服务函数
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void RTC_Alarm_IRQHandler(void)
{
    if(RESET != rtc_flag_get(RTC_FLAG_ALRM0))
    {
        printf("rtc alarm start success\n");
        // app_system_softreset();
        rtc_flag_clear(RTC_FLAG_ALRM0);
        exti_flag_clear(EXTI_17);
    }
}

/*
*********************************************************************************************************
*    函 数 名: time_to_second_function
*    功能说明: 时间（年月日时分秒）转换为Unix时间戳（秒数）- 适配NB通信
*    形    参: 
*    @time        : 时间数组，格式为[年,月,日,时,分,秒]（年为4位完整年份，如2024）
*    @second        : 指向uint32_t的指针，用于存储转换后的Unix时间戳
*    返 回 值: 无
*********************************************************************************************************
*/
void time_to_second_function(uint32_t *time, uint32_t *second)
{
    struct tm pt = {0};         /* 必须先清零：mktime() 还会读 tm_isdst，不清零会用到栈上的随机值 */
    time_t    t_second = 0;

    /* 兼容两种年份输入：4位完整年份(2024) 与 相对2000的年份(24)。
       原代码写死 time[0]+100，若调用者传 2024 会得到 2124 年 */
    pt.tm_year = (int)((time[0] >= 1900) ? (time[0] - 1900) : (time[0] + 100));
    pt.tm_mon  = (int)time[1] - 1;  // tm_mon是0-11，需将1-12的月份减1
    pt.tm_mday = (int)time[2];      // 日期（1-31）
    pt.tm_hour = (int)time[3];      // 小时（24小时制，0-23）
    pt.tm_min  = (int)time[4];      // 分钟（0-59）
    pt.tm_sec  = (int)time[5];      // 秒钟（0-59）
    pt.tm_isdst = 0;                // 明确不使用夏令时，避免结果随TZ变化

    t_second = mktime(&pt);
    if((time_t)-1 == t_second)
    {
        printf("\n\r** mktime failed! **\n\r");
        return;
    }
    *second = (uint32_t)t_second;   // 转换为Unix时间戳
}

/*
*********************************************************************************************************
*    函 数 名: local_to_utc_time
*    功能说明: 本地时间转换为UTC时间（支持时区偏移计算，处理跨月/跨年）
*    形    参:  
*    @utc_time    : 指向rtc_time_t的指针，用于存储转换后的UTC时间
*    @timezone    : 时区偏移（本地时间=UTC时间+timezone，如UTC+8时区传入-8，UTC-5传入5）
*    @local_time    : 输入的本地时间（rtc_time_t结构体，含年/月/日/时/分/秒/星期）
*    返 回 值: 无
*********************************************************************************************************
*/
void local_to_utc_time(rtc_time_t *utc_time, int8_t timezone, rtc_time_t local_time)
{
    int year,month,day,hour,week;
    int lastday = 0;            // 当前月份的总天数
    int lastlastday = 0;        // 上一个月份的总天数

    // 初始化本地时间参数
    year    = local_time.year;    // 4位完整年份
    month = local_time.month;    // 月份（1-12）
    day     = local_time.data;    // 日期（1-31，变量名data实际为day）
    hour     = local_time.hour + timezone;  // 计算UTC小时（本地小时+时区偏移）
    week  = local_time.week;    // 星期（1-7）
    
    // 计算当前月份和上一个月份的总天数（处理闰年2月）
    // 大月（1,3,5,7,8,10,12）：31天；小月（4,6,9,11）：30天；2月：平年28天，闰年29天
    if(month==1 || month==3 || month==5 || month==7 || month==8 || month==10 || month==12)
    {
        lastday = 31;  // 当前月份为大月，31天
        lastlastday = 30;  // 上一个月份默认30天（需特殊处理3月和1月）
        
        if(month == 3)  // 当前月份是3月，上一个月份是2月（需判断闰年）
        {
            if((year%400 == 0)||(year%4 == 0 && year%100 != 0))// 闰年判断
                lastlastday = 29;
            else
                lastlastday = 28;
        }
        
        if(month == 8 || month == 1)  // 当前月份是8月（上一个月7月，31天）或1月（上一个月12月，31天）
            lastlastday = 31;
    }
    else if(month == 4 || month == 6 || month == 9 || month == 11)  // 当前月份为小月，30天
    {
        lastday = 30;
        lastlastday = 31;  // 上一个月份为大月，31天
    }
    else  // 当前月份是2月（需判断闰年）
    {
        lastlastday = 31;  // 上一个月份是1月，31天
        if((year%400 == 0)||(year%4 == 0 && year%100 != 0))// 闰年
            lastday = 29;
        else
            lastday = 28;
    }

    // 处理小时>=24的情况（跨天，日期+1，星期+1）
    if(hour >= 24)
    {                    
        hour -= 24;
        day += 1;
        week += 1;        // 星期加1
        if(week > 7)
            week = 1;  // 星期超过7则重置为1（1=周一）  
        // 处理日期超过当前月份总天数（跨月，月份+1）
        if(day > lastday)
        {         
            day -= lastday;
            month += 1;
            // 处理月份超过12（跨年，年份+1）
            if(month > 12)
            {
                month -= 12;
                year += 1;
            }
        }
    }
    
    // 处理小时<0的情况（跨天，日期-1，星期-1）
    if(hour < 0)
    {
        hour += 24;
        day -= 1;
        week -= 1;
        if(week < 1)
            week = 7;  // 星期小于1则重置为7（7=周日）
        // 处理日期<1（跨月，月份-1）
        if(day < 1)
        {
            day = lastlastday;  // 日期设为上一个月份的总天数
            month -= 1;
            // 处理月份<1（跨年，年份-1）
            if(month < 1)
            {
                month = 12;
                year -= 1;
            }
        }
    }

    // 赋值转换后的UTC时间
    utc_time->year  = year;
    utc_time->month = month;
    utc_time->data  = day;
    utc_time->week     = week;
    utc_time->hour  = hour;
    utc_time->min   = local_time.min;  // 分钟不变
    utc_time->sec   = local_time.sec;  // 秒钟不变
}

/*
*********************************************************************************************************
*    函 数 名: RTC_ByteToBcd2
*    功能说明: 将字节转换为BCD格式
*    形    参: 
*    @Value        : 待转换的字节值
*    返 回 值: 转换后的BCD格式字节值
*********************************************************************************************************
*/
static uint8_t RTC_ByteToBcd2(uint8_t Value)
{
    uint8_t bcdhigh = 0;
    
    while (Value >= 10)
    {
    bcdhigh++;
    Value -= 10;
    }
    
    return  ((uint8_t)(bcdhigh << 4) | Value);
}

/*
*********************************************************************************************************
*    函 数 名: RTC_Bcd2ToByte
*    功能说明: 将BCD格式的字节转换为字节值
*    形    参: 
*    @Value        : 待转换的BCD格式字节值
*    返 回 值: 转换后的字节值
*********************************************************************************************************
*/
static uint8_t RTC_Bcd2ToByte(uint8_t Value)
{
    uint8_t tmp = 0;
    tmp = ((uint8_t)(Value & (uint8_t)0xF0) >> (uint8_t)0x4) * 10;
    return (tmp + (Value & (uint8_t)0x0F));
}
/*
*********************************************************************************************************
*    函 数 名: TimeBySecond
*    功能说明: 根据Unix时间戳（秒数）设置RTC时间（含时区转换：UTC+8）
*    形    参: 
*    @second        : Unix时间戳（从1970-01-01 00:00:00 UTC开始的秒数）
*    返 回 值: 无
*********************************************************************************************************
*/
void TimeBySecond(uint32_t second)
{
    struct tm *pt;
    struct tm  tm_buf;
    time_t     t_second;
    rtc_time_t rtc_time;

    /* 0 是无效时间戳（会得到1970年），直接丢弃 */
    if(0 == second)
    {
        printf("\n\r** TimeBySecond: invalid timestamp! **\n\r");
        return;
    }

    /* 时区转换：UTC+8，将传入的UTC时间戳转为本地时间 */
    t_second = (time_t)second + 8 * 60 * 60;

    /* 用 gmtime 而不是 localtime：时区偏移已在上面手工加过，
       再调 localtime 会按 TZ 环境再叠加一次偏移，造成时间快 8 小时 */
    pt = gmtime(&t_second);
    if(NULL == pt)
    {
        return;
    }
    tm_buf = *pt;   /* gmtime 返回内部静态缓冲区，RTOS 环境下先拷贝再使用 */

    rtc_time.year  = (uint16_t)(tm_buf.tm_year + 1900);  // 4位完整年份
    rtc_time.month = (uint8_t)(tm_buf.tm_mon + 1);       // 月份（1-12）
    rtc_time.data  = (uint8_t)tm_buf.tm_mday;            // 日期（1-31）
    rtc_time.hour  = (uint8_t)tm_buf.tm_hour;            // 小时（24小时制，0-23）
    rtc_time.min   = (uint8_t)tm_buf.tm_min;             // 分钟（0-59）
    rtc_time.sec   = (uint8_t)tm_buf.tm_sec;             // 秒钟（0-59）
    rtc_time.week  = 0;                                  // 星期由 RTC_set_Time 自动计算

    /* 调用统一时间设置接口 */
    RTC_set_Time(rtc_time);
}

/*
*********************************************************************************************************
*    函 数 名: rtc_test
*    功能说明: RTC时间读取测试函数（循环打印当前时间）
*    形    参:  无
*    返 回 值: 无
*********************************************************************************************************
*/
void rtc_test(void)
{
    static rtc_time_t rtc_test;
    while(1)
    {
        RTC_Get_Time(&rtc_test);
        // 打印格式：日期-月份-年份，星期，时间（时:分:秒）
        printf("data:%d-%02d-%02d,week:%d,time:%02d:%02d:%02d\n",rtc_test.year,rtc_test.month,rtc_test.data,
                                        rtc_test.week,rtc_test.hour,rtc_test.min,rtc_test.sec);
        dwt_delay_ms(1000);  // 每秒刷新一次
    }
}






