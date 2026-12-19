/** ***************************************************************************
 * @File Name: ebtn_APP_Keys.c
 * @brief 自定义按键参数配置文件及按键定义
 * @credit : bobwenstudy / easy_button https://github.com/bobwenstudy/easy_button
 * @Author : Sighthesia / easy_button-Application https://github.com/Sighthesia/easy_button-Application/tree/main
 * @Version : 1.3.0
 * @Creat Date : 2025-05-10
 * ----------------------------------------------------------------------------
 * @Modification
 * @Author : Sighthesia
 * @Changes :
 *   - 使用查表法定义键位与GPIO映射，增加 `EBTN_ACTIVE_LOW/HIGH` 语义化电平
 *   - 组合键配置改为变参宏 `COMBO_KEYS`，支持自适应长度
 *   - 导出数组与大小常量，便于 `ebtn_APP` 自动化初始化
 *   - 注释精简与开源风格统一
 *   - 通过包含 `ebtn_APP_HAL.h` 获取平台定义（HAL 头默认包含 `main.h`），移除对 `main.h` 的直接包含
 *   - 2026-11-23 zb/zh: 恢复箱门按键 PA11(高电平有效) 的引脚定义与按键表条目，由 configUSE_DOOR 宏控制
 *   - 2026-11-23 zb/zh: 市电检测 PC3 的引脚定义与按键表条目纳入 configUSE_AC220V_COUPLING 宏控制
*   - 2026-11-23 zb/zh: 恢复 12V 适配器检测 PWR_KEY 的引脚定义与按键表条目，由 configUSE_KEY_PWR 宏控制
 *   - 2026-11-24 zb/zh: 适配雅江改进板(LQFP144)：复位键 PB1→PE10；预留检测键按新板管脚修正
 *                        (水浸 PF11 / 防雷 PF12 / 空开 PF13 / 箱门 PF15；市电光耦检测已关闭)
 *   - 2026-11-25 zb/zh: PWR_KEY 由臆造的 PF14 改为文档 PWR-TST=PE7（PE7 已从 LIS3DH 释放）
 *   - 2026-11-25 zb/zh: 新增 INPUT1_KEY(PF12)/INPUT2_KEY(PF13) 两路备用输入管脚宏与按键表条目；
 *                        INPUT_3(PF14) 归防雷 SPD_KEY(原 PF12)
 * @Modifi Date : 2025-09-14
 */
#include "ebtn_APP_Keys.h"
#include "ebtn_APP_HAL.h"

/* -------------------------------- 此处修改按键引脚定义-------------------------------- */
/*
    按键(恢复出厂设置):    PE10（雅江改进板）
    修改记录: V1.1  2026-11-21  zb/zh  复位键引脚由 PD4 改为 PB1（低电平有效）
    修改记录: V1.4  2026-11-24  zb/zh  复位键由 PB1 改为 PE10（雅江改进板低电平有效）
    市电检测:              PC3（旧板，新板已关闭）
    修改记录: V1.2  2026-11-23  zb/zh  增加市电检测 PC3（Doc/03.硬件资源.txt 第22行：AC220V_IN，经光耦 U7 隔离），
                               用按键框架做防抖检测，按下(有效电平)=有市电，松开=失电
    修改记录: V1.3  2026-11-23  zb/zh  市电检测(PC3)纳入 configUSE_AC220V_COUPLING 宏控制
*/
#define RESET_KEY_PIN               GPIO_PIN_10
#define RESET_KEY_GPIO_PORT         GPIOE
#define RESET_KEY_GPIO_CLK          RCU_GPIOE
#define RESET_KEY_ACTIVE_LEVEL      EBTN_ACTIVE_LOW

#if (configUSE_AC220V_COUPLING == 1)
/* 市电检测（光耦 U7 输出，开集电极：有市电时把 PC3 拉低 -> 低电平有效） */
    #define AC220V_KEY_PIN              GPIO_PIN_3
    #define AC220V_KEY_GPIO_PORT        GPIOC
    #define AC220V_KEY_GPIO_CLK         RCU_GPIOC
    #define AC220V_KEY_ACTIVE_LEVEL     EBTN_ACTIVE_LOW
#endif

