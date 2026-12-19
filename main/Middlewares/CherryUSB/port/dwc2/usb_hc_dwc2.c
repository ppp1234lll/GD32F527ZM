/*
*********************************************************************************************************
*    函 数 名: GD32 DWC2 主机驱动(CherryUSB 移植)
*    功能说明: usb_hc_dwc2.c
*    形    参: V1.4
*    返 回 值: DWC2 主机通道/中断/URB 调度
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-11-28   zb/zh    移除中断计数/寄存器 dump/GAHBCFG/HCDMA 探针等调试输出, 仅保留错误打印
*        V1.1    2026-11-28   zb/zh    OUT 被NAK后重传改为冲FIFO+重推数据(修复发送挂死); OUT 超时取消后
*                                      清TxFIFO残留; IN 提交前让出通道给排队中的 OUT; 超时打印带寄存器
*        V1.2    2026-11-30   zb/zh    OUT 等不到通道(返回 -USB_ERR_NOMEM)时打印通道占用者诊断(定位 ECM 发不出帧)
*        V1.3    2026-12-04   zb/zh    链路诊断(定位 4G 隧道上行瓶颈): 新增 bulk IN/OUT 包数与字节数、OUT 被 NAK 次数、
*                                      OUT 等通道最长毫秒数、单个 1ms 帧内最多完成包数这几个计数, 由 cam_tunnel.c 的
*                                      [TUNNEL] alive 行每 60s 汇总打印。只在中断里累加, 不改任何收发逻辑
*        V1.4    2026-12-05   zb/zh    新增 DWC2_DBG_LOG(默认0): [dwc2] 四类诊断打印改用 dwc2_dbg, 默认全部关闭,
*                                      串口只留给平台收发原始报文
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/
/*
 * Copyright (c) 2022, sakumisu
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "usbh_core.h"
#include "usbh_hub.h"
#include "usb_dwc2_reg.h"
#include "usb_dwc2_param.h"

#define USB_OTG_GLB     ((DWC2_GlobalTypeDef *)(bus->hcd.reg_base))
#define USB_OTG_PCGCCTL *(__IO uint32_t *)((uint32_t)bus->hcd.reg_base + USB_OTG_PCGCCTL_BASE)
#define USB_OTG_HPRT    *(__IO uint32_t *)((uint32_t)bus->hcd.reg_base + USB_OTG_HOST_PORT_BASE)
#define USB_OTG_HOST    ((DWC2_HostTypeDef *)(bus->hcd.reg_base + USB_OTG_HOST_BASE))
#define USB_OTG_HC(i)   ((DWC2_HostChannelTypeDef *)(bus->hcd.reg_base + USB_OTG_HOST_CHANNEL_BASE + ((i)*USB_OTG_HOST_CHANNEL_SIZE)))

/* [dwc2] 诊断打印: 串口只留给平台报文时默认关闭; 排查 USB 收发问题时改成 1 */
#define DWC2_DBG_LOG    0
#if (DWC2_DBG_LOG != 0)
#define dwc2_dbg(...)   printf(__VA_ARGS__)
#else
#define dwc2_dbg(...)   ((void)0)
#endif

struct dwc2_chan {
    uint8_t ep0_state;
    uint16_t num_packets;
    uint32_t xferlen;
    uint8_t chidx;
    bool inuse;
    bool do_ssplit;
    bool do_csplit;
    uint8_t hub_addr;
    uint8_t hub_port;
    uint16_t ssplit_frame;
    usb_osal_sem_t waitsem;
    struct usbh_urb *urb;
    uint32_t iso_frame_idx;
    uint8_t *xfer_buff;     /* slave模式: 本次传输的数据缓冲 */
    uint32_t in_pos;        /* slave模式: IN 数据已搬入的字节数 */
    uint8_t nak_retry;      /* 收到NAK后的重传次数 */
    volatile bool nak_wait; /* 收到NAK后等下一个SOF再重传(按帧节拍, 避免中断风暴) */
};

struct dwc2_hcd {
    volatile bool port_csc;
    volatile bool port_pec;
    volatile bool port_occ;
    struct dwc2_hw_params hw_params;
    struct dwc2_user_params user_params;
    volatile uint8_t out_waiting; /* 有 OUT 传输在排队等通道(IN 提交前先让出) */
    struct dwc2_chan chan_pool[16];
} g_dwc2_hcd[CONFIG_USBHOST_MAX_BUS];

/* 链路诊断计数(V1.3): 本机 USB 主机只有一个通道、收发分时, 这几个数用来看"满负荷时每秒实际过了多少个 64 字节包、
 * 一个 1ms 帧里最多过了几个包", 据此判断隧道上行是卡在 4G 链路还是卡在 USB 驱动。只累加, 不参与任何逻辑 */
volatile uint32_t g_dwc2_in_pkts;             /* bulk IN 完成的包数(4G 模块 -> 单片机) */
volatile uint32_t g_dwc2_in_bytes;
volatile uint32_t g_dwc2_out_pkts;            /* bulk OUT 完成的包数(单片机 -> 4G 模块) */
volatile uint32_t g_dwc2_out_bytes;
volatile uint32_t g_dwc2_out_nak;             /* bulk OUT 被模块 NAK 的次数(每次重传至少损失一个 1ms 帧) */
volatile uint32_t g_dwc2_max_pkts_frame;      /* 单个 1ms 帧内完成的最多包数(收+发, 开机以来) */
volatile uint32_t g_dwc2_out_wait_max;        /* bulk OUT 提交时等主机通道的最长毫秒数(开机以来) */
static uint32_t s_pkt_frame;                  /* 上一个包所在的帧号(HFNUM) */
static uint32_t s_pkt_in_frame;               /* 当前帧内已完成的包数 */

/* 注意: 本文件的 USB_OTG_HOST 宏依赖函数内名为 bus 的局部变量, 这里直接取全局总线句柄(本工程只有 1 条) */
static inline void dwc2_stat_pkt(void)
{
    uint32_t frame = ((DWC2_HostTypeDef *)(g_usbhost_bus[0].hcd.reg_base + USB_OTG_HOST_BASE))->HFNUM & 0xFFFFU;

    if(frame != s_pkt_frame)
    {
        if(s_pkt_in_frame > g_dwc2_max_pkts_frame)
        {
            g_dwc2_max_pkts_frame = s_pkt_in_frame;
        }
        s_pkt_frame = frame;
        s_pkt_in_frame = 0;
    }
    s_pkt_in_frame++;
}

#define DWC2_EP0_STATE_SETUP     0
#define DWC2_EP0_STATE_INDATA    1
#define DWC2_EP0_STATE_OUTDATA   2
#define DWC2_EP0_STATE_INSTATUS  3
#define DWC2_EP0_STATE_OUTSTATUS 4

static inline int dwc2_reset(struct usbh_bus *bus)
{
    volatile uint32_t count = 0U;

    /* Wait for AHB master IDLE state. */
    do {
        if (++count > 200000U) {
            return -1;
        }
    } while ((USB_OTG_GLB->GRSTCTL & USB_OTG_GRSTCTL_AHBIDL) == 0U);

    /* Core Soft Reset */
    count = 0U;
    USB_OTG_GLB->GRSTCTL |= USB_OTG_GRSTCTL_CSRST;

    if (g_dwc2_hcd[bus->hcd.hcd_id].hw_params.snpsid < 0x4F54420AU) {
        do {
            if (++count > 200000U) {
                USB_LOG_ERR("DWC2 reset timeout\r\n");
                return -1;
            }
        } while ((USB_OTG_GLB->GRSTCTL & USB_OTG_GRSTCTL_CSRST) == USB_OTG_GRSTCTL_CSRST);
    } else {
        do {
            if (++count > 200000U) {
                USB_LOG_ERR("DWC2 reset timeout\r\n");
                return -1;
            }
        } while ((USB_OTG_GLB->GRSTCTL & USB_OTG_GRSTCTL_CSRSTDONE) != USB_OTG_GRSTCTL_CSRSTDONE);

        USB_OTG_GLB->GRSTCTL &= ~USB_OTG_GRSTCTL_CSRST;
        USB_OTG_GLB->GRSTCTL |= USB_OTG_GRSTCTL_CSRSTDONE;
    }

    return 0;
}

static inline int dwc2_core_init(struct usbh_bus *bus)
{
    int ret;
    uint32_t regval;

    if (g_dwc2_hcd[bus->hcd.hcd_id].user_params.phy_type == DWC2_PHY_TYPE_PARAM_FS) {
        /* Select FS Embedded PHY */
        USB_OTG_GLB->GUSBCFG |= USB_OTG_GUSBCFG_PHYSEL;
    } else {
        regval = USB_OTG_GLB->GUSBCFG;
        regval &= ~USB_OTG_GUSBCFG_PHYSEL;
        /* disable external vbus source */
        regval &= ~(USB_OTG_GUSBCFG_ULPIEVBUSD | USB_OTG_GUSBCFG_ULPIEVBUSI);
        /* disable ULPI FS/LS */
        regval &= ~(USB_OTG_GUSBCFG_ULPIFSLS | USB_OTG_GUSBCFG_ULPICSM);

        switch (g_dwc2_hcd[bus->hcd.hcd_id].user_params.phy_type) {
            case DWC2_PHY_TYPE_PARAM_ULPI:
                regval |= USB_OTG_GUSBCFG_ULPI_UTMI_SEL;
                regval &= ~USB_OTG_GUSBCFG_PHYIF16;
                regval &= ~USB_OTG_GUSBCFG_DDR_SEL;

                break;
            case DWC2_PHY_TYPE_PARAM_UTMI:
                regval &= ~USB_OTG_GUSBCFG_ULPI_UTMI_SEL;
                regval &= ~USB_OTG_GUSBCFG_PHYIF16;

                if (g_dwc2_hcd[bus->hcd.hcd_id].user_params.phy_utmi_width == 16) {
                    regval |= USB_OTG_GUSBCFG_PHYIF16;
                }
                break;

            default:
                break;
        }
        USB_OTG_GLB->GUSBCFG = regval;
    }

    /* Reset after a PHY select */
    ret = dwc2_reset(bus);
    return ret;
}

static inline void dwc2_set_mode(struct usbh_bus *bus, uint8_t mode)
{
    USB_OTG_GLB->GUSBCFG &= ~(USB_OTG_GUSBCFG_FHMOD | USB_OTG_GUSBCFG_FDMOD);

    if (mode == USB_OTG_MODE_HOST) {
        USB_OTG_GLB->GUSBCFG |= USB_OTG_GUSBCFG_FHMOD;
    } else if (mode == USB_OTG_MODE_DEVICE) {
        USB_OTG_GLB->GUSBCFG |= USB_OTG_GUSBCFG_FDMOD;
    }

    while (1) {
        if ((USB_OTG_GLB->GINTSTS & 0x1U) == USB_OTG_MODE_HOST) {
            break;
        }
        usb_osal_msleep(10);
    }
}

static inline int dwc2_flush_rxfifo(struct usbh_bus *bus)
{
    volatile uint32_t count = 0U;

    /* Wait for AHB master IDLE state. */
    do {
        if (++count > 200000U) {
            return -1;
        }
    } while ((USB_OTG_GLB->GRSTCTL & USB_OTG_GRSTCTL_AHBIDL) == 0U);

    count = 0;
    USB_OTG_GLB->GRSTCTL = USB_OTG_GRSTCTL_RXFFLSH;

    do {
        if (++count > 200000U) {
            return -1;
        }
    } while ((USB_OTG_GLB->GRSTCTL & USB_OTG_GRSTCTL_RXFFLSH) == USB_OTG_GRSTCTL_RXFFLSH);

    return 0;
}

static inline int dwc2_flush_txfifo(struct usbh_bus *bus, uint32_t num)
{
    volatile uint32_t count = 0U;

    /* Wait for AHB master IDLE state. */
    do {
        if (++count > 200000U) {
            return -1;
        }
    } while ((USB_OTG_GLB->GRSTCTL & USB_OTG_GRSTCTL_AHBIDL) == 0U);

    count = 0;
    USB_OTG_GLB->GRSTCTL = (USB_OTG_GRSTCTL_TXFFLSH | (num << 6));

    do {
        if (++count > 200000U) {
            return -1;
        }
    } while ((USB_OTG_GLB->GRSTCTL & USB_OTG_GRSTCTL_TXFFLSH) == USB_OTG_GRSTCTL_TXFFLSH);

    return 0;
}

static inline void dwc2_drivebus(struct usbh_bus *bus, uint8_t state)
{
    __IO uint32_t hprt0 = 0U;

    hprt0 = USB_OTG_HPRT;

    hprt0 &= ~(USB_OTG_HPRT_PENA | USB_OTG_HPRT_PCDET |
               USB_OTG_HPRT_PENCHNG | USB_OTG_HPRT_POCCHNG);

    if (((hprt0 & USB_OTG_HPRT_PPWR) == 0U) && (state == 1U)) {
        USB_OTG_HPRT = (USB_OTG_HPRT_PPWR | hprt0);
    }
    if (((hprt0 & USB_OTG_HPRT_PPWR) == USB_OTG_HPRT_PPWR) && (state == 0U)) {
        USB_OTG_HPRT = ((~USB_OTG_HPRT_PPWR) & hprt0);
    }
}

