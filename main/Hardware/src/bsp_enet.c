/*
 * @Description: 以太网模块源文件
 * @Version: v1.0.0
 * @Autor: gxf
 * @Date: 2022-02-05 22:07:46
 * @LastEditors: gxf
 * @LastEditTime: 2022-02-07 09:12:32
 * 修改记录 :
 *    版本号   日期          作者     说明
 *    V1.1    2026-11-24   zb/zh    适配雅江改进板(LQFP144)：ETH_RESET PB10→PG3，PB0 改作电磁锁状态不再配置 RMII_RXER
 *    V1.3    2026-11-26   zb/zh    无网线时快速判定并跳过 enet_init，导出 g_enet_cable_skipped 供插线后补初始化
 *    V1.4    2026-11-30   zb/zh    修复"先开机再插网线网口不运行": 无网线开机时 ENET 软件复位超时走的是失败分支而不是
 *                                      "无网线"分支, 补初始化标志没有置位; 现任何初始化失败都置位 g_enet_cable_skipped,
 *                                      enet_hard_reset() 改为返回初始化结果供链路线程判断
 *    V1.5    2026-11-30   zb/zh    定位网口不通(PHY 芯片损坏): 临时加过软件复位前 MDIO 读 PHY、PA1 采样 REF_CLK、寄存器打印,
 *                                      定位完成后已全部删除, 代码与 V1.4 一致
 */

#include "bsp.h"
#include "bsp_enet.h"
#include "lwipopts.h"

// 以太网复位引脚: PG3
#define ENET_RESET_GPIO_CLK               RCU_GPIOG
#define ENET_RESET_GPIO_PORT              GPIOG
#define ENET_RESET_PIN                    GPIO_PIN_3

#define ENET_CABLE_CHECK_CNT             100U    /* 网线检测重试次数，等待 PHY 建立链路(约2s) */
#define ENET_CABLE_CHECK_DELAY_MS        20U

static __IO uint32_t enet_init_status = 0;
static uint8_t s_enet_no_cable = 0;              /* 本次初始化确认无网线，避免后续重试重复等待 */
volatile uint8_t g_enet_cable_skipped = 0;       /* 开机无网线跳过 PHY 初始化，插线后需补初始化 */

static void enet_gpio_config(void);
static void enet_mac_dma_config(void);
static void nvic_configuration(void);
static void enet_delay_feed(uint32_t ms);
static uint8_t enet_cable_connected(void);

/*
*********************************************************************************************************
*    函 数 名: enet_phy_wait_callback
*    功能说明: 以太网驱动PHY等待循环的喂狗钩子(覆盖gd32f4xx_enet.c中的弱函数).
*              未插入网线时, PHY链路/自协商等待会持续较长时间, 在此喂狗避免看门狗复位.
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void enet_phy_wait_callback(void)
{
    FeedFwdgt();
}

/*
*********************************************************************************************************
*    函 数 名: enet_delay_feed
*    功能说明: 带喂狗的延时, 延时过程中定期喂狗
*    形    参: ms - 延时时间(ms)
*    返 回 值: 无
*********************************************************************************************************
*/
static void enet_delay_feed(uint32_t ms)
{
    while(ms > 100U)
    {
        delay_ms(100);
        FeedFwdgt();
        ms -= 100U;
    }

    delay_ms(ms);
    FeedFwdgt();
}