#if (configUSE_DOOR == 1)
/* 开门检测（门磁开关 Open_door：雅江改进板 PF15） */
    #define DOOR_KEY_PIN                GPIO_PIN_15
    #define DOOR_KEY_GPIO_PORT          GPIOF
    #define DOOR_KEY_GPIO_CLK           RCU_GPIOF
    #define DOOR_KEY_ACTIVE_LEVEL       EBTN_ACTIVE_HIGH
#endif

#if (configUSE_KEY_PWR == 1)
    /* 电源测试按键 PWR-TST：雅江改进板 PE7（旧值 PF14 为臆造，PE7 已从 LIS3DH 释放） */
    #define PWR_KEY_PIN                 GPIO_PIN_7
    #define PWR_KEY_GPIO_PORT           GPIOE
    #define PWR_KEY_GPIO_CLK            RCU_GPIOE
    #define PWR_KEY_ACTIVE_LEVEL        EBTN_ACTIVE_HIGH
#endif

#if (configUSE_KEY_WATER == 1)
    /* 漏水检测 WATER：雅江改进板 PF11 */
    #define WATER_KEY_PIN               GPIO_PIN_11
    #define WATER_KEY_GPIO_PORT         GPIOF
    #define WATER_KEY_GPIO_CLK          RCU_GPIOF
    #define WATER_KEY_ACTIVE_LEVEL      EBTN_ACTIVE_HIGH
#endif

#if (configUSE_KEY_SPD == 1)
    /* 开关量输入3 INPUT_3：雅江改进板 PF14（防雷检测） */
    #define SPD_KEY_PIN               GPIO_PIN_14
    #define SPD_KEY_GPIO_PORT         GPIOF
    #define SPD_KEY_GPIO_CLK          RCU_GPIOF
    #define SPD_KEY_ACTIVE_LEVEL      EBTN_ACTIVE_HIGH
#endif

#if (configUSE_KEY_MCB_COUPLING == 1)
    /* 开关量输入2 INPUT_2：雅江改进板 PF13（空开预留） */
    #define MCB_KEY_PIN               GPIO_PIN_13
    #define MCB_KEY_GPIO_PORT         GPIOF
    #define MCB_KEY_GPIO_CLK          RCU_GPIOF
    #define MCB_KEY_ACTIVE_LEVEL      EBTN_ACTIVE_LOW
#endif

#if (configUSE_KEY_INPUT2 == 1)
    /* 通用开关量输入2 INPUT_2：雅江改进板 PF13，高电平有效 */
    #define INPUT2_KEY_PIN            GPIO_PIN_13
    #define INPUT2_KEY_GPIO_PORT      GPIOF
    #define INPUT2_KEY_GPIO_CLK       RCU_GPIOF
    #define INPUT2_KEY_ACTIVE_LEVEL   EBTN_ACTIVE_HIGH
#endif

#if (configUSE_KEY_INPUT1 == 1)
    /* 备用开关量输入1 INPUT_1：雅江改进板 PF12，高电平有效 */
    #define INPUT1_KEY_PIN            GPIO_PIN_12
    #define INPUT1_KEY_GPIO_PORT      GPIOF
    #define INPUT1_KEY_GPIO_CLK       RCU_GPIOF
    #define INPUT1_KEY_ACTIVE_LEVEL   EBTN_ACTIVE_HIGH
#endif

/** ***************************************************************************
 * @brief 定义默认按键参数结构体
 * @ref ebtn_APP_Keys.h
 */
ebtn_btn_param_t buttons_parameters = EBTN_PARAMS_INIT(
    DEBOUNCE_TIME,            // 按下防抖超时
    RELEASE_DEBOUNCE_TIME,    // 松开防抖超时
    CLICK_AND_PRESS_MIN_TIME, // 按键最短时间
    CLICK_AND_PRESS_MAX_TIME, // 按键最长时间
    MULTI_CLICK_MAX_TIME,     // 连续点击最大间隔(ms)
    KEEPALIVE_TIME_PERIOD,    // 长按报告事件间隔(ms)
    MAX_CLICK_COUNT           // 最大连续点击次数
);

/* -------------------------------- 此处修改按键定义 -------------------------------- */

