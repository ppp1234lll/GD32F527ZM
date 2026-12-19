/*
*********************************************************************************************************
*    函 数 名: 电磁锁驱动模块（XG4031B）
*    功能说明: elock.c
*    形    参: V1.3
*    返 回 值: 提供电磁锁点动开锁(高电平有效)与锁开关信号反馈读取
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-02   zb/zh    新建：PB1 低电平开锁 1s 自动释放，PB0 高=锁定/低=开锁，含自检程序
*        V1.1    2026-12-03   zb/zh    用独立状态标志替代 tick==0 哨兵、增加 FreeRTOS 单次软件定时器兜底释放防主任务阻塞烧线圈
*        V1.2    2026-12-03   zb/zh    修正控制极性为 PB1 高电平开锁、空闲和释放拉低，避免上电持续开锁
*        V1.3    2026-12-03   zb/zh    电磁锁反馈脚 PB0 由上拉输入改为下拉输入
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/

#include "./Driver/inc/elock.h"
#include "bsp.h"
#include "main.h"
#include "timers.h"

/*
    雅江改进板硬件资源：
        电磁锁状态 LOCK_STATUS : PB0（蓝/白并线，锁开关信号反馈）
        电磁锁控制 LOCK_CTRL   : PB1（红/黑并线，高电平开锁；PB1 高有效，空闲低电平）
    XG4031B 规格：额定电压 DC5V/12V/24V，通电时间 ≤3s（不可长时间通电）
*/
#define ELOCK_CTRL_GPIO_CLK     RCU_GPIOB
#define ELOCK_CTRL_GPIO_PORT    GPIOB
#define ELOCK_CTRL_GPIO_PIN     GPIO_PIN_1

#define ELOCK_STS_GPIO_CLK      RCU_GPIOB
#define ELOCK_STS_GPIO_PORT     GPIOB
#define ELOCK_STS_GPIO_PIN      GPIO_PIN_0

static volatile uint32_t s_unlock_tick   = 0U;
static volatile uint8_t  s_unlock_active = 0U;  /* 1=当前处于开锁脉冲期间 */
static TimerHandle_t     s_elock_timer   = NULL;

static void elock_release_now(void)
{
    if (xTaskGetSchedulerState() == taskSCHEDULER_RUNNING)
    {
        taskENTER_CRITICAL();
        gpio_bit_reset(ELOCK_CTRL_GPIO_PORT, ELOCK_CTRL_GPIO_PIN);
        s_unlock_active = 0U;
        taskEXIT_CRITICAL();
    }
    else
    {
        gpio_bit_reset(ELOCK_CTRL_GPIO_PORT, ELOCK_CTRL_GPIO_PIN);
        s_unlock_active = 0U;
    }
}

static void elock_timer_cb(TimerHandle_t xTimer)
{
    (void)xTimer;
    elock_release_now();
}

/*
*********************************************************************************************************
*    函 数 名: elock_init
*    功能说明: 初始化电磁锁控制与反馈引脚，默认锁定
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void elock_init(void)
{
    rcu_periph_clock_enable(ELOCK_CTRL_GPIO_CLK);
    rcu_periph_clock_enable(ELOCK_STS_GPIO_CLK);

    /* 控制脚：推挽输出，空闲低电平（不开锁） */
    gpio_mode_set(ELOCK_CTRL_GPIO_PORT, GPIO_MODE_OUTPUT, GPIO_PUPD_NONE, ELOCK_CTRL_GPIO_PIN);
    gpio_output_options_set(ELOCK_CTRL_GPIO_PORT, GPIO_OTYPE_PP, GPIO_OSPEED_50MHZ, ELOCK_CTRL_GPIO_PIN);
    gpio_bit_reset(ELOCK_CTRL_GPIO_PORT, ELOCK_CTRL_GPIO_PIN);

    /* 反馈脚：下拉输入，由锁体开关信号驱动 */
    gpio_mode_set(ELOCK_STS_GPIO_PORT, GPIO_MODE_INPUT, GPIO_PUPD_PULLDOWN, ELOCK_STS_GPIO_PIN);

    s_unlock_tick = 0U;
    s_unlock_active = 0U;
}

/*
*********************************************************************************************************
*    函 数 名: elock_unlock
*    功能说明: 点动开锁：拉高 PB1，由软件定时器及 elock_poll() 双重保证 1s 后自动恢复
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void elock_unlock(void)
{
    if (xTaskGetSchedulerState() == taskSCHEDULER_RUNNING)
    {
        if (s_elock_timer == NULL)
        {
            s_elock_timer = xTimerCreate("elock", pdMS_TO_TICKS(ELOCK_PULSE_MS),
                                         pdFALSE, NULL, elock_timer_cb);
        }
        taskENTER_CRITICAL();
        gpio_bit_set(ELOCK_CTRL_GPIO_PORT, ELOCK_CTRL_GPIO_PIN);
        s_unlock_tick = HAL_GetTick();
        s_unlock_active = 1U;
        taskEXIT_CRITICAL();

        if (s_elock_timer != NULL)
        {
            (void)xTimerReset(s_elock_timer, 0);
        }
    }
    else
    {
        gpio_bit_set(ELOCK_CTRL_GPIO_PORT, ELOCK_CTRL_GPIO_PIN);
        s_unlock_tick = HAL_GetTick();
        s_unlock_active = 1U;
    }
}

/*
*********************************************************************************************************
*    函 数 名: elock_poll
*    功能说明: 开锁脉冲到期恢复；作为软件定时器的冗余兜底，亦支持调度前自检
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void elock_poll(void)
{
    if ((s_unlock_active != 0U) && ((HAL_GetTick() - s_unlock_tick) >= ELOCK_PULSE_MS))
    {
        elock_release_now();
    }
}

/*
*********************************************************************************************************
*    函 数 名: elock_is_locked
*    功能说明: 读取电磁锁反馈状态
*    形    参: 无
*    返 回 值: 1=已锁定，0=已开锁
*********************************************************************************************************
*/
uint8_t elock_is_locked(void)
{
    return gpio_input_bit_get(ELOCK_STS_GPIO_PORT, ELOCK_STS_GPIO_PIN) ? 1 : 0;
}

/*
*********************************************************************************************************
*    函 数 名: elock_test
*    功能说明: 电磁锁自检：打印开锁前/脉冲中/释放后反馈状态，验证驱动与接线
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void elock_test(void)
{
    printf("\r\n[ELOCK] init state: %s\r\n", elock_is_locked() ? "LOCKED" : "UNLOCKED");

    elock_unlock();
    delay_ms(200);
    elock_poll();
    printf("[ELOCK] during pulse: %s\r\n", elock_is_locked() ? "LOCKED" : "UNLOCKED");

    delay_ms(ELOCK_PULSE_MS);
    elock_poll();
    printf("[ELOCK] after pulse: %s\r\n", elock_is_locked() ? "LOCKED" : "UNLOCKED");
}
/******************************************  (END OF FILE) **********************************************/
