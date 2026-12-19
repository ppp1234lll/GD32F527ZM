/**
  ******************************************************************************
  * @file    LwIP/LwIP_HTTP_Server_Netconn_RTOS/Inc/lwipopts.h
  * @author  MCD Application Team
  * @brief   lwIP Options Configuration.
  ******************************************************************************
  * @attention
  * Copyright (c) 2017 STMicroelectronics.
  * All rights reserved.
  * This software is licensed under terms that can be found in the LICENSE file
  * in the root directory of this software component.
  * If no LICENSE file comes with this software, it is provided AS-IS.
  ******************************************************************************
  */

/*
*********************************************************************************************************
*    函 数 名: lwIP 配置
*    功能说明: lwipopts.h
*    形    参: V1.8
*    返 回 值: lwIP 2.2.1 编译期配置
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-11-27   zb/zh    使能 DHCP 与 core locking input, PBUF_POOL_BUFSIZE 改 1600 以适配 USB ECM 网卡
*        V1.1    2026-11-28   zb/zh    新增 LWIP_HOOK_IP4_ROUTE 路由钩子, 组播/广播报文固定走有线网口, 修复 4G 起来后大华摄像机搜索、print 组播失效
*        V1.2    2026-11-28   zb/zh    为 4G 隧道客户端扩容: MEMP_NUM_NETCONN 8→16, MEMP_NUM_TCP_PCB 6→14, PBUF_POOL_SIZE 50→64
*        V1.3    2026-11-28   zb/zh    打开 LWIP_NETIF_LOOPBACK, 支持隧道转发到单片机自身 web(127.0.0.1:80)
*        V1.4    2026-11-28   zb/zh    试验 MEM_SIZE 30K→48K 未改善隧道收包停摆, 已回退为 30K(问题根因是 ECM 发送阻塞, 见 usbh_cdc_ecm.c V1.1)
*        V1.5    2026-11-28   zb/zh    MEM_SIZE 30K→128K(隧道发送缓冲因堆内无大块连续空间永久堵死, 见 cam_tunnel.c V1.4;
                                      64K 时 4 路浏览器并发仍会把堆占满导致页面截断);
*                                      只打开 mem 统计供隧道诊断打印
*        V1.6    2026-11-30   zb/zh    MEM_SIZE 128K→256K: 实测 4 路浏览器并发传首页时堆峰值 118.5K, httpd 偶发因内存不足
*                                      中途放弃页面导致页面截断; 设备单机最多 6 路并发, 留足余量
*        V1.7    2026-12-03   zb/zh    按实际单浏览器+单隧道转发场景收敛 lwIP 内存：MEM_SIZE 256K→96K、PBUF_POOL_SIZE 64→36、
*                                      TCP_SND_BUF 11→6*MSS、TCP_SND_QUEUELEN 8x→4x、MEMP_NUM_TCP_SEG 150→64、TCP_WND 30→12*MSS，
*                                      释放 AHB SRAM 约 206 KB
*        V1.8    2026-12-03   zb/zh    修复经 4G 隧道打开大华页面慢: 隧道连接在途上限(所有浏览器连接共用)按 6*MSS 只有约 60KB/s。
*                                      新增 TUNNEL_TCP_SND_WND(32*MSS): cam_tunnel.c 只给隧道连接放大在途上限,
*                                      TCP_SND_QUEUELEN 相应加上 窗口/MSS(24->56), MEM_SIZE 96K->128K 承载在途数据
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/
#ifndef __LWIPOPTS_H__
#define __LWIPOPTS_H__

/* -----------------------------------------------------------------------------
 * MAC Address Configuration
 * -------------------------------------------------------------------------- */
#define LWIP_CHECKSUM_CTRL_PER_NETIF        1
 
#define MAC_ADDR0   0xB8
#define MAC_ADDR1   0xAE
#define MAC_ADDR2   0x1D
#define MAC_ADDR3   0x00
#define MAC_ADDR4   0x04
#define MAC_ADDR5   0x00


/**
SYS_LIGHTWEIGHT_PROT==1:如果您确实需要任务间保护
 */
#define SYS_LIGHTWEIGHT_PROT            1

/* NO_SYS 表示无操作系统模拟层，无操作系统为1，有操作系统设置为0 
   注意这个参数设置会编译不同 */
