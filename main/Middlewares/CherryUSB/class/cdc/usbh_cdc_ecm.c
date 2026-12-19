/*
*********************************************************************************************************
*    函 数 名: USB 主机 CDC-ECM 网卡驱动(4G 模块)
*    功能说明: usbh_cdc_ecm.c
*    形    参: V1.5
*    返 回 值: 把 4G 模块的 ECM 网口接入 lwIP, 提供 bulk 收发线程与网卡输出接口
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-11-28   zb/zh    新建文件头注释；发送 URB 超时 500ms→50ms，避免隧道传大页面时阻塞 lwIP 核心锁导致下行停摆
*        V1.1    2026-11-28   zb/zh    发送改为异步队列 + 独立发送线程: eth_output 只拷贝入队, 不再在 lwIP 核心锁里等 USB
*        V1.2    2026-11-30   zb/zh    发送失败日志增加错误码(定位 4G 拨号成功但 ECM 发不出帧、隧道/平台 connect timeout)
*        V1.3    2026-11-30   zb/zh    接收线程退出时通知平台层(usbh_cdc_ecm_rx_gone), 配合接收线程只创建一次的修复
*        V1.4    2026-12-03   zb/zh    发送队列由"6 个自带 1544 字节缓冲的槽"改为"64 个 pbuf 引用"(不拷贝帧内容, 少占 9KB RAM):
*                                      lwIP 一轮 tcp_output 突发超过 6 帧就排不进原队列, 隧道 TCP 在途窗口加大后
*                                      吞吐仍被卡在 6*MSS/往返; 现 usbh_cdc_ecm_eth_output 改为直接接收 pbuf 并挂引用,
*                                      删除 usbh_cdc_ecm_get_eth_txbuf(), 发送线程发送时才把 pbuf 链汇总拷进 URB 缓冲
*        V1.5    2026-12-04   zb/zh    链路诊断: 新增 g_cdc_ecm_rx_alive(接收线程存活)/g_cdc_ecm_rx_err(bulk IN 提交错误累计),
*                                      供 gsm_ecm.c 的 [ECMSTAT] 汇总打印; 接收线程退出时打印具体错误码。收发逻辑未改
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/
/*
 * Copyright (c) 2024, sakumisu
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "usbh_core.h"
#include "usbh_cdc_ecm.h"
#include "lwip/pbuf.h"

#undef USB_DBG_TAG
#define USB_DBG_TAG "usbh_cdc_ecm"
#include "usb_log.h"

#define DEV_FORMAT "/dev/cdc_ether"

/* general descriptor field offsets */
#define DESC_bLength            0 /** Length offset */
#define DESC_bDescriptorType    1 /** Descriptor type offset */
#define DESC_bDescriptorSubType 2 /** Descriptor subtype offset */

/* interface descriptor field offsets */
#define INTF_DESC_bInterfaceNumber  2 /** Interface number offset */
#define INTF_DESC_bAlternateSetting 3 /** Alternate setting offset */

#define CONFIG_USBHOST_CDC_ECM_PKT_FILTER   0x000C
/* ML307R 上报的 ECM Max Segment Size 是 1544(1500 + 44), 比标准以太网帧 1514 大 30。
 * 按标准 1514 分配缓冲的话, 万一设备真按 1544 发包会被截断成错误帧, 所以直接用 1544。 */
#define CONFIG_USBHOST_CDC_ECM_ETH_MAX_SIZE 1544U

static USB_NOCACHE_RAM_SECTION USB_MEM_ALIGNX uint8_t g_cdc_ecm_rx_buffer[USB_ALIGN_UP(CONFIG_USBHOST_CDC_ECM_ETH_MAX_SIZE, CONFIG_USB_ALIGN_SIZE)];
static USB_NOCACHE_RAM_SECTION USB_MEM_ALIGNX uint8_t g_cdc_ecm_tx_buffer[USB_ALIGN_UP(CONFIG_USBHOST_CDC_ECM_ETH_MAX_SIZE, CONFIG_USB_ALIGN_SIZE)];
static USB_NOCACHE_RAM_SECTION USB_MEM_ALIGNX uint8_t g_cdc_ecm_inttx_buffer[USB_ALIGN_UP(16, CONFIG_USB_ALIGN_SIZE)];

