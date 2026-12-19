/*
 * Copyright (c) 2024, sakumisu
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef USBH_CDC_ECM_H
#define USBH_CDC_ECM_H

#include "usb_cdc.h"

struct usbh_cdc_ecm {
    struct usbh_hubport *hport;
    struct usb_endpoint_descriptor *bulkin;  /* Bulk IN endpoint */
    struct usb_endpoint_descriptor *bulkout; /* Bulk OUT endpoint */
    struct usb_endpoint_descriptor *intin;   /* Interrupt IN endpoint */
    struct usbh_urb bulkout_urb; /* Bulk out endpoint */
    struct usbh_urb bulkin_urb; /* Bulk IN endpoint */
    struct usbh_urb intin_urb; /* Interrupt IN endpoint */

    uint8_t ctrl_intf; /* Control interface number */
    uint8_t data_intf; /* Data interface number */
    uint8_t minor;

    uint8_t mac[6];
    bool connect_status;
    uint16_t max_segment_size;
    uint32_t speed[2];

    void *user_data;
};

#ifdef __cplusplus
extern "C" {
#endif

struct pbuf;

int usbh_cdc_ecm_get_connect_status(struct usbh_cdc_ecm *cdc_ecm_class);

void usbh_cdc_ecm_run(struct usbh_cdc_ecm *cdc_ecm_class);
void usbh_cdc_ecm_stop(struct usbh_cdc_ecm *cdc_ecm_class);

/* 发送一帧(以太网帧): 只在 pbuf 上多挂一个引用排进发送队列, 返回后调用方照常 pbuf_free 自己的引用;
 * 帧内容由发送线程在提交 USB 传输前汇总拷进 URB 缓冲, 发完释放本层的引用。
 * 返回 0 成功, 负值为 USB_ERR_xxx(队列满返回 -USB_ERR_NOMEM, 这一帧没排上) */
int usbh_cdc_ecm_eth_output(struct pbuf *p);
void usbh_cdc_ecm_eth_input(uint8_t *buf, uint32_t buflen);
void usbh_cdc_ecm_rx_thread(CONFIG_USB_OSAL_THREAD_SET_ARGV);
void usbh_cdc_ecm_tx_thread(CONFIG_USB_OSAL_THREAD_SET_ARGV);
void usbh_cdc_ecm_tx_start(void);
/* ECM 接收线程退出时调用, 允许下次枚举重新创建 */
void usbh_cdc_ecm_rx_gone(void);

#ifdef __cplusplus
}
#endif

#endif /* USBH_CDC_ECM_H */
