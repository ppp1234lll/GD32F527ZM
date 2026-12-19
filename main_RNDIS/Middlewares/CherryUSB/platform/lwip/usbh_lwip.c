/*
*********************************************************************************************************
*    函 数 名: CherryUSB USB 网卡(CDC-ECM / RNDIS)对接 lwIP 平台层
*    功能说明: usbh_lwip.c
*    形    参: V1.7
*    返 回 值: 提供 ECM/RNDIS 网卡的 netif 注册/注销与 DHCP 客户端
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-11-27   zb/zh    ECM 掉线时把默认路由回退到有线网卡, 避免 netif_default 悬空
*        V1.1    2026-11-28   zb/zh    ECM 就绪时启动异步发送线程, 发送不再占用 lwIP 核心锁
*        V1.2    2026-11-30   zb/zh    收包改为拷贝进 PBUF_POOL(原来 PBUF_REF 直接指向 USB 接收缓冲区, 缓冲区被下一帧
*                                      覆盖后应用读到重复/错位字节, 4G 隧道帧错位、连发小包丢第一个均源于此);
*                                      增加 USBH_LWIP_RX_DUMP 诊断开关(打印每个带载荷 TCP 帧的 seq, 默认关)
*        V1.3    2026-11-30   zb/zh    ECM 收包线程栈 2048 -> 3072 字: 该线程直接跑 tcpip_input(整条 lwIP 输入), 实测空载
*                                      只剩 246 字, 走隧道大流量时有越界风险(与 ethernetif.c 有线口同类问题)
*        V1.4    2026-11-30   zb/zh    修复模块重新枚举后 4G 发不出帧/重枚举失败: ECM 接收线程只创建一次(原来每次枚举都新建, 新旧线程共用全局 bulkin_urb 互相干扰, 单通道主机通道泄漏 inuse 不复位)
*        V1.5    2026-12-03   zb/zh    修复重枚举重复 netif_add 触发 netif.c:399 "netif already added" 死循环:
*                                      run 前检查并先清理已挂接的 netif、补 LOCK_TCPIP_CORE 保护、防 dhcp_handle 重复创建与误删、修正掉线默认路由回退顺序
*        V1.6    2026-12-03   zb/zh    ECM linkoutput 不再先把 pbuf 链汇总拷进 TX 缓冲, 直接把 pbuf 交给
*                                      usbh_cdc_ecm_eth_output() 排队(见 usbh_cdc_ecm.c V1.4)
*        V1.7    2026-12-03   zb/zh    启用 RNDIS 平台分支: 重写 run/stop(重复 netif_add 防护、掉线默认路由回退、
*                                      DHCP 定时器、接收/发送线程复用), netif 链表检查函数上移供两套网卡共用
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/
/*
 * Copyright (c) 2024, sakumisu
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "netif/etharp.h"
#include "lwip/netif.h"
#include "lwip/pbuf.h"
#include "lwip/tcpip.h"
#if LWIP_DHCP
#include "lwip/dhcp.h"
#include "lwip/prot/dhcp.h"
#endif

#include "usbh_core.h"

#if LWIP_TCPIP_CORE_LOCKING_INPUT != 1
#warning suggest you to set LWIP_TCPIP_CORE_LOCKING_INPUT to 1, usb handles eth input with own thread
#endif

#if LWIP_TCPIP_CORE_LOCKING != 1
#error must set LWIP_TCPIP_CORE_LOCKING to 1
#endif

#if PBUF_POOL_BUFSIZE < 1600
#error PBUF_POOL_BUFSIZE must be larger than 1600
#endif

#if TCPIP_THREAD_STACKSIZE < 1024
#error TCPIP_THREAD_STACKSIZE must be >= 1024
#endif

#if !defined(CONFIG_USBHOST_PLATFORM_CDC_ECM) &&   \
    !defined(CONFIG_USBHOST_PLATFORM_CDC_RNDIS) && \
    !defined(CONFIG_USBHOST_PLATFORM_CDC_NCM) &&   \
    !defined(CONFIG_USBHOST_PLATFORM_ASIX) &&      \
    !defined(CONFIG_USBHOST_PLATFORM_RTL8152)
#error "Please enable at least one USB Ethernet platform in usb_config.h or Kconfig"
#endif

// #define CONFIG_USBHOST_PLATFORM_CDC_ECM
// #define CONFIG_USBHOST_PLATFORM_CDC_RNDIS
// #define CONFIG_USBHOST_PLATFORM_CDC_NCM
// #define CONFIG_USBHOST_PLATFORM_ASIX
// #define CONFIG_USBHOST_PLATFORM_RTL8152

ip_addr_t g_ipaddr;
ip_addr_t g_netmask;
ip_addr_t g_gateway;

/* 诊断开关: 1-打印每个带载荷的 TCP 接收帧(seq/载荷前 6 字节); 平时为 0 */
#define USBH_LWIP_RX_DUMP 0