// 按键ID为 ebtn_APP_Keys.h 中的枚举定义，初始化函数会为所有枚举值初始化

/** ***************************************************************************
 * @brief 按键列表结构体数组，用于将按键ID与GPIO引脚以及触发电平进行绑定，
 * 同时使用查表检测,免去需要为每个按键手动添加检测方式
 * @note 此处填入所需的按键ID及其GPIO信息和触发时电平
 */
    
/* 使能GPIO时钟 */
key_config_t keys_config_list[] = {
    // 示例：四个按键
    // 按键ID，    GPIO端口，            GPIO引脚，        触发电平
    {RESET_KEY,  RESET_KEY_GPIO_PORT,  RESET_KEY_PIN,  RESET_KEY_ACTIVE_LEVEL},  // 复位       PE10，低电平触发
#if (configUSE_DOOR == 1)
    {DOOR_KEY,   DOOR_KEY_GPIO_PORT,   DOOR_KEY_PIN,   DOOR_KEY_ACTIVE_LEVEL},   // 开门检测   PF15，高电平触发
#endif
#if (configUSE_AC220V_COUPLING == 1)
    {AC220V_KEY, AC220V_KEY_GPIO_PORT, AC220V_KEY_PIN, AC220V_KEY_ACTIVE_LEVEL}, // 市电检测   PC3(旧板)，低电平=有市电
#endif
#if (configUSE_KEY_PWR == 1)
    {PWR_KEY,    PWR_KEY_GPIO_PORT,    PWR_KEY_PIN,    PWR_KEY_ACTIVE_LEVEL},    // 电源测试   PE7
#endif
#if (configUSE_KEY_WATER == 1)
    {WATER_KEY,  WATER_KEY_GPIO_PORT,  WATER_KEY_PIN,  WATER_KEY_ACTIVE_LEVEL},  // 水浸       PF11，高电平触发
#endif
#if (configUSE_KEY_SPD == 1)
    {SPD_KEY,    SPD_KEY_GPIO_PORT,  SPD_KEY_PIN,  SPD_KEY_ACTIVE_LEVEL},        // 防雷检测   PF12，低电平触发
#endif
#if (configUSE_KEY_MCB_COUPLING == 1)
    {MCB_KEY,    MCB_KEY_GPIO_PORT,  MCB_KEY_PIN,  MCB_KEY_ACTIVE_LEVEL},        // 空开检测   PF13，低电平触发
#endif
#if (configUSE_KEY_INPUT2 == 1)
    {INPUT2_KEY, INPUT2_KEY_GPIO_PORT, INPUT2_KEY_PIN, INPUT2_KEY_ACTIVE_LEVEL}, // 通用输入2  PF13，高电平触发
#endif
#if (configUSE_KEY_INPUT1 == 1)
    {INPUT1_KEY, INPUT1_KEY_GPIO_PORT, INPUT1_KEY_PIN, INPUT1_KEY_ACTIVE_LEVEL}, // 备用输入1  PF12，高电平触发
#endif
};

/* --------------------------------- 此处修改组合键配置 -------------------------------- */

/** ***************************************************************************
 * @brief 组合键配置表，定义每个组合键包含哪些单独按键
 * @note 支持自适应长度的按键数组，无固定长度限制
 */
const combo_config_t combo_keys_config_list[1] = {{(combo_key_enum_t)0, 0, NULL}  // 底部亚元，避免空数组警告
    // 示例：四个组合键
    //         组合键ID,    按键1, 按键2, ..., 按键N
//    COMBO_KEYS(COMBO_KEY_1, KEY_1, KEY_2),
//    COMBO_KEYS(COMBO_KEY_2, KEY_2, KEY_3),
//    COMBO_KEYS(COMBO_KEY_3, KEY_1, KEY_2, KEY_3),
//    COMBO_KEYS(COMBO_KEY_4, KEY_1, KEY_2, KEY_3, KEY_4),
};

/* -------------------------------- 此处修改可选参数 -------------------------------- */

/** ***************************************************************************
 * @brief 按键单独参数配置表（可选）
 * @note 只为需要单独参数的按键配置，未配置的按键将自动使用默认的 buttons_parameters
 * @note 如果所有按键都使用默认参数，此表可以为空
 */