/* 异步发送队列(2026-11-28): lwIP 的 eth_output 在持有核心锁时被 tcp_output 调用,
 * 若在这里直接提交 USB OUT, 模块上行拥塞时会 NAK 数百毫秒, 核心锁被占住 ->
 * 下行(请求/PING)无法投递 -> 隧道路由"假死"、心跳超时。
 * 现在 eth_output 只把帧排进队列并唤醒发送线程, URB 由发送线程慢慢等。
 *
 * 2026-12-03 队列改为只挂 pbuf 引用, 不拷贝帧内容:
 *   原来每个槽自带 1544 字节缓冲、只有 6 个槽, lwIP 一轮 tcp_output 突发超过 6 帧就排不进去
 *   (排不进的段 lwIP 留到下一次 tcp_output 再发), 一个 32 段的 TCP 在途窗口要分 5 个往返才发得完,
 *   隧道在途窗口加大后吞吐还是被卡在 6*MSS/往返。现在深度 64: 帧内容仍留在 lwIP 自己的 pbuf 里
 *   (发出并确认之前 TCP 本来就持有), 队列本身只占 64 个指针; 发送线程发送时才汇总拷进 URB 缓冲。
 *   lwIP 2.2.1 支持网卡驱动在发送路径上 pbuf_ref() 延迟发送(TCP 重传前会检查段是否仍被驱动引用)。 */
#define ECM_TXQ_NUM 64
static struct pbuf *g_ecm_txq[ECM_TXQ_NUM];
static volatile uint16_t g_ecm_txq_head;    /* 写位置: 持 lwIP 核心锁的一方 */
static volatile uint16_t g_ecm_txq_tail;    /* 读位置: 发送线程 */
static usb_osal_sem_t g_ecm_tx_sem;

/* 接收链路诊断(V1.5): rx_alive=0 表示 bulk IN 接收线程已退出, 此时网卡"能发不能收" */
volatile uint32_t g_cdc_ecm_rx_alive = 0;
volatile uint32_t g_cdc_ecm_rx_err   = 0;

static struct usbh_cdc_ecm g_cdc_ecm_class;

static int usbh_cdc_ecm_set_eth_packet_filter(struct usbh_cdc_ecm *cdc_ecm_class, uint16_t filter_value)
{
    struct usb_setup_packet *setup;

    if (!cdc_ecm_class || !cdc_ecm_class->hport) {
        return -USB_ERR_INVAL;
    }
    setup = cdc_ecm_class->hport->setup;

    setup->bmRequestType = USB_REQUEST_DIR_OUT | USB_REQUEST_CLASS | USB_REQUEST_RECIPIENT_INTERFACE;
    setup->bRequest = CDC_REQUEST_SET_ETHERNET_PACKET_FILTER;
    setup->wValue = filter_value;
    setup->wIndex = cdc_ecm_class->ctrl_intf;
    setup->wLength = 0;

    return usbh_control_transfer(cdc_ecm_class->hport, setup, NULL);
}

int usbh_cdc_ecm_get_connect_status(struct usbh_cdc_ecm *cdc_ecm_class)
{
    int ret;

    usbh_int_urb_fill(&cdc_ecm_class->intin_urb, cdc_ecm_class->hport, cdc_ecm_class->intin, g_cdc_ecm_inttx_buffer, 16, USB_OSAL_WAITING_FOREVER, NULL, NULL);
    ret = usbh_submit_urb(&cdc_ecm_class->intin_urb);
    if (ret < 0) {
        return ret;
    }

    if (g_cdc_ecm_inttx_buffer[1] == CDC_ECM_NOTIFY_CODE_NETWORK_CONNECTION) {
        if (g_cdc_ecm_inttx_buffer[2] == CDC_ECM_NET_CONNECTED) {
            cdc_ecm_class->connect_status = true;
        } else {
            cdc_ecm_class->connect_status = false;
        }
    } else if (g_cdc_ecm_inttx_buffer[1] == CDC_ECM_NOTIFY_CODE_CONNECTION_SPEED_CHANGE) {
        memcpy(cdc_ecm_class->speed, &g_cdc_ecm_inttx_buffer[8], 8);
    }
    return 0;
}