void usbh_lwip_eth_output_common(struct pbuf *p, uint8_t *buf)
{
    struct pbuf *q;
    uint8_t *buffer;

    buffer = buf;
    for (q = p; q != NULL; q = q->next) {
        usb_memcpy(buffer, q->payload, q->len);
        buffer += q->len;
    }
}

void usbh_lwip_eth_input_common(struct netif *netif, uint8_t *buf, uint32_t len)
{
    err_t err;
    struct pbuf *p;

    /* 2026-11-30: 原实现在 LWIP_TCPIP_CORE_LOCKING_INPUT=1 时分配 PBUF_REF、不拷贝, pbuf 的 payload 直接
     * 指向 USB 接收缓冲区。但 TCP 收下数据后这个 pbuf 会一直挂在 netconn 接收队列里等应用来读, 而 ECM
     * 接收线程 input 一返回就用同一块缓冲区重新提交下一次 USB 接收: 下一帧在应用读走之前到达, 上一帧的
     * 内容就被覆盖。表现为应用读到重复/错位的字节(4G 隧道帧错位、OPEN+DATA 连发丢第一个), 流量越大越
     * 容易出现。这里改为拷贝进 PBUF_POOL, 单帧最多 1544 字节, 开销可以忽略。 */
    p = pbuf_alloc(PBUF_RAW, len, PBUF_POOL);
    if (p != NULL) {
        usb_memcpy(p->payload, buf, len);
#if USBH_LWIP_RX_DUMP
        /* 诊断: 打印每个带载荷的 IPv4 TCP 帧的 seq 与载荷前 6 字节(定位隧道字节流重复/错位发生在哪一层) */
        if ((len > 54U) && (buf[12] == 0x08) && (buf[13] == 0x00) && (buf[23] == 6U) && ((buf[14] & 0xF0U) == 0x40U)) {
            uint16_t iphlen = (uint16_t)(buf[14] & 0x0FU) * 4U;
            uint16_t tcpoff = (uint16_t)(buf[14U + iphlen + 12U] >> 4) * 4U;
            uint16_t pay = (uint16_t)(len - 14U - iphlen - tcpoff);
            if ((pay > 0U) && ((14U + iphlen + tcpoff) < len)) {
                const uint8_t *pl = &buf[14U + iphlen + tcpoff];
                printf("[ECMRX] len=%u seq=%02X%02X%02X%02X pay=%u %02X%02X%02X%02X%02X%02X\r\n",
                       (unsigned)len, buf[38], buf[39], buf[40], buf[41], (unsigned)pay,
                       pl[0], pl[1], pl[2], pl[3], pl[4], pl[5]);
            }
        }
#endif
        err = netif->input(p, netif);
        if (err != ERR_OK) {
            pbuf_free(p);
        }
    } else {
        USB_LOG_ERR("No memory to alloc pbuf\r\n");
    }
}

struct usb_osal_timer *dhcp_handle;

static void dhcp_timeout(void *arg)
{
    struct netif *netif = (struct netif *)arg;
#if LWIP_DHCP
    struct dhcp *dhcp;
#endif
    if (netif_is_up(netif)) {
#if LWIP_DHCP
        dhcp = netif_dhcp_data(netif);

        if (dhcp && (dhcp->state == DHCP_STATE_BOUND)) {
#endif
            USB_LOG_INFO("IPv4 Address     : %s\r\n", ipaddr_ntoa(&netif->ip_addr));
            USB_LOG_INFO("IPv4 Subnet mask : %s\r\n", ipaddr_ntoa(&netif->netmask));
            USB_LOG_INFO("IPv4 Gateway     : %s\r\n\r\n", ipaddr_ntoa(&netif->gw));

            usb_osal_timer_stop(dhcp_handle);
#if LWIP_DHCP
        }
#endif
    } else {
    }
}