const special_key_list_t special_keys_list[1] = {{(key_enum_t)KEYS_COUNT, NULL}  // 底部亚元，避免空数组警告
    /* --------------------------------- 此处配置需要单独参数的按键 -------------------------------- */
    // 示例：只配置需要单独参数的按键

    // 方式1：使用单独参数配置宏（推荐）
    // KEY_SPECIAL_CONFIG(KEY_2, fast_response_parameters),  // KEY_2使用快速响应参数
    // KEY_SPECIAL_CONFIG(KEY_4, slow_response_parameters),  // KEY_4使用慢速响应参数

    // 方式2：手动配置
    // {KEY_3, &special_parameters},  // KEY_3使用单独参数

    // 如果所有按键都使用默认参数，可以留空
    // 初始化函数会为所有按键使用 buttons_parameters
};

/** ***************************************************************************
 * @brief 组合键单独参数配置表（可选）
 * @note 只为需要单独参数的组合键配置，未配置的组合键将自动使用默认的 buttons_parameters
 * @note 如果所有组合键都使用默认参数，此表可以为空
 */
const special_combo_key_list_t special_combo_keys_list[1] = {{(combo_key_enum_t)0, NULL}  // 底部亚元，避免空数组警告
    /* --------------------------------- 此处配置需要单独参数的组合键 -------------------------------- */
    // 示例：只配置需要单独参数的组合键

    // 方式1：使用单独参数配置宏（推荐）
    // COMBO_SPECIAL_CONFIG(COMBO_KEY_1, long_press_parameters),  // COMBO_KEY_1使用长按参数
    // COMBO_SPECIAL_CONFIG(COMBO_KEY_3, quick_combo_parameters), // COMBO_KEY_3使用快速组合参数

    // 方式2：手动配置
    // {COMBO_KEY_2, &special_combo_parameters},  // COMBO_KEY_2使用单独组合参数

    // 如果所有组合键都使用默认参数，可以留空
    // 初始化函数会为所有组合键使用 buttons_parameters
};

/* -------------------------------- 自定义配置部分结束 ------------------------------- */

ebtn_btn_t btn_array[KEYS_COUNT] = {0};                                               // 基于枚举自动确定数组大小
ebtn_btn_combo_t btn_combo_array[COMBO_KEYS_COUNT] = {0};                             // 使用实际组合键数量
const uint8_t btn_array_size = KEYS_COUNT;                                            // 按键数组大小由枚举自动确定
const uint8_t btn_combo_array_size = COMBO_KEYS_COUNT;                                // 组合键数组大小为实际数量
const uint8_t keys_list_size = EBTN_ARRAY_SIZE(keys_config_list);                     // 硬件配置列表大小
const uint8_t combo_config_list_size = EBTN_ARRAY_SIZE(combo_keys_config_list);       // 组合键配置表大小
const uint8_t special_key_config_list_size = EBTN_ARRAY_SIZE(special_keys_list);      // 按键配置表大小
const uint8_t special_combo_key_list_size = EBTN_ARRAY_SIZE(special_combo_keys_list); // 组合键配置表大小

/*
*********************************************************************************************************
*    函 数 名: bsp_InitKeyHard
*    功能说明: 配置按键对应的GPIO
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void bsp_InitKeyHard(void)
{    
    uint8_t i;
    /* 第1步：打开GPIO时钟 */
    rcu_periph_clock_enable(RCU_GPIOA);
    rcu_periph_clock_enable(RCU_GPIOB);
    rcu_periph_clock_enable(RCU_GPIOC);
    rcu_periph_clock_enable(RCU_GPIOD);
    rcu_periph_clock_enable(RCU_GPIOE);
    rcu_periph_clock_enable(RCU_GPIOF);
        
   /* 第2步：配置所有的按键GPIO为浮动输入模式(实际上CPU复位后就是输入状态) */
    for (i = 0; i < KEYS_COUNT; i++)
    {
        gpio_mode_set(keys_config_list[i].gpio_port, GPIO_MODE_INPUT, GPIO_PUPD_NONE,keys_config_list[i].gpio_pin);
    }
}