#define NO_SYS                          0

/**
 * NO_SYS_NO_TIMERS==1: Drop support for sys_timeout when NO_SYS==1
 * Mainly for compatibility to old versions.
 */
#define NO_SYS_NO_TIMERS                0

/* ---------- 内存选项 ---------- */
/* 内存对齐，按照 4 字节对齐  */
#define MEM_ALIGNMENT                   4

/* 堆内存的大小：单浏览器访问 + 单路隧道转发 + 平台通信/上传场景。隧道连接在途上限放大到 32*MSS 后,
 * 传页面时堆上最多多出约 50KB 的在途数据(已确认即释放), 96K 余量偏紧, 取 128K */
#define MEM_SIZE                        (128*1024)

/* MEMP_NUM_PBUF: 设置内存池的数量  */
#define MEMP_NUM_PBUF                   25
#define MEMP_NUM_NETBUF                 32
/* MEMP_NUM_UDP_PCB: UDP协议控制块的数量. */
#define MEMP_NUM_UDP_PCB                4
/* MEMP_NUM_TCP_PCB: TCP的数量. (4G 隧道客户端占 1 条隧道 + 最多 6 路摄像机连接, 由 6 调到 14) */
#define MEMP_NUM_TCP_PCB                14
/* MEMP_NUM_TCP_PCB_LISTEN: 监听TCP的数量. */
#define MEMP_NUM_TCP_PCB_LISTEN         2
/* MEMP_NUM_NETCONN: netconn 数量(httpd/tcp_client/onvif/上传等共用, 含 4G 隧道客户端的 7 条, 由 8 调到 16) */
#define MEMP_NUM_NETCONN                16
/* MEMP_NUM_TCP_SEG: 同时排队的TCP段数量. 隧道连接在途 32*MSS 时占 32 个, 加其它连接的余量取 64 */
#define MEMP_NUM_TCP_SEG                64
/* MEMP_NUM_SYS_TIMEOUT: 超时模拟活动的数量. */
#define MEMP_NUM_SYS_TIMEOUT            15


/* ---------- Pbuf选项 ---------- */
/* PBUF_POOL 内存池中每个内存块数量(单目标隧道已限窗 4~6*MSS，36×1600=57.6KB 充足，较 64 省 44.8KB) */
#define PBUF_POOL_SIZE                  36
/* PBUF_POOL_BUFSIZE: pbuf池中每个pbuf的大小.
 * CherryUSB 的 usbh_lwip.c 强制要求 >= 1600(USB 网卡零拷贝收包单帧上限) */
#define PBUF_POOL_BUFSIZE               1600


/* ---------- 回环选项 ---------- */
/* LWIP_NETIF_LOOPBACK: 打开 127.0.0.1 回环(lwip_init 会自动注册 loopif)。
 * 4G 隧道"远程登录单片机自身 web"时, 隧道客户端连接 127.0.0.1:80, 需要它。
 * 打开后 LWIP_HAVE_LOOPIF = LWIP_NETIF_LOOPBACK && !LWIP_SINGLE_NETIF, 本项目为 1。 */
#define LWIP_NETIF_LOOPBACK             1


/* ---------- TCP选项 ---------- */
#define LWIP_TCP                        1
#define TCP_TTL                         255

/* 控制TCP是否应该对到达的段进行排队
   秩序。如果你的设备内存不足，定义为0。 */
#define TCP_QUEUE_OOSEQ                 0

/* TCP最大段大小 */
#define TCP_MSS                         (1500 - 40)   /* TCP_MSS = (Ethernet MTU - IP header size - TCP header size) */

/* 隧道连接(cam_tunnel.c, 4G 隧道客户端到服务器的那一条 TCP)的在途数据上限, 字节。
 * lwIP 每条连接"已递交未确认"的数据不超过 pcb->snd_buf, 吞吐 <= snd_buf / 往返时延。隧道里所有浏览器连接复用
 * 这一条 TCP, 4G 往返约 100ms 时按下面 TCP_SND_BUF(6*MSS)只有约 60KB/s(2026-12-03 实测 58KB/s)。
 * cam_tunnel.c 在连接建立后把这条连接的 snd_buf/ssthresh 改成这个值(其它连接仍用 TCP_SND_BUF)。
 * 16 位字段, 必须 <= 65535; 堆上占用约 窗口/1460 个 MSS 大小的 pbuf(32*MSS 约 50KB, 已计入 MEM_SIZE);
 * ECM 发送队列深度须不小于 窗口/MSS(usbh_cdc_ecm.c ECM_TXQ_NUM), 否则一轮突发排不进去 */