static int usbh_cdc_ecm_connect(struct usbh_hubport *hport, uint8_t intf)
{
    struct usb_endpoint_descriptor *ep_desc;
    int ret;
    uint8_t altsetting = 0;
    char mac_buffer[12];
    uint8_t *p;
    uint8_t cur_iface = 0xff;
    uint8_t mac_str_idx = 0xff;
    uint32_t desc_len = 0;

    struct usbh_cdc_ecm *cdc_ecm_class = &g_cdc_ecm_class;

    memset(cdc_ecm_class, 0, sizeof(struct usbh_cdc_ecm));

    cdc_ecm_class->hport = hport;
    cdc_ecm_class->ctrl_intf = intf;
    cdc_ecm_class->data_intf = intf + 1;

    hport->config.intf[intf].priv = cdc_ecm_class;
    hport->config.intf[intf + 1].priv = NULL;

    p = hport->raw_config_desc;
    while (p[DESC_bLength]) {
        switch (p[DESC_bDescriptorType]) {
            case USB_DESCRIPTOR_TYPE_INTERFACE:
                cur_iface = p[INTF_DESC_bInterfaceNumber];
                //cur_alt_setting = p[INTF_DESC_bAlternateSetting];
                break;
            case CDC_CS_INTERFACE:
                if ((cur_iface == cdc_ecm_class->ctrl_intf) && p[DESC_bDescriptorSubType] == CDC_FUNC_DESC_ETHERNET_NETWORKING) {
                    struct cdc_eth_descriptor *desc = (struct cdc_eth_descriptor *)p;
                    mac_str_idx = desc->iMACAddress;
                    cdc_ecm_class->max_segment_size = desc->wMaxSegmentSize;
                    goto get_mac;
                }
                break;

            default:
                break;
        }
        /* skip to next descriptor */
        desc_len += p[DESC_bLength];
        p += p[DESC_bLength];

        if (desc_len > hport->config.config_desc.wTotalLength) {
            return -USB_ERR_INVAL;
        }
    }

get_mac:
    if (mac_str_idx == 0xff) {
        USB_LOG_ERR("Do not find cdc ecm mac string\r\n");
        return -1;
    }

    memset(mac_buffer, 0, 12);
    ret = usbh_get_string_desc(cdc_ecm_class->hport, mac_str_idx, (uint8_t *)mac_buffer, 12);
    if (ret < 0) {
        return ret;
    }

    for (int i = 0, j = 0; i < 12; i += 2, j++) {
        char byte_str[3];
        byte_str[0] = mac_buffer[i];
        byte_str[1] = mac_buffer[i + 1];
        byte_str[2] = '\0';

        uint32_t byte = strtoul(byte_str, NULL, 16);
        cdc_ecm_class->mac[j] = (unsigned char)byte;
    }

    USB_LOG_INFO("CDC ECM MAC address %02x:%02x:%02x:%02x:%02x:%02x\r\n",
                 cdc_ecm_class->mac[0],
                 cdc_ecm_class->mac[1],
                 cdc_ecm_class->mac[2],
                 cdc_ecm_class->mac[3],
                 cdc_ecm_class->mac[4],
                 cdc_ecm_class->mac[5]);

    if (cdc_ecm_class->max_segment_size > CONFIG_USBHOST_CDC_ECM_ETH_MAX_SIZE) {
        USB_LOG_ERR("CDC ECM Max Segment Size is overflow, default is %u, but now %u\r\n", CONFIG_USBHOST_CDC_ECM_ETH_MAX_SIZE, cdc_ecm_class->max_segment_size);
    } else {
        USB_LOG_INFO("CDC ECM Max Segment Size:%u\r\n", cdc_ecm_class->max_segment_size);
    }

    /* enable int ep */
    ep_desc = &hport->config.intf[intf].altsetting[0].ep[0].ep_desc;
    USBH_EP_INIT(cdc_ecm_class->intin, ep_desc);

    if (hport->config.intf[intf + 1].altsetting_num > 1) {
        altsetting = hport->config.intf[intf + 1].altsetting_num - 1;

        for (uint8_t i = 0; i < hport->config.intf[intf + 1].altsetting[altsetting].intf_desc.bNumEndpoints; i++) {
            ep_desc = &hport->config.intf[intf + 1].altsetting[altsetting].ep[i].ep_desc;

            if (ep_desc->bEndpointAddress & 0x80) {
                USBH_EP_INIT(cdc_ecm_class->bulkin, ep_desc);
            } else {
                USBH_EP_INIT(cdc_ecm_class->bulkout, ep_desc);
            }
        }

        USB_LOG_INFO("Select cdc ecm altsetting: %d\r\n", altsetting);
        usbh_set_interface(cdc_ecm_class->hport, cdc_ecm_class->data_intf, altsetting);
    } else {
        for (uint8_t i = 0; i < hport->config.intf[intf + 1].altsetting[0].intf_desc.bNumEndpoints; i++) {
            ep_desc = &hport->config.intf[intf + 1].altsetting[0].ep[i].ep_desc;

            if (ep_desc->bEndpointAddress & 0x80) {
                USBH_EP_INIT(cdc_ecm_class->bulkin, ep_desc);
            } else {
                USBH_EP_INIT(cdc_ecm_class->bulkout, ep_desc);
            }
        }
    }

    /* bit0 Promiscuous
    * bit1 ALL Multicast
    * bit2 Directed
    * bit3 Broadcast
    * bit4 Multicast
    */
    ret = usbh_cdc_ecm_set_eth_packet_filter(cdc_ecm_class, CONFIG_USBHOST_CDC_ECM_PKT_FILTER);
    if (ret < 0) {
        return ret;
    }
    USB_LOG_INFO("Set CDC ECM packet filter:%04x\r\n", CONFIG_USBHOST_CDC_ECM_PKT_FILTER);

    strncpy(hport->config.intf[intf].devname, DEV_FORMAT, CONFIG_USBHOST_DEV_NAMELEN);

    USB_LOG_INFO("Register CDC ECM Class:%s\r\n", hport->config.intf[intf].devname);

    usbh_cdc_ecm_run(cdc_ecm_class);
    return ret;
}