static inline uint8_t usbh_get_port_speed(struct usbh_bus *bus, const uint8_t port)
{
    __IO uint32_t hprt0 = 0U;
    uint8_t speed;

    hprt0 = USB_OTG_HPRT;

    speed = (hprt0 & USB_OTG_HPRT_PSPD) >> 17;

    if (speed == HPRT0_PRTSPD_HIGH_SPEED) {
        return USB_SPEED_HIGH;
    } else if (speed == HPRT0_PRTSPD_FULL_SPEED) {
        return USB_SPEED_FULL;
    } else if (speed == HPRT0_PRTSPD_LOW_SPEED) {
        return USB_SPEED_LOW;
    } else {
        return USB_SPEED_UNKNOWN;
    }
}

static inline void dwc2_chan_char_init(struct usbh_bus *bus,
                                       uint8_t ch_num,
                                       uint8_t dev_addr,
                                       uint8_t ep_addr,
                                       uint8_t ep_type,
                                       uint16_t ep_mps,
                                       uint8_t ep_mult,
                                       uint8_t speed)
{
    uint32_t regval;

    /* Program the HCCHAR register */
    regval = (((uint32_t)ep_mps << USB_OTG_HCCHAR_MPSIZ_Pos) & USB_OTG_HCCHAR_MPSIZ) |
             ((((uint32_t)ep_addr & 0x7FU) << USB_OTG_HCCHAR_EPNUM_Pos) & USB_OTG_HCCHAR_EPNUM) |
             (((uint32_t)ep_type << USB_OTG_HCCHAR_EPTYP_Pos) & USB_OTG_HCCHAR_EPTYP) |
             (((uint32_t)ep_mult << USB_OTG_HCCHAR_MC_Pos) & USB_OTG_HCCHAR_MC) |
             (((uint32_t)dev_addr << USB_OTG_HCCHAR_DAD_Pos) & USB_OTG_HCCHAR_DAD);

    if ((ep_addr & 0x80U) == 0x80U) {
        regval |= USB_OTG_HCCHAR_EPDIR;
    }

    /* LS device plugged to HUB */
    if ((speed == USB_SPEED_LOW) && (usbh_get_port_speed(bus, 0) != USB_SPEED_LOW)) {
        regval |= USB_OTG_HCCHAR_LSDEV;
    }

    if (ep_type == USB_ENDPOINT_TYPE_INTERRUPT) {
        regval |= USB_OTG_HCCHAR_ODDFRM;
    }

    USB_OTG_HC((uint32_t)ch_num)->HCCHAR = regval;
}

static inline void dwc2_chan_splt_init(struct usbh_bus *bus, uint8_t ch_num)
{
    struct dwc2_chan *chan;
    uint32_t hcsplt;

    chan = &g_dwc2_hcd[bus->hcd.hcd_id].chan_pool[ch_num];

    if (chan->do_ssplit) {
        hcsplt = USB_OTG_HCSPLT_SPLITEN;
        hcsplt |= (chan->hub_addr << USB_OTG_HCSPLT_HUBADDR_Pos);
        hcsplt |= chan->hub_port;

        if (chan->do_csplit) {
            hcsplt |= USB_OTG_HCSPLT_COMPLSPLT;
        } else {
            hcsplt &= ~USB_OTG_HCSPLT_COMPLSPLT;
        }

        USB_OTG_HC((uint32_t)ch_num)->HCSPLT = hcsplt;
    } else {
        USB_OTG_HC((uint32_t)ch_num)->HCSPLT = 0U;
    }
}

/* ================= slave(非DMA)模式的 FIFO 搬运 =================
 * GD32F4 的 USBFS 是 slave-only 核: GAHBCFG.DMAEN / HCDMA 都不存在(写入读回为0),
 * 所以主机通道的数据必须由软件读写 DFIFO(偏移 0x1000) 来搬:
 *   - OUT/SETUP: 把数据写进 TxFIFO(每写一个word, 由内核按 MPS 切成包发出去)
 *   - IN       : 内核把收到的包放进 RxFIFO 并置 RXFLVL 中断, 软件读 GRXSTSP 后
 *                按 BCNT 从 FIFO 把数据读出来
 */
static inline uint32_t dwc2_txfifo_space(struct usbh_bus *bus)
{
    /* GNPTXSTS[15:0]: 非周期 TxFIFO 剩余可用字数 */
    return (*(volatile uint32_t *)((uint32_t)bus->hcd.reg_base + 0x02CU) & 0xFFFFU);
}

static int dwc2_push_tx_fifo(struct usbh_bus *bus, const uint8_t *buf, uint32_t len)
{
    volatile uint32_t *dfifo = (volatile uint32_t *)((uint32_t)bus->hcd.reg_base + USB_OTG_FIFO_BASE);
    uint32_t sent = 0;
    uint32_t val;
    uint32_t wait;

    while (sent < len) {
        /* TxFIFO 只有几十个word, 满时要等内核发走数据(通道已使能) */
        wait = 0;
        while (dwc2_txfifo_space(bus) == 0U) {
            if (++wait > 2000000U) {
                USB_LOG_ERR("txfifo no space, sent=%u/%u\r\n", (unsigned)sent, (unsigned)len);
                return -USB_ERR_TIMEOUT;
            }
        }

        if ((len - sent) >= 4U) {
            memcpy(&val, buf + sent, 4);
            *dfifo = val;
            sent += 4U;
        } else {
            /* 尾包不足4字节, 补0凑一个word(FIFO 只接受整字写) */
            val = 0;
            memcpy(&val, buf + sent, len - sent);
            *dfifo = val;
            sent = len;
        }
    }

    return 0;
}

static void dwc2_pop_rx_fifo(struct usbh_bus *bus, struct dwc2_chan *chan, uint32_t bcnt)
{
    volatile uint32_t *dfifo = (volatile uint32_t *)((uint32_t)bus->hcd.reg_base + USB_OTG_FIFO_BASE);
    uint32_t words = (bcnt + 3U) / 4U;
    uint32_t i;

    for (i = 0; i < words; i++) {
        uint32_t val = *dfifo;      /* 读FIFO把数据取走 */
        uint32_t off = i * 4U;

        if ((chan->xfer_buff != NULL) && (off < bcnt)) {
            uint32_t room = chan->xferlen - chan->in_pos - off;
            uint32_t n = bcnt - off;
            uint8_t *dst = chan->xfer_buff + chan->in_pos + off;

            if (n > 4U) {
                n = 4U;
            }
            if ((room > 0U) && (n > room)) {
                n = room;           /* 不越界写用户缓冲 */
            }
            if (n > 0U) {
                memcpy(dst, &val, n);
            }
        }
    }

    if (chan->xfer_buff != NULL) {
        chan->in_pos += bcnt;
    }
}

static void dwc2_chan_init(struct usbh_bus *bus,
                           uint8_t ch_num,
                           uint8_t dev_addr,
                           uint8_t ep_addr,
                           uint8_t ep_type,
                           uint16_t ep_mps,
                           uint8_t ep_mult,
                           uint8_t speed)
{
    USB_OTG_HC((uint32_t)ch_num)->HCINTMSK = 0U;

    /* Clear old interrupt conditions for this host channel. */
    USB_OTG_HC((uint32_t)ch_num)->HCINT = 0xFFFFFFFFU;

    /* Enable the top level host channel interrupt. */
    USB_OTG_HOST->HAINTMSK |= 1UL << (ch_num & 0xFU);

    dwc2_chan_char_init(bus, ch_num, dev_addr, ep_addr, ep_type, ep_mps, ep_mult, speed);
    dwc2_chan_splt_init(bus, ch_num);
}

static inline void dwc2_chan_transfer(struct usbh_bus *bus, uint8_t ch_num, uint8_t ep_addr, uint8_t *buf, uint32_t size, uint16_t num_packets, uint8_t pid)
{
    __IO uint32_t tmpreg;
    uint8_t is_oddframe;
    size_t flags;
    struct dwc2_chan *chan;
    uint32_t dbg_txsts_pre = 0;
    uint32_t dbg_txsts_post = 0;
    /* 说明: 曾经试过 bulk OUT 在"使能前"写 FIFO, 实测数据发不出去, 保持使能后写 */

    chan = &g_dwc2_hcd[bus->hcd.hcd_id].chan_pool[ch_num];

    /* 记录本次传输缓冲(slave模式 IN 数据要搬到这里) */
    chan->xfer_buff = buf;
    chan->in_pos = 0;
    chan->nak_retry = 0;
    chan->nak_wait = false;

    /* Initialize the HCTSIZn register */
    USB_OTG_HC(ch_num)->HCTSIZ = (size & USB_OTG_HCTSIZ_XFRSIZ) |
                                 (((uint32_t)num_packets << 19) & USB_OTG_HCTSIZ_PKTCNT) |
                                 (((uint32_t)pid << 29) & USB_OTG_HCTSIZ_DPID);

    /* slave模式: 内核没有 DMA, 不写 HCDMA。
     * 注意顺序: 必须先使能通道再推数据 —— 内核要靠通道上下文决定这批数据
     * 进非周期FIFO还是周期FIFO, 通道没使能时写 DFIFO 会被直接丢弃
     * (实测: 提前推数据时 GNPTXSTS 空闲字数一点不变)。 */
    flags = usb_osal_enter_critical_section();

    /* Enable channel interrupts required for this transfer.
     * 注意: 这个 GD 核完成传输时不一定置 CHHLT(实测只置 XFRC+ACK),
     * 所以 XFRC 等事件必须单独放开掩码, 否则一个中断都收不到 */
    USB_OTG_HC((uint32_t)ch_num)->HCINTMSK = USB_OTG_HCINTMSK_CHHM |
                                            USB_OTG_HCINTMSK_XFRCM |
                                            USB_OTG_HCINTMSK_ACKM |
                                            USB_OTG_HCINTMSK_NAKM |
                                            USB_OTG_HCINTMSK_STALLM |
                                            USB_OTG_HCINTMSK_AHBERR |
                                            USB_OTG_HCINTMSK_DTERRM |
                                            USB_OTG_HCINTMSK_BBERRM |
                                            USB_OTG_HCINTMSK_TXERRM;

    is_oddframe = (((uint32_t)USB_OTG_HOST->HFNUM & 0x01U) != 0U) ? 0U : 1U;
    USB_OTG_HC(ch_num)->HCCHAR &= ~USB_OTG_HCCHAR_ODDFRM;
    USB_OTG_HC(ch_num)->HCCHAR |= (uint32_t)is_oddframe << 29;

    /* Set host channel enable */
    tmpreg = USB_OTG_HC(ch_num)->HCCHAR;
    tmpreg &= ~USB_OTG_HCCHAR_CHDIS;
    tmpreg |= USB_OTG_HCCHAR_CHENA;
    USB_OTG_HC(ch_num)->HCCHAR = tmpreg;

    usb_osal_leave_critical_section(flags);

    /* 使能之后再推 OUT/SETUP 数据(FIFO 有空间就写, 满了等内核发走) */
    if (((ep_addr & 0x80U) == 0U) && (buf != NULL) && (size > 0U)) {
        if (pid == HC_PID_SETUP) {
            dbg_txsts_pre = dwc2_txfifo_space(bus);
        }

        dwc2_push_tx_fifo(bus, buf, size);

        if (pid == HC_PID_SETUP) {
            dbg_txsts_post = dwc2_txfifo_space(bus);
        }
    }

    (void)dbg_txsts_pre;
    (void)dbg_txsts_post;
}

static inline void dwc2_chan_enable_csplit(struct usbh_bus *bus, uint8_t ch_num, bool enable)
{
    if (enable) {
        USB_OTG_HC((uint32_t)ch_num)->HCSPLT |= USB_OTG_HCSPLT_COMPLSPLT;
    } else {
        USB_OTG_HC((uint32_t)ch_num)->HCSPLT &= ~USB_OTG_HCSPLT_COMPLSPLT;
    }
}

static void dwc2_halt(struct usbh_bus *bus, uint8_t ch_num)
{
    volatile uint32_t ChannelEna = (USB_OTG_HC(ch_num)->HCCHAR & USB_OTG_HCCHAR_CHENA) >> 31;
    volatile uint32_t count = 0U;
    volatile uint32_t value;

    if (((USB_OTG_GLB->GAHBCFG & USB_OTG_GAHBCFG_DMAEN) == USB_OTG_GAHBCFG_DMAEN) &&
        (ChannelEna == 0U)) {
        return;
    }

    USB_OTG_HC(ch_num)->HCINTMSK = 0;

    value = USB_OTG_HC(ch_num)->HCCHAR;
    value |= USB_OTG_HCCHAR_CHDIS;
    value |= USB_OTG_HCCHAR_CHENA;
    USB_OTG_HC(ch_num)->HCCHAR = value;
    do {
        if (++count > 200000U) {
            break;
        }
    } while (USB_OTG_HC(ch_num)->HCCHAR & USB_OTG_HCCHAR_CHENA);

    USB_OTG_HC(ch_num)->HCINT = USB_OTG_HC(ch_num)->HCINT;
}

/* ============ 枚举失败时的寄存器级诊断(GD32 没有真实 GHWCFG, 只能看寄存器) ============
 * HPRT:    bit0 PCSTS(连接) bit2 PENA(端口使能) bit8 PRST [17:18] PSPD(1=全速)
 * HCINT:   bit0 XFRC(完成) bit1 CHHLT(通道停止) bit4 NAK bit5 ACK bit7 XACTERR bit10 BBLERR
 * HCTSIZ:  [18:0] XFRSIZ(剩余字节) [30:29] PID
 * HFNUM:   [15:0] 帧号(每1ms +1, 用于确认 SOF/帧计数在跑)
 */
