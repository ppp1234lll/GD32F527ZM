/*
*********************************************************************************************************
*    函 数 名: GD32F527 USBHS(DWC2) 主机移植适配层
*    功能说明: usb_glue_gd.c
*    形    参: V1.1
*    返 回 值: 提供 USBHS 时钟/GPIO/中断初始化与 GD32 硬件参数, 供 CherryUSB 主机栈调用
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-11-27   zb/zh    从 testUSB(GD32F470 USBFS) 移植到 GD32F527 USBHS:
*                                      接口改 PB14/PB15(AF12), 时钟改 PLLSAIP=48MHz, 仅保留主机模式
*        V1.1    2026-11-28   zb/zh    去掉 PHY/底层初始化详细寄存器打印, 仅保留一行初始化成功
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/
/*
 * Copyright (c) 2024, sakumisu
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * GD32F527 USBHS(DWC2) 移植适配层
 *
 * 注意: GD32 的 USB 控制器没有标准的 GSNPSID / GHWCFG1~4 寄存器, 且部分寄存器非标准,
 *      因此硬件参数(端点数/FIFO深度等)必须按芯片手册在这里手动给出, 见 dwc2_get_gd_reg().
 *
 * 硬件连接(雅江改进板):
 *   ML307R USB_DM/DP --0Ω-- PB14(USBHS_DM)/PB15(USBHS_DP), AF12
 *   模块 USB_VBUS 直接接 VCC_5V, 主机侧不需要控制 VBUS, 用 GCCFG.VBUSIG 忽略 VBUS 检测
 */
#include <stdio.h>
#include <string.h>
#include "gd32f527.h"
#include "usbh_core.h"
#include "usb_dwc2_param.h"

#if !defined(CONFIG_USB_DWC2_GD)
#error must define CONFIG_USB_DWC2_GD when use GD32 chips
#endif

/* GD32F527 USBHS 硬件参数(芯片没有 GSNPSID/GHWCFG 寄存器, 按手册给出固定值)
 * SNPSID : 必须小于 0x4F54420A, 这样复位时等待 CSRST 自动清零
 * HWCFG2 : op_mode=非OTG设备, fs_phy=专用全速PHY, 端点6个, 主机通道1个, 动态FIFO
 * HWCFG3 : FIFO 总深度=1024 words(4096字节), 与 GD 固件库 USB_DATA_FIFO_SIZE(0x1000) 一致
 * HWCFG4 : 支持独立 TxFIFO, 4 个周期 IN 端点
 *
 * 主机通道数保持 1: 参考工程实测 GD32 USB 内核只有通道0 稳定可用(占用通道1/2 时
 * 连通道0 也一起停住), 这里沿用单通道 + 软件分时复用(见 usb_hc_dwc2.c 的 NAK 分时)。
 * 全速 12Mbps 下 1 个通道的带宽已远大于 4G 实际吞吐, 不影响 ECM 网卡速率。
 */
#define GD32_USBHS_SNPSID   0x4F54300AU
#define GD32_USBHS_HWCFG1   0x00000000U
#define GD32_USBHS_HWCFG2   ((0x4U << 0)  | \
                             (0x1U << 8)  | \
                             (0x5U << 10) | \
                             (0x0U << 14) | \
                             (0x1U << 19))
#define GD32_USBHS_HWCFG3   ((1024U << 16) | \
                             (0x6U << 4)   | \
                             (0x8U << 0))
#define GD32_USBHS_HWCFG4   ((0x4U << 26) | \
                             (0x1U << 25))

/**
 * @brief       获取 GD32 USBHS 的硬件参数(替代 GSNPSID/GHWCFG 寄存器)
 * @param       reg_base : 控制器寄存器基地址
 * @retval      无
 */
void dwc2_get_gd_reg(uint32_t reg_base,
                     uint32_t *snpsid,
                     uint32_t *hwcfg1,
                     uint32_t *hwcfg2,
                     uint32_t *hwcfg3,
                     uint32_t *hwcfg4)
{
    (void)reg_base;

    *snpsid = GD32_USBHS_SNPSID;
    *hwcfg1 = GD32_USBHS_HWCFG1;
    *hwcfg2 = GD32_USBHS_HWCFG2;
    *hwcfg3 = GD32_USBHS_HWCFG3;
    *hwcfg4 = GD32_USBHS_HWCFG4;
}