/* ECM / RNDIS 两套 netif 共用的链表检查: 重枚举时避免对同一个 netif 重复 netif_add */
static uint8_t usbh_lwip_netif_in_list(struct netif *target)
{
    struct netif *n;
    for (n = netif_list; n != NULL; n = n->next) {
        if (n == target) {
            return 1U;
        }
    }
    return 0U;
}

#ifdef CONFIG_USBHOST_PLATFORM_CDC_ECM
#include "usbh_cdc_ecm.h"

struct netif g_cdc_ecm_netif;

static err_t usbh_cdc_ecm_linkoutput(struct netif *netif, struct pbuf *p)
{
    int ret;
    (void)netif;

    /* 2026-12-03: 不在这里汇总拷贝, 直接把 pbuf 交给类驱动排进发送队列(类驱动挂引用, 发完释放) */
    ret = usbh_cdc_ecm_eth_output(p);
    if (ret < 0) {
        return ERR_BUF;
    } else {
        return ERR_OK;
    }
}

void usbh_cdc_ecm_eth_input(uint8_t *buf, uint32_t buflen)
{
    usbh_lwip_eth_input_common(&g_cdc_ecm_netif, buf, buflen);
}

static err_t usbh_cdc_ecm_if_init(struct netif *netif)
{
    LWIP_ASSERT("netif != NULL", (netif != NULL));

    netif->mtu = 1500;
    netif->flags = NETIF_FLAG_BROADCAST | NETIF_FLAG_ETHARP | NETIF_FLAG_LINK_UP | NETIF_FLAG_UP;
    netif->state = NULL;
    netif->name[0] = 'E';
    netif->name[1] = 'X';
    netif->output = etharp_output;
    netif->linkoutput = usbh_cdc_ecm_linkoutput;
    return ERR_OK;
}

static usb_osal_thread_t g_ecm_rx_thread;    /* ECM 接收线程句柄: 模块重新枚举时复用, 不重复创建 */

/* 接收线程退出时调用(由 usbh_cdc_ecm.c 的接收线程在删除自己之前调用) */
void usbh_cdc_ecm_rx_gone(void)
{
    g_ecm_rx_thread = NULL;
}

void usbh_cdc_ecm_stop(struct usbh_cdc_ecm *cdc_ecm_class);

void usbh_cdc_ecm_run(struct usbh_cdc_ecm *cdc_ecm_class)
{
    struct netif *netif = &g_cdc_ecm_netif;
    uint8_t already_added;

    LOCK_TCPIP_CORE();
    already_added = usbh_lwip_netif_in_list(netif);
    UNLOCK_TCPIP_CORE();
    if (already_added != 0U) {
        /* 重枚举/异常重入时旧 netif 尚未摘除：先清理，避免 netif_add 在 netif.c:399 陷入死循环 */
        usbh_cdc_ecm_stop(cdc_ecm_class);
    }

    netif->hwaddr_len = 6;
    memcpy(netif->hwaddr, cdc_ecm_class->mac, 6);

    IP4_ADDR(&g_ipaddr, 0, 0, 0, 0);
    IP4_ADDR(&g_netmask, 0, 0, 0, 0);
    IP4_ADDR(&g_gateway, 0, 0, 0, 0);

    LOCK_TCPIP_CORE();
    netif = netif_add(netif, &g_ipaddr, &g_netmask, &g_gateway, NULL, usbh_cdc_ecm_if_init, tcpip_input);
    if (netif != NULL) {
        netif_set_default(netif);
    }
    UNLOCK_TCPIP_CORE();
    if (netif == NULL) {
        USB_LOG_ERR("usbh_cdc_ecm_run: netif_add failed\r\n");
        return;
    }

    if (dhcp_handle == NULL) {
        dhcp_handle = usb_osal_timer_create("dhcp", 200, dhcp_timeout, netif, true);
        if (dhcp_handle == NULL) {
            USB_LOG_ERR("timer creation failed! \r\n");
            return;
        }
    }

    /* 接收线程只创建一次: 模块重新枚举(SIM 切换/注册被拒复位模块)会再次进入本函数, 原来每次都新建线程,
     * 旧线程在设备 5s 内重新枚举成功后会继续用同一个全局 bulkin_urb 提交, 两个线程互相干扰, 单通道主机
     * 的通道被泄漏(inuse 永不复位), 之后 ECM 发不出帧、重枚举的控制传输也全部失败 */
    if (g_ecm_rx_thread == NULL) {
        g_ecm_rx_thread = usb_osal_thread_create("usbh_cdc_ecm_rx", 3072, CONFIG_USBHOST_PSC_PRIO + 1, usbh_cdc_ecm_rx_thread, NULL);
    }
    usbh_cdc_ecm_tx_start();       /* 异步发送线程: 避免 lwIP 核心锁里等 USB OUT */
#if LWIP_DHCP
    LOCK_TCPIP_CORE();
    dhcp_start(netif);
    UNLOCK_TCPIP_CORE();
    usb_osal_timer_start(dhcp_handle);
#endif
}