static int usbh_cdc_ecm_disconnect(struct usbh_hubport *hport, uint8_t intf)
{
    int ret = 0;

    struct usbh_cdc_ecm *cdc_ecm_class = (struct usbh_cdc_ecm *)hport->config.intf[intf].priv;

    if (cdc_ecm_class) {
        if (cdc_ecm_class->bulkin) {
            usbh_kill_urb(&cdc_ecm_class->bulkin_urb);
        }

        if (cdc_ecm_class->bulkout) {
            usbh_kill_urb(&cdc_ecm_class->bulkout_urb);
        }

        if (cdc_ecm_class->intin) {
            usbh_kill_urb(&cdc_ecm_class->intin_urb);
        }

        if (hport->config.intf[intf].devname[0] != '\0') {
            usb_osal_thread_schedule_other();
            USB_LOG_INFO("Unregister CDC ECM Class:%s\r\n", hport->config.intf[intf].devname);
            usbh_cdc_ecm_stop(cdc_ecm_class);
        }

        memset(cdc_ecm_class, 0, sizeof(struct usbh_cdc_ecm));
    }

    return ret;
}

void usbh_cdc_ecm_rx_thread(CONFIG_USB_OSAL_THREAD_SET_ARGV)
{
    uint32_t g_cdc_ecm_rx_length;
    uint32_t err_cnt = 0;
    int ret;

    (void)CONFIG_USB_OSAL_THREAD_GET_ARGV;
    USB_LOG_INFO("Create cdc ecm rx thread\r\n");

    g_cdc_ecm_class.connect_status = false;
    if (usbh_find_class_instance("/dev/cdc_ether") == NULL) {
        goto delete;
    }

    /* 不等中断IN的 NETWORK_CONNECTION 通知, 直接把网卡置为已连接:
     * 1) 部分 4G 模块(ML307R 就是)根本不上报这个通知;
     * 2) 本机单通道主机上, 中断IN的 urb 会反复拿不到通道而长时间挂住,
     *    把接收线程卡在这段等待里, bulk 帧(DHCP OFFER/ARP)一个也收不到。
     * ECM 收 bulk 帧本来就不依赖该通知, 链路由 DHCP 能否拿到 IP 反映。 */
    g_cdc_ecm_class.connect_status = true;
    USB_LOG_INFO("cdc ecm ready, start receiving\r\n");

    g_cdc_ecm_rx_length = 0;
    g_cdc_ecm_rx_alive = 1U;
    while (1) {
        usbh_bulk_urb_fill(&g_cdc_ecm_class.bulkin_urb, g_cdc_ecm_class.hport, g_cdc_ecm_class.bulkin, g_cdc_ecm_rx_buffer, CONFIG_USBHOST_CDC_ECM_ETH_MAX_SIZE, USB_OSAL_WAITING_FOREVER, NULL, NULL);
        ret = usbh_submit_urb(&g_cdc_ecm_class.bulkin_urb);
        if (ret < 0) {
            if (ret == -USB_ERR_NAK) {
                /* 本机单通道主机驱动会为写操作分时让出通道, 这里只是"暂时没数据"。
                 * 必须让出几 ms 再重提: 否则立即重提会一直霸占唯一通道,
                 * 串口/网卡的 OUT 传输(含 DHCP 报文)全部拿不到通道而失败。 */
                usb_osal_msleep(2);
                continue;
            }

            /* 关键: 单次错误绝不能让接收线程退出。
             * 一旦退出, 网卡就永久"能发不能收": TCP 仍能发出数据(所以服务器看到
             * device authenticated), 但再也收不到任何下行报文, 也不回 ACK,
             * 对端重传到拥塞窗口塌到 1, 表现为隧道假死、页面打不开。
             * 这里重提 urb; 连续失败约 5 秒才认为设备真的掉了。 */
            g_cdc_ecm_rx_err++;
            if (++err_cnt >= 500) {
                USB_LOG_ERR("cdc ecm bulkin failed %u times, err=%d\r\n", err_cnt, ret);
                goto delete;
            }

            usb_osal_msleep(10);
            continue;
        }

        err_cnt = 0;

        g_cdc_ecm_rx_length = g_cdc_ecm_class.bulkin_urb.actual_length;
        if (g_cdc_ecm_rx_length == 0) {
            continue;
        }

        /* urb 长度就是 ETH_MAX_SIZE, 满帧(1514)时actual_length也会等于它,
         * 那是一条合法的最长以太网帧, 不能当溢出丢掉 */
        USB_LOG_DBG("rxlen:%d\r\n", g_cdc_ecm_rx_length);

        usbh_cdc_ecm_eth_input(g_cdc_ecm_rx_buffer, g_cdc_ecm_rx_length);

        g_cdc_ecm_rx_length = 0;
    }
    // clang-format off
delete:
    /* 走到这里 = 连续 500 次 bulk IN 失败(约 5s): 之后只能发不能收, 直到模块重新枚举重建本线程 */
    g_cdc_ecm_rx_alive = 0U;
    USB_LOG_ERR("cdc ecm rx thread deleted (cumulative bulk IN errors %u): ECM can TX but NOT RX until re-enumeration\r\n",
                (unsigned)g_cdc_ecm_rx_err);
    usbh_cdc_ecm_rx_gone();          /* 允许下次枚举时重新创建接收线程 */
    usb_osal_thread_delete(NULL);
    // clang-format on
}

