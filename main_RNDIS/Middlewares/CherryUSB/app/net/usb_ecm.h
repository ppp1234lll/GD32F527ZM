/*
*********************************************************************************************************
*    函 数 名: USB主机驱动(CherryUSB, 驱动 ML307R 4G 模块 ECM 网卡)接口
*    功能说明: usb_ecm.h
*    形    参: V1.9
*    返 回 值: 提供 USB 主机初始化、4G 网卡(ECM/RNDIS)就绪/IP 查询与枚举诊断
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-11-27   zb/zh    新增, 参考 testUSB 工程移植
*        V1.1    2026-11-27   zb/zh    由 APP/Driver 迁入 CherryUSB/app/net, 与例程目录结构一致
*        V1.2    2026-11-27   zb/zh    文件名由 usb_host 改为 usb_ecm
*        V1.3    2026-11-27   zb/zh    初始化前后打印剩余堆, 便于判断 usbh_initialize 是否返回
*        V1.4    2026-11-27   zb/zh    增加 ECM 网卡就绪/IP/netif索引查询, 供 gsm_ecm.c 使用
*        V1.5    2026-11-27   zb/zh    注释同步: ECM 业务文件改名 gsm_ecm.c
*        V1.6    2026-11-28   zb/zh    打印精简(实现见 usb_ecm.c)
*        V1.7    2026-11-28   zb/zh    增加 ECM 网关/MAC 查询, 供网页无线网络页显示
*        V1.8    2026-12-04   zb/zh    声明 usb_4g_active_mode(), 供网页显示实际枚举的 4G 网卡类型
*        V1.9    2026-12-04   zb/zh    声明 usb_4g_get_diag(), 供网页显示 RNDIS 枚举阶段诊断
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/
#ifndef _USB_ECM_H_
#define _USB_ECM_H_

#include <stdint.h>

/* USB 主机初始化: 必须在 lwIP(tcpip_init) 之后、4G 模块上电之前调用, 只调用一次 */
void usb_host_init(void);

/* 是否已完成初始化: 1-已初始化 0-未初始化 */
uint8_t usb_host_is_inited(void);

/* ECM 网卡是否已就绪(链路 UP 且 DHCP 拿到非 0 地址): 1-就绪 0-未就绪 */
uint8_t usb_ecm_link_ready(void);
/* 实际枚举出来的 4G 网卡类型: 0=无 1=CDC-ECM 2=RNDIS */
uint8_t usb_4g_active_mode(void);
/* RNDIS 枚举阶段诊断字符串(no class / intf xx:xx:xx / init ok / dhcp... / rx ok / fail@N eXX) */
void usb_4g_get_diag(char *buf, uint16_t len);

/* 读取 ECM 网卡 IPv4 地址: 1-成功 0-未就绪; buf 建议至少 16 字节 */
uint8_t usb_ecm_get_ip(char *buf, uint8_t len);

/* ECM 网卡在 lwIP 中的接口索引(netconn_bind_if 用): 0-未就绪 */
uint8_t usb_ecm_get_netif_index(void);

/* 读取 ECM 网卡网关: 1-成功 0-未就绪 */
uint8_t usb_ecm_get_gateway(char *buf, uint8_t len);

/* 读取 ECM 网卡 MAC(XX:XX:XX:XX:XX:XX): 1-成功 0-未就绪 */
uint8_t usb_ecm_get_mac(char *buf, uint8_t len);

#endif