void usbh_cdc_ecm_stop(struct usbh_cdc_ecm *cdc_ecm_class)
{
    struct netif *netif = &g_cdc_ecm_netif;
    (void)cdc_ecm_class;

#if LWIP_DHCP
    if (dhcp_handle != NULL) {
        usb_osal_timer_stop(dhcp_handle);
        usb_osal_timer_delete(dhcp_handle);
        dhcp_handle = NULL;
    }
#endif
    LOCK_TCPIP_CORE();
    if (usbh_lwip_netif_in_list(netif) != 0U) {
#if LWIP_DHCP
        dhcp_stop(netif);
        dhcp_cleanup(netif);
#endif
        netif_set_down(netif);
        netif_remove(netif);
        /* 4G 网卡掉线(模块重启/热插拔): 先摘除自身后再把默认路由回退到剩余有线网卡 */
        if ((netif_default == NULL) || (netif_default == netif)) {
            struct netif *fallback = netif_list;
            while ((fallback != NULL) && (fallback->name[0] == 'l') && (fallback->name[1] == 'o')) {
                fallback = fallback->next;
            }
            if (fallback != NULL) {
                netif_set_default(fallback);
            }
        }
    }
    UNLOCK_TCPIP_CORE();
}
#endif

#ifdef CONFIG_USBHOST_PLATFORM_CDC_RNDIS
#include "usbh_rndis.h"

struct netif g_rndis_netif;

/* 说明: 官方例程里的 5s keepalive 定时器在本工程不启用。
 * 本机 DWC2 主机只有一条非周期通道, bulk IN 长期挂起时定时器线程再发控制传输会抢通道,
 * 与历史记录 V2.8~V3.1 的 "IN 抢占导致 OUT 超时" 是同一类问题; 有数据流时 RNDIS 不要求 keepalive,
 * usbh_rndis_keepalive() 保留供调试使用。 */

static err_t usbh_rndis_linkoutput(struct netif *netif, struct pbuf *p)
{
    (void)netif;

    /* 与 ECM 一致: 不在这里汇总拷贝, 直接把 pbuf 交给类驱动排进异步发送队列 */
    if (usbh_rndis_eth_output(p) < 0) {
        return ERR_BUF;
    }
    return ERR_OK;
}

void usbh_rndis_eth_input(uint8_t *buf, uint32_t buflen)
{
    usbh_lwip_eth_input_common(&g_rndis_netif, buf, buflen);
}

static err_t usbh_rndis_if_init(struct netif *netif)
{
    LWIP_ASSERT("netif != NULL", (netif != NULL));

    netif->mtu = 1500;
    netif->flags = NETIF_FLAG_BROADCAST | NETIF_FLAG_ETHARP | NETIF_FLAG_LINK_UP | NETIF_FLAG_UP;
    netif->state = NULL;
    netif->name[0] = 'E';
    netif->name[1] = 'X';
    netif->output = etharp_output;
    netif->linkoutput = usbh_rndis_linkoutput;
    return ERR_OK;
}

/* RNDIS 接收线程只创建一次: 模块重新枚举时复用, 避免两个线程共用全局 bulkin_urb */
static usb_osal_thread_t g_rndis_rx_thread;