static int usbh_reset_port(struct usbh_bus *bus, const uint8_t port)
{
    __IO uint32_t hprt0 = 0U;
    volatile uint32_t timeout = 0;
    int ret;

    hprt0 = USB_OTG_HPRT;

    hprt0 &= ~(USB_OTG_HPRT_PENA | USB_OTG_HPRT_PCDET |
               USB_OTG_HPRT_PENCHNG | USB_OTG_HPRT_POCCHNG);

    USB_OTG_HPRT = (USB_OTG_HPRT_PRST | hprt0);
    usb_osal_msleep(100U);
    USB_OTG_HPRT = ((~USB_OTG_HPRT_PRST) & hprt0);
    /* 复位恢复时间(TDRSTR)给足: 原来只等 10ms, ML307R 这类 4G 模块经常还没
     * 准备好应答, 首笔控制传输直接 TXERR, 表现为"偶尔枚举失败" */
    usb_osal_msleep(50U);

    while (!(USB_OTG_HPRT & USB_OTG_HPRT_PENA)) {
        if (!(USB_OTG_HPRT & USB_OTG_HPRT_PCSTS)) {
            ret = -USB_ERR_NOTCONN; /* Port not connected */
            goto out;
        }
        timeout++;
        if (timeout > 10) {
            ret = -USB_ERR_TIMEOUT;
            USB_LOG_ERR("Reset port timeout\r\n");
            goto out;
        }
        usb_osal_msleep(10U);
    }

    /* 端口使能后再留一点稳定时间 */
    usb_osal_msleep(20U);
    ret = 0;

out:
    return ret;
}

/**
  * @brief  dwc2_get_glb_intstatus: return the global USB interrupt status
  * @retval status
  */
static inline uint32_t dwc2_get_glb_intstatus(struct usbh_bus *bus)
{
    uint32_t tmpreg;

    tmpreg = USB_OTG_GLB->GINTSTS;
    tmpreg &= USB_OTG_GLB->GINTMSK;

    return tmpreg;
}

static inline uint16_t dwc2_get_full_frame_num(struct usbh_bus *bus)
{
    uint16_t frame = usbh_get_frame_number(bus);

    /* USB_OTG_HFNUM_FRNUM_Msk is 0xFFFF but max frame num is 0x3FFF */
    return ((frame & 0x3FFF) >> 3);
}

/**
 * dwc2_calc_frame_interval() - Calculates the correct frame Interval value for
 * the HFIR register according to PHY type and speed
 *
 * NOTE: The caller can modify the value of the HFIR register only after the
 * Port Enable bit of the Host Port Control and Status register (HPRT.EnaPort)
 * has been set
 */
uint32_t dwc2_calc_frame_interval(struct usbh_bus *bus)
{
    uint32_t usbcfg;
    uint32_t hprt0;
    int clock = 60; /* default value */

    usbcfg = USB_OTG_GLB->GUSBCFG;
    hprt0 = USB_OTG_HPRT;

    if (!(usbcfg & USB_OTG_GUSBCFG_PHYSEL) && (usbcfg & USB_OTG_GUSBCFG_ULPI_UTMI_SEL) &&
        !(usbcfg & USB_OTG_GUSBCFG_PHYIF16))
        clock = 60;
    if ((usbcfg & USB_OTG_GUSBCFG_PHYSEL) && g_dwc2_hcd[bus->hcd.hcd_id].hw_params.fs_phy_type ==
                                                 GHWCFG2_FS_PHY_TYPE_SHARED_ULPI)
        clock = 48;
    if (!(usbcfg & USB_OTG_GUSBCFG_PHYLPCS) && !(usbcfg & USB_OTG_GUSBCFG_PHYSEL) &&
        !(usbcfg & USB_OTG_GUSBCFG_ULPI_UTMI_SEL) && (usbcfg & USB_OTG_GUSBCFG_PHYIF16))
        clock = 30;
    if (!(usbcfg & USB_OTG_GUSBCFG_PHYLPCS) && !(usbcfg & USB_OTG_GUSBCFG_PHYSEL) &&
        !(usbcfg & USB_OTG_GUSBCFG_ULPI_UTMI_SEL) && !(usbcfg & USB_OTG_GUSBCFG_PHYIF16))
        clock = 60;
    if ((usbcfg & USB_OTG_GUSBCFG_PHYLPCS) && !(usbcfg & USB_OTG_GUSBCFG_PHYSEL) &&
        !(usbcfg & USB_OTG_GUSBCFG_ULPI_UTMI_SEL) && (usbcfg & USB_OTG_GUSBCFG_PHYIF16))
        clock = 48;
    if ((usbcfg & USB_OTG_GUSBCFG_PHYSEL) && !(usbcfg & USB_OTG_GUSBCFG_PHYIF16) &&
        g_dwc2_hcd[bus->hcd.hcd_id].hw_params.fs_phy_type == GHWCFG2_FS_PHY_TYPE_SHARED_UTMI)
        clock = 48;
    if ((usbcfg & USB_OTG_GUSBCFG_PHYSEL) &&
        g_dwc2_hcd[bus->hcd.hcd_id].hw_params.fs_phy_type == GHWCFG2_FS_PHY_TYPE_DEDICATED)
        clock = 48;

    if ((hprt0 & USB_OTG_HPRT_PSPD) >> USB_OTG_HPRT_PSPD_Pos == HPRT0_PRTSPD_HIGH_SPEED)
        /* High speed case */
        return 125 * clock - 1;

    /* FS/LS case */
    return 1000 * clock - 1;
}

static int dwc2_chan_alloc(struct usbh_bus *bus)
{
    size_t flags;
    int chidx;

    flags = usb_osal_enter_critical_section();
    for (chidx = 0; chidx < g_dwc2_hcd[bus->hcd.hcd_id].hw_params.host_channels; chidx++) {
        if (!g_dwc2_hcd[bus->hcd.hcd_id].chan_pool[chidx].inuse) {
            g_dwc2_hcd[bus->hcd.hcd_id].chan_pool[chidx].inuse = true;
            usb_osal_leave_critical_section(flags);

            g_dwc2_hcd[bus->hcd.hcd_id].chan_pool[chidx].do_ssplit = 0;
            g_dwc2_hcd[bus->hcd.hcd_id].chan_pool[chidx].do_csplit = 0;
            return chidx;
        }
    }
    usb_osal_leave_critical_section(flags);
    return -1;
}

static void dwc2_chan_free(struct dwc2_chan *chan)
{
    size_t flags;

    flags = usb_osal_enter_critical_section();
    if (chan->urb) {
        chan->urb->hcpriv = NULL;
        chan->urb = NULL;
    }
    chan->inuse = false;
    usb_osal_leave_critical_section(flags);
}

static uint16_t dwc2_calculate_packet_num(uint32_t input_size, uint8_t ep_addr, uint16_t ep_mps, uint32_t *output_size)
{
    uint16_t num_packets;

    num_packets = (uint16_t)((input_size + ep_mps - 1U) / ep_mps);

    if (num_packets > 0x3FF) {
        num_packets = 0x3FF; // pktcnt 10bits
    }

    if (input_size == 0) {
        num_packets = 1;
    }

    if (ep_addr & 0x80) {
        input_size = num_packets * ep_mps;
    } else {
        input_size = MIN(0x3FF * ep_mps, input_size);
    }

    *output_size = input_size;
    return num_packets;
}

static void dwc2_control_urb_init(struct usbh_bus *bus, uint8_t chidx, struct usbh_urb *urb, struct usb_setup_packet *setup, uint8_t *buffer, uint32_t buflen)
{
    struct dwc2_chan *chan;
    uint32_t datalen;
    uint8_t data_pid;

    chan = &g_dwc2_hcd[bus->hcd.hcd_id].chan_pool[chidx];

    /* split buflen with ep mps
     * IN 方向一律按单包下发: 这颗GD核的slave模式在一个通道操作里发完第一包后就停下,
     * 多包要由完成中断里续传(见 inchan handler) */
    if ((chan->ep0_state == DWC2_EP0_STATE_INDATA) ||
        (chan->do_ssplit && (chan->ep0_state == DWC2_EP0_STATE_OUTDATA))) {
        uint16_t mps = USB_GET_MAXPACKETSIZE(urb->ep->wMaxPacketSize);
        uint32_t packets_done;

        datalen = (buflen > mps) ? mps : buflen;

        /* 控制传输数据阶段首包固定 DATA1, 之后交替;
         * actual_length 里含8字节setup, 所以用 (actual_length-8)/mps 的奇偶判断 */
        packets_done = (urb->actual_length > 8U) ? ((urb->actual_length - 8U) / mps) : 0U;
        data_pid = (packets_done & 1U) ? HC_PID_DATA0 : HC_PID_DATA1;
    } else {
        datalen = buflen; // buflen = setup->wLength
        data_pid = HC_PID_DATA1;
    }

    if (chan->ep0_state == DWC2_EP0_STATE_SETUP) /* fill setup */
    {
        chan->num_packets = dwc2_calculate_packet_num(8, 0x00, USB_GET_MAXPACKETSIZE(urb->ep->wMaxPacketSize), &chan->xferlen);
        dwc2_chan_init(bus,
                       chidx,
                       urb->hport->dev_addr,
                       0x00,
                       USB_ENDPOINT_TYPE_CONTROL,
                       USB_GET_MAXPACKETSIZE(urb->ep->wMaxPacketSize),
                       1,
                       urb->hport->speed);
        dwc2_chan_transfer(bus, chidx, 0x00, (uint8_t *)setup, chan->xferlen, chan->num_packets, HC_PID_SETUP);
    } else if (chan->ep0_state == DWC2_EP0_STATE_INDATA) /* fill in data */
    {
        chan->num_packets = dwc2_calculate_packet_num(datalen, 0x80, USB_GET_MAXPACKETSIZE(urb->ep->wMaxPacketSize), &chan->xferlen);
        dwc2_chan_init(bus,
                       chidx,
                       urb->hport->dev_addr,
                       0x80,
                       USB_ENDPOINT_TYPE_CONTROL,
                       USB_GET_MAXPACKETSIZE(urb->ep->wMaxPacketSize),
                       1,
                       urb->hport->speed);
        dwc2_chan_transfer(bus, chidx, 0x80, buffer, chan->xferlen, chan->num_packets, data_pid);
    } else if (chan->ep0_state == DWC2_EP0_STATE_OUTDATA) /* fill out data */
    {
        chan->num_packets = dwc2_calculate_packet_num(datalen, 0x00, USB_GET_MAXPACKETSIZE(urb->ep->wMaxPacketSize), &chan->xferlen);
        dwc2_chan_init(bus,
                       chidx,
                       urb->hport->dev_addr,
                       0x00,
                       USB_ENDPOINT_TYPE_CONTROL,
                       USB_GET_MAXPACKETSIZE(urb->ep->wMaxPacketSize),
                       1,
                       urb->hport->speed);
        dwc2_chan_transfer(bus, chidx, 0x00, buffer, chan->xferlen, chan->num_packets, data_pid);
    } else if (chan->ep0_state == DWC2_EP0_STATE_INSTATUS) /* fill in status */
    {
        chan->num_packets = dwc2_calculate_packet_num(0, 0x80, USB_GET_MAXPACKETSIZE(urb->ep->wMaxPacketSize), &chan->xferlen);
        dwc2_chan_init(bus,
                       chidx,
                       urb->hport->dev_addr,
                       0x80,
                       USB_ENDPOINT_TYPE_CONTROL,
                       USB_GET_MAXPACKETSIZE(urb->ep->wMaxPacketSize),
                       1,
                       urb->hport->speed);
        dwc2_chan_transfer(bus, chidx, 0x80, NULL, chan->xferlen, chan->num_packets, HC_PID_DATA1);
    } else if (chan->ep0_state == DWC2_EP0_STATE_OUTSTATUS) /* fill out status */
    {
        chan->num_packets = dwc2_calculate_packet_num(0, 0x00, USB_GET_MAXPACKETSIZE(urb->ep->wMaxPacketSize), &chan->xferlen);
        dwc2_chan_init(bus,
                       chidx,
                       urb->hport->dev_addr,
                       0x00,
                       USB_ENDPOINT_TYPE_CONTROL,
                       USB_GET_MAXPACKETSIZE(urb->ep->wMaxPacketSize),
                       1,
                       urb->hport->speed);
        dwc2_chan_transfer(bus, chidx, 0x00, NULL, chan->xferlen, chan->num_packets, HC_PID_DATA1);
    }
}