/*
*********************************************************************************************************
*    函 数 名: enet_cable_connected
*    功能说明: 读取 PHY 的 BSR 链路位判断网线是否插入（只配置 MDC 时钟，不复位 PHY）
*    形    参: 无
*    返 回 值: 1 - 网线已插入；0 - 未插入或 PHY 异常
*********************************************************************************************************
*/
static uint8_t enet_cable_connected(void)
{
    uint16_t phy_value = 0U;
    uint32_t reg = ENET_MAC_PHY_CTL;
    uint32_t ahbclk = rcu_clock_freq_get(CK_AHB);
    uint8_t i;

    reg &= ~ENET_MAC_PHY_CTL_CLR;
    if (ENET_RANGE(ahbclk, 20000000U, 35000000U)) {
        reg |= ENET_MDC_HCLK_DIV16;
    } else if (ENET_RANGE(ahbclk, 35000000U, 60000000U)) {
        reg |= ENET_MDC_HCLK_DIV26;
    } else if (ENET_RANGE(ahbclk, 60000000U, 100000000U)) {
        reg |= ENET_MDC_HCLK_DIV42;
    } else if (ENET_RANGE(ahbclk, 100000000U, 150000000U)) {
        reg |= ENET_MDC_HCLK_DIV62;
    } else {
        reg |= ENET_MDC_HCLK_DIV102;
    }
    ENET_MAC_PHY_CTL = reg;

    /* 连续多次读取，避免 PHY 链路尚未建立或 MDIO 偶发失败时误判为未插网线 */
    for (i = 0U; i < ENET_CABLE_CHECK_CNT; i++)
    {
        if ((SUCCESS == enet_phy_write_read(ENET_PHY_READ, PHY_ADDRESS, PHY_REG_BSR, &phy_value)) &&
            (0U != (phy_value & PHY_LINKED_STATUS)))
        {
            return 1U;
        }
        enet_delay_feed(ENET_CABLE_CHECK_DELAY_MS);
    }
    printf("PHY cable check timeout, BSR=0x%04X\r\n", phy_value);
    return 0U;
}

/*
*********************************************************************************************************
*    函 数 名: enet_system_setup
*    功能说明: 初始化以太网系统GPIO、时钟、MAC、DMA、SysTick.
*    形    参: 无
*    返 回 值: 0 - 初始化失败; 1 - 初始化成功
*********************************************************************************************************
*/
#define ENET_INIT_RETRY_MAX      3
#define ENET_INIT_RETRY_DELAY_MS 300

uint8_t enet_system_setup(void)
{
    uint8_t retry_count = 0;

    FeedFwdgt();                        /* 进入网口初始化前先喂狗 */

    /* configure the NVIC for ENET */
    nvic_configuration();

    /* configure the GPIO ports for ethernet pins */
    enet_gpio_config();
    FeedFwdgt();

    /* configure the ethernet MAC/DMA */
    do {
        enet_mac_dma_config();          /* 内部PHY等待循环会通过enet_phy_wait_callback定期喂狗 */

        if(enet_init_status != 0) {
            break;
        }

        /* 确认无网线时不再重复 PHY 硬复位与链路等待 */
        if (s_enet_no_cable) {
            break;
        }

        retry_count++;
        printf("Ethernet init failed, retrying (%d/%d)...\r\n", retry_count, ENET_INIT_RETRY_MAX);
        FeedFwdgt();

        /* PHY硬复位后重试，比单纯软件复位更可靠 */
        gpio_bit_reset(ENET_RESET_GPIO_PORT, ENET_RESET_PIN);
        enet_delay_feed(50);
        gpio_bit_set(ENET_RESET_GPIO_PORT, ENET_RESET_PIN);
        enet_delay_feed(ENET_INIT_RETRY_DELAY_MS);

    } while(retry_count < ENET_INIT_RETRY_MAX);

    if(0 == enet_init_status)
    {
        printf("Ethernet init failed after %d retries!!!\r\n", ENET_INIT_RETRY_MAX + 1);
        FeedFwdgt();
        /* 硬件没有初始化成功(无网线/软件复位超时等任何原因): 标记后由链路线程在检测到网线时补做 */
        g_enet_cable_skipped = 1;
        return 0;  /* 初始化失败 */
    }

    enet_interrupt_enable(ENET_DMA_INT_NIE);
    enet_interrupt_enable(ENET_DMA_INT_RIE);

#ifdef SELECT_DESCRIPTORS_ENHANCED_MODE
    enet_desc_select_enhanced_mode();
#endif /* SELECT_DESCRIPTORS_ENHANCED_MODE */

    printf("Ethernet init success!\r\n");
    return 1;  /* 初始化成功 */
}