void usbh_rndis_rx_gone(void)
{
    g_rndis_rx_thread = NULL;
}

void usbh_rndis_run(struct usbh_rndis *rndis_class)
{
    struct netif *netif = &g_rndis_netif;
    uint8_t already_added;

    LOCK_TCPIP_CORE();
    already_added = usbh_lwip_netif_in_list(netif);
    UNLOCK_TCPIP_CORE();
    if (already_added != 0U) {
        /* 重枚举/异常重入时旧 netif 尚未摘除：先清理，避免 netif_add 在 netif.c:399 陷入死循环 */
        usbh_rndis_stop(rndis_class);
    }

    netif->hwaddr_len = 6;
    memcpy(netif->hwaddr, rndis_class->mac, 6);

    IP4_ADDR(&g_ipaddr, 0, 0, 0, 0);
    IP4_ADDR(&g_netmask, 0, 0, 0, 0);
    IP4_ADDR(&g_gateway, 0, 0, 0, 0);

    LOCK_TCPIP_CORE();
    netif = netif_add(netif, &g_ipaddr, &g_netmask, &g_gateway, NULL, usbh_rndis_if_init, tcpip_input);
    if (netif != NULL) {
        netif_set_default(netif);
    }
    UNLOCK_TCPIP_CORE();
    if (netif == NULL) {
        USB_LOG_ERR("usbh_rndis_run: netif_add failed\r\n");
        return;
    }

    if (dhcp_handle == NULL) {
        dhcp_handle = usb_osal_timer_create("dhcp", 200, dhcp_timeout, netif, true);
        if (dhcp_handle == NULL) {
            USB_LOG_ERR("timer creation failed! \r\n");
            return;
        }
    }

    if (g_rndis_rx_thread == NULL) {
        g_rndis_rx_thread = usb_osal_thread_create("usbh_rndis_rx", 3072, CONFIG_USBHOST_PSC_PRIO + 1, usbh_rndis_rx_thread, NULL);
    }
    usbh_rndis_tx_start();       /* 异步发送线程: 避免 lwIP 核心锁里等 USB OUT */

#if LWIP_DHCP
    LOCK_TCPIP_CORE();
    dhcp_start(netif);
    UNLOCK_TCPIP_CORE();
    usb_osal_timer_start(dhcp_handle);
#endif
}

void usbh_rndis_stop(struct usbh_rndis *rndis_class)
{
    struct netif *netif = &g_rndis_netif;
    (void)rndis_class;

#if LWIP_DHCP
    if (dhcp_handle != NULL) {
        usb_osal_timer_stop(dhcp_handle);
        usb_osal_timer_delete(dhcp_handle);
        dhcp_handle = NULL;
    }
#endif
    LOCK_TCPIP_CORE();
    if (usbh_lwip_netif_in_list(netif) != 0U) {
#if LWIP_DHCP
        dhcp_stop(netif);
        dhcp_cleanup(netif);
#endif
        netif_set_down(netif);
        netif_remove(netif);
        /* 4G 网卡掉线(模块重启/热插拔): 先摘除自身后再把默认路由回退到剩余有线网卡 */
        if ((netif_default == NULL) || (netif_default == netif)) {
            struct netif *fallback = netif_list;
            while ((fallback != NULL) && (fallback->name[0] == 'l') && (fallback->name[1] == 'o')) {
                fallback = fallback->next;
            }
            if (fallback != NULL) {
                netif_set_default(fallback);
            }
        }
    }
    UNLOCK_TCPIP_CORE();
}
#endif

#ifdef CONFIG_USBHOST_PLATFORM_CDC_NCM
#include "usbh_cdc_ncm.h"

struct netif g_cdc_ncm_netif;

static err_t usbh_cdc_ncm_linkoutput(struct netif *netif, struct pbuf *p)
{
    int ret;
    (void)netif;

    usbh_lwip_eth_output_common(p, usbh_cdc_ncm_get_eth_txbuf());
    ret = usbh_cdc_ncm_eth_output(p->tot_len);
    if (ret < 0) {
        return ERR_BUF;
    } else {
        return ERR_OK;
    }
}