static uint8_t g_usbhs_busid = 0;

volatile uint32_t g_usb_irq_cnt = 0;    /* USBHS 中断计数(调试用) */

/* USBHS 核心寄存器偏移, 用于调试时观察控制器状态 */
#define USBHS_REG(off)   (*(volatile uint32_t *)(USBHS_BASE + (off)))
#define USBHS_GUSBCS     USBHS_REG(0x00CU)
#define USBHS_GRSTCTL    USBHS_REG(0x010U)
#define USBHS_GINTF      USBHS_REG(0x014U)
#define USBHS_GINTEN     USBHS_REG(0x018U)
#define USBHS_GRFLEN     USBHS_REG(0x024U)
#define USBHS_HNPTFLEN   USBHS_REG(0x028U)
#define USBHS_GCCFG      USBHS_REG(0x038U)
#define USBHS_HCTL       USBHS_REG(0x400U)
#define USBHS_HPRT       USBHS_REG(0x440U)

/**
 * @brief       打印USBHS控制器状态(调试用)
 * @note        HPRT.PSSTS[3:0]: 0-未连接 1-已连接 2-已使能 3-挂起
 * @param       无
 * @retval      无
 */
void usb_diag_print(void)
{
    printf("USBHS reg: GINTF=%08X GINTEN=%08X GUSBCS=%08X GCCFG=%08X HCTL=%08X HPRT=%08X irq=%lu\r\n",
           (unsigned int)USBHS_GINTF, (unsigned int)USBHS_GINTEN,
           (unsigned int)USBHS_GUSBCS, (unsigned int)USBHS_GCCFG,
           (unsigned int)USBHS_HCTL, (unsigned int)USBHS_HPRT,
           (unsigned long)g_usb_irq_cnt);
}

/**
 * @brief       配置 USB 48MHz 时钟(CK48M)
 * @note        GD32F527 手册规定 CK_PLLQ 最高 40MHz, 不能像 GD32F4 那样用 PLLQ 出 48MHz;
 *              IRC48M 精度 ±2%, 不满足 USB 要求。这里用 PLLSAIP:
 *              主 PLL: HXTAL 25MHz / PLLPSC 25 = 1MHz
 *              PLLSAI VCO = 1MHz * PLLSAIN(192) = 192MHz, PLLSAIP = /4 -> 48MHz
 * @param       无
 * @retval      无
 */
static void usb_hs_ck48m_init(void)
{
    if((RCU_CTL & RCU_CTL_PLLSAIEN) == 0U)
    {
        /* PLLSAI 与主 PLL 共用 PLLPSC, PLLSAIP=01 -> /4 */
        RCU_PLLSAI = (192U << 6U) | (0x1U << 16U);
        RCU_CTL |= RCU_CTL_PLLSAIEN;
        while(0U == (RCU_CTL & RCU_CTL_PLLSAISTB))
        {
        }
    }

    rcu_pll48m_clock_config(RCU_PLL48MSRC_PLLSAIP);     /* PLL48M = PLLSAIP */
    rcu_ck48m_clock_config(RCU_CK48MSRC_PLL48M);        /* CK48M  = PLL48M */
}

/**
 * @brief       USBHS 主机模式 PHY 修正(必须在内核软复位之后调用)
 * @note        1) GUSBCS.EMBPHY=1 选择芯片内部全速 PHY
 *              2) GCCFG = PWRON + VBUS A/B比较器 + VBUSIG(忽略VBUS检测, 模块由5V直接供电)
 * @param       无
 * @retval      无
 */
extern void usbd_dwc2_delay_ms(uint8_t ms);

void usb_gd_host_phy_fixup(void)
{
    USBHS_GUSBCS |= (1U << 6);                                      /* EMBPHY: 内部全速PHY */
    USBHS_GCCFG = (1U << 16) | (1U << 18) | (1U << 19) | (1U << 21);/* PWRON|VBUSACEN|VBUSBCEN|VBUSIG */
    usbd_dwc2_delay_ms(20);
}