#define TUNNEL_TCP_SND_WND              (32*TCP_MSS)

/* TCP发送者缓冲区空间(字节): 单连接 6*MSS=8.76KB，降低每连接对 ram_heap 的峰值占用 */
#define TCP_SND_BUF                     (6*TCP_MSS)

/*  TCP_SND_QUEUELEN: TCP发送队列长度(pbuf 个数), 至少为 (2 * TCP_SND_BUF/TCP_MSS) = 12。
 *  隧道连接的在途上限放大到 TUNNEL_TCP_SND_WND 后每段一个 MSS 大小的 pbuf, 所以还要加上 窗口/MSS */
#define TCP_SND_QUEUELEN                ((4* TCP_SND_BUF/TCP_MSS) + (TUNNEL_TCP_SND_WND/TCP_MSS))

/* TCP接收窗口: 12*MSS=17.5KB，匹配 PBUF_POOL_SIZE=36 */
#define TCP_WND                         (12*TCP_MSS)


/* ---------- ICMP 选项 ---------- */
#define LWIP_ICMP                       1

/* ---------- DNS 选项 ---------- */
#define LWIP_DNS                        1

/* ---------- 组播 选项 ---------- */
#define LWIP_IGMP                       1    // 开启组播功能
#define LWIP_RAW                        1

/* ---------- IPv4 路由钩子 ---------- */
/* 4G ECM 网卡注册后会抢占 netif_default, 而组播/广播地址不属于任何子网,
 * lwIP 会把这类报文交给 netif_default 发往 4G, 导致 ONVIF/大华搜索、print 组播
 * 收不到. 此钩子让组播/广播报文固定走有线网口, 单播路由保持不变.
 * 参数用 void*: lwipopts.h 被 ip4_addr.h 包含, 此处不能引用 ip4_addr_t */
struct netif;
struct netif *lwip_ip4_route_hook(const void *dest);
#define LWIP_HOOK_IP4_ROUTE(dst)       lwip_ip4_route_hook(dst)

/* ---------- DHCP 选项 ---------- */
/* 4G ECM 网卡由模块内置 DHCP 服务器分配地址, 必须使能 DHCP 客户端.
 * 有线网口(ethernetif.c)仍使用静态 IP, 不受影响 */
#define LWIP_DHCP                       1

/* ---------- 内核锁选项 ---------- */
/* usbh_lwip.c 强制要求: USB 收包线程与 tcpip 线程共用一把 core lock,
 * 且收包时用 PBUF_REF 零拷贝指向 USB 缓冲, 必须加锁同步 */
#define LWIP_TCPIP_CORE_LOCKING         1
#define LWIP_TCPIP_CORE_LOCKING_INPUT   1


/* ---------- UDP 选项 ---------- */
#define LWIP_UDP                        1
#define UDP_TTL                         255


/* ---------- Statistics 选项 ---------- */
/* 2026-11-28: 只保留 mem 统计, 供隧道诊断打印堆用量与分配失败次数, 其余模块不统计 */
#define LWIP_STATS                      1
#define LINK_STATS                      0
#define ETHARP_STATS                    0
#define IPFRAG_STATS                    0
#define IP_STATS                        0
#define ICMP_STATS                      0
#define IGMP_STATS                      0
#define UDP_STATS                       0
#define TCP_STATS                       0
#define MEMP_STATS                      0
#define SYS_STATS                       0
#define DHCP_STATS                      0
#define DNS_STATS                       0
#define MEM_STATS                       1
#define LWIP_PROVIDE_ERRNO              1

/* ---------- 链接回调选项 ---------- */
/* WIP_NETIF_LINK_CALLBACK==1:支持来自接口的回调函数
   每当链接改变(例如，向下链接)
 */
#define LWIP_NETIF_LINK_CALLBACK        1
/*
   --------------------------------------
   ---------- 帧校验和选项 ----------
   --------------------------------------
*/