static void dwc2_bulk_intr_urb_init(struct usbh_bus *bus, uint8_t chidx, struct usbh_urb *urb, uint8_t *buffer, uint32_t buflen)
{
    struct dwc2_chan *chan;
    uint32_t datalen;
    uint8_t data_pid;
    uint16_t mps = USB_GET_MAXPACKETSIZE(urb->ep->wMaxPacketSize);

    chan = &g_dwc2_hcd[bus->hcd.hcd_id].chan_pool[chidx];

    if ((urb->ep->bEndpointAddress & 0x80U) && (USB_GET_ENDPOINT_TYPE(urb->ep->bmAttributes) == USB_ENDPOINT_TYPE_BULK)) {
        /* 批量IN: 一次只下一个包, 由完成中断续传(同控制IN的原因)
         *
         * DATA toggle 必须跨 urb 连续: urb->data_toggle 里存的是"下一个期望的
         * PID", 完成中断里从 HCTSIZ.DPID 取(这颗核完成后会把 DPID 自动翻到
         * 下一个)。原来这里用 (actual_length/mps) 现算, 每个新 urb 都从 DATA0
         * 重新开始, 与设备侧已经翻到 DATA1 的 toggle 对不上, 内核报 DTERR 并
         * 停掉通道 —— 表现就是"发完 AT 收到第一包后, 再也收不到数据"。 */
        datalen = (buflen > mps) ? mps : buflen;
        data_pid = (urb->data_toggle == 0U) ? HC_PID_DATA0 : HC_PID_DATA1;
    } else if (chan->do_ssplit) {
        datalen = (buflen > mps) ? mps : buflen;
        data_pid = (urb->data_toggle == 0) ? HC_PID_DATA0 : HC_PID_DATA1;
    } else {
        /* 批量/中断 OUT 也一次只推一个包: TxFIFO 只有 320 字节, 整笔推(比如 1KB)
         * 会在 FIFO 边界卡住 —— 通道等数据等不到, urb 永不完成, 上层调用直接死等 */
        if ((USB_GET_ENDPOINT_TYPE(urb->ep->bmAttributes) == USB_ENDPOINT_TYPE_BULK) &&
            ((urb->ep->bEndpointAddress & 0x80U) == 0U)) {
            datalen = (buflen > mps) ? mps : buflen;
        } else {
            datalen = buflen;
        }
        data_pid = (urb->data_toggle == 0) ? HC_PID_DATA0 : HC_PID_DATA1;
    }

    chan->num_packets = dwc2_calculate_packet_num(datalen, urb->ep->bEndpointAddress, mps, &chan->xferlen);
    dwc2_chan_init(bus,
                   chidx,
                   urb->hport->dev_addr,
                   urb->ep->bEndpointAddress,
                   USB_GET_ENDPOINT_TYPE(urb->ep->bmAttributes),
                   mps,
                   USB_GET_MULT(urb->ep->wMaxPacketSize) + 1,
                   urb->hport->speed);
    dwc2_chan_transfer(bus, chidx, urb->ep->bEndpointAddress, buffer, chan->xferlen, chan->num_packets, data_pid);
}

#if 0
static void dwc2_iso_urb_init(struct usbh_bus *bus, uint8_t chidx, struct usbh_urb *urb, struct usbh_iso_frame_packet *iso_packet)
{
    struct dwc2_chan *chan;

    chan = &g_dwc2_hcd[bus->hcd.hcd_id].chan_pool[chidx];

    chan->num_packets = dwc2_calculate_packet_num(iso_packet->transfer_buffer_length, urb->ep->bEndpointAddress, USB_GET_MAXPACKETSIZE(urb->ep->wMaxPacketSize), &chan->xferlen);
    dwc2_chan_init(bus, chidx, urb->hport->dev_addr, urb->ep->bEndpointAddress, USB_ENDPOINT_TYPE_ISOCHRONOUS, USB_GET_MAXPACKETSIZE(urb->ep->wMaxPacketSize), urb->hport->speed);
    dwc2_chan_transfer(bus, chidx, urb->ep->bEndpointAddress, iso_packet->transfer_buffer, chan->xferlen, chan->num_packets, HC_PID_DATA0);
}
#endif

extern void usb_hc_low_level_init(struct usbh_bus *bus);
extern void usb_hc_low_level_deinit(struct usbh_bus *bus);

int usb_hc_init(struct usbh_bus *bus)
{
    int ret;

    memset(&g_dwc2_hcd[bus->hcd.hcd_id], 0, sizeof(struct dwc2_hcd));

    usb_hc_low_level_init(bus);

    USB_LOG_INFO("========== dwc2 hcd params ==========\r\n");
    USB_LOG_INFO("CID:%08x\r\n", (unsigned int)USB_OTG_GLB->CID);
    USB_LOG_INFO("GSNPSID:%08x\r\n", (unsigned int)USB_OTG_GLB->GSNPSID);
    USB_LOG_INFO("GHWCFG1:%08x\r\n", (unsigned int)USB_OTG_GLB->GHWCFG1);
    USB_LOG_INFO("GHWCFG2:%08x\r\n", (unsigned int)USB_OTG_GLB->GHWCFG2);
    USB_LOG_INFO("GHWCFG3:%08x\r\n", (unsigned int)USB_OTG_GLB->GHWCFG3);
    USB_LOG_INFO("GHWCFG4:%08x\r\n", (unsigned int)USB_OTG_GLB->GHWCFG4);

    dwc2_get_hwparams(bus->hcd.reg_base, &g_dwc2_hcd[bus->hcd.hcd_id].hw_params);
    dwc2_get_user_params(bus->hcd.reg_base, &g_dwc2_hcd[bus->hcd.hcd_id].user_params);

    if (g_dwc2_hcd[bus->hcd.hcd_id].user_params.phy_utmi_width == 0) {
        g_dwc2_hcd[bus->hcd.hcd_id].user_params.phy_utmi_width = 8;
    }
    if (g_dwc2_hcd[bus->hcd.hcd_id].user_params.total_fifo_size == 0) {
        g_dwc2_hcd[bus->hcd.hcd_id].user_params.total_fifo_size = g_dwc2_hcd[bus->hcd.hcd_id].hw_params.total_fifo_size;
    }

    for (uint8_t chidx = 0; chidx < g_dwc2_hcd[bus->hcd.hcd_id].hw_params.host_channels; chidx++) {
        g_dwc2_hcd[bus->hcd.hcd_id].chan_pool[chidx].waitsem = usb_osal_sem_create(0);
        USB_ASSERT(g_dwc2_hcd[bus->hcd.hcd_id].chan_pool[chidx].waitsem != NULL);
    }

    USB_LOG_INFO("dwc2 has %d channels and dfifo depth(32-bit words) is %d\r\n",
                 g_dwc2_hcd[bus->hcd.hcd_id].hw_params.host_channels,
                 g_dwc2_hcd[bus->hcd.hcd_id].user_params.total_fifo_size);

    USB_ASSERT_MSG(g_dwc2_hcd[bus->hcd.hcd_id].hw_params.arch == GHWCFG2_INT_DMA_ARCH, "This dwc2 version does not support dma mode, so stop working");
    USB_ASSERT_MSG((g_dwc2_hcd[bus->hcd.hcd_id].user_params.host_rx_fifo_size +
                    g_dwc2_hcd[bus->hcd.hcd_id].user_params.host_nperio_tx_fifo_size +
                    g_dwc2_hcd[bus->hcd.hcd_id].user_params.host_perio_tx_fifo_size) <=
                       g_dwc2_hcd[bus->hcd.hcd_id].user_params.total_fifo_size,
                   "Your fifo config is overflow, please check");

    USB_OTG_GLB->GAHBCFG &= ~USB_OTG_GAHBCFG_GINT;

    /* This is vendor register */
    USB_OTG_GLB->GCCFG = g_dwc2_hcd[bus->hcd.hcd_id].user_params.host_gccfg;

    if (g_dwc2_hcd[bus->hcd.hcd_id].user_params.phy_type != DWC2_PHY_TYPE_PARAM_FS) {
        USB_ASSERT_MSG(g_dwc2_hcd[bus->hcd.hcd_id].hw_params.hs_phy_type != 0, "This dwc2 version does not support hs, so stop working");
    }

    ret = dwc2_core_init(bus);

    /* Force Host Mode*/
    dwc2_set_mode(bus, USB_OTG_MODE_HOST);

#ifdef CONFIG_USB_DWC2_GD
    /* GD32: 内核软复位会清掉 vendor 寄存器(PHY上电/内嵌PHY选择), 必须在复位之后重写 */
    extern void usb_gd_host_phy_fixup(void);
    usb_gd_host_phy_fixup();
#endif

    USB_ASSERT_MSG((USB_OTG_GLB->GRXFSIZ & 0xffff) >= g_dwc2_hcd[bus->hcd.hcd_id].user_params.host_rx_fifo_size,
                   "host_rx_fifo_size cannot be larger than power_on_value %u", (unsigned int)(USB_OTG_GLB->GRXFSIZ & 0xffff));
    USB_ASSERT_MSG(((USB_OTG_GLB->DIEPTXF0_HNPTXFSIZ >> 16) & 0xffff) >= g_dwc2_hcd[bus->hcd.hcd_id].user_params.host_nperio_tx_fifo_size,
                   "host_nperio_tx_fifo_size cannot be larger than power_on_value %u", (unsigned int)((USB_OTG_GLB->DIEPTXF0_HNPTXFSIZ >> 16) & 0xffff));
    USB_ASSERT_MSG(((USB_OTG_GLB->HPTXFSIZ >> 16) & 0xffff) >= g_dwc2_hcd[bus->hcd.hcd_id].user_params.host_perio_tx_fifo_size,
                   "host_perio_tx_fifo_size cannot be larger than power_on_value %u", (unsigned int)((USB_OTG_GLB->HPTXFSIZ >> 16) & 0xffff));

    /* B-peripheral session valid override enable */
    USB_OTG_GLB->GOTGCTL &= ~USB_OTG_GOTGCTL_BVALOEN;
    USB_OTG_GLB->GOTGCTL &= ~USB_OTG_GOTGCTL_BVALOVAL;

    USB_OTG_GLB->GUSBCFG |= USB_OTG_GUSBCFG_TOCAL;

    /* Restart the Phy Clock */
    USB_OTG_PCGCCTL = 0U;

    /* Set default Max speed support */
    USB_OTG_HOST->HCFG &= ~USB_OTG_HCFG_FSLSS;

    USB_OTG_HOST->HCFG &= ~USB_OTG_HCFG_FSLSPCS;
    if (g_dwc2_hcd[bus->hcd.hcd_id].user_params.phy_type == DWC2_PHY_TYPE_PARAM_FS) {
        bus->hcd.roothub.speed = USB_SPEED_FULL;
        USB_OTG_HOST->HCFG |= USB_OTG_HCFG_FSLSPCLKSEL_48_MHZ;
    } else {
        bus->hcd.roothub.speed = USB_SPEED_HIGH;
        USB_OTG_HOST->HCFG |= USB_OTG_HCFG_FSLSPCLKSEL_30_60_MHZ;
    }

    if (g_dwc2_hcd[bus->hcd.hcd_id].hw_params.snpsid > 0x4F54292AU) {
        USB_OTG_HOST->HFIR |= USB_OTG_HFIR_RELOAD_CTRL;
    }

    /* Clear all pending HC Interrupts */
    for (uint8_t i = 0U; i < g_dwc2_hcd[bus->hcd.hcd_id].hw_params.host_channels; i++) {
        USB_OTG_HC(i)->HCINT = 0xFFFFFFFFU;
        USB_OTG_HC(i)->HCINTMSK = 0U;
    }

    /* Disable all interrupts. */
    USB_OTG_GLB->GINTMSK = 0U;

    /* Clear any pending interrupts */
    USB_OTG_GLB->GINTSTS = 0xFFFFFFFFU;

    /* set FIFO size */
    USB_OTG_GLB->GRXFSIZ = g_dwc2_hcd[bus->hcd.hcd_id].user_params.host_rx_fifo_size;
    USB_OTG_GLB->DIEPTXF0_HNPTXFSIZ = (uint32_t)(((g_dwc2_hcd[bus->hcd.hcd_id].user_params.host_nperio_tx_fifo_size << 16) & USB_OTG_NPTXFD) |
                                                 g_dwc2_hcd[bus->hcd.hcd_id].user_params.host_rx_fifo_size);
    USB_OTG_GLB->HPTXFSIZ = (uint32_t)(((g_dwc2_hcd[bus->hcd.hcd_id].user_params.host_perio_tx_fifo_size << 16) & USB_OTG_HPTXFSIZ_PTXFD) |
                                       (g_dwc2_hcd[bus->hcd.hcd_id].user_params.host_rx_fifo_size + g_dwc2_hcd[bus->hcd.hcd_id].user_params.host_nperio_tx_fifo_size));

    ret = dwc2_flush_txfifo(bus, 0x10U);
    ret = dwc2_flush_rxfifo(bus);

    /* GD32F4: 无内部 DMA, 保持 slave 模式(GAHBCFG 只实现 GINT 位) */

    /* Enable interrupts matching to the Host mode ONLY.
     * RXFLVL 必须打开: slave 模式下 IN 数据全靠它搬进内存 */
    USB_OTG_GLB->GINTMSK |= (USB_OTG_GINTMSK_PRTIM | USB_OTG_GINTMSK_HCIM |
                             USB_OTG_GINTMSK_RXFLVLM |
                             USB_OTG_GINTSTS_DISCINT);

    dwc2_drivebus(bus, 1);
    usb_osal_msleep(200);

    USB_OTG_GLB->GAHBCFG |= USB_OTG_GAHBCFG_GINT;

    return ret;
}

int usb_hc_deinit(struct usbh_bus *bus)
{
    USB_OTG_GLB->GAHBCFG &= ~USB_OTG_GAHBCFG_GINT;

    dwc2_flush_txfifo(bus, 0x10U);
    dwc2_flush_rxfifo(bus);

    /* Flush out any leftover queued requests. */
    for (uint8_t chidx = 0; chidx < g_dwc2_hcd[bus->hcd.hcd_id].hw_params.host_channels; chidx++) {
        dwc2_halt(bus, chidx);
    }

    /* Disable all interrupts. */
    USB_OTG_GLB->GINTMSK = 0U;

    /* Clear any pending Host interrupts */
    USB_OTG_HOST->HAINT = 0xFFFFFFFFU;
    USB_OTG_GLB->GINTSTS = 0xFFFFFFFFU;

    dwc2_drivebus(bus, 0);
    usb_osal_msleep(200);

    for (uint8_t chidx = 0; chidx < g_dwc2_hcd[bus->hcd.hcd_id].hw_params.host_channels; chidx++) {
        usb_osal_sem_delete(g_dwc2_hcd[bus->hcd.hcd_id].chan_pool[chidx].waitsem);
    }

    usb_hc_low_level_deinit(bus);
    return 0;
}