/**
 * @brief       USB主机底层初始化(时钟/GPIO/中断)
 * @param       bus : USB主机总线
 * @retval      无
 */
void usb_hc_low_level_init(struct usbh_bus *bus)
{
    (void)bus;

    usb_hs_ck48m_init();
    rcu_periph_clock_enable(RCU_USBHS);

    /* PB14(USBHS_DM) / PB15(USBHS_DP), AF12 */
    rcu_periph_clock_enable(RCU_GPIOB);
    gpio_mode_set(GPIOB, GPIO_MODE_AF, GPIO_PUPD_NONE, GPIO_PIN_14 | GPIO_PIN_15);
    gpio_output_options_set(GPIOB, GPIO_OTYPE_PP, GPIO_OSPEED_MAX, GPIO_PIN_14 | GPIO_PIN_15);
    gpio_af_set(GPIOB, GPIO_AF_12, GPIO_PIN_14 | GPIO_PIN_15);

    /* 优先级6: 必须低于(数值不小于) configLIBRARY_MAX_SYSCALL_INTERRUPT_PRIORITY(2),
     * 因为中断里会调用 FreeRTOS 的 FromISR API */
    nvic_irq_enable((uint8_t)USBHS_IRQn, 6U, 0U);

    printf("[USB] USBHS host init ok (PB14/PB15, 48MHz)\r\n");
}

/**
 * @brief       USB主机底层去初始化
 * @param       bus : USB主机总线
 * @retval      无
 */
void usb_hc_low_level_deinit(struct usbh_bus *bus)
{
    (void)bus;

    nvic_irq_disable((uint8_t)USBHS_IRQn);
    rcu_periph_clock_disable(RCU_USBHS);
}

#ifndef CONFIG_USB_DWC2_CUSTOM_PARAM
/* USBHS FIFO 共 1024 words(4096字节):
 * 主机 Rx=512(2KB) + 非周期Tx=256(1KB) + 周期Tx=128(512B) = 896, 其余留作余量 */
const struct dwc2_user_params param_usbhs = {
    .phy_type = DWC2_PHY_TYPE_PARAM_FS,
    .device_dma_enable = false,
    .device_dma_desc_enable = false,
    .device_rx_fifo_size = 512,
    .device_tx_fifo_size = {
        [0] = 16,
        [1] = 64,
        [2] = 16,
        [3] = 16,
        [4] = 0,
        [5] = 0,
        [6] = 0,
        [7] = 0,
        [8] = 0,
        [9] = 0,
        [10] = 0,
        [11] = 0,
        [12] = 0,
        [13] = 0,
        [14] = 0,
        [15] = 0 },

    .device_gccfg = ((1 << 16) | (1 << 21)),   /* PWRON(bit16) | VBUSIG(bit21, 忽略VBUS检测) */

    .host_rx_fifo_size = 512,
    .host_nperio_tx_fifo_size = 256,
    .host_perio_tx_fifo_size = 128,
    .host_gccfg = ((1 << 16) | (1 << 18) | (1 << 19) | (1 << 21)),
    .b_session_valid_override = false,

    .total_fifo_size = 1024                    /* 4096 byte */
};

void dwc2_get_user_params(uint32_t reg_base, struct dwc2_user_params *params)
{
    (void)reg_base;

    memcpy(params, &param_usbhs, sizeof(struct dwc2_user_params));
}
#endif

extern uint32_t SystemCoreClock;

void usbd_dwc2_delay_ms(uint8_t ms)
{
    uint32_t count = SystemCoreClock / 1000 * ms;
    while (count--) {
        __asm volatile("nop");
    }
}

/**
 * @brief       USBHS 中断服务函数
 * @param       无
 * @retval      无
 */
void USBHS_IRQHandler(void)
{
    g_usb_irq_cnt++;

    USBH_IRQHandler(g_usbhs_busid);     /* 主机: 驱动4G模块 */
}