void usbh_cdc_ncm_eth_input(uint8_t *buf, uint32_t buflen)
{
    usbh_lwip_eth_input_common(&g_cdc_ncm_netif, buf, buflen);
}

static err_t usbh_cdc_ncm_if_init(struct netif *netif)
{
    LWIP_ASSERT("netif != NULL", (netif != NULL));

    netif->mtu = 1500;
    netif->flags = NETIF_FLAG_BROADCAST | NETIF_FLAG_ETHARP | NETIF_FLAG_LINK_UP | NETIF_FLAG_UP;
    netif->state = NULL;
    netif->name[0] = 'E';
    netif->name[1] = 'X';
    netif->output = etharp_output;
    netif->linkoutput = usbh_cdc_ncm_linkoutput;
    return ERR_OK;
}

void usbh_cdc_ncm_run(struct usbh_cdc_ncm *cdc_ncm_class)
{
    struct netif *netif = &g_cdc_ncm_netif;

    netif->hwaddr_len = 6;
    memcpy(netif->hwaddr, cdc_ncm_class->mac, 6);

    IP4_ADDR(&g_ipaddr, 0, 0, 0, 0);
    IP4_ADDR(&g_netmask, 0, 0, 0, 0);
    IP4_ADDR(&g_gateway, 0, 0, 0, 0);

    netif = netif_add(netif, &g_ipaddr, &g_netmask, &g_gateway, NULL, usbh_cdc_ncm_if_init, tcpip_input);
    netif_set_default(netif);
    while (!netif_is_up(netif)) {
    }

    dhcp_handle = usb_osal_timer_create("dhcp", 200, dhcp_timeout, netif, true);
    if (dhcp_handle == NULL) {
        USB_LOG_ERR("timer creation failed! \r\n");
        while (1) {
        }
    }

    usb_osal_thread_create("usbh_cdc_ncm_rx", 2048, CONFIG_USBHOST_PSC_PRIO + 1, usbh_cdc_ncm_rx_thread, NULL);
#if LWIP_DHCP
    dhcp_start(netif);
    usb_osal_timer_start(dhcp_handle);
#endif
}

void usbh_cdc_ncm_stop(struct usbh_cdc_ncm *cdc_ncm_class)
{
    struct netif *netif = &g_cdc_ncm_netif;
    (void)cdc_ncm_class;

#if LWIP_DHCP
    dhcp_stop(netif);
    dhcp_cleanup(netif);
    usb_osal_timer_delete(dhcp_handle);
#endif
    netif_set_down(netif);
    netif_remove(netif);
}
#endif

#ifdef CONFIG_USBHOST_PLATFORM_ASIX
#include "usbh_asix.h"

struct netif g_asix_netif;

static err_t usbh_asix_linkoutput(struct netif *netif, struct pbuf *p)
{
    int ret;
    (void)netif;

    usbh_lwip_eth_output_common(p, usbh_asix_get_eth_txbuf());
    ret = usbh_asix_eth_output(p->tot_len);
    if (ret < 0) {
        return ERR_BUF;
    } else {
        return ERR_OK;
    }
}

void usbh_asix_eth_input(uint8_t *buf, uint32_t buflen)
{
    usbh_lwip_eth_input_common(&g_asix_netif, buf, buflen);
}

static err_t usbh_asix_if_init(struct netif *netif)
{
    LWIP_ASSERT("netif != NULL", (netif != NULL));

    netif->mtu = 1500;
    netif->flags = NETIF_FLAG_BROADCAST | NETIF_FLAG_ETHARP | NETIF_FLAG_LINK_UP | NETIF_FLAG_UP;
    netif->state = NULL;
    netif->name[0] = 'E';
    netif->name[1] = 'X';
    netif->output = etharp_output;
    netif->linkoutput = usbh_asix_linkoutput;
    return ERR_OK;
}