/* 
The STM32F4x7 allows computing and verifying the IP, UDP, TCP and ICMP checksums by hardware:
 - To use this feature let the following define uncommented.
 - To disable it and process by CPU comment the  the checksum.
*/
//#define CHECKSUM_BY_HARDWARE 


#ifdef CHECKSUM_BY_HARDWARE
  /* CHECKSUM_GEN_IP==0: Generate checksums by hardware for outgoing IP packets.*/
  #define CHECKSUM_GEN_IP                 0
  /* CHECKSUM_GEN_UDP==0: Generate checksums by hardware for outgoing UDP packets.*/
  #define CHECKSUM_GEN_UDP                0
  /* CHECKSUM_GEN_TCP==0: Generate checksums by hardware for outgoing TCP packets.*/
  #define CHECKSUM_GEN_TCP                0 
  /* CHECKSUM_CHECK_IP==0: Check checksums by hardware for incoming IP packets.*/
  #define CHECKSUM_CHECK_IP               0
  /* CHECKSUM_CHECK_UDP==0: Check checksums by hardware for incoming UDP packets.*/
  #define CHECKSUM_CHECK_UDP              0
  /* CHECKSUM_CHECK_TCP==0: Check checksums by hardware for incoming TCP packets.*/
  #define CHECKSUM_CHECK_TCP              0
  /* CHECKSUM_CHECK_ICMP==0: Check checksums by hardware for incoming ICMP packets.*/
  #define CHECKSUM_GEN_ICMP               0
#else
  /* CHECKSUM_GEN_IP==1: Generate checksums in software for outgoing IP packets.*/
  #define CHECKSUM_GEN_IP                 1
  /* CHECKSUM_GEN_UDP==1: Generate checksums in software for outgoing UDP packets.*/
  #define CHECKSUM_GEN_UDP                1
  /* CHECKSUM_GEN_TCP==1: Generate checksums in software for outgoing TCP packets.*/
  #define CHECKSUM_GEN_TCP                1
  /* CHECKSUM_CHECK_IP==1: Check checksums in software for incoming IP packets.*/
  #define CHECKSUM_CHECK_IP               1
  /* CHECKSUM_CHECK_UDP==1: Check checksums in software for incoming UDP packets.*/
  #define CHECKSUM_CHECK_UDP              1
  /* CHECKSUM_CHECK_TCP==1: Check checksums in software for incoming TCP packets.*/
  #define CHECKSUM_CHECK_TCP              1
  /* CHECKSUM_CHECK_ICMP==1: Check checksums by hardware for incoming ICMP packets.*/
  #define CHECKSUM_GEN_ICMP               1
#endif


/*
   ----------------------------------------------
   ---------- 连续层的选择 ----------
   ----------------------------------------------
*/
/**
 * LWIP_NETCONN==1:启用Netconn API(需要使用api_lib.c)
 */
#define LWIP_NETCONN                    1

/*
   ------------------------------------
   ---------- Socket选项 ----------
   ------------------------------------
*/
/**
 * LWIP_SOCKET==1:启用Socket API(要求使用Socket .c)
 */
#define LWIP_SOCKET                     1

/*
   ------------------------------------
   ---------- httpd options ----------
   ------------------------------------
*/
/** Set this to 1 to include "fsdata_custom.c" instead of "fsdata.c" for the
 * file system (to prevent changing the file included in CVS) */
#define HTTPD_USE_CUSTOM_FSDATA         1
/*
   ---------------------------------
   ---------- 操作系统选项 ----------
   ---------------------------------
*/

#define DEFAULT_UDP_RECVMBOX_SIZE       32
#define DEFAULT_TCP_RECVMBOX_SIZE       10
#define DEFAULT_ACCEPTMBOX_SIZE         10
#define DEFAULT_THREAD_STACKSIZE        1024


#define TCPIP_THREAD_NAME              "TCP/IP"
#define TCPIP_THREAD_STACKSIZE          2048
#define TCPIP_MBOX_SIZE                 8
#define TCPIP_THREAD_PRIO               20
#define LWIP_SO_RCVTIMEO                1
#define LWIP_SO_RCVBUF                  1
#define RECV_BUFSIZE_DEFAULT            8192

// ==============================================
//  LWIP 调试总开关（必须打开）
// ==============================================
#define LWIP_DEBUG                      1

#endif /* __LWIPOPTS_H__ */