/*
*********************************************************************************************************
*    函 数 名: enet_mac_dma_config
*    功能说明: 初始化以太网MAC/DMA.
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
static void enet_mac_dma_config(void)
{
    ErrStatus reval_state = ERROR;

    /* enable SYSCFG clock and select RMII */
    rcu_periph_clock_enable(RCU_SYSCFG);
    syscfg_enet_phy_interface_config(SYSCFG_ENET_PHY_RMII);

    /* enable ethernet clock  */
    rcu_periph_clock_enable(RCU_ENET);
    rcu_periph_clock_enable(RCU_ENETTX);
    rcu_periph_clock_enable(RCU_ENETRX);

    /* reset ethernet on AHB bus */
    enet_deinit();

    reval_state = enet_software_reset();
    if(ERROR == reval_state) 
    {
        enet_init_status = 0;
        return;
    }

    /* 网线未插入时不进入 PHY 链路/自协商等待，直接置初始化失败 */
    if (0U == enet_cable_connected())
    {
        printf("Ethernet cable not connected, skip PHY negotiation\r\n");
        enet_init_status = 0;
        s_enet_no_cable = 1;
        g_enet_cable_skipped = 1;
        return;
    }
    s_enet_no_cable = 0;
    g_enet_cable_skipped = 0;

#ifdef CHECKSUM_BY_HARDWARE
    enet_init_status = enet_init(ENET_AUTO_NEGOTIATION, ENET_AUTOCHECKSUM_DROP_FAILFRAMES, ENET_BROADCAST_FRAMES_PASS);
#else
    enet_init_status = enet_init(ENET_AUTO_NEGOTIATION, ENET_NO_AUTOCHECKSUM, ENET_BROADCAST_FRAMES_PASS);
#endif /* CHECKSUM_BY_HARDWARE */
    enet_fliter_feature_enable(ENET_MULTICAST_FILTER_PASS);
}