void usbh_asix_run(struct usbh_asix *asix_class)
{
    struct netif *netif = &g_asix_netif;

    netif->hwaddr_len = 6;
    memcpy(netif->hwaddr, asix_class->mac, 6);

    IP4_ADDR(&g_ipaddr, 0, 0, 0, 0);
    IP4_ADDR(&g_netmask, 0, 0, 0, 0);
    IP4_ADDR(&g_gateway, 0, 0, 0, 0);

    netif = netif_add(netif, &g_ipaddr, &g_netmask, &g_gateway, NULL, usbh_asix_if_init, tcpip_input);
    netif_set_default(netif);
    while (!netif_is_up(netif)) {
    }

    dhcp_handle = usb_osal_timer_create("dhcp", 200, dhcp_timeout, netif, true);
    if (dhcp_handle == NULL) {
        USB_LOG_ERR("timer creation failed! \r\n");
        while (1) {
        }
    }

    usb_osal_thread_create("usbh_asix_rx", 2048, CONFIG_USBHOST_PSC_PRIO + 1, usbh_asix_rx_thread, NULL);
#if LWIP_DHCP
    dhcp_start(netif);
    usb_osal_timer_start(dhcp_handle);
#endif
}

void usbh_asix_stop(struct usbh_asix *asix_class)
{
    struct netif *netif = &g_asix_netif;
    (void)asix_class;

#if LWIP_DHCP
    dhcp_stop(netif);
    dhcp_cleanup(netif);
    usb_osal_timer_delete(dhcp_handle);
#endif
    netif_set_down(netif);
    netif_remove(netif);
}
#endif

#ifdef CONFIG_USBHOST_PLATFORM_RTL8152
#include "usbh_rtl8152.h"

struct netif g_rtl8152_netif;

static err_t usbh_rtl8152_linkoutput(struct netif *netif, struct pbuf *p)
{
    int ret;
    (void)netif;

    usbh_lwip_eth_output_common(p, usbh_rtl8152_get_eth_txbuf());
    ret = usbh_rtl8152_eth_output(p->tot_len);
    if (ret < 0) {
        return ERR_BUF;
    } else {
        return ERR_OK;
    }
}

void usbh_rtl8152_eth_input(uint8_t *buf, uint32_t buflen)
{
    usbh_lwip_eth_input_common(&g_rtl8152_netif, buf, buflen);
}

static err_t usbh_rtl8152_if_init(struct netif *netif)
{
    LWIP_ASSERT("netif != NULL", (netif != NULL));

    netif->mtu = 1500;
    netif->flags = NETIF_FLAG_BROADCAST | NETIF_FLAG_ETHARP | NETIF_FLAG_LINK_UP | NETIF_FLAG_UP;
    netif->state = NULL;
    netif->name[0] = 'E';
    netif->name[1] = 'X';
    netif->output = etharp_output;
    netif->linkoutput = usbh_rtl8152_linkoutput;
    return ERR_OK;
}

void usbh_rtl8152_run(struct usbh_rtl8152 *rtl8152_class)
{
    struct netif *netif = &g_rtl8152_netif;

    netif->hwaddr_len = 6;
    memcpy(netif->hwaddr, rtl8152_class->mac, 6);

    IP4_ADDR(&g_ipaddr, 0, 0, 0, 0);
    IP4_ADDR(&g_netmask, 0, 0, 0, 0);
    IP4_ADDR(&g_gateway, 0, 0, 0, 0);

    netif = netif_add(netif, &g_ipaddr, &g_netmask, &g_gateway, NULL, usbh_rtl8152_if_init, tcpip_input);
    netif_set_default(netif);
    while (!netif_is_up(netif)) {
    }

    dhcp_handle = usb_osal_timer_create("dhcp", 200, dhcp_timeout, netif, true);
    if (dhcp_handle == NULL) {
        USB_LOG_ERR("timer creation failed! \r\n");
        while (1) {
        }
    }

    usb_osal_thread_create("usbh_rtl8152_rx", 2048, CONFIG_USBHOST_PSC_PRIO + 1, usbh_rtl8152_rx_thread, NULL);
#if LWIP_DHCP
    dhcp_start(netif);
    usb_osal_timer_start(dhcp_handle);
#endif
}

void usbh_rtl8152_stop(struct usbh_rtl8152 *rtl8152_class)
{
    struct netif *netif = &g_rtl8152_netif;
    (void)rtl8152_class;

#if LWIP_DHCP
    dhcp_stop(netif);
    dhcp_cleanup(netif);
    usb_osal_timer_delete(dhcp_handle);
#endif
    netif_set_down(netif);
    netif_remove(netif);
}
#endif