uint16_t usbh_get_frame_number(struct usbh_bus *bus)
{
    return (USB_OTG_HOST->HFNUM & USB_OTG_HFNUM_FRNUM);
}

int usbh_roothub_control(struct usbh_bus *bus, struct usb_setup_packet *setup, uint8_t *buf)
{
    __IO uint32_t hprt0;
    uint8_t nports;
    uint8_t port;
    uint32_t status;

    nports = CONFIG_USBHOST_MAX_RHPORTS;
    port = setup->wIndex;
    if (setup->bmRequestType & USB_REQUEST_RECIPIENT_DEVICE) {
        switch (setup->bRequest) {
            case HUB_REQUEST_CLEAR_FEATURE:
                switch (setup->wValue) {
                    case HUB_FEATURE_HUB_C_LOCALPOWER:
                        break;
                    case HUB_FEATURE_HUB_C_OVERCURRENT:
                        break;
                    default:
                        return -USB_ERR_NOTSUPP;
                }
                break;
            case HUB_REQUEST_SET_FEATURE:
                switch (setup->wValue) {
                    case HUB_FEATURE_HUB_C_LOCALPOWER:
                        break;
                    case HUB_FEATURE_HUB_C_OVERCURRENT:
                        break;
                    default:
                        return -USB_ERR_NOTSUPP;
                }
                break;
            case HUB_REQUEST_GET_DESCRIPTOR:
                break;
            case HUB_REQUEST_GET_STATUS:
                memset(buf, 0, 4);
                break;
            default:
                break;
        }
    } else if (setup->bmRequestType & USB_REQUEST_RECIPIENT_OTHER) {
        switch (setup->bRequest) {
            case HUB_REQUEST_CLEAR_FEATURE:
                if (!port || port > nports) {
                    return -USB_ERR_INVAL;
                }

                switch (setup->wValue) {
                    case HUB_PORT_FEATURE_ENABLE:
                        USB_OTG_HPRT &= ~USB_OTG_HPRT_PENA;
                        break;
                    case HUB_PORT_FEATURE_SUSPEND:
                    case HUB_PORT_FEATURE_C_SUSPEND:
                        break;
                    case HUB_PORT_FEATURE_POWER:
                        dwc2_drivebus(bus, 0);
                        break;
                    case HUB_PORT_FEATURE_C_CONNECTION:
                        g_dwc2_hcd[bus->hcd.hcd_id].port_csc = 0;
                        break;
                    case HUB_PORT_FEATURE_C_ENABLE:
                        g_dwc2_hcd[bus->hcd.hcd_id].port_pec = 0;
                        break;
                    case HUB_PORT_FEATURE_C_OVER_CURREN:
                        g_dwc2_hcd[bus->hcd.hcd_id].port_occ = 0;
                        break;
                    case HUB_PORT_FEATURE_C_RESET:
                        break;
                    default:
                        return -USB_ERR_NOTSUPP;
                }
                break;
            case HUB_REQUEST_SET_FEATURE:
                if (!port || port > nports) {
                    return -USB_ERR_INVAL;
                }

                switch (setup->wValue) {
                    case HUB_PORT_FEATURE_SUSPEND:
                        break;
                    case HUB_PORT_FEATURE_POWER:
                        dwc2_drivebus(bus, 1);
                        break;
                    case HUB_PORT_FEATURE_RESET:
                        return usbh_reset_port(bus, port);

                    default:
                        return -USB_ERR_NOTSUPP;
                }
                break;
            case HUB_REQUEST_GET_STATUS:
                if (!port || port > nports) {
                    return -USB_ERR_INVAL;
                }
                hprt0 = USB_OTG_HPRT;

                status = 0;
                if (g_dwc2_hcd[bus->hcd.hcd_id].port_csc) {
                    status |= (1 << HUB_PORT_FEATURE_C_CONNECTION);
                }
                if (g_dwc2_hcd[bus->hcd.hcd_id].port_pec) {
                    status |= (1 << HUB_PORT_FEATURE_C_ENABLE);
                }
                if (g_dwc2_hcd[bus->hcd.hcd_id].port_occ) {
                    status |= (1 << HUB_PORT_FEATURE_C_OVER_CURREN);
                }

                if (hprt0 & USB_OTG_HPRT_PCSTS) {
                    status |= (1 << HUB_PORT_FEATURE_CONNECTION);
                }
                if (hprt0 & USB_OTG_HPRT_PENA) {
                    status |= (1 << HUB_PORT_FEATURE_ENABLE);
                    if (usbh_get_port_speed(bus, port) == USB_SPEED_LOW) {
                        status |= (1 << HUB_PORT_FEATURE_LOWSPEED);
                    } else if (usbh_get_port_speed(bus, port) == USB_SPEED_HIGH) {
                        status |= (1 << HUB_PORT_FEATURE_HIGHSPEED);
                    }
                }
                if (hprt0 & USB_OTG_HPRT_POCA) {
                    status |= (1 << HUB_PORT_FEATURE_OVERCURRENT);
                }
                if (hprt0 & USB_OTG_HPRT_PRST) {
                    status |= (1 << HUB_PORT_FEATURE_RESET);
                }
                if (hprt0 & USB_OTG_HPRT_PPWR) {
                    status |= (1 << HUB_PORT_FEATURE_POWER);
                }

                memcpy(buf, &status, 4);
                break;
            default:
                break;
        }
    }
    return 0;
}

int usbh_submit_urb(struct usbh_urb *urb)
{
    struct dwc2_chan *chan;
    struct usbh_bus *bus;
    size_t flags;
    int ret = 0;
    int chidx;

    if (!urb || !urb->hport || !urb->ep || !urb->hport->bus) {
        return -USB_ERR_INVAL;
    }

    /* dma addr must be aligned 4 bytes */
    USB_ASSERT_MSG(!((uintptr_t)urb->setup % 4) && !((uintptr_t)urb->transfer_buffer % 4),
                   "urb->setup or urb->transfer_buffer is not aligned 4 bytes");

#ifdef CONFIG_USB_DCACHE_ENABLE
    USB_ASSERT_MSG(!((uintptr_t)urb->setup % CONFIG_USB_ALIGN_SIZE) &&
                       !((uintptr_t)urb->transfer_buffer % CONFIG_USB_ALIGN_SIZE),
                   "urb->setup or urb->transfer_buffer is not aligned %d", CONFIG_USB_ALIGN_SIZE);
#endif
    bus = urb->hport->bus;

    if (!(USB_OTG_HPRT & USB_OTG_HPRT_PCSTS) || !urb->hport->connected) {
        return -USB_ERR_NOTCONN;
    }

    if (urb->errorcode == -USB_ERR_BUSY) {
        return -USB_ERR_BUSY;
    }

    /* 全速 bulk 端点的 wMaxPacketSize 规范上限是 64 字节。部分 4G 模块(ML307R 就是)
     * 照抄高速描述符报 512, 而本核非周期/周期 TX FIFO 的 power-on 深度只有 320/256 字节,
     * 512 会让下面的 FIFO 检查直接判 -USB_ERR_RANGE, 所有 OUT 传输(含 DHCP 报文)
     * 都发不出去。这里按规范把全速 bulk 端点钳到 64。 */
    if ((urb->hport->speed == USB_SPEED_FULL) &&
        (USB_GET_ENDPOINT_TYPE(urb->ep->bmAttributes) == USB_ENDPOINT_TYPE_BULK) &&
        (USB_GET_MAXPACKETSIZE(urb->ep->wMaxPacketSize) > 64U)) {
        urb->ep->wMaxPacketSize = 64U;
    }

    if (urb->ep->bEndpointAddress & 0x80) {
        /* Check if pipe rx fifo is overflow */
        if (USB_GET_MAXPACKETSIZE(urb->ep->wMaxPacketSize) > (g_dwc2_hcd[bus->hcd.hcd_id].user_params.host_rx_fifo_size * 4)) {
            return -USB_ERR_RANGE;
        }
    } else {
        /* Check if intr and iso pipe tx fifo is overflow */
        if (((USB_GET_ENDPOINT_TYPE(urb->ep->bmAttributes) == USB_ENDPOINT_TYPE_ISOCHRONOUS) ||
             (USB_GET_ENDPOINT_TYPE(urb->ep->bmAttributes) == USB_ENDPOINT_TYPE_INTERRUPT)) &&
            USB_GET_MAXPACKETSIZE(urb->ep->wMaxPacketSize) > (g_dwc2_hcd[bus->hcd.hcd_id].user_params.host_perio_tx_fifo_size * 4)) {
            return -USB_ERR_RANGE;
        } else {
            /* Check if control and bulk pipe tx fifo is overflow */
            if (USB_GET_MAXPACKETSIZE(urb->ep->wMaxPacketSize) > (g_dwc2_hcd[bus->hcd.hcd_id].user_params.host_nperio_tx_fifo_size * 4)) {
                return -USB_ERR_RANGE;
            }
        }
    }

    /* 这颗核只有 1 个可用通道, 通道被占时等一下(占用方最长只占
     * DWC2_NAK_SLICE_FRAMES 帧就会让出来), 不要直接返回错误 */
    {
        struct dwc2_hcd *hcd = &g_dwc2_hcd[bus->hcd.hcd_id];
        bool is_in = (urb->ep->bEndpointAddress & 0x80U) != 0U;

        /* 分时补充: 已经有 OUT 在排队时, 新的 IN 提交先让出 2ms。
         * 模块持续上行数据时, 接收线程(高优先级)的 IN 一完成就立刻重提, OUT 永远抢不到通道,
         * 等 200ms 后报 -USB_ERR_NOMEM, 整帧丢失(日志里每 20s 一条 ret=-1)。
         * OUT 可能来自另一个线程, 等待标志用完必须清零, 否则 IN 会被一直压着。 */
        if (is_in && (hcd->out_waiting != 0U)) {
            usb_osal_msleep(2);
        }

        for (int wait = 0;; wait++) {
            chidx = dwc2_chan_alloc(bus);
            if (chidx >= 0) {
                if (!is_in && ((uint32_t)wait > g_dwc2_out_wait_max)) {
                    g_dwc2_out_wait_max = (uint32_t)wait;    /* 诊断: 这次发送等了约 wait 毫秒才拿到通道 */
                }
                break;
            }
            if (wait >= 200) {
                if (!is_in) {
                    struct dwc2_chan *hc0 = &hcd->chan_pool[0];
                    hcd->out_waiting = 0;
                    dwc2_dbg("[dwc2] OUT no channel: ep=0x%02X holder_ep=0x%02X holder_inuse=%u holder_nak=%u nak_wait=%u nchan=%u\r\n",
                           (unsigned)urb->ep->bEndpointAddress,
                           (hc0->urb != NULL) ? (unsigned)hc0->urb->ep->bEndpointAddress : 0xFFU,
                           (unsigned)hc0->inuse, (unsigned)hc0->nak_retry, (unsigned)hc0->nak_wait,
                           (unsigned)hcd->hw_params.host_channels);
                }
                return -USB_ERR_NOMEM;
            }
            if (!is_in) {
                hcd->out_waiting = 1;
            }
            usb_osal_msleep(1);
        }
        if (!is_in) {
            hcd->out_waiting = 0;
        }
    }

    flags = usb_osal_enter_critical_section();

    chan = &g_dwc2_hcd[bus->hcd.hcd_id].chan_pool[chidx];
    chan->chidx = chidx;
    chan->urb = urb;
    chan->do_ssplit = 0;

    if (urb->hport->speed != USB_SPEED_HIGH &&
        usbh_get_port_speed(bus, 0) == USB_SPEED_HIGH) {
        chan->do_ssplit = 1;
        chan->do_csplit = 0;
        chan->hub_port = urb->hport->port;
        chan->hub_addr = urb->hport->parent->hub_addr;
    }

    urb->hcpriv = chan;
    urb->errorcode = -USB_ERR_BUSY;
    urb->actual_length = 0;

    usb_osal_leave_critical_section(flags);

    if (urb->setup) {
        usb_dcache_clean((uintptr_t)urb->setup, USB_ALIGN_UP(sizeof(struct usb_setup_packet), CONFIG_USB_ALIGN_SIZE));
    }

    if (urb->transfer_buffer) {
        if ((urb->setup && urb->setup->bmRequestType & 0x80) || (urb->ep->bEndpointAddress & 0x80)) {
            usb_dcache_invalidate((uintptr_t)urb->transfer_buffer, USB_ALIGN_UP(urb->transfer_buffer_length, CONFIG_USB_ALIGN_SIZE));
        } else {
            usb_dcache_clean((uintptr_t)urb->transfer_buffer, USB_ALIGN_UP(urb->transfer_buffer_length, CONFIG_USB_ALIGN_SIZE));
        }
    }

    switch (USB_GET_ENDPOINT_TYPE(urb->ep->bmAttributes)) {
        case USB_ENDPOINT_TYPE_CONTROL:
            chan->ep0_state = DWC2_EP0_STATE_SETUP;
            dwc2_control_urb_init(bus, chidx, urb, urb->setup, urb->transfer_buffer, urb->transfer_buffer_length);
            break;
        case USB_ENDPOINT_TYPE_BULK:
        case USB_ENDPOINT_TYPE_INTERRUPT:
            dwc2_bulk_intr_urb_init(bus, chidx, urb, urb->transfer_buffer, urb->transfer_buffer_length);
            break;
        case USB_ENDPOINT_TYPE_ISOCHRONOUS:
            break;
        default:
            break;
    }

    if (urb->timeout > 0) {
        /* wait until timeout or sem give */
        ret = usb_osal_sem_take(chan->waitsem, urb->timeout);
        if (ret < 0) {
            goto errout_timeout;
        }
        urb->timeout = 0;
        ret = urb->errorcode;
        /* we can free chan when waitsem is done */
        dwc2_chan_free(chan);
    }
    return ret;
errout_timeout:
    urb->timeout = 0;

    dwc2_dbg("[dwc2] transfer timeout: EP%02X ch%u ep0_state=%u err=%d hcchar=%08X hctsiz=%08X nptxsts=%08X\r\n",
           (unsigned)urb->ep->bEndpointAddress, (unsigned)chan->chidx,
           (unsigned)chan->ep0_state, ret,
           (unsigned)USB_OTG_HC(chidx)->HCCHAR, (unsigned)USB_OTG_HC(chidx)->HCTSIZ,
           (unsigned)(*(volatile uint32_t *)((uint32_t)bus->hcd.reg_base + 0x02CU)));
    usbh_kill_urb(urb);
    return ret;
}