/*
*********************************************************************************************************
*    函 数 名: nvic_configuration
*    功能说明: 初始化NVIC.
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
static void nvic_configuration(void)
{
    nvic_irq_enable(ENET_IRQn, 6, 0); // Must be >= configLIBRARY_MAX_SYSCALL_INTERRUPT_PRIORITY (which is 5)
}

/*
*********************************************************************************************************
*    函 数 名: enet_gpio_config
*    功能说明: 初始化GPIO.
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
static void enet_gpio_config(void)
{
    rcu_periph_clock_enable(RCU_GPIOA);
    rcu_periph_clock_enable(RCU_GPIOB);
    rcu_periph_clock_enable(RCU_GPIOC);
    rcu_periph_clock_enable(ENET_RESET_GPIO_CLK);

    /* PA1: ETH_RMII_REF_CLK */
    gpio_mode_set(GPIOA, GPIO_MODE_AF, GPIO_PUPD_NONE, GPIO_PIN_1);
    gpio_output_options_set(GPIOA, GPIO_OTYPE_PP, GPIO_OSPEED_MAX, GPIO_PIN_1);

    /* PA2: ETH_MDIO */
    gpio_mode_set(GPIOA, GPIO_MODE_AF, GPIO_PUPD_NONE, GPIO_PIN_2);
    gpio_output_options_set(GPIOA, GPIO_OTYPE_PP, GPIO_OSPEED_MAX, GPIO_PIN_2);

    /* PA7: ETH_RMII_CRS_DV */
    gpio_mode_set(GPIOA, GPIO_MODE_AF, GPIO_PUPD_NONE, GPIO_PIN_7);
    gpio_output_options_set(GPIOA, GPIO_OTYPE_PP, GPIO_OSPEED_MAX, GPIO_PIN_7);

    gpio_af_set(GPIOA, GPIO_AF_11, GPIO_PIN_1);
    gpio_af_set(GPIOA, GPIO_AF_11, GPIO_PIN_2);
    gpio_af_set(GPIOA, GPIO_AF_11, GPIO_PIN_7);

    /* PB11: ETH_RMII_TX_EN */
    gpio_mode_set(GPIOB, GPIO_MODE_AF, GPIO_PUPD_NONE, GPIO_PIN_11);
    gpio_output_options_set(GPIOB, GPIO_OTYPE_PP, GPIO_OSPEED_MAX, GPIO_PIN_11);

    /* PB12: ETH_RMII_TXD0 */
    gpio_mode_set(GPIOB, GPIO_MODE_AF, GPIO_PUPD_NONE, GPIO_PIN_12);
    gpio_output_options_set(GPIOB, GPIO_OTYPE_PP, GPIO_OSPEED_MAX, GPIO_PIN_12);

    /* PB13: ETH_RMII_TXD1 */
    gpio_mode_set(GPIOB, GPIO_MODE_AF, GPIO_PUPD_NONE, GPIO_PIN_13);
    gpio_output_options_set(GPIOB, GPIO_OTYPE_PP, GPIO_OSPEED_MAX, GPIO_PIN_13);

    gpio_af_set(GPIOB, GPIO_AF_11, GPIO_PIN_11);
    gpio_af_set(GPIOB, GPIO_AF_11, GPIO_PIN_12);
    gpio_af_set(GPIOB, GPIO_AF_11, GPIO_PIN_13);

    /* PC1: ETH_MDC */
    gpio_mode_set(GPIOC, GPIO_MODE_AF, GPIO_PUPD_NONE, GPIO_PIN_1);
    gpio_output_options_set(GPIOC, GPIO_OTYPE_PP, GPIO_OSPEED_MAX, GPIO_PIN_1);

    /* PC4: ETH_RMII_RXD0 */
    gpio_mode_set(GPIOC, GPIO_MODE_AF, GPIO_PUPD_NONE, GPIO_PIN_4);
    gpio_output_options_set(GPIOC, GPIO_OTYPE_PP, GPIO_OSPEED_MAX, GPIO_PIN_4);

    /* PC5: ETH_RMII_RXD1 */
    gpio_mode_set(GPIOC, GPIO_MODE_AF, GPIO_PUPD_NONE, GPIO_PIN_5);
    gpio_output_options_set(GPIOC, GPIO_OTYPE_PP, GPIO_OSPEED_MAX, GPIO_PIN_5);

    gpio_af_set(GPIOC, GPIO_AF_11, GPIO_PIN_1);
    gpio_af_set(GPIOC, GPIO_AF_11, GPIO_PIN_4);
    gpio_af_set(GPIOC, GPIO_AF_11, GPIO_PIN_5);

    /* 新板 PB0 已改作电磁锁状态(LOCK_STATUS)，RMII 不接 RXER，不再配置 */

    /* PG3: ETH_RESET */
    gpio_mode_set(ENET_RESET_GPIO_PORT, GPIO_MODE_OUTPUT, GPIO_PUPD_NONE,ENET_RESET_PIN);
    gpio_output_options_set(ENET_RESET_GPIO_PORT, GPIO_OTYPE_PP, GPIO_OSPEED_50MHZ,ENET_RESET_PIN);

    /* 硬复位 */
    gpio_bit_reset(ENET_RESET_GPIO_PORT, ENET_RESET_PIN);
    enet_delay_feed(50);
    gpio_bit_set(ENET_RESET_GPIO_PORT, ENET_RESET_PIN);
    enet_delay_feed(50);
}

/*
*********************************************************************************************************
*    函 数 名: enet_hard_reset
*    功能说明: 硬件复位函数.
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
uint8_t enet_hard_reset(void)
{
    FeedFwdgt();

    gpio_bit_reset(ENET_RESET_GPIO_PORT, ENET_RESET_PIN);
    enet_delay_feed(50);
    gpio_bit_set(ENET_RESET_GPIO_PORT, ENET_RESET_PIN);
    enet_delay_feed(100);

    return enet_system_setup();
}