int usbh_cdc_ecm_eth_output(struct pbuf *p)
{
    uint16_t next;

    if (g_ecm_tx_sem == NULL) {
        return -USB_ERR_NODEV;       /* 发送线程还没起来(未枚举完成) */
    }
    if (p == NULL) {
        return -USB_ERR_INVAL;
    }
    if (p->tot_len > CONFIG_USBHOST_CDC_ECM_ETH_MAX_SIZE) {
        return -USB_ERR_INVAL;
    }

    next = (uint16_t)((g_ecm_txq_head + 1) % ECM_TXQ_NUM);
    if (next == g_ecm_txq_tail) {
        return -USB_ERR_NOMEM;       /* 队列满: 这一帧没排上, lwIP 会留到下一次 tcp_output 再发 */
    }
    /* 先挂引用再入队: 调用方返回后就 pbuf_free 自己的引用, 本层的引用由发送线程发完释放 */
    pbuf_ref(p);
    g_ecm_txq[g_ecm_txq_head] = p;
    g_ecm_txq_head = next;
    usb_osal_sem_give(g_ecm_tx_sem);
    return 0;
}

void usbh_cdc_ecm_tx_thread(CONFIG_USB_OSAL_THREAD_SET_ARGV)
{
    (void)CONFIG_USB_OSAL_THREAD_GET_ARGV;
    USB_LOG_INFO("Create cdc ecm tx thread\r\n");

    for (;;) {
        if (usb_osal_sem_take(g_ecm_tx_sem, USB_OSAL_WAITING_FOREVER) != 0) {
            continue;
        }
        while (g_ecm_txq_tail != g_ecm_txq_head) {
            uint16_t slot = g_ecm_txq_tail;
            struct pbuf *p = g_ecm_txq[slot];
            struct pbuf *q;
            uint8_t *buf;

            g_ecm_txq[slot] = NULL;
            /* 先出队再发送: 等 USB 期间 lwIP 还能继续往队列里排 */
            g_ecm_txq_tail = (uint16_t)((slot + 1) % ECM_TXQ_NUM);

            if (p == NULL) {
                continue;
            }
            if (g_cdc_ecm_class.hport != NULL) {
                int ret;

                /* 到这里帧内容才被读: 汇总 pbuf 链后拷进 URB 缓冲(本线程独占 g_cdc_ecm_tx_buffer) */
                buf = g_cdc_ecm_tx_buffer;
                for (q = p; q != NULL; q = q->next) {
                    usb_memcpy(buf, q->payload, q->len);
                    buf += q->len;
                }
                usbh_bulk_urb_fill(&g_cdc_ecm_class.bulkout_urb, g_cdc_ecm_class.hport, g_cdc_ecm_class.bulkout,
                                   g_cdc_ecm_tx_buffer, p->tot_len, 1000, NULL, NULL);
                ret = usbh_submit_urb(&g_cdc_ecm_class.bulkout_urb);
                if (ret < 0) {
                    USB_LOG_ERR("cdc ecm tx thread fail len=%u err=%d\r\n", (unsigned)p->tot_len, ret);
                }
            }
            /* 模块已拔出/重新枚举(hport == NULL): 直接丢弃。两种情况都释放本层在 usbh_cdc_ecm_eth_output 里挂的引用 */
            pbuf_free(p);
        }
    }
}

