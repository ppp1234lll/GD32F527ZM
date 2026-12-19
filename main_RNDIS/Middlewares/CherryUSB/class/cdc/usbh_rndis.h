/*
*********************************************************************************************************
*    函 数 名: USB 主机 RNDIS 网卡驱动接口(4G 模块)
*    功能说明: usbh_rndis.h
*    形    参: V1.0
*    返 回 值: 声明 RNDIS 类实例、lwIP 对接回调与异步发送队列接口
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-03   zb/zh    从 CherryUSB v1.6.1 class/wireless/usbh_rndis.h 移植, 发送接口改为 pbuf 引用队列
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/
/*
 * Copyright (c) 2022, sakumisu
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef USBH_RNDIS_H
#define USBH_RNDIS_H

#include "usb_cdc.h"

struct usbh_rndis {
    struct usbh_hubport *hport;
    struct usb_endpoint_descriptor *bulkin;  /* Bulk IN endpoint */
    struct usb_endpoint_descriptor *bulkout; /* Bulk OUT endpoint */
    struct usbh_urb bulkin_urb;
    struct usbh_urb bulkout_urb;

    uint8_t ctrl_intf; /* RNDIS control interface number */
    uint8_t data_intf; /* RNDIS data interface number */
    uint8_t minor;

    uint32_t request_id;
    uint32_t max_transfer_pkts;
    uint32_t max_transfer_size;
    uint32_t link_speed;
    bool connect_status;
    uint8_t mac[6];

    void *user_data;
};

#ifdef __cplusplus
extern "C" {
#endif

struct pbuf;

int usbh_rndis_get_connect_status(struct usbh_rndis *rndis_class);
int usbh_rndis_keepalive(struct usbh_rndis *rndis_class);

void usbh_rndis_run(struct usbh_rndis *rndis_class);
void usbh_rndis_stop(struct usbh_rndis *rndis_class);

/* 发送一帧(以太网帧): 只在 pbuf 上多挂一个引用排进发送队列, 返回后调用方照常 pbuf_free 自己的引用;
 * RNDIS 44 字节包头由发送线程在提交 USB 传输前填充, 发完释放本层的引用。
 * 返回 0 成功, 负值为 USB_ERR_xxx(队列满返回 -USB_ERR_NOMEM) */
int usbh_rndis_eth_output(struct pbuf *p);
void usbh_rndis_eth_input(uint8_t *buf, uint32_t buflen);
void usbh_rndis_rx_thread(CONFIG_USB_OSAL_THREAD_SET_ARGV);
void usbh_rndis_tx_thread(CONFIG_USB_OSAL_THREAD_SET_ARGV);
void usbh_rndis_tx_start(void);
/* RNDIS 接收线程退出时调用, 允许下次枚举时重新创建 */
void usbh_rndis_rx_gone(void);

#ifdef __cplusplus
}
#endif

#endif /* USBH_RNDIS_H */
