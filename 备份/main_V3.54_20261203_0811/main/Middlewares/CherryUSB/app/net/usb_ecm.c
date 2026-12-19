/*
*********************************************************************************************************
*    函 数 名: USB主机驱动(CherryUSB, 驱动 ML307R 4G 模块 ECM 网卡)
*    功能说明: usb_ecm.c
*    形    参: V1.7
*    返 回 值: 初始化 CherryUSB 主机栈, 注册 USB 事件打印
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-11-27   zb/zh    新增, 参考 testUSB 工程移植(GD32F527 USBHS)
*        V1.1    2026-11-27   zb/zh    由 APP/Driver 迁入 CherryUSB/app/net, 与例程目录结构一致
*        V1.2    2026-11-27   zb/zh    文件名由 usb_host 改为 usb_ecm
*        V1.3    2026-11-27   zb/zh    初始化前后打印剩余堆, 便于判断 usbh_initialize 是否返回
*        V1.4    2026-11-27   zb/zh    增加 ECM 网卡就绪/IP/netif索引查询接口(gsm_ecm.c 使用)
*        V1.5    2026-11-27   zb/zh    注释同步: ECM 业务文件改名 gsm_ecm.c
*        V1.6    2026-11-28   zb/zh    精简打印: 只保留主机初始化完成与设备插拔事件
*        V1.7    2026-11-28   zb/zh    增加 ECM 网关/MAC 查询接口
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/

#include "main.h"
#include "gd32f527.h"
#include "usb_ecm.h"
#include "usbh_core.h"
#include "lwip/netif.h"
#include "lwip/ip_addr.h"

/* ECM 网卡(lwIP)由 usbh_lwip.c 注册, 这里只做状态查询 */
extern struct netif g_cdc_ecm_netif;

#define USB_HOST_BUSID      0            /* USB 主机总线号 */
#define USB_HOST_REG_BASE   USBHS_BASE   /* 4G 模块接 USBHS(PB14/PB15) */

static volatile uint8_t s_usb_host_inited = 0;

/*
*********************************************************************************************************
*	函 数 名: usb_host_event_handler
*	功能说明: USB 主机事件回调(设备接入/拔出/配置完成等)
*	形    参: busid : 总线号, hub_index/hub_port : 端口, intf : 接口号, event : 事件
*	返 回 值: 无
*********************************************************************************************************
*/
static void usb_host_event_handler(uint8_t busid, uint8_t hub_index, uint8_t hub_port, uint8_t intf, uint8_t event)
{
    switch(event)
    {
        case USBH_EVENT_DEVICE_CONNECTED:
            printf("[USB] dev connected\r\n");
            break;

        case USBH_EVENT_DEVICE_DISCONNECTED:
            printf("[USB] dev disconnected\r\n");
            break;

        default:
            break;
    }
}

/*
*********************************************************************************************************
*	函 数 名: usb_host_init
*	功能说明: 初始化 USB 主机(驱动 4G 模块 ECM 网卡)
*	形    参: 无
*	返 回 值: 无
*	注    意: 必须在 lwIP 的 tcpip_init() 之后调用(ECM 网卡注册 netif/DHCP 要用到 tcpip 线程),
*	          且只需调用一次; 内部创建的 USB 线程依赖 FreeRTOS 调度器已启动。
*********************************************************************************************************
*/
void usb_host_init(void)
{
    if(s_usb_host_inited)
    {
        return;
    }

    s_usb_host_inited = 1;
    usbh_initialize(USB_HOST_BUSID, USB_HOST_REG_BASE, usb_host_event_handler);
    printf("[USB] host init ok, free heap=%u\r\n", (unsigned)xPortGetFreeHeapSize());
}

/*
*********************************************************************************************************
*	函 数 名: usb_host_is_inited
*	功能说明: 查询 USB 主机是否已初始化
*	形    参: 无
*	返 回 值: 1-已初始化 0-未初始化
*********************************************************************************************************
*/
uint8_t usb_host_is_inited(void)
{
    return s_usb_host_inited;
}

/*
*********************************************************************************************************
*	函 数 名: usb_ecm_link_ready
*	功能说明: 查询 ECM 网卡是否可用(链路 UP 且已通过 DHCP 拿到地址)
*	形    参: 无
*	返 回 值: 1-可用 0-不可用
*********************************************************************************************************
*/
uint8_t usb_ecm_link_ready(void)
{
    if(netif_is_up(&g_cdc_ecm_netif) == 0)
    {
        return 0;
    }
    return (uint8_t)(ip4_addr_isany_val(*netif_ip4_addr(&g_cdc_ecm_netif)) == 0);
}

/*
*********************************************************************************************************
*	函 数 名: usb_ecm_get_ip
*	功能说明: 获取 ECM 网卡 IPv4 地址(点分十进制)
*	形    参: buf : 输出缓冲; len : 缓冲长度(建议 >= 16)
*	返 回 值: 1-成功 0-网卡未就绪
*********************************************************************************************************
*/
uint8_t usb_ecm_get_ip(char *buf, uint8_t len)
{
    if((buf == NULL) || (len < 8))
    {
        return 0;
    }
    buf[0] = '\0';
    if(usb_ecm_link_ready() == 0)
    {
        return 0;
    }
    ip4addr_ntoa_r(netif_ip4_addr(&g_cdc_ecm_netif), buf, len);
    return 1;
}

/*
*********************************************************************************************************
*	函 数 名: usb_ecm_get_netif_index
*	功能说明: 获取 ECM 网卡在 lwIP 中的接口索引(用于 netconn_bind_if)
*	形    参: 无
*	返 回 值: 接口索引, 0 表示未就绪
*********************************************************************************************************
*/
uint8_t usb_ecm_get_netif_index(void)
{
    if(usb_ecm_link_ready() == 0)
    {
        return 0;
    }
    return netif_get_index(&g_cdc_ecm_netif);
}

/*
*********************************************************************************************************
*	函 数 名: usb_ecm_get_gateway
*	功能说明: 获取 ECM 网卡网关(点分十进制)
*	形    参: buf : 输出缓冲; len : 缓冲长度(建议 >= 16)
*	返 回 值: 1-成功 0-网卡未就绪
*********************************************************************************************************
*/
uint8_t usb_ecm_get_gateway(char *buf, uint8_t len)
{
    if((buf == NULL) || (len < 8))
    {
        return 0;
    }
    buf[0] = '\0';
    if(usb_ecm_link_ready() == 0)
    {
        return 0;
    }
    ip4addr_ntoa_r(netif_ip4_gw(&g_cdc_ecm_netif), buf, len);
    return 1;
}

/*
*********************************************************************************************************
*	函 数 名: usb_ecm_get_mac
*	功能说明: 获取 ECM 网卡 MAC 地址(XX:XX:XX:XX:XX:XX)
*	形    参: buf : 输出缓冲; len : 缓冲长度(建议 >= 18)
*	返 回 值: 1-成功 0-网卡未就绪
*********************************************************************************************************
*/
uint8_t usb_ecm_get_mac(char *buf, uint8_t len)
{
    uint8_t *mac;

    if((buf == NULL) || (len < 18))
    {
        return 0;
    }
    buf[0] = '\0';
    if(usb_ecm_link_ready() == 0)
    {
        return 0;
    }
    mac = g_cdc_ecm_netif.hwaddr;
    snprintf(buf, len, "%02X:%02X:%02X:%02X:%02X:%02X",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    return 1;
}