int usbh_kill_urb(struct usbh_urb *urb)
{
    struct dwc2_chan *chan;
    struct usbh_bus *bus;
    size_t flags;
    bool is_out;

    if (!urb || !urb->hcpriv || !urb->hport->bus) {
        return -USB_ERR_INVAL;
    }

    bus = urb->hport->bus;
    is_out = ((urb->ep->bEndpointAddress & 0x80U) == 0U);

    flags = usb_osal_enter_critical_section();

    chan = (struct dwc2_chan *)urb->hcpriv;
    if (!chan) {
        usb_osal_leave_critical_section(flags);
        return -USB_ERR_INVAL;
    }

    dwc2_halt(bus, chan->chidx);

    urb->errorcode = -USB_ERR_SHUTDOWN;
    usb_osal_leave_critical_section(flags);

    /* OUT 传输被中途取消: 已经推进非周期 TxFIFO、但内核还没取走的字节会残留在 FIFO 里,
     * 下一帧发送时会被内核当成首包内容发出去(整帧内容错位)。单通道下此刻不可能有别的 OUT
     * 在用 FIFO, 冲掉是安全的。 */
    if (is_out) {
        (void)dwc2_flush_txfifo(bus, 0x10U);
    }

    if (urb->timeout) {
        usb_osal_sem_give(chan->waitsem);
    } else {
        dwc2_chan_free(chan);
    }

    if (urb->complete) {
        urb->complete(urb->arg, urb->errorcode);
    }

    return 0;
}

static inline void dwc2_urb_waitup(struct usbh_urb *urb)
{
    struct dwc2_chan *chan;

    chan = (struct dwc2_chan *)urb->hcpriv;

    if (urb->timeout) {
        usb_osal_sem_give(chan->waitsem);
    } else {
        dwc2_chan_free(chan);
    }

    if (urb->complete) {
        if (urb->errorcode < 0) {
            urb->complete(urb->arg, urb->errorcode);
        } else {
            urb->complete(urb->arg, urb->actual_length);
        }
    }
}

/* 这颗 GD 核收到设备的 NAK 应答后, 会把通道直接停掉(CHENA=0)却不置 CHH,
 * 只留下 NAK 状态位(实测 HCINT=0x10)。原代码把 NAK 处理嵌在
 * "CHH|XFRC" 判断内部, 这种情形永远进不去, 于是 urb 一直死等到超时
 * (表现就是枚举第一步 GET_DESCRIPTOR 卡死)。
 *
 * 处理方式: 通道寄存器(HCTSIZ/HCCHAR/FIFO)里的传输上下文都还在, 重新使能
 * 通道就能从原位置续传。但重传节拍必须限制在"每帧一次" —— 若在中断里
 * 立刻重使能, 内核会马上再回 NAK, 变成十几万次/秒的中断风暴, 而且几十微秒
 * 就把"重试次数"耗光, 让串口读在模块应答前就报错。这里用 SOF 中断(1ms)
 * 来驱动重传, 等价于硬件自动重试。 */
/* OUT 方向 NAK 重传上限(按帧计, 约 20ms; 单通道下别占太久) */
#define DWC2_OUT_NAK_RETRY_MAX 20U

/* 单通道分时: 批量/中断 IN 连续 NAK 超过这么多帧(1ms/帧)就先把通道让出去。
 * 太小会频繁重装通道拖慢接收, 30ms 内一定能让出给写操作 */
#define DWC2_NAK_SLICE_FRAMES 30U

/* 通道错误状态位(用于打印诊断) */
#define DWC2_HCINT_ERR_MASK (USB_OTG_HCINT_AHBERR | USB_OTG_HCINT_STALL | USB_OTG_HCINT_TXERR | \
                             USB_OTG_HCINT_BBERR | USB_OTG_HCINT_DTERR | USB_OTG_HCINT_FRMOR)

static uint32_t s_dbg_err = 0;

static void dwc2_err_dump(struct usbh_bus *bus, const char *tag, uint32_t ch_num, uint32_t st)
{
    if (s_dbg_err >= 10U) {
        return;
    }
    s_dbg_err++;
    dwc2_dbg("[dwc2] %s ch%u err int=%08X char=%08X tsiz=%08X hprt=%08X\r\n",
           tag, (unsigned)ch_num, (unsigned)st,
           (unsigned)USB_OTG_HC(ch_num)->HCCHAR,
           (unsigned)USB_OTG_HC(ch_num)->HCTSIZ,
           (unsigned)USB_OTG_HPRT);
}

static bool dwc2_is_pure_nak(uint32_t st)
{
    return ((st & USB_OTG_HCINT_NAK) &&
            ((st & (USB_OTG_HCINT_CHH | USB_OTG_HCINT_XFRC | USB_OTG_HCINT_STALL)) == 0U));
}

static void dwc2_chan_restart(struct usbh_bus *bus, uint8_t ch_num)
{
    __IO uint32_t tmpreg;
    uint32_t hctsiz;
    uint8_t is_oddframe;
    struct dwc2_chan *chan = &g_dwc2_hcd[bus->hcd.hcd_id].chan_pool[ch_num];
    bool out_has_data = ((USB_OTG_HC(ch_num)->HCCHAR & USB_OTG_HCCHAR_EPDIR) == 0U) &&
                        (chan->xfer_buff != NULL) && (chan->xferlen > 0U);
    static uint32_t s_out_nak_log = 0U;

    /* OUT 方向带数据的包(SETUP/DATA): 通道被 NAK 停掉后, 内核不会再取走 TxFIFO 里原来的那份数据,
     * 只重新置 CHENA 会变成"通道开着但一直等数据", 没有任何中断, urb 只能等到超时(表现为第一帧
     * 大包之后所有发送全部 500ms 超时, 平台收不到数据)。
     * 这里按内核驱动(dwc2_hc_start_transfer)的做法: 保存 HCTSIZ -> 冲非周期 TxFIFO -> 重写 HCTSIZ
     * -> 使能通道 -> 把同一包数据重新推入。先冲 FIFO 保证不管内核是否已丢弃旧数据, 都只发一份。 */
    if (out_has_data) {
        if (s_out_nak_log < 5U) {
            s_out_nak_log++;
            dwc2_dbg("[dwc2] out nak restart ch%u retry=%u len=%u nptxsts=%08X\r\n",
                   (unsigned)ch_num, (unsigned)chan->nak_retry, (unsigned)chan->xferlen,
                   (unsigned)(*(volatile uint32_t *)((uint32_t)bus->hcd.reg_base + 0x02CU)));
        }
        hctsiz = USB_OTG_HC(ch_num)->HCTSIZ;
        (void)dwc2_flush_txfifo(bus, 0x10U);
        USB_OTG_HC(ch_num)->HCTSIZ = hctsiz;
    }

    /* 清掉残留状态位, 否则 NAK 位会让通道一直"有待处理事件" */
    USB_OTG_HC(ch_num)->HCINT = USB_OTG_HC(ch_num)->HCINT;

    /* 重传发生在之后的某一帧, ODDFRM 必须按当前帧号重算,
     * 用旧值重使能会被内核判成帧不匹配(偶发 FRMOR/走不下去) */
    is_oddframe = (((uint32_t)USB_OTG_HOST->HFNUM & 0x01U) != 0U) ? 0U : 1U;
    tmpreg = USB_OTG_HC(ch_num)->HCCHAR;
    tmpreg &= ~(USB_OTG_HCCHAR_ODDFRM | USB_OTG_HCCHAR_CHDIS);
    tmpreg |= ((uint32_t)is_oddframe << 29);
    tmpreg |= USB_OTG_HCCHAR_CHENA;
    USB_OTG_HC(ch_num)->HCCHAR = tmpreg;

    if (out_has_data) {
        (void)dwc2_push_tx_fifo(bus, chan->xfer_buff, chan->xferlen);
    }
}

/* 让出 1 次 NAK 重传机会, 等下一个 SOF(1ms) 再使能通道 */
static void dwc2_nak_wait_sof(struct usbh_bus *bus, struct dwc2_chan *chan)
{
    chan->nak_wait = true;
    USB_OTG_GLB->GINTMSK |= USB_OTG_GINTMSK_SOFM;
}

/* SOF 到了: 把等着的通道重新使能; 没有等待者了就关掉 SOF 中断 */
static void dwc2_sof_irq_handler(struct usbh_bus *bus)
{
    struct dwc2_hcd *hcd = &g_dwc2_hcd[bus->hcd.hcd_id];
    uint8_t ch_num;
    bool still_wait = false;


    for (ch_num = 0U; ch_num < hcd->hw_params.host_channels; ch_num++) {
        struct dwc2_chan *chan = &hcd->chan_pool[ch_num];

        if (!chan->nak_wait) {
            continue;
        }

        chan->nak_wait = false;

        if ((chan->urb != NULL) && (USB_OTG_HC(ch_num)->HCINTMSK != 0U) &&
            ((USB_OTG_HC(ch_num)->HCCHAR & USB_OTG_HCCHAR_CHENA) == 0U)) {
            dwc2_chan_restart(bus, ch_num);
            still_wait = true;
        }
    }

    if (!still_wait) {
        USB_OTG_GLB->GINTMSK &= ~USB_OTG_GINTMSK_SOFM;
    }
}