void usbh_cdc_ecm_tx_start(void)
{
    if (g_ecm_tx_sem != NULL) {
        return;
    }
    g_ecm_tx_sem = usb_osal_sem_create(0);
    if (g_ecm_tx_sem == NULL) {
        USB_LOG_ERR("cdc ecm tx sem create failed\r\n");
        return;
    }
    usb_osal_thread_create("usbh_cdc_ecm_tx", 2048, CONFIG_USBHOST_PSC_PRIO + 1, usbh_cdc_ecm_tx_thread, NULL);
}

const struct usbh_class_driver cdc_ecm_class_driver = {
    .driver_name = "cdc_ecm",
    .connect = usbh_cdc_ecm_connect,
    .disconnect = usbh_cdc_ecm_disconnect
};

CLASS_INFO_DEFINE const struct usbh_class_info cdc_ecm_class_info = {
    .match_flags = USB_CLASS_MATCH_INTF_CLASS | USB_CLASS_MATCH_INTF_SUBCLASS | USB_CLASS_MATCH_INTF_PROTOCOL,
    .bInterfaceClass = USB_DEVICE_CLASS_CDC,
    .bInterfaceSubClass = CDC_ETHERNET_NETWORKING_CONTROL_MODEL,
    .bInterfaceProtocol = CDC_COMMON_PROTOCOL_NONE,
    .id_table = NULL,
    .class_driver = &cdc_ecm_class_driver
};