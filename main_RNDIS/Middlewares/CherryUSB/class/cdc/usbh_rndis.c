/*
*********************************************************************************************************
*    函 数 名: USB 主机 RNDIS 网卡驱动(4G 模块)
*    功能说明: usbh_rndis.c
*    形    参: V1.2
*    返 回 值: 把 4G 模块的 RNDIS 网口接入 lwIP, 提供 bulk 收发线程与网卡输出接口
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-03   zb/zh    从 CherryUSB v1.6.1 官方 class/wireless/usbh_rndis.c 移植并按本工程 ECM 的
*                                      现场稳定性修复重写: 64 深 pbuf 引用异步发送队列、控制传输互斥、
*                                      RNDIS 多消息收包解析与越界保护、接收线程单次错误不退出、MAC 查询失败回退
*        V1.1    2026-12-04   zb/zh    修复上板 USB 网卡未就绪: 控制传输 wIndex 回归官方 0, 应答改为轮询跳过残留/
*                                      指示消息, OID 列表失败不再中止枚举且只查 MAC, 端点/altsetting 放宽,
*                                      增加接口 0 兜底类匹配与 WRN 级诊断日志
*        V1.2    2026-12-04   zb/zh    新增枚举阶段诊断变量 g_rndis_diag_*(接口类/阶段/错误码), 网页无串口也能定位
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/
/*
 * Copyright (c) 2022, sakumisu
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "usbh_core.h"
#include "usbh_rndis.h"
#include "rndis_protocol.h"
#include "lwip/pbuf.h"

#undef USB_DBG_TAG
#define USB_DBG_TAG "usbh_rndis"
#include "usb_log.h"

#define DEV_FORMAT "/dev/rndis"

/* RNDIS 控制消息缓冲, 与 CONFIG_USBHOST_REQUEST_BUFFER_LEN(512) 保持一致 */
#define RNDIS_CTRL_BUF_SIZE           512U
/* rndis_data_packet_t 为 11 个 uint32 = 44 字节; 标准以太网帧最长 1514 字节 */
#define RNDIS_DATA_PACKET_HDR_SIZE    44U
#define RNDIS_ETH_FRAME_MAX           (RNDIS_DATA_PACKET_HDR_SIZE + 1514U)
#define RNDIS_OID_SUPPORTED_MAX       128U
#define RNDIS_TXQ_NUM                 64U

/* 头部结构尺寸与 RNDIS 协议一致(编译期校验, 不允许包头被编译器填充) */
typedef char rndis_hdr_size_check_t[(sizeof(rndis_data_packet_t) == RNDIS_DATA_PACKET_HDR_SIZE) ? 1 : -1];

#if (CONFIG_USBHOST_RNDIS_ETH_MAX_RX_SIZE < (RNDIS_ETH_FRAME_MAX + 1U)) || \
    (CONFIG_USBHOST_RNDIS_ETH_MAX_TX_SIZE < (RNDIS_ETH_FRAME_MAX + 1U))
#error "CONFIG_USBHOST_RNDIS_ETH_MAX_RX/TX_SIZE must be >= 1559 (44B RNDIS header + 1514B frame + 1B short packet)"
#endif

static USB_NOCACHE_RAM_SECTION USB_MEM_ALIGNX uint8_t g_rndis_buf[RNDIS_CTRL_BUF_SIZE];
static USB_NOCACHE_RAM_SECTION USB_MEM_ALIGNX uint8_t g_rndis_rx_buffer[USB_ALIGN_UP(CONFIG_USBHOST_RNDIS_ETH_MAX_RX_SIZE, CONFIG_USB_ALIGN_SIZE)];
static USB_NOCACHE_RAM_SECTION USB_MEM_ALIGNX uint8_t g_rndis_tx_buffer[USB_ALIGN_UP(CONFIG_USBHOST_RNDIS_ETH_MAX_TX_SIZE, CONFIG_USB_ALIGN_SIZE)];

static uint32_t s_oid_supported[RNDIS_OID_SUPPORTED_MAX];
static struct usbh_rndis g_rndis_class;
static usb_osal_mutex_t g_rndis_ctrl_mutex;

/* 异步发送队列: 与 usbh_cdc_ecm.c V1.4 一致, 只挂 pbuf 引用, 不在 lwIP 核心锁里等 USB OUT。
 * 隧道 TCP 在途窗口放大到 32*MSS 后, 一轮 tcp_output 的突发不会因队列过浅被卡住。 */
static struct pbuf *g_rndis_txq[RNDIS_TXQ_NUM];
static volatile uint16_t g_rndis_txq_head;
static volatile uint16_t g_rndis_txq_tail;
static usb_osal_sem_t g_rndis_tx_sem;

/* 上板诊断: 没有串口日志时, 网页 "USB连接" 字段直接显示 RNDIS 枚举到哪一步。
 * stage: 0=类驱动从未被调用 1=命中接口 2=端点就绪 3=INIT_OK 4=MAC_OK
 *        5=SET_OK 6=netif已注册(DHCP中) 7=收到首个数据包; 0x80 位表示在该步失败 */
volatile uint8_t g_rndis_diag_stage = 0;
volatile uint8_t g_rndis_diag_intf[3] = { 0, 0, 0 };
volatile int16_t g_rndis_diag_err = 0;

/*
 * RNDIS 控制传输统一入口。
 * 所有 SEND_ENCAPSULATED_COMMAND / GET_ENCAPSULATED_RESPONSE 共用 hport->setup,
 * 这里用互斥量串行化。
 * wIndex 固定 0: 与 CherryUSB 官方 RNDIS Host 驱动一致, ML307R 在接口号非 0 时也要求 0,
 * 上一版改用真实控制接口号会导致 INITIALIZE_MSG 无应答(上板表现为 USB 网卡未就绪)。
 */
static int usbh_rndis_ctrl_xfer(struct usbh_rndis *rndis_class, uint8_t dir, uint8_t *buf, uint16_t len)
{
    struct usb_setup_packet *setup;
    int ret;

    if ((rndis_class == NULL) || (rndis_class->hport == NULL) || (g_rndis_ctrl_mutex == NULL)) {
        return -USB_ERR_NODEV;
    }

    ret = usb_osal_mutex_take(g_rndis_ctrl_mutex);
    if (ret != 0) {
        return ret;
    }

    setup = rndis_class->hport->setup;
    setup->bmRequestType = dir | USB_REQUEST_CLASS | USB_REQUEST_RECIPIENT_INTERFACE;
    setup->bRequest = (dir == USB_REQUEST_DIR_IN) ? CDC_REQUEST_GET_ENCAPSULATED_RESPONSE : CDC_REQUEST_SEND_ENCAPSULATED_COMMAND;
    setup->wValue = 0;
    setup->wIndex = 0;
    setup->wLength = len;

    ret = usbh_control_transfer(rndis_class->hport, setup, buf);
    (void)usb_osal_mutex_give(g_rndis_ctrl_mutex);
    return ret;
}

/* 读取并解析一条封装应答, 成功返回 0, *msglen 带回设备声明的消息长度 */
static int usbh_rndis_parse_resp(struct usbh_rndis *rndis_class, uint32_t *msglen)
{
    rndis_generic_msg_t *resp_generic;
    uint32_t len;
    int ret;

    ret = usbh_rndis_ctrl_xfer(rndis_class, USB_REQUEST_DIR_IN, g_rndis_buf, (uint16_t)RNDIS_CTRL_BUF_SIZE);
    if (ret < (int)sizeof(rndis_generic_msg_t)) {
        USB_LOG_ERR("rndis resp recv error, ret: %d\r\n", ret);
        return (ret < 0) ? ret : -USB_ERR_RANGE;
    }

    resp_generic = (rndis_generic_msg_t *)g_rndis_buf;
    len = resp_generic->MessageLength;
    if ((len < sizeof(rndis_generic_msg_t)) || (len > (uint32_t)ret)) {
        USB_LOG_ERR("rndis resp length error, msg=%u, actual=%d\r\n", (unsigned)len, ret);
        return -USB_ERR_RANGE;
    }
    if (msglen != NULL) {
        *msglen = len;
    }

    switch (resp_generic->MessageType) {
        case REMOTE_NDIS_INITIALIZE_CMPLT: {
            rndis_initialize_cmplt_t *resp_init = (rndis_initialize_cmplt_t *)g_rndis_buf;
            if (len < sizeof(rndis_initialize_cmplt_t)) {
                return -USB_ERR_RANGE;
            }
            rndis_class->max_transfer_pkts = resp_init->MaxPacketsPerTransfer;
            rndis_class->max_transfer_size = resp_init->MaxTransferSize;
            USB_LOG_INFO("rndis MaxPacketsPerTransfer:%u MaxTransferSize:%u\r\n",
                         (unsigned)resp_init->MaxPacketsPerTransfer, (unsigned)resp_init->MaxTransferSize);
            if (resp_init->Status != RNDIS_STATUS_SUCCESS) {
                USB_LOG_ERR("rndis initialize cmplt status=0x%08x\r\n", (unsigned)resp_init->Status);
                return -USB_ERR_INVAL;
            }
            break;
        }
        case REMOTE_NDIS_QUERY_CMPLT: {
            /* 部分模块把 InformationBufferOffset 填成从消息头起算(20)而不是从 RequestId 起算(16),
             * 这里只记录不判错, 由 query 函数按实际偏移兼容处理, 避免整条应答被丢弃导致枚举失败。 */
            break;
        }
        case REMOTE_NDIS_SET_CMPLT: {
            rndis_set_cmplt_t *resp_set = (rndis_set_cmplt_t *)g_rndis_buf;
            if (len >= sizeof(rndis_set_cmplt_t) && resp_set->Status != RNDIS_STATUS_SUCCESS) {
                USB_LOG_ERR("rndis set cmplt status=0x%08x\r\n", (unsigned)resp_set->Status);
            }
            break;
        }
        case REMOTE_NDIS_KEEPALIVE_CMPLT: {
            rndis_keepalive_cmplt_t *resp_keep = (rndis_keepalive_cmplt_t *)g_rndis_buf;
            if (len >= sizeof(rndis_keepalive_cmplt_t) && resp_keep->Status != RNDIS_STATUS_SUCCESS) {
                USB_LOG_ERR("rndis keepalive cmplt status=0x%08x\r\n", (unsigned)resp_keep->Status);
            }
            break;
        }
        case REMOTE_NDIS_RESET_CMPLT:
            break;
        case REMOTE_NDIS_INDICATE_STATUS_MSG: {
            rndis_indicate_status_t *resp_indicate = (rndis_indicate_status_t *)g_rndis_buf;
            if (len < sizeof(rndis_indicate_status_t)) {
                return -USB_ERR_RANGE;
            }
            if (resp_indicate->Status == RNDIS_STATUS_MEDIA_CONNECT) {
                rndis_class->connect_status = true;
            } else if (resp_indicate->Status == RNDIS_STATUS_MEDIA_DISCONNECT) {
                rndis_class->connect_status = false;
            }
            break;
        }
        default:
            break;
    }

    return 0;
}

/*
 * 读取应答直到拿到期望的消息类型。
 * 必须这样兜底的原因(上板定位): usbh_control_transfer() 在返回长度 < 8 时会把 OUT 命令重发 3 次,
 * 模块会排队多条应答; 另外部分模块在 INIT_CMPLT 前先插一条 INDICATE_STATUS。
 * 上一版只认"下一条应答就是期望类型", 于是残留应答直接让整个枚举失败(网页 USB连接 未就绪)。
 */
static int usbh_rndis_wait_resp(struct usbh_rndis *rndis_class, uint32_t expected_type, uint32_t *msglen, uint8_t max_try)
{
    rndis_generic_msg_t *resp;
    uint32_t len = 0;
    int ret;

    for (uint8_t i = 0; i < max_try; i++) {
        ret = usbh_rndis_parse_resp(rndis_class, &len);
        if (ret == 0) {
            resp = (rndis_generic_msg_t *)g_rndis_buf;
            if (resp->MessageType == expected_type) {
                if (msglen != NULL) {
                    *msglen = len;
                }
                return 0;
            }
            USB_LOG_WRN("rndis skip resp type=0x%08x, expect=0x%08x\r\n",
                        (unsigned)resp->MessageType, (unsigned)expected_type);
        } else {
            USB_LOG_WRN("rndis resp read ret=%d, retry %u\r\n", ret, (unsigned)i);
        }
        usb_osal_msleep(20);
    }
    USB_LOG_ERR("rndis wait resp 0x%08x timeout\r\n", (unsigned)expected_type);
    return -USB_ERR_TIMEOUT;
}

static int usbh_rndis_init_msg_transfer(struct usbh_rndis *rndis_class)
{
    rndis_initialize_msg_t *cmd;
    uint32_t msglen = 0;
    int ret;

    cmd = (rndis_initialize_msg_t *)g_rndis_buf;
    memset(cmd, 0, sizeof(rndis_initialize_msg_t));
    cmd->MessageType = REMOTE_NDIS_INITIALIZE_MSG;
    cmd->MessageLength = sizeof(rndis_initialize_msg_t);
    cmd->RequestId = rndis_class->request_id++;
    cmd->MajorVersion = RNDIS_MAJOR_VERSION;
    cmd->MinorVersion = RNDIS_MINOR_VERSION;
    cmd->MaxTransferSize = 0x4000U;

    ret = usbh_rndis_ctrl_xfer(rndis_class, USB_REQUEST_DIR_OUT, g_rndis_buf, (uint16_t)sizeof(rndis_initialize_msg_t));
    if (ret < 0) {
        return ret;
    }
    ret = usbh_rndis_wait_resp(rndis_class, REMOTE_NDIS_INITIALIZE_CMPLT, &msglen, 6U);
    if (ret < 0) {
        USB_LOG_ERR("rndis initialize failed at resp, ret=%d\r\n", ret);
        return ret;
    }
    USB_LOG_WRN("rndis INITIALIZE_CMPLT ok, msglen=%u\r\n", (unsigned)msglen);
    return 0;
}

static int usbh_rndis_query_msg_transfer(struct usbh_rndis *rndis_class,
                                         uint32_t oid,
                                         uint32_t query_len,
                                         uint8_t *info,
                                         uint32_t info_max_len,
                                         uint32_t *info_len)
{
    rndis_query_msg_t *cmd;
    rndis_query_cmplt_t *resp;
    uint32_t msglen = 0;
    uint32_t iblen;
    uint32_t iboff;
    int ret;

    if (info_len != NULL) {
        *info_len = 0;
    }
    if ((query_len > info_max_len) || ((sizeof(rndis_query_msg_t) + query_len) > RNDIS_CTRL_BUF_SIZE)) {
        return -USB_ERR_NOMEM;
    }

    cmd = (rndis_query_msg_t *)g_rndis_buf;
    memset(g_rndis_buf, 0, sizeof(rndis_query_msg_t) + query_len);
    cmd->MessageType = REMOTE_NDIS_QUERY_MSG;
    cmd->MessageLength = sizeof(rndis_query_msg_t) + query_len;
    cmd->RequestId = rndis_class->request_id++;
    cmd->Oid = oid;
    cmd->InformationBufferLength = query_len;
    cmd->InformationBufferOffset = 20U;
    cmd->DeviceVcHandle = 0;

    ret = usbh_rndis_ctrl_xfer(rndis_class, USB_REQUEST_DIR_OUT, g_rndis_buf, (uint16_t)cmd->MessageLength);
    if (ret < 0) {
        USB_LOG_ERR("rndis query oid:%08x send error, ret: %d\r\n", (unsigned)oid, ret);
        return ret;
    }

    ret = usbh_rndis_wait_resp(rndis_class, REMOTE_NDIS_QUERY_CMPLT, &msglen, 6U);
    if (ret < 0) {
        USB_LOG_ERR("rndis query oid=0x%08x no cmplt, ret=%d\r\n", (unsigned)oid, ret);
        return ret;
    }

    resp = (rndis_query_cmplt_t *)g_rndis_buf;
    iblen = resp->InformationBufferLength;
    iboff = sizeof(rndis_generic_msg_t) + resp->InformationBufferOffset;
    if ((iboff + iblen) > msglen) {
        /* 有些模块把 InformationBufferOffset 按消息头起算, 退回标准固定偏移 */
        iboff = sizeof(rndis_query_cmplt_t);
        if ((iboff + iblen) > msglen) {
            USB_LOG_ERR("rndis query oid=0x%08x bad iblen=%u msglen=%u\r\n",
                        (unsigned)oid, (unsigned)iblen, (unsigned)msglen);
            return -USB_ERR_RANGE;
        }
    }
    if (iblen > info_max_len) {
        USB_LOG_WRN("rndis query oid=0x%08x iblen=%u truncated to %u\r\n",
                    (unsigned)oid, (unsigned)iblen, (unsigned)info_max_len);
        iblen = info_max_len;
    }

    if ((iblen > 0U) && (info != NULL)) {
        memcpy(info, g_rndis_buf + iboff, iblen);
    }
    if (info_len != NULL) {
        *info_len = iblen;
    }
    return 0;
}

static int usbh_rndis_set_msg_transfer(struct usbh_rndis *rndis_class, uint32_t oid, const uint8_t *info, uint32_t info_len)
{
    rndis_set_msg_t *cmd;
    uint32_t msglen = 0;
    int ret;

    if ((sizeof(rndis_set_msg_t) + info_len) > RNDIS_CTRL_BUF_SIZE) {
        return -USB_ERR_NOMEM;
    }

    cmd = (rndis_set_msg_t *)g_rndis_buf;
    memset(g_rndis_buf, 0, sizeof(rndis_set_msg_t) + info_len);
    cmd->MessageType = REMOTE_NDIS_SET_MSG;
    cmd->MessageLength = sizeof(rndis_set_msg_t) + info_len;
    cmd->RequestId = rndis_class->request_id++;
    cmd->Oid = oid;
    cmd->InformationBufferLength = info_len;
    cmd->InformationBufferOffset = 20U;
    cmd->DeviceVcHandle = 0;
    if ((info_len > 0U) && (info != NULL)) {
        memcpy(g_rndis_buf + sizeof(rndis_set_msg_t), info, info_len);
    }

    ret = usbh_rndis_ctrl_xfer(rndis_class, USB_REQUEST_DIR_OUT, g_rndis_buf, (uint16_t)cmd->MessageLength);
    if (ret < 0) {
        USB_LOG_ERR("rndis set oid:%08x send error, ret: %d\r\n", (unsigned)oid, ret);
        return ret;
    }

    /* 部分模块不支持被设置的 OID, 只回 INDICATE_STATUS 或不回 SET_CMPLT;
     * 设置失败不视为致命错误, 否则整个网卡枚举被中断。 */
    ret = usbh_rndis_wait_resp(rndis_class, REMOTE_NDIS_SET_CMPLT, &msglen, 3U);
    if (ret < 0) {
        USB_LOG_WRN("rndis set oid=0x%08x no SET_CMPLT, ret=%d\r\n", (unsigned)oid, ret);
    }
    return ret;
}

int usbh_rndis_get_connect_status(struct usbh_rndis *rndis_class)
{
    uint8_t data[4] = { 0 };
    uint32_t data_len = 0;
    int ret;

    ret = usbh_rndis_query_msg_transfer(rndis_class, OID_GEN_MEDIA_CONNECT_STATUS, 4U, data, sizeof(data), &data_len);
    if (ret < 0) {
        return ret;
    }
    if (data_len >= 1U) {
        rndis_class->connect_status = (data[0] == (uint8_t)NDIS_MEDIA_STATE_CONNECTED) ? true : false;
    }
    return 0;
}

int usbh_rndis_keepalive(struct usbh_rndis *rndis_class)
{
    rndis_keepalive_msg_t *cmd;
    uint32_t msglen = 0;
    int ret;

    cmd = (rndis_keepalive_msg_t *)g_rndis_buf;
    memset(cmd, 0, sizeof(rndis_keepalive_msg_t));
    cmd->MessageType = REMOTE_NDIS_KEEPALIVE_MSG;
    cmd->MessageLength = sizeof(rndis_keepalive_msg_t);
    cmd->RequestId = rndis_class->request_id++;

    ret = usbh_rndis_ctrl_xfer(rndis_class, USB_REQUEST_DIR_OUT, g_rndis_buf, (uint16_t)sizeof(rndis_keepalive_msg_t));
    if (ret < 0) {
        return ret;
    }
    return usbh_rndis_wait_resp(rndis_class, REMOTE_NDIS_KEEPALIVE_CMPLT, &msglen, 2U);
}

static int usbh_rndis_connect(struct usbh_hubport *hport, uint8_t intf)
{
    struct usb_endpoint_descriptor *ep_desc;
    struct usbh_rndis *rndis_class = &g_rndis_class;
    uint8_t data[6];
    uint8_t altsetting = 0;
    uint8_t num_ep;
    uint32_t data_len = 0;
    uint32_t oid_num;
    uint32_t packet_filter = 0x0fU;
    uint8_t multicast_list[6] = { 0x01, 0x00, 0x5E, 0x00, 0x00, 0x01 };
    int ret;

    /* 同一个模块可能同时枚举出多个可匹配接口(标准 RNDIS / CDC-ACM 风格 RNDIS / Android RNDIS),
     * 只允许第一个成功的连接占用全局类实例; 同时校验数据接口确实带 bulk IN/OUT。 */
    if (rndis_class->hport != NULL) {
        return -USB_ERR_INVAL;
    }
    g_rndis_diag_err = 0;
    g_rndis_diag_stage = 1;
    g_rndis_diag_intf[0] = hport->config.intf[intf].altsetting[0].intf_desc.bInterfaceClass;
    g_rndis_diag_intf[1] = hport->config.intf[intf].altsetting[0].intf_desc.bInterfaceSubClass;
    g_rndis_diag_intf[2] = hport->config.intf[intf].altsetting[0].intf_desc.bInterfaceProtocol;
    if ((intf + 1U) >= hport->config.config_desc.bNumInterfaces) {
        return -USB_ERR_INVAL;
    }
    if (hport->config.intf[intf + 1U].altsetting_num == 0U) {
        return -USB_ERR_INVAL;
    }

    /* 优先用 altsetting 0; 只有它没有端点时才去挑一个带 >=2 端点的备用设置(CDC-ECM 常见)。
     * 上一版无条件选最后一个 altsetting, 在 RNDIS 多 altsetting 设备上会选错端点。 */
    num_ep = hport->config.intf[intf + 1U].altsetting[0].intf_desc.bNumEndpoints;
    if (num_ep < 2U) {
        for (uint8_t a = 1U; a < hport->config.intf[intf + 1U].altsetting_num; a++) {
            if (hport->config.intf[intf + 1U].altsetting[a].intf_desc.bNumEndpoints >= 2U) {
                altsetting = a;
                num_ep = hport->config.intf[intf + 1U].altsetting[a].intf_desc.bNumEndpoints;
                break;
            }
        }
    }
    if (num_ep < 2U) {
        return -USB_ERR_INVAL;
    }

    memset(rndis_class, 0, sizeof(struct usbh_rndis));
    rndis_class->hport = hport;
    rndis_class->ctrl_intf = intf;
    rndis_class->data_intf = (uint8_t)(intf + 1U);
    hport->config.intf[intf].priv = rndis_class;
    hport->config.intf[intf + 1U].priv = NULL;

    if (g_rndis_ctrl_mutex == NULL) {
        g_rndis_ctrl_mutex = usb_osal_mutex_create();
        if (g_rndis_ctrl_mutex == NULL) {
            ret = -USB_ERR_NOMEM;
            goto error_out;
        }
    }

    /* 与官方 RNDIS 驱动一致: 只按方向取 IN/OUT, 不强制 bmAttributes 必须是 bulk,
     * 个别 4G 模块的数据接口描述符里端点属性不规范。 */
    for (uint8_t i = 0; i < num_ep; i++) {
        ep_desc = &hport->config.intf[intf + 1U].altsetting[altsetting].ep[i].ep_desc;
        if (ep_desc->bEndpointAddress & 0x80U) {
            if (rndis_class->bulkin == NULL) {
                USBH_EP_INIT(rndis_class->bulkin, ep_desc);
            }
        } else {
            if (rndis_class->bulkout == NULL) {
                USBH_EP_INIT(rndis_class->bulkout, ep_desc);
            }
        }
    }
    if ((rndis_class->bulkin == NULL) || (rndis_class->bulkout == NULL)) {
        USB_LOG_ERR("rndis data intf %u missing IN/OUT endpoint\r\n", (unsigned)rndis_class->data_intf);
        ret = -USB_ERR_INVAL;
        goto error_out;
    }
    if (altsetting != 0U) {
        USB_LOG_WRN("Select rndis data altsetting: %u\r\n", (unsigned)altsetting);
        (void)usbh_set_interface(hport, rndis_class->data_intf, altsetting);
    }

    /* 上板诊断: 当前工程日志级别为 WARNING, 因此关键进度用 WRN 打印, 保证串口能看到 */
    USB_LOG_WRN("RNDIS control intf %u (%02x/%02x/%02x), data intf %u, ep 0x%02x/0x%02x\r\n",
                 (unsigned)intf,
                 hport->config.intf[intf].altsetting[0].intf_desc.bInterfaceClass,
                 hport->config.intf[intf].altsetting[0].intf_desc.bInterfaceSubClass,
                 hport->config.intf[intf].altsetting[0].intf_desc.bInterfaceProtocol,
                 (unsigned)rndis_class->data_intf,
                 rndis_class->bulkin->bEndpointAddress,
                 rndis_class->bulkout->bEndpointAddress);

    g_rndis_diag_stage = 2;
    ret = usbh_rndis_init_msg_transfer(rndis_class);
    if (ret < 0) {
        USB_LOG_ERR("rndis initialize failed: %d\r\n", ret);
        goto error_out;
    }
    g_rndis_diag_stage = 3;

    /* INITIALIZE_CMPLT 已经握手成功, 后续 OID 只作信息用途。
     * 上一版把 OID_GEN_SUPPORTED_LIST 失败当致命错误并遍历全部 OID 查询, 任一模块对该 OID
     * 返回 NOT_SUPPORTED/格式不符就会放弃枚举(上板表现为 USB 网卡未就绪), 且几十次控制传输
     * 在单通道全速 USB 上耗时过长。这里改成: 失败只记录, 只查 DHCP/ARP 唯一必需的 MAC。 */
    data_len = 0;
    ret = usbh_rndis_query_msg_transfer(rndis_class, OID_GEN_SUPPORTED_LIST, 0U,
                                        (uint8_t *)s_oid_supported, sizeof(s_oid_supported), &data_len);
    if (ret < 0) {
        USB_LOG_WRN("rndis OID_GEN_SUPPORTED_LIST unsupported, ret=%d(continue)\r\n", ret);
    }
    oid_num = data_len / 4U;
    if (oid_num > RNDIS_OID_SUPPORTED_MAX) {
        oid_num = RNDIS_OID_SUPPORTED_MAX;
    }
    USB_LOG_WRN("rndis supported OID num: %u\r\n", (unsigned)oid_num);

    ret = usbh_rndis_query_msg_transfer(rndis_class, OID_802_3_CURRENT_ADDRESS, 6U, data, sizeof(data), &data_len);
    if ((ret == 0) && (data_len >= 6U)) {
        memcpy(rndis_class->mac, data, 6U);
    } else {
        USB_LOG_WRN("rndis MAC query failed, ret=%d len=%u\r\n", ret, (unsigned)data_len);
    }

    /* MAC 必须有效: 模块不支持 OID 或返回全 0 时, 用本地管理地址兜底, 否则 DHCP/ARP 无法工作 */
    {
        uint8_t j;
        for (j = 0; j < 6U; j++) {
            if (rndis_class->mac[j] != 0U) {
                break;
            }
        }
        if (j == 6U) {
            uint8_t fallback_mac[6] = { 0x02, 0x00, 0x00, 0x52, 0x4E, 0x44 };
            USB_LOG_WRN("rndis MAC empty, use fallback local MAC\r\n");
            memcpy(rndis_class->mac, fallback_mac, 6U);
        }
    }

    g_rndis_diag_stage = 4;

    /* 包过滤与组播列表设置失败不视为致命错误: 部分模块只实现查询 OID */
    if (usbh_rndis_set_msg_transfer(rndis_class, OID_GEN_CURRENT_PACKET_FILTER,
                                    (const uint8_t *)&packet_filter, 4U) < 0) {
        USB_LOG_WRN("rndis set packet filter failed\r\n");
    }
    if (usbh_rndis_set_msg_transfer(rndis_class, OID_802_3_MULTICAST_LIST, multicast_list, 6U) < 0) {
        USB_LOG_WRN("rndis set multicast list failed\r\n");
    }

    USB_LOG_WRN("rndis MAC address %02x:%02x:%02x:%02x:%02x:%02x\r\n",
                rndis_class->mac[0], rndis_class->mac[1], rndis_class->mac[2],
                rndis_class->mac[3], rndis_class->mac[4], rndis_class->mac[5]);

    /* 与 ECM 驱动一致: 不等 INDICATE_STATUS/媒体连接通知, 直接置为已连接。
     * ML307R 不上报该通知, 链路是否真正可用由 DHCP 能否拿到地址反映。 */
    rndis_class->connect_status = true;

    g_rndis_diag_stage = 5;
    strncpy(hport->config.intf[intf].devname, DEV_FORMAT, CONFIG_USBHOST_DEV_NAMELEN);
    USB_LOG_WRN("Register RNDIS Class:%s, start DHCP\r\n", hport->config.intf[intf].devname);
    usbh_rndis_run(rndis_class);
    g_rndis_diag_stage = 6;
    return 0;

error_out:
    g_rndis_diag_err = (int16_t)ret;
    g_rndis_diag_stage |= 0x80U;
    rndis_class->hport = NULL;
    hport->config.intf[intf].priv = NULL;
    memset(rndis_class, 0, sizeof(struct usbh_rndis));
    return ret;
}

static int usbh_rndis_disconnect(struct usbh_hubport *hport, uint8_t intf)
{
    struct usbh_rndis *rndis_class = (struct usbh_rndis *)hport->config.intf[intf].priv;

    if (rndis_class != NULL) {
        if (rndis_class->bulkin != NULL) {
            usbh_kill_urb(&rndis_class->bulkin_urb);
        }
        if (rndis_class->bulkout != NULL) {
            usbh_kill_urb(&rndis_class->bulkout_urb);
        }

        if (hport->config.intf[intf].devname[0] != '\0') {
            usb_osal_thread_schedule_other();
            USB_LOG_INFO("Unregister RNDIS Class:%s\r\n", hport->config.intf[intf].devname);
            usbh_rndis_stop(rndis_class);
        }

        /* 先置空 hport, 让异步发送线程丢弃在途 pbuf, 不再用已释放的端点提交 URB */
        rndis_class->hport = NULL;
        memset(rndis_class, 0, sizeof(struct usbh_rndis));
    }
    return 0;
}

/* 一个 USB 批量传输里可能聚合多条 RNDIS_PACKET_MSG, 逐条解析并做越界保护 */
static void usbh_rndis_parse_rx(uint8_t *buf, uint32_t len)
{
    uint32_t offset = 0;

    while (len >= sizeof(rndis_data_packet_t)) {
        rndis_data_packet_t temp;
        rndis_data_packet_t *pmsg = (rndis_data_packet_t *)(buf + offset);
        uint32_t data_abs;

        /* 包头可能未按 4 字节对齐(前一条消息长度非 4 的倍数) */
        if (offset & 0x3U) {
            usb_memcpy(&temp, pmsg, sizeof(rndis_data_packet_t));
            pmsg = &temp;
        }

        if (pmsg->MessageType != REMOTE_NDIS_PACKET_MSG) {
            USB_LOG_ERR("Error rndis packet message, offset:%u, remain:%u\r\n", (unsigned)offset, (unsigned)len);
            break;
        }
        if ((pmsg->MessageLength < sizeof(rndis_data_packet_t)) || (pmsg->MessageLength > len)) {
            USB_LOG_ERR("Error rndis message length:%u, remain:%u\r\n", (unsigned)pmsg->MessageLength, (unsigned)len);
            break;
        }

        /* DataOffset 从 RequestId 字段(消息头第 8 字节)起算 */
        data_abs = sizeof(rndis_generic_msg_t) + pmsg->DataOffset;
        if ((data_abs + pmsg->DataLength) > pmsg->MessageLength) {
            USB_LOG_ERR("Error rndis data length:%u, msglen:%u\r\n",
                        (unsigned)pmsg->DataLength, (unsigned)pmsg->MessageLength);
            break;
        }

        if ((pmsg->DataLength >= 14U) && (pmsg->DataLength <= 1514U)) {
            usbh_rndis_eth_input(buf + offset + data_abs, pmsg->DataLength);
        } else {
            USB_LOG_DBG("rndis skip short/long frame len=%u\r\n", (unsigned)pmsg->DataLength);
        }

        offset += pmsg->MessageLength;
        len -= pmsg->MessageLength;

        /* 尾部可能带 1 字节短包(消息长度恰为 wMaxPacketSize 整数倍时) */
        if (len < 4U) {
            break;
        }
    }
}

void usbh_rndis_rx_thread(CONFIG_USB_OSAL_THREAD_SET_ARGV)
{
    uint32_t rx_length;
    uint32_t err_cnt = 0;
    int ret;

    (void)CONFIG_USB_OSAL_THREAD_GET_ARGV;
    USB_LOG_INFO("Create rndis rx thread\r\n");

    if (usbh_find_class_instance(DEV_FORMAT) == NULL) {
        goto delete;
    }

    while (1) {
        if ((g_rndis_class.hport == NULL) || (g_rndis_class.bulkin == NULL)) {
            break;
        }

        usbh_bulk_urb_fill(&g_rndis_class.bulkin_urb, g_rndis_class.hport, g_rndis_class.bulkin,
                           g_rndis_rx_buffer, CONFIG_USBHOST_RNDIS_ETH_MAX_RX_SIZE,
                           USB_OSAL_WAITING_FOREVER, NULL, NULL);
        ret = usbh_submit_urb(&g_rndis_class.bulkin_urb);
        if (ret < 0) {
            if (ret == -USB_ERR_NAK) {
                /* 单通道主机上让出通道, 否则 OUT 传输一直拿不到通道 */
                usb_osal_msleep(2);
                continue;
            }

            /* 与 ECM 一致: 单次错误绝不能让接收线程退出, 连续失败约 5 秒才认为设备真掉线 */
            if (++err_cnt >= 500U) {
                USB_LOG_ERR("rndis bulkin failed %u times, err=%d\r\n", (unsigned)err_cnt, ret);
                break;
            }
            usb_osal_msleep(10);
            continue;
        }

        err_cnt = 0;
        rx_length = g_rndis_class.bulkin_urb.actual_length;
        if (rx_length == 0U) {
            continue;
        }
        if (rx_length > CONFIG_USBHOST_RNDIS_ETH_MAX_RX_SIZE) {
            USB_LOG_ERR("rndis rx overflow %u\r\n", (unsigned)rx_length);
            continue;
        }
        if ((g_rndis_diag_stage & 0x80U) == 0U) {
            g_rndis_diag_stage = 7;     /* 已收到首个 RNDIS 数据包 */
        }
        usbh_rndis_parse_rx(g_rndis_rx_buffer, rx_length);
    }

    // clang-format off
delete:
    USB_LOG_INFO("Delete rndis rx thread\r\n");
    usbh_rndis_rx_gone();        /* 允许下次枚举时重新创建接收线程 */
    usb_osal_thread_delete(NULL);
    // clang-format on
}

int usbh_rndis_eth_output(struct pbuf *p)
{
    uint16_t next;

    if (g_rndis_tx_sem == NULL) {
        return -USB_ERR_NODEV;       /* 发送线程还没起来(未枚举完成) */
    }
    if (p == NULL) {
        return -USB_ERR_INVAL;
    }
    if ((p->tot_len < 14U) || (p->tot_len > 1514U)) {
        return -USB_ERR_INVAL;
    }

    next = (uint16_t)((g_rndis_txq_head + 1U) % RNDIS_TXQ_NUM);
    if (next == g_rndis_txq_tail) {
        return -USB_ERR_NOMEM;
    }
    pbuf_ref(p);
    g_rndis_txq[g_rndis_txq_head] = p;
    g_rndis_txq_head = next;
    usb_osal_sem_give(g_rndis_tx_sem);
    return 0;
}

void usbh_rndis_tx_thread(CONFIG_USB_OSAL_THREAD_SET_ARGV)
{
    (void)CONFIG_USB_OSAL_THREAD_GET_ARGV;
    USB_LOG_INFO("Create rndis tx thread\r\n");

    for (;;) {
        if (usb_osal_sem_take(g_rndis_tx_sem, USB_OSAL_WAITING_FOREVER) != 0) {
            continue;
        }
        while (g_rndis_txq_tail != g_rndis_txq_head) {
            uint16_t slot = g_rndis_txq_tail;
            struct pbuf *p = g_rndis_txq[slot];
            struct pbuf *q;
            uint8_t *buf;
            rndis_data_packet_t *hdr;
            uint16_t mps;
            uint32_t len;

            g_rndis_txq[slot] = NULL;
            g_rndis_txq_tail = (uint16_t)((slot + 1U) % RNDIS_TXQ_NUM);

            if (p == NULL) {
                continue;
            }

            if ((g_rndis_class.hport != NULL) && (g_rndis_class.bulkout != NULL)) {
                hdr = (rndis_data_packet_t *)g_rndis_tx_buffer;
                memset(hdr, 0, sizeof(rndis_data_packet_t));
                buf = g_rndis_tx_buffer + sizeof(rndis_data_packet_t);
                for (q = p; q != NULL; q = q->next) {
                    usb_memcpy(buf, q->payload, q->len);
                    buf += q->len;
                }

                hdr->MessageType = REMOTE_NDIS_PACKET_MSG;
                hdr->MessageLength = sizeof(rndis_data_packet_t) + p->tot_len;
                hdr->DataOffset = sizeof(rndis_data_packet_t) - sizeof(rndis_generic_msg_t);
                hdr->DataLength = p->tot_len;

                len = hdr->MessageLength;
                mps = (uint16_t)USB_GET_MAXPACKETSIZE(g_rndis_class.bulkout->wMaxPacketSize);
                /* 消息长度恰为 wMaxPacketSize 整数倍时, 追加 1 字节短包通知设备传输结束 */
                if ((mps != 0U) && ((len % mps) == 0U)) {
                    g_rndis_tx_buffer[len] = 0U;
                    len += 1U;
                }

                usbh_bulk_urb_fill(&g_rndis_class.bulkout_urb, g_rndis_class.hport, g_rndis_class.bulkout,
                                   g_rndis_tx_buffer, len, 1000, NULL, NULL);
                if (usbh_submit_urb(&g_rndis_class.bulkout_urb) < 0) {
                    USB_LOG_ERR("rndis tx thread fail len=%u\r\n", (unsigned)len);
                }
            }
            /* 模块已拔出/重枚举: 直接丢弃。两种情况都释放在 eth_output 里挂的引用 */
            pbuf_free(p);
        }
    }
}

void usbh_rndis_tx_start(void)
{
    if (g_rndis_tx_sem != NULL) {
        return;
    }
    g_rndis_tx_sem = usb_osal_sem_create(0);
    if (g_rndis_tx_sem == NULL) {
        USB_LOG_ERR("rndis tx sem create failed\r\n");
        return;
    }
    usb_osal_thread_create("usbh_rndis_tx", 2048, CONFIG_USBHOST_PSC_PRIO + 1, usbh_rndis_tx_thread, NULL);
}

static const struct usbh_class_driver rndis_class_driver = {
    .driver_name = "rndis",
    .connect = usbh_rndis_connect,
    .disconnect = usbh_rndis_disconnect
};

/* 标准 RNDIS: Wireless / Radio Frequency / RNDIS */
CLASS_INFO_DEFINE const struct usbh_class_info rndis_class_info = {
    .match_flags = USB_CLASS_MATCH_INTF_CLASS | USB_CLASS_MATCH_INTF_SUBCLASS | USB_CLASS_MATCH_INTF_PROTOCOL,
    .bInterfaceClass = USB_DEVICE_CLASS_WIRELESS,
    .bInterfaceSubClass = 0x01,
    .bInterfaceProtocol = 0x03,
    .id_table = NULL,
    .class_driver = &rndis_class_driver
};

/* 部分 4G 模块/手机把 RNDIS 控制口枚举成 CDC-ACM(protocol 0xff) 或 MISC(0xef/0x04/0x01),
 * 连接函数会校验数据接口必须带 bulk 端点, 不会误把 AT 串口当成网卡。 */
CLASS_INFO_DEFINE const struct usbh_class_info rndis_cdcacm_class_info = {
    .match_flags = USB_CLASS_MATCH_INTF_CLASS | USB_CLASS_MATCH_INTF_SUBCLASS | USB_CLASS_MATCH_INTF_PROTOCOL,
    .bInterfaceClass = USB_DEVICE_CLASS_CDC,
    .bInterfaceSubClass = CDC_ABSTRACT_CONTROL_MODEL,
    .bInterfaceProtocol = 0xff,
    .id_table = NULL,
    .class_driver = &rndis_class_driver
};

CLASS_INFO_DEFINE const struct usbh_class_info rndis_android_class_info = {
    .match_flags = USB_CLASS_MATCH_INTF_CLASS | USB_CLASS_MATCH_INTF_SUBCLASS | USB_CLASS_MATCH_INTF_PROTOCOL,
    .bInterfaceClass = USB_DEVICE_CLASS_MISC,
    .bInterfaceSubClass = 0x04,
    .bInterfaceProtocol = 0x01,
    .id_table = NULL,
    .class_driver = &rndis_class_driver
};

/* 兜底: 部分 4G 模块把 RNDIS 控制口枚举成厂商自定义类(0xff/0x00/0x00), 上面三种都匹配不到。
 * 只匹配接口 0 且不限制 class, 由 connect 自行校验数据接口端点;
 * 前面已有更具体的类驱动会优先命中(ECM / 标准 RNDIS / hub), 不会抢别的设备。 */
CLASS_INFO_DEFINE const struct usbh_class_info rndis_intf0_class_info = {
    .match_flags = USB_CLASS_MATCH_INTF_NUM,
    .bInterfaceClass = 0,
    .bInterfaceSubClass = 0,
    .bInterfaceProtocol = 0,
    .bInterfaceNumber = 0,
    .id_table = NULL,
    .class_driver = &rndis_class_driver
};