static void dwc2_inchan_irq_handler(struct usbh_bus *bus, uint8_t ch_num)
{
    uint32_t chan_intstatus;
    struct dwc2_chan *chan;
    struct usbh_urb *urb;

    chan_intstatus = USB_OTG_HC(ch_num)->HCINT;

    chan = &g_dwc2_hcd[bus->hcd.hcd_id].chan_pool[ch_num];
    urb = chan->urb;

    if (chan_intstatus & DWC2_HCINT_ERR_MASK) {
        dwc2_err_dump(bus, "in", ch_num, chan_intstatus);
    }

    /* 先清掉已取到的状态位: ACK 之类的残留位不清掉, 通道会停在半途
     * (实测 256字节 IN 传输只发出第一个64字节包, 之后再也不动) */
    USB_OTG_HC(ch_num)->HCINT = chan_intstatus;

    /* 纯 NAK(没有 CHH/XFRC): 设备说"现在没数据", 通道被内核停了。
     * 不在这里直接重使能(实测会变成十几万次/秒的中断风暴), 打标记交给
     * 下一个 SOF(1ms) 重传。
     *
     * 单通道硬件(见 usb_glue_gd.c)必须分时: 批量/中断 IN 连续 NAK 超过
     * DWC2_NAK_SLICE_FRAMES 帧就按"暂无数据"上报(-USB_ERR_NAK), 把通道让出来
     * 给写操作; 上层(usbh_serial)下次读时会重新提交。控制传输不受限制,
     * 由 urb 自身的超时兜底。 */
    if (dwc2_is_pure_nak(chan_intstatus)) {
        if (USB_OTG_HC(ch_num)->HCCHAR & USB_OTG_HCCHAR_CHENA) {
            /* 通道还开着, 内核会自己重试, 不用管 */
            return;
        }

        if ((urb != NULL) && (chan->nak_retry >= DWC2_NAK_SLICE_FRAMES) &&
            (USB_GET_ENDPOINT_TYPE(urb->ep->bmAttributes) != USB_ENDPOINT_TYPE_CONTROL)) {
            USB_OTG_HC(ch_num)->HCINTMSK = 0U;
            USB_OTG_HC(ch_num)->HCINT = 0xFFFFFFFFU;
            urb->errorcode = -USB_ERR_NAK;
            dwc2_urb_waitup(urb);
            return;
        }

        chan->nak_retry++;
        dwc2_nak_wait_sof(bus, chan);
        return;
    }

    if (chan_intstatus & (USB_OTG_HCINT_CHH | USB_OTG_HCINT_XFRC)) {
        /* 通道仍处于使能状态说明内核没有自动停(这个GD核常见), 主动停止,
         * 否则下次重装通道会写不进去 */
        if (USB_OTG_HC(ch_num)->HCCHAR & USB_OTG_HCCHAR_CHENA) {
            dwc2_halt(bus, ch_num);
        }

        if (chan_intstatus & USB_OTG_HCINT_XFRC) {
            uint32_t count = chan->xferlen - (USB_OTG_HC(ch_num)->HCTSIZ & USB_OTG_HCTSIZ_XFRSIZ); /* how many size has received */
            uint8_t data_toggle = ((USB_OTG_HC(ch_num)->HCTSIZ & USB_OTG_HCTSIZ_DPID) >> USB_OTG_HCTSIZ_DPID_Pos);

            if (USB_GET_ENDPOINT_TYPE(urb->ep->bmAttributes) == USB_ENDPOINT_TYPE_BULK) {
                dwc2_stat_pkt();                         /* 诊断: bulk IN 完成一个包 */
                g_dwc2_in_pkts++;
                g_dwc2_in_bytes += count;
            }

            urb->actual_length += count;
            urb->transfer_buffer_length -= count;

            if (data_toggle == HC_PID_DATA0) {
                urb->data_toggle = 0;
            } else {
                urb->data_toggle = 1;
            }

            if (chan->do_csplit) {
                chan->do_csplit = 0;
                dwc2_chan_enable_csplit(bus, ch_num, false);
            }

            if (USB_GET_ENDPOINT_TYPE(urb->ep->bmAttributes) == USB_ENDPOINT_TYPE_CONTROL) {
                if (chan->ep0_state == DWC2_EP0_STATE_INDATA) {
                    /* 多包 IN: 这颗GD核在一个通道操作里发完第一包就停了,
                     * 所以改成"一次一个包", 这里续传下一个包 */
                    if ((urb->transfer_buffer_length > 0U) && (count == USB_GET_MAXPACKETSIZE(urb->ep->wMaxPacketSize))) {
                        dwc2_control_urb_init(bus, ch_num, urb, urb->setup, urb->transfer_buffer + urb->actual_length - 8, urb->transfer_buffer_length);
                    } else {
                        chan->ep0_state = DWC2_EP0_STATE_OUTSTATUS;
                        dwc2_control_urb_init(bus, ch_num, urb, urb->setup, urb->transfer_buffer, urb->transfer_buffer_length);
                    }
                } else if (chan->ep0_state == DWC2_EP0_STATE_INSTATUS) {
                    chan->ep0_state = DWC2_EP0_STATE_SETUP;
                    urb->errorcode = 0;
                    dwc2_urb_waitup(urb);
                }
            } else if (USB_GET_ENDPOINT_TYPE(urb->ep->bmAttributes) == USB_ENDPOINT_TYPE_ISOCHRONOUS) {
            } else {
                if ((USB_GET_ENDPOINT_TYPE(urb->ep->bmAttributes) == USB_ENDPOINT_TYPE_BULK) &&
                    (urb->transfer_buffer_length > 0U) && (count == USB_GET_MAXPACKETSIZE(urb->ep->wMaxPacketSize))) {
                    /* 批量IN: 同样一次一个包续传 */
                    dwc2_bulk_intr_urb_init(bus, ch_num, urb, urb->transfer_buffer + urb->actual_length, urb->transfer_buffer_length);
                } else {
                    usb_dcache_invalidate((uintptr_t)urb->transfer_buffer, USB_ALIGN_UP(urb->actual_length, CONFIG_USB_ALIGN_SIZE));
                    urb->errorcode = 0;
                    dwc2_urb_waitup(urb);
                }
            }
        } else if (chan_intstatus & USB_OTG_HCINT_AHBERR) {
            urb->errorcode = -USB_ERR_IO;
            dwc2_urb_waitup(urb);
        } else if (chan_intstatus & USB_OTG_HCINT_STALL) {
            urb->errorcode = -USB_ERR_STALL;
            dwc2_urb_waitup(urb);
        } else if (chan_intstatus & USB_OTG_HCINT_NAK) {
            if (chan->do_ssplit) {
                /* restart ssplit transfer */
                switch (USB_GET_ENDPOINT_TYPE(urb->ep->bmAttributes)) {
                    case USB_ENDPOINT_TYPE_CONTROL:
                        chan->do_csplit = 0;
                        dwc2_control_urb_init(bus, ch_num, urb, urb->setup, urb->transfer_buffer + urb->actual_length - 8, urb->transfer_buffer_length);
                        break;
                    case USB_ENDPOINT_TYPE_BULK:
                        chan->do_csplit = 0;
                        dwc2_bulk_intr_urb_init(bus, ch_num, urb, urb->transfer_buffer + urb->actual_length, urb->transfer_buffer_length);
                        break;
                    case USB_ENDPOINT_TYPE_INTERRUPT:
                        chan->do_csplit = 0;
                        dwc2_chan_enable_csplit(bus, ch_num, false);
                        urb->errorcode = -USB_ERR_NAK;
                        dwc2_urb_waitup(urb);
                        break;

                    default:
                        break;
                }
            } else {
                urb->errorcode = -USB_ERR_NAK;
                dwc2_urb_waitup(urb);
            }
        } else if (chan_intstatus & USB_OTG_HCINT_ACK) {
            if (chan->do_ssplit) {
                /* start csplit transfer */
                chan->do_csplit = 1;
                chan->ssplit_frame = dwc2_get_full_frame_num(bus);
                switch (USB_GET_ENDPOINT_TYPE(urb->ep->bmAttributes)) {
                    case USB_ENDPOINT_TYPE_CONTROL:
                        dwc2_control_urb_init(bus, ch_num, urb, urb->setup, urb->transfer_buffer + urb->actual_length - 8, urb->transfer_buffer_length);
                        break;
                    case USB_ENDPOINT_TYPE_BULK:
                    case USB_ENDPOINT_TYPE_INTERRUPT:
                        dwc2_bulk_intr_urb_init(bus, ch_num, urb, urb->transfer_buffer + urb->actual_length, urb->transfer_buffer_length);
                        break;

                    default:
                        break;
                }
            }
        } else if (chan_intstatus & USB_OTG_HCINT_NYET) {
            if (chan->do_ssplit) {
                /* restart csplit transfer */
                chan->do_csplit = 1;
                chan->ssplit_frame = dwc2_get_full_frame_num(bus);
                switch (USB_GET_ENDPOINT_TYPE(urb->ep->bmAttributes)) {
                    case USB_ENDPOINT_TYPE_CONTROL:
                        dwc2_control_urb_init(bus, ch_num, urb, urb->setup, urb->transfer_buffer + urb->actual_length - 8, urb->transfer_buffer_length);
                        break;
                    case USB_ENDPOINT_TYPE_BULK:
                    case USB_ENDPOINT_TYPE_INTERRUPT:
                        dwc2_bulk_intr_urb_init(bus, ch_num, urb, urb->transfer_buffer + urb->actual_length, urb->transfer_buffer_length);
                        break;

                    default:
                        break;
                }
            } else {
                urb->errorcode = -USB_ERR_NAK;
                dwc2_urb_waitup(urb);
            }
        } else if (chan_intstatus & USB_OTG_HCINT_TXERR) {
            urb->errorcode = -USB_ERR_IO;
            dwc2_urb_waitup(urb);
        } else if (chan_intstatus & USB_OTG_HCINT_BBERR) {
            urb->errorcode = -USB_ERR_BABBLE;
            dwc2_urb_waitup(urb);
        } else if (chan_intstatus & USB_OTG_HCINT_DTERR) {
            /* DATA toggle 不同步: 换一个 toggle 重试几次, 不要直接判死
             * (批量端点靠这个自动纠正, 否则一次错位后整个口就收不到数据) */
            if ((USB_GET_ENDPOINT_TYPE(urb->ep->bmAttributes) == USB_ENDPOINT_TYPE_BULK) &&
                (chan->nak_retry < 8U)) {
                chan->nak_retry++;
                urb->data_toggle ^= 1U;
                dwc2_bulk_intr_urb_init(bus, ch_num, urb, urb->transfer_buffer + urb->actual_length, urb->transfer_buffer_length);
            } else {
                urb->errorcode = -USB_ERR_DT;
                dwc2_urb_waitup(urb);
            }
        } else if (chan_intstatus & USB_OTG_HCINT_FRMOR) {
            urb->errorcode = -USB_ERR_IO;
            dwc2_urb_waitup(urb);
        }
    }
}

static void dwc2_outchan_irq_handler(struct usbh_bus *bus, uint8_t ch_num)
{
    uint32_t chan_intstatus;
    struct dwc2_chan *chan;
    struct usbh_urb *urb;

    chan_intstatus = USB_OTG_HC(ch_num)->HCINT;

    chan = &g_dwc2_hcd[bus->hcd.hcd_id].chan_pool[ch_num];
    urb = chan->urb;

    if (chan_intstatus & DWC2_HCINT_ERR_MASK) {
        dwc2_err_dump(bus, "out", ch_num, chan_intstatus);
    }

    /* 先清掉已取到的状态位: ACK 之类的残留位不清掉, 通道会停在半途
     * (实测 256字节 IN 传输只发出第一个64字节包, 之后再也不动) */
    USB_OTG_HC(ch_num)->HCINT = chan_intstatus;

    /* 纯 NAK(没有 CHH/XFRC): 通道被内核停掉了。同样按帧节拍重传。
     * 注意: 通道被停时 TX FIFO 里的数据可能被丢弃, 续传能否把数据补发出去
     * 取决于内核, 因此 OUT 方向只做有限次重传, 超时报错让上层重发。 */
    if (dwc2_is_pure_nak(chan_intstatus)) {
        if (USB_OTG_HC(ch_num)->HCCHAR & USB_OTG_HCCHAR_CHENA) {
            return;
        }
        if ((urb != NULL) && (USB_GET_ENDPOINT_TYPE(urb->ep->bmAttributes) == USB_ENDPOINT_TYPE_BULK)) {
            g_dwc2_out_nak++;                            /* 诊断: 模块暂时收不下, 这次重传要等到下一个 SOF */
        }
        if ((urb != NULL) && (chan->nak_retry < DWC2_OUT_NAK_RETRY_MAX)) {
            chan->nak_retry++;
            dwc2_nak_wait_sof(bus, chan);
            return;
        }
        if (urb != NULL) {
            USB_OTG_HC(ch_num)->HCINTMSK = 0U;
            USB_OTG_HC(ch_num)->HCINT = 0xFFFFFFFFU;
            urb->errorcode = -USB_ERR_NAK;
            dwc2_urb_waitup(urb);
        }
        return;
    }

    if (chan_intstatus & (USB_OTG_HCINT_CHH | USB_OTG_HCINT_XFRC)) {
        /* 通道仍处于使能状态说明内核没有自动停(这个GD核常见), 主动停止,
         * 否则下次重装通道会写不进去 */
        if (USB_OTG_HC(ch_num)->HCCHAR & USB_OTG_HCCHAR_CHENA) {
            dwc2_halt(bus, ch_num);
        }

        if (chan_intstatus & USB_OTG_HCINT_XFRC) {
            uint32_t count = USB_OTG_HC(ch_num)->HCTSIZ & USB_OTG_HCTSIZ_XFRSIZ;                                          /* last packet size */
            uint32_t has_used_packets = chan->num_packets - ((USB_OTG_HC(ch_num)->HCTSIZ & USB_OTG_HCTSIZ_PKTCNT) >> 19); /* how many packets have used */
            uint32_t olen = (has_used_packets - 1) * USB_GET_MAXPACKETSIZE(urb->ep->wMaxPacketSize) + count;              /* the same with urb->actual_length += chan->xferlen; */
            uint8_t data_toggle = ((USB_OTG_HC(ch_num)->HCTSIZ & USB_OTG_HCTSIZ_DPID) >> USB_OTG_HCTSIZ_DPID_Pos);

            if (USB_GET_ENDPOINT_TYPE(urb->ep->bmAttributes) == USB_ENDPOINT_TYPE_BULK) {
                dwc2_stat_pkt();                         /* 诊断: bulk OUT 完成一个包 */
                g_dwc2_out_pkts++;
                g_dwc2_out_bytes += olen;
            }

            urb->actual_length += olen;

            if (chan->ep0_state == DWC2_EP0_STATE_OUTDATA || urb->setup == NULL) {
                if (urb->transfer_buffer_length > olen) {
                    urb->transfer_buffer_length -= olen;
                } else {
                    urb->transfer_buffer_length = 0;
                }
            }

            if (data_toggle == HC_PID_DATA0) {
                urb->data_toggle = 0;
            } else {
                urb->data_toggle = 1;
            }

            if (chan->do_csplit) {
                chan->do_csplit = 0;
                dwc2_chan_enable_csplit(bus, ch_num, false);
            }

            if (USB_GET_ENDPOINT_TYPE(urb->ep->bmAttributes) == USB_ENDPOINT_TYPE_CONTROL) {
                if (chan->ep0_state == DWC2_EP0_STATE_SETUP) {
                    if (urb->setup->wLength) {
                        if (urb->setup->bmRequestType & 0x80) {
                            chan->ep0_state = DWC2_EP0_STATE_INDATA;
                        } else {
                            chan->ep0_state = DWC2_EP0_STATE_OUTDATA;
                        }
                    } else {
                        chan->ep0_state = DWC2_EP0_STATE_INSTATUS;
                    }
                    dwc2_control_urb_init(bus, ch_num, urb, urb->setup, urb->transfer_buffer, urb->transfer_buffer_length);
                } else if (chan->ep0_state == DWC2_EP0_STATE_OUTDATA) {
                    if (chan->do_ssplit && urb->transfer_buffer_length > 0) {
                        dwc2_control_urb_init(bus, ch_num, urb, urb->setup, urb->transfer_buffer + urb->actual_length - 8, urb->transfer_buffer_length);
                    } else {
                        chan->ep0_state = DWC2_EP0_STATE_INSTATUS;
                        dwc2_control_urb_init(bus, ch_num, urb, urb->setup, urb->transfer_buffer, urb->transfer_buffer_length);
                    }
                } else if (chan->ep0_state == DWC2_EP0_STATE_OUTSTATUS) {
                    usb_dcache_invalidate((uintptr_t)urb->transfer_buffer, USB_ALIGN_UP(urb->actual_length - 8, CONFIG_USB_ALIGN_SIZE));
                    chan->ep0_state = DWC2_EP0_STATE_SETUP;
                    urb->errorcode = 0;
                    dwc2_urb_waitup(urb);
                }
            } else if (USB_GET_ENDPOINT_TYPE(urb->ep->bmAttributes) == USB_ENDPOINT_TYPE_ISOCHRONOUS) {
            } else {
                if ((chan->do_ssplit && urb->transfer_buffer_length > 0) ||
                    ((USB_GET_ENDPOINT_TYPE(urb->ep->bmAttributes) == USB_ENDPOINT_TYPE_BULK) &&
                     (urb->transfer_buffer_length > 0U) &&
                     (olen == USB_GET_MAXPACKETSIZE(urb->ep->wMaxPacketSize)))) {
                    /* 批量 OUT: 满包说明后面还有数据, 继续发下一包 */
                    dwc2_bulk_intr_urb_init(bus, ch_num, urb, urb->transfer_buffer + urb->actual_length, urb->transfer_buffer_length);
                } else {
                    urb->errorcode = 0;
                    dwc2_urb_waitup(urb);
                }
            }
        } else if (chan_intstatus & USB_OTG_HCINT_AHBERR) {
            urb->errorcode = -USB_ERR_IO;
            dwc2_urb_waitup(urb);
        } else if (chan_intstatus & USB_OTG_HCINT_STALL) {
            urb->errorcode = -USB_ERR_STALL;
            dwc2_urb_waitup(urb);
        } else if (chan_intstatus & USB_OTG_HCINT_NAK) {
            if (chan->do_ssplit) {
                /* restart ssplit transfer */
                switch (USB_GET_ENDPOINT_TYPE(urb->ep->bmAttributes)) {
                    case USB_ENDPOINT_TYPE_CONTROL:
                        chan->do_csplit = 0;
                        dwc2_control_urb_init(bus, ch_num, urb, urb->setup, urb->transfer_buffer + urb->actual_length - 8, urb->transfer_buffer_length);
                        break;
                    case USB_ENDPOINT_TYPE_BULK:
                        chan->do_csplit = 0;
                        dwc2_bulk_intr_urb_init(bus, ch_num, urb, urb->transfer_buffer + urb->actual_length, urb->transfer_buffer_length);
                        break;
                    case USB_ENDPOINT_TYPE_INTERRUPT:
                        chan->do_csplit = 0;
                        dwc2_chan_enable_csplit(bus, ch_num, false);
                        urb->errorcode = -USB_ERR_NAK;
                        dwc2_urb_waitup(urb);
                        break;

                    default:
                        break;
                }
            } else {
                urb->errorcode = -USB_ERR_NAK;
                dwc2_urb_waitup(urb);
            }
        } else if (chan_intstatus & USB_OTG_HCINT_ACK) {
            if (chan->do_ssplit) {
                /* start csplit transfer */
                chan->do_csplit = 1;
                chan->ssplit_frame = dwc2_get_full_frame_num(bus);
                switch (USB_GET_ENDPOINT_TYPE(urb->ep->bmAttributes)) {
                    case USB_ENDPOINT_TYPE_CONTROL:
                        dwc2_control_urb_init(bus, ch_num, urb, urb->setup, urb->transfer_buffer + urb->actual_length - 8, urb->transfer_buffer_length);
                        break;
                    case USB_ENDPOINT_TYPE_BULK:
                    case USB_ENDPOINT_TYPE_INTERRUPT:
                        dwc2_bulk_intr_urb_init(bus, ch_num, urb, urb->transfer_buffer + urb->actual_length, urb->transfer_buffer_length);
                        break;

                    default:
                        break;
                }
            }
        } else if (chan_intstatus & USB_OTG_HCINT_NYET) {
            if (chan->do_ssplit) {
                /* restart csplit transfer */
                chan->do_csplit = 1;
                chan->ssplit_frame = dwc2_get_full_frame_num(bus);
                switch (USB_GET_ENDPOINT_TYPE(urb->ep->bmAttributes)) {
                    case USB_ENDPOINT_TYPE_CONTROL:
                        dwc2_control_urb_init(bus, ch_num, urb, urb->setup, urb->transfer_buffer + urb->actual_length - 8, urb->transfer_buffer_length);
                        break;
                    case USB_ENDPOINT_TYPE_BULK:
                    case USB_ENDPOINT_TYPE_INTERRUPT:
                        dwc2_bulk_intr_urb_init(bus, ch_num, urb, urb->transfer_buffer + urb->actual_length, urb->transfer_buffer_length);
                        break;

                    default:
                        break;
                }
            } else {
                urb->errorcode = -USB_ERR_NAK;
                dwc2_urb_waitup(urb);
            }
        } else if (chan_intstatus & USB_OTG_HCINT_TXERR) {
            urb->errorcode = -USB_ERR_IO;
            dwc2_urb_waitup(urb);
        } else if (chan_intstatus & USB_OTG_HCINT_BBERR) {
            urb->errorcode = -USB_ERR_BABBLE;
            dwc2_urb_waitup(urb);
        } else if (chan_intstatus & USB_OTG_HCINT_DTERR) {
            urb->errorcode = -USB_ERR_DT;
            dwc2_urb_waitup(urb);
        } else if (chan_intstatus & USB_OTG_HCINT_FRMOR) {
            urb->errorcode = -USB_ERR_IO;
            dwc2_urb_waitup(urb);
        }
    }
}

static void dwc2_port_irq_handler(struct usbh_bus *bus)
{
    __IO uint32_t hprt0, hprt0_dup, regval;

    /* Handle Host Port Interrupts */
    hprt0 = USB_OTG_HPRT;
    hprt0_dup = USB_OTG_HPRT;

    hprt0_dup &= ~(USB_OTG_HPRT_PENA | USB_OTG_HPRT_PCDET |
                   USB_OTG_HPRT_PENCHNG | USB_OTG_HPRT_POCCHNG);

    /* Check whether Port Connect detected */
    if ((hprt0 & USB_OTG_HPRT_PCDET) == USB_OTG_HPRT_PCDET) {
        if ((hprt0 & USB_OTG_HPRT_PCSTS) == USB_OTG_HPRT_PCSTS) {
            bus->hcd.roothub.int_buffer[0] = (1 << 1);
            usbh_hub_thread_wakeup(&bus->hcd.roothub);
        }
        hprt0_dup |= USB_OTG_HPRT_PCDET;
        g_dwc2_hcd[bus->hcd.hcd_id].port_csc = 1;
    }

    /* Check whether Port Enable Changed */
    if ((hprt0 & USB_OTG_HPRT_PENCHNG) == USB_OTG_HPRT_PENCHNG) {
        hprt0_dup |= USB_OTG_HPRT_PENCHNG;
        g_dwc2_hcd[bus->hcd.hcd_id].port_pec = 1;

        if ((hprt0 & USB_OTG_HPRT_PENA) == USB_OTG_HPRT_PENA) {
            regval = USB_OTG_HOST->HFIR;
            regval &= ~USB_OTG_HFIR_FRIVL;
            regval |= dwc2_calc_frame_interval(bus) & USB_OTG_HFIR_FRIVL;
            USB_OTG_HOST->HFIR = regval;

            if (g_dwc2_hcd[bus->hcd.hcd_id].user_params.phy_type == DWC2_PHY_TYPE_PARAM_FS) {
                if ((hprt0 & USB_OTG_HPRT_PSPD) == (HPRT0_PRTSPD_LOW_SPEED << 17)) {
                    if ((USB_OTG_HOST->HCFG & USB_OTG_HCFG_FSLSPCS) != USB_OTG_HCFG_FSLSPCLKSEL_6_MHZ) {
                        regval = USB_OTG_HOST->HCFG;
                        regval &= ~USB_OTG_HCFG_FSLSPCS;
                        regval |= USB_OTG_HCFG_FSLSPCLKSEL_6_MHZ;
                        USB_OTG_HOST->HCFG = regval;
                    }
                } else {
                    if ((USB_OTG_HOST->HCFG & USB_OTG_HCFG_FSLSPCS) != USB_OTG_HCFG_FSLSPCLKSEL_48_MHZ) {
                        regval = USB_OTG_HOST->HCFG;
                        regval &= ~USB_OTG_HCFG_FSLSPCS;
                        regval |= USB_OTG_HCFG_FSLSPCLKSEL_48_MHZ;
                        USB_OTG_HOST->HCFG = regval;
                    }
                }
            }
        } else {
        }
    }

    /* Check for an overcurrent */
    if ((hprt0 & USB_OTG_HPRT_POCCHNG) == USB_OTG_HPRT_POCCHNG) {
        hprt0_dup |= USB_OTG_HPRT_POCCHNG;
        g_dwc2_hcd[bus->hcd.hcd_id].port_occ = 1;
    }
    /* Clear Port Interrupts */
    USB_OTG_HPRT = hprt0_dup;
}

/* slave模式: RxFIFO 非空时, 把收到的包搬进对应通道的 urb 缓冲 */
static uint32_t g_dwc2_rx_dbg = 0;

static void dwc2_rxflvl_irq_handler(struct usbh_bus *bus)
{
    volatile uint32_t *glb = (volatile uint32_t *)bus->hcd.reg_base;
    uint32_t sts, chnum, bcnt, pktsts;
    struct dwc2_chan *chan;
    int guard = 64;

    while ((glb[0x014U >> 2] & USB_OTG_GINTSTS_RXFLVL) && (guard-- > 0)) {
        sts = glb[0x020U >> 2];     /* GRXSTSP: 读它会弹出该条记录 */
        chnum = sts & 0x0FU;
        bcnt = (sts >> 4) & 0x7FFU;
        pktsts = (sts >> 17) & 0x0FU;

        /* 这颗GD核(RxFIFO记录)的 PKTSTS 编号:
         *   1 = OUT数据(设备侧)  2 = IN数据包(带BCNT, 需要把数据搬走)
         *   3 = IN传输完成(无数据) 6 = SETUP完成(设备侧)
         * 之前按 DWC2 手册写成 1 是错的, 会导致数据不搬、后续记录错位 */
        if (((pktsts == 2U) || (pktsts == 1U)) && (bcnt != 0U)) {
            if (chnum < 16U) {
                chan = &g_dwc2_hcd[bus->hcd.hcd_id].chan_pool[chnum];
                dwc2_pop_rx_fifo(bus, chan, bcnt);
            }
        }
    }
}

void USBH_IRQHandler(uint8_t busid)
{
    uint32_t gint_status, chan_int;
    struct usbh_bus *bus;

    bus = &g_usbhost_bus[busid];
    gint_status = dwc2_get_glb_intstatus(bus);
    if ((USB_OTG_GLB->GINTSTS & 0x1U) == USB_OTG_MODE_HOST) {
        /* Avoid spurious interrupt */
        if (gint_status == 0) {
            return;
        }

        /* 必须先搬 RxFIFO 数据: 通道完成中断(XFRC)会把 urb 直接交给上层,
         * 若这时数据还没搬完, 上层拿到的是残缺数据 */
        if (gint_status & USB_OTG_GINTSTS_RXFLVL) {
            dwc2_rxflvl_irq_handler(bus);
        }

        if (gint_status & USB_OTG_GINTSTS_HPRTINT) {
            dwc2_port_irq_handler(bus);
        }
        if (gint_status & USB_OTG_GINTSTS_DISCINT) {
            g_dwc2_hcd[bus->hcd.hcd_id].port_csc = 1;
            bus->hcd.roothub.int_buffer[0] = (1 << 1);
            usbh_hub_thread_wakeup(&bus->hcd.roothub);

            USB_OTG_GLB->GINTSTS = USB_OTG_GINTSTS_DISCINT;
        }
        if (gint_status & USB_OTG_GINTSTS_HCINT) {
            chan_int = (USB_OTG_HOST->HAINT & USB_OTG_HOST->HAINTMSK) & 0xFFFFU;
            for (uint8_t i = 0U; i < g_dwc2_hcd[bus->hcd.hcd_id].hw_params.host_channels; i++) {
                if ((chan_int & (1UL << (i & 0xFU))) != 0U) {
                    if ((USB_OTG_HC(i)->HCCHAR & USB_OTG_HCCHAR_EPDIR) == USB_OTG_HCCHAR_EPDIR) {
                        dwc2_inchan_irq_handler(bus, i);
                    } else {
                        dwc2_outchan_irq_handler(bus, i);
                    }
                }
            }
            USB_OTG_GLB->GINTSTS = USB_OTG_GINTSTS_HCINT;
        }
        if (gint_status & USB_OTG_GINTSTS_SOF) {
            USB_OTG_GLB->GINTSTS = USB_OTG_GINTSTS_SOF;
            dwc2_sof_irq_handler(bus);
        }
    }
}