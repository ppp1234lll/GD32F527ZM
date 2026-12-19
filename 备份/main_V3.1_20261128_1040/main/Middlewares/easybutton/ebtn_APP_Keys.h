/** ***************************************************************************
 * @File Name: ebtn_APP_Keys.h
 * @brief 自定义按键参数配置文件
 * @credit : bobwenstudy / easy_button https://github.com/bobwenstudy/easy_button
 * @Author : Sighthesia / easy_button-Application https://github.com/Sighthesia/easy_button-Application/tree/main
 * @Version : 1.3.0
 * @Creat Date : 2025-05-10
 * ----------------------------------------------------------------------------
 * @Modification
 * @Author : Sighthesia
 * @Changes :
 *   - 统一命名：`MAX_KEY` → `KEYS_COUNT`，结构体/数组命名更语义化
 *   - 修正组合键数组大小：引入 `COMBO_KEYS_COUNT=(MAX_COMBO_KEY-COMBO_KEY_BASE)`
 *   - 增加类型安全的内联转换函数：`combo_id_to_index` / `index_to_combo_id`
 *   - 注释精简与开源风格统一，强调配置思路与用法
 *   - 依赖 HAL 的平台类型由 `ebtn_APP_HAL.h` 提供（HAL 头默认包含 `main.h`），避免本头直接包含平台头
 *   - 2026-11-23 zb/zh: 增加 DOOR_KEY(箱门 PA11) 按键ID，由 configUSE_DOOR 宏控制
 *   - 2026-11-23 zb/zh: AC220V_KEY 按键ID 纳入 configUSE_AC220V_COUPLING 宏控制
*   - 2026-11-23 zb/zh: 增加 PWR_KEY(12V适配器检测) 按键ID，由 configUSE_KEY_PWR 宏控制
 *   - 2026-11-25 zb/zh: 新增 INPUT1_KEY(PF12)/INPUT2_KEY(PF13) 两路备用开关量输入ID；
 *                        INPUT_3(PF14) 归防雷 SPD_KEY
 * @Modifi Date : 2025-09-14
 */
#ifndef EBTN_KEYS_CONFIG_H
#define EBTN_KEYS_CONFIG_H

#ifdef __cplusplus
extern "C"
{
#endif

#include "ebtn.h"
#include "./SYSTEM/sys/sys.h"
#include "appconfig.h"

/* ------------------------------- 此处修改按键参数定义 ------------------------------- */

// 统一单位: ms；特殊值说明：0=不启用，0xFFFF=不限制上限（按库语义）
#define DEBOUNCE_TIME               20  // 防抖：按下防抖超时
#define RELEASE_DEBOUNCE_TIME       20  // 防抖：松开防抖超时
#define CLICK_AND_PRESS_MIN_TIME    20  // 触发最短时间（小于该值不触发 Click/Press）
#define CLICK_AND_PRESS_MAX_TIME    400 // 短按最长时间（超过则触发 Press；0xFFFF=不检查最大值）
#define MULTI_CLICK_MAX_TIME        500   // 连击间隔超时（两个按键之间的最大间隔）
#define KEEPALIVE_TIME_PERIOD       1000  // 长按周期（每周期增加 keepalive_cnt）
#define MAX_CLICK_COUNT             6     // 最大连续短击次数（0=不检查连击）

/* -------------------------------- 此处修改按键ID定义 -------------------------------- */

/** ***************************************************************************
 * @brief 按键ID枚举
 */

typedef enum
{
    RESET_KEY = 0,
#if (configUSE_DOOR == 1)
    DOOR_KEY,   // 箱门检测(PA11)：高电平=门开
#endif
#if (configUSE_AC220V_COUPLING == 1)
    AC220V_KEY, // 市电检测(PC3)：光耦隔离后的数字量，按“按键”方式做防抖检测，按下=有市电
#endif
#if (configUSE_KEY_PWR == 1)
    PWR_KEY,    // 12V适配器检测：按下(有效电平)=12V正常，松开=12V断电
#endif
#if (configUSE_KEY_WATER == 1)
    WATER_KEY,
#endif
#if (configUSE_KEY_SPD == 1)
    SPD_KEY,
#endif
#if (configUSE_KEY_MCB_COUPLING == 1)
    MCB_KEY,
#endif
#if (configUSE_KEY_INPUT1 == 1)
    INPUT1_KEY,  // 备用开关量输入1 INPUT_1(PF12)
#endif
#if (configUSE_KEY_INPUT2 == 1)
    INPUT2_KEY,  // 备用开关量输入2 INPUT_2(PF13)
#endif
    // 更多按键......
    KEYS_COUNT // 最大按键，用于提供按键数量
} key_enum_t;

#define COMBO_KEY_BASE 100 // 组合键ID基值，根据实际按键数量调整，避免与单键 ID 空间重叠

/** ***************************************************************************
 * @brief 组合键ID枚举
 */
typedef enum
{
    // 示例：四个组合键
    COMBO_KEY_1 = COMBO_KEY_BASE, // 组合键基值，避免与单键 ID 空间重叠

    // 更多组合键......
    MAX_COMBO_KEY // 最大组合键，用于提供组合键数量
} combo_key_enum_t;

/* ---------------------------------- 自定义配置部分结束 ---------------------------------- */

/** ***************************************************************************
 * @brief 自定义按键配置结构体宏定义
 */
typedef struct
{
    key_enum_t key_id;       // 按键按键ID
    uint32_t gpio_port; // GPIO端口
    uint16_t gpio_pin;       // GPIO引脚
    uint8_t active_level;    // 有效电平(EBTN_ACTIVE_LOW=低电平有效，EBTN_ACTIVE_HIGH=高电平有效)
} key_config_t;

/** ***************************************************************************
 * @brief 组合键配置结构体
 */
typedef struct
{
    combo_key_enum_t combo_key_id; // 组合键ID
    uint8_t key_count;             // 组合键包含的按键数量
    const uint8_t *keys;           // 按键数组指针，支持自适应长度
} combo_config_t;

/* -------------------------------- 查表配置结构体 -------------------------------- */

/** ***************************************************************************
 * @brief 按键配置表项结构体
 */
typedef struct
{
    key_enum_t key_id;        // 按键ID
    ebtn_btn_param_t *params; // 按键参数指针
} special_key_list_t;

/** ***************************************************************************
 * @brief 组合键配置表项结构体
 */
typedef struct
{
    combo_key_enum_t combo_key_id; // 组合键ID
    ebtn_btn_param_t *params;      // 组合键参数指针
} special_combo_key_list_t;

/* -------------------------------- 配置表辅助宏定义 -------------------------------- */

/** ***************************************************************************
 * @brief 按键特殊参数配置宏
 * @note 用于配置需要特殊参数的按键
 */
#define KEY_SPECIAL_CONFIG(key_id, params) {key_id, &params}

/** ***************************************************************************
 * @brief 组合键特殊参数配置宏
 * @note 用于配置需要特殊参数的组合键
 */
#define COMBO_SPECIAL_CONFIG(combo_key_id, params) {combo_key_id, &params}

/** ***************************************************************************
 * @brief 通用可变参数宏，支持任意数量按键
 */
#define COMBO_KEYS(combo_id, ...)                                                                       \
    {                                                                                                   \
        combo_id, sizeof((uint8_t[]){__VA_ARGS__}) / sizeof(uint8_t), (const uint8_t[]) { __VA_ARGS__ } \
    }

    /* ------------------------------ 组合键数量计算 ------------------------------ */

#define COMBO_KEYS_COUNT (MAX_COMBO_KEY - COMBO_KEY_BASE) // 实际组合键数量

    /*------------------------------ 语义化有效电平定义 ------------------------------ */

#define EBTN_ACTIVE_LOW  0u  // 低电平有效
#define EBTN_ACTIVE_HIGH 1u // 高电平有效

    extern key_config_t keys_config_list[];    // 按键硬件配置数组
    extern ebtn_btn_t btn_array[];             // 按键结构体数组
    extern ebtn_btn_combo_t btn_combo_array[]; // 组合键结构体数组

    extern const combo_config_t combo_keys_config_list[];            // 组合键配置表
    extern const special_key_list_t special_keys_list[];             // 按键配置表
    extern const special_combo_key_list_t special_combo_keys_list[]; // 组合键配置表

    extern const uint8_t btn_array_size;               // 按键结构体数组大小
    extern const uint8_t btn_combo_array_size;         // 组合键结构体数组大小
    extern const uint8_t keys_list_size;               // 按键配置数组大小
    extern const uint8_t combo_config_list_size;       // 组合键配置表大小
    extern const uint8_t special_key_config_list_size; // 按键特殊参数配置表大小
    extern const uint8_t special_combo_key_list_size;  // 组合键特殊参数配置表大小

    // 添加组合键索引转换函数声明
    static inline uint8_t combo_id_to_index(combo_key_enum_t combo_id);
    static inline combo_key_enum_t index_to_combo_id(uint8_t index);
    extern ebtn_btn_param_t buttons_parameters; // 默认按键参数

#ifdef __cplusplus
}
#endif

/* ------------------------------ 内联函数实现 ------------------------------ */
// 组合键 ID 到数组索引的转换
static inline uint8_t combo_id_to_index(combo_key_enum_t combo_id)
{
    return (uint8_t)(combo_id - COMBO_KEY_BASE);
}

// 数组索引到组合键 ID 的转换
static inline combo_key_enum_t index_to_combo_id(uint8_t index)
{
    return (combo_key_enum_t)(index + COMBO_KEY_BASE);
}

// 按键引脚初始化
void bsp_InitKeyHard(void);

#endif /* EBTN_KEYS_CONFIG_H */

