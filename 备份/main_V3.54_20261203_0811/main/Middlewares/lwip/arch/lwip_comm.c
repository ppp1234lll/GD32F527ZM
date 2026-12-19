/**
 ****************************************************************************************************
 * @file        lwip_comm.c
 * @author      正点原子团队(ALIENTEK)
 * @version     V1.0
 * @date        2022-08-01
 * @brief       lwIP配置驱动
 * @license     Copyright (c) 2020-2032, 广州市星翼电子科技有限公司
 * 修改记录 :
 *    版本号   日期          作者     说明
 *    V1.0    2026-11-26   zb/zh    开机无网线跳过初始化时，插线后补做完整网口初始化
 *    V1.1    2026-11-26   zb/zh    补初始化后重新挂接 DMA 描述符，修复先无网线开机再插网不通
 *    V1.2    2026-11-28   zb/zh    新增 lwip_ip4_route_hook 路由钩子，组播/广播报文固定走有线网口
 *    V1.3    2026-11-30   zb/zh    修复"先开机再插网线网口不运行": (1)硬件未初始化成功时 ENET 停在复位状态, MDIO 读不到链路状态, 链路线程改为每 5s 直接重试 enet_hard_reset(), 成功后再走连通流程; (2)检测到链路才补初始化的路径改为检查返回值, 失败时不把链路标成连通, 2s 后重试; (3)链路线程栈 512->768 字(重试路径要跑 enet_init)
 *    V1.4    2026-11-30   zb/zh    网口不通已定位为 PHY 芯片损坏, 删除硬件初始化重试失败时的 PHY/寄存器诊断打印(临时加的)
 ****************************************************************************************************
 */

#include "lwip_comm.h"
#include "main.h"


extern xSemaphoreHandle g_rx_semaphore;
__lwip_dev g_lwipdev;                       /* lwip控制结构体 */
struct netif lwip_netif;                    // 定义一个全局的网络接口

#ifdef LWIP_PROVIDE_ERRNO
int errno;
#endif

struct netif g_lwip_netif;                                  /* 定义一个全局的网络接口 */

/* LINK线程配置 */
#define LWIP_LINK_TASK_PRIO             8                   /* 任务优先级 */
#define LWIP_LINK_STK_SIZE              (768)               /* 任务堆栈大小(硬件重试路径要跑 enet_init, 512 偏紧) */
#define LWIP_LINK_HW_RETRY_MS           5000                /* 网口硬件未初始化成功时, 重试硬件初始化的间隔 */
void lwip_link_thread( void * argument );                   /* 链路线程 */


/**
 * @breif       lwip 默认IP设置
 * @param       lwipx: lwip控制结构体指针
 * @retval      无
 */
void lwip_comm_default_ip_set(__lwip_dev *lwipx)
{
    
    static uint8_t last_domename[128] = {0};
    struct local_ip_t *param;
    struct remote_ip *remote;
    int    ip[4] = {0};
    int    ret   = 0;
    
    remote = app_get_remote_network_function();
    param = app_get_local_network_function();    

    /* 获取本地IP */
    lwipx->ip[0] = param->ip[0];    
    lwipx->ip[1] = param->ip[1];
    lwipx->ip[2] = param->ip[2];
    lwipx->ip[3] = param->ip[3];
    
    /* 获取本地子网掩码 */
    lwipx->netmask[0] = param->netmask[0];    
    lwipx->netmask[1] = param->netmask[1];
    lwipx->netmask[2] = param->netmask[2];
    lwipx->netmask[3] = param->netmask[3];
    
    /* 获取默认网关 */
    lwipx->gateway[0] = param->gateway[0];    
    lwipx->gateway[1] = param->gateway[1];
    lwipx->gateway[2] = param->gateway[2];
    lwipx->gateway[3] = param->gateway[3];    
    
    /* 获取MAC */
    lwipx->mac[0] = param->mac[0];     // 高三字节(IEEE称之为组织唯一ID,OUI)地址固定为:2.0.0
    lwipx->mac[1] = param->mac[1];
    lwipx->mac[2] = param->mac[2];
    lwipx->mac[3] = param->mac[3];     // 低三字节用STM32的唯一ID
    lwipx->mac[4] = param->mac[4];
    lwipx->mac[5] = param->mac[5]; 
    
    lwipx->dns[0] = param->dns[0];
    lwipx->dns[1] = param->dns[1];
    lwipx->dns[2] = param->dns[2];
    lwipx->dns[3] = param->dns[3];
    
    /* 获取远端IP */
    ret = sscanf((char*)remote->inside_iporname,"%d.%d.%d.%d",&ip[0],&ip[1],&ip[2],&ip[3]);
    if(ret != 4)
    {
        if (memcmp(last_domename,remote->inside_iporname,128) != 0) {
            memcpy(last_domename,remote->inside_iporname,128);
            lwipx->domename = 0;         // 通过域名获取ip
        }
        /* 内外连接地址是域名 */
        lwipx->iporname = 1;
    }
    else
    {
        lwipx->iporname = 0;
        /* 内外连接地址是IP */
        lwipx->remoteip[0]=ip[0];    
        lwipx->remoteip[1]=ip[1];
        lwipx->remoteip[2]=ip[2];
        lwipx->remoteip[3]=ip[3];
    }
    
    /* 获取远端端口 */
    lwipx->remoteport = remote->inside_port;
//    /* 默认远端IP为:192.168.2.134 */
//    lwipx->remoteip[0] = 192;
//    lwipx->remoteip[1] = 168;
//    lwipx->remoteip[2] = 2;
//    lwipx->remoteip[3] = 134;
//    
//    /* MAC地址设置 */
//    lwipx->mac[0] = 0xB8;
//    lwipx->mac[1] = 0xAE;
//    lwipx->mac[2] = 0x1D;
//    lwipx->mac[3] = 0x00;
//    lwipx->mac[4] = 0x04;
//    lwipx->mac[5] = 0x00;
//    
//    /* 默认本地IP为:192.168.2.30 */
//    lwipx->ip[0] = 192;
//    lwipx->ip[1] = 168;
//    lwipx->ip[2] = 2;
//    lwipx->ip[3] = 30;
//    /* 默认子网掩码:255.255.255.0 */
//    lwipx->netmask[0] = 255;
//    lwipx->netmask[1] = 255;
//    lwipx->netmask[2] = 255;
//    lwipx->netmask[3] = 0;
//    
//    /* 默认网关:192.168.2.1 */
//    lwipx->gateway[0] = 192;
//    lwipx->gateway[1] = 168;
//    lwipx->gateway[2] = 2;
//    lwipx->gateway[3] = 1;
}

/**
 * @breif       IPv4 路由钩子: 组播/广播报文固定走有线网口(由 LWIP_HOOK_IP4_ROUTE 调用)
 *              4G ECM 网卡注册后成为 netif_default, 组播/广播地址不属于任何子网,
 *              lwIP 会把这类报文交给 netif_default 发往 4G, 导致 ONVIF/大华搜索、
 *              print 组播失效. 单播仍返回 NULL 交由 lwIP 按原流程路由.
 * @param       dest: 目的 IPv4 地址(ip4_addr_t)
 * @retval      有线网口: 组播/广播且有线网口已连通
 *              NULL: 其它情况, lwIP 继续按子网匹配 -> netif_default 路由
 */
struct netif *lwip_ip4_route_hook(const void *dest)
{
    const ip4_addr_t *dst = (const ip4_addr_t *)dest;

    if (!ip4_addr_ismulticast(dst) && (dst->addr != IPADDR_BROADCAST))
    {
        return NULL;
    }

    if (!netif_is_up(&g_lwip_netif) || !netif_is_link_up(&g_lwip_netif))
    {
        return NULL;
    }

    return &g_lwip_netif;
}

/**
 * @breif       LWIP初始化(LWIP启动的时候使用)
 * @param       无
 * @retval      0,成功
 *              1,内存错误
 *              2,以太网芯片初始化失败
 *              3,网卡添加失败.
 */
uint8_t lwip_comm_init(void)
{
    struct netif *netif_init_flag;                  /* 调用netif_add()函数时的返回值,用于判断网络初始化是否成功 */
    ip_addr_t ipaddr;                               /* ip地址 */
    ip_addr_t netmask;                              /* 子网掩码 */
    ip_addr_t gw;                                   /* 默认网关 */
    
    tcpip_init(NULL, NULL);

    lwip_comm_default_ip_set(&g_lwipdev);           /* 设置默认IP等信息 */

    IP4_ADDR(&ipaddr, g_lwipdev.ip[0], g_lwipdev.ip[1], g_lwipdev.ip[2], g_lwipdev.ip[3]);
    IP4_ADDR(&netmask, g_lwipdev.netmask[0], g_lwipdev.netmask[1], g_lwipdev.netmask[2], g_lwipdev.netmask[3]);
    IP4_ADDR(&gw, g_lwipdev.gateway[0], g_lwipdev.gateway[1], g_lwipdev.gateway[2], g_lwipdev.gateway[3]);
    printf("MAC    :................%d.%d.%d.%d.%d.%d\r\n", g_lwipdev.mac[0], g_lwipdev.mac[1], g_lwipdev.mac[2], g_lwipdev.mac[3], g_lwipdev.mac[4], g_lwipdev.mac[5]);
    printf("IP ADDR:................%d.%d.%d.%d\r\n", g_lwipdev.ip[0], g_lwipdev.ip[1], g_lwipdev.ip[2], g_lwipdev.ip[3]);
    printf("NETMASK:................%d.%d.%d.%d\r\n", g_lwipdev.netmask[0], g_lwipdev.netmask[1], g_lwipdev.netmask[2], g_lwipdev.netmask[3]);
    printf("GATEWAY:................%d.%d.%d.%d\r\n", g_lwipdev.gateway[0], g_lwipdev.gateway[1], g_lwipdev.gateway[2], g_lwipdev.gateway[3]);

    /* 向网卡列表中添加一个网口 */
    netif_init_flag = netif_add(&g_lwip_netif, (const ip_addr_t *)&ipaddr, (const ip_addr_t *)&netmask, (const ip_addr_t *)&gw, NULL, &ethernetif_init, &tcpip_input);
    
    if (netif_init_flag == NULL)
    {
		g_lwipdev.init = 0;
        return 1;                                   /* 网卡添加失败 */
    }
    else                                            /* 网口添加成功后,设置netif为默认值,并且打开netif网口 */
    {
        g_lwipdev.init = 1;
        memcpy(g_lwip_netif.hwaddr, g_lwipdev.mac, 6);
        enet_mac_address_set(ENET_MAC_ADDRESS0, g_lwip_netif.hwaddr);
        netif_set_default(&g_lwip_netif);           /* 设置netif为默认网口 */

#if LWIP_NETIF_LINK_CALLBACK
        // lwip_link_status_updated(&g_lwip_netif);    /* DHCP链接状态更新函数 */
        // netif_set_link_callback(&g_lwip_netif, lwip_link_status_updated);
        taskENTER_CRITICAL();           /* 进入临界区 */
        /* 查询PHY连接状态任务 */
        sys_thread_new("eth_link",
                       lwip_link_thread,            /* 任务入口函数 */
                       &g_lwip_netif,               /* 任务入口函数参数 */
                       LWIP_LINK_STK_SIZE,          /* 任务栈大小 */
                       LWIP_LINK_TASK_PRIO);        /* 任务的优先级 */
        taskEXIT_CRITICAL();           /* 退出临界区 */
#endif
    }
    g_lwipdev.link_status = LWIP_LINK_OFF;          /* 链接标记为0 */
        
    /* 启动网络功能 */
    igmp_init();
    httpd_init();
    lwip_ping_multi_init();
    lwip_ping_remote_init();
    dns_init();

    return 0;                                       /* 操作OK. */
}

/**
  * @brief       检查ETH链路状态，更新netif
  * @param       argument: netif
  * @retval      无
  */
void lwip_link_thread( void * argument )
{
    uint16_t regval = 0;
    struct netif *netif = (struct netif *) argument;
    int link_again_num = 0;
    uint8_t link_up;
    TickType_t hw_retry_tick = 0;

    while(1)
    {
        /* eth 任务正在进行网络复位时, link 线程只做轮询不做任何操作, 避免竞态 */
        if(g_lwipdev.resetting)
        {
            vTaskDelay(100);
            continue;
        }
        
        /* 读取PHY状态寄存器，获取链接信息 */
        enet_phy_write_read(ENET_PHY_READ, PHY_ADDRESS, PHY_REG_BSR, &regval);

        link_up = ((regval & PHY_LINKED_STATUS) != 0);

        /* 硬件未初始化成功时(开机无网线导致 ENET 软件复位超时), 整个 ENET 含 MDIO 都停在复位状态,
         * 上面的 BSR 读不到真实链路状态, 不能只靠轮询: 定期直接重试硬件初始化, 网线插上、参考时钟
         * 恢复后初始化成功, 再走下面的连通流程 */
        if ((link_up == 0) && g_enet_cable_skipped &&
            ((xTaskGetTickCount() - hw_retry_tick) >= pdMS_TO_TICKS(LWIP_LINK_HW_RETRY_MS)))
        {
            hw_retry_tick = xTaskGetTickCount();
            if (enet_hard_reset() != 0)
            {
                g_enet_cable_skipped = 0;
                ethernetif_init(netif);           /* 重新挂接 DMA 描述符 */
                link_up = 1;
            }
        }
        
        /* 判断链接状态 */
        if(link_up == 0)
        {
            g_lwipdev.link_status = LWIP_LINK_OFF;
            link_again_num ++ ;
            if (link_again_num >= 2)                    /* 网线一段时间没有插入 */
            {
                vTaskDelay(200);
                continue;
            }
            else                                        /* 关闭虚拟网卡及以太网中断 */
            {
                led_control_function(LD_LAN,LD_OFF);
                led_control_function(LD_LAN_EXT,LD_OFF);
                g_lwipdev.netif_state = 0;			  
                enet_disable();
                enet_interrupt_disable(ENET_DMA_INT_NIE);
                enet_interrupt_disable(ENET_DMA_INT_RIE);                
                netif_set_down(netif);
                netif_set_link_down(netif);
                printf("ETH链路断开\r\n");
            }
        }
        else                                            /* 网线插入检测 */
        {
            link_again_num = 0;

            if (g_lwipdev.link_status == LWIP_LINK_OFF)/* 开启以太网及虚拟网卡 */
            {
                /* 开机时硬件没有初始化成功(无网线/软件复位超时): 插线后补做完整初始化。
                 * PHY 刚复位链路可能还没协商好, 补做失败时不能把链路标成连通, 2s 后再试 */
                if (g_enet_cable_skipped)
                {
                    if (enet_hard_reset() == 0)
                    {
                        g_enet_cable_skipped = 1;
                        printf("ETH链路检测到网线, 网口硬件初始化失败, 2s后重试\r\n");
                        vTaskDelay(2000);
                        continue;
                    }
                    g_enet_cable_skipped = 0;
                    /* enet_deinit() 会复位 DMA 描述符寄存器，必须重新挂接描述符，否则收发包不通 */
                    ethernetif_init(netif);
                }

                led_control_function(LD_LAN,LD_ON);
                led_control_function(LD_LAN_EXT,LD_ON);

                if (g_lwipdev.netif_state == 0)
                {
                    lwip_start_function();
                }
                else
                {
                    enet_enable();
                    enet_interrupt_enable(ENET_DMA_INT_NIE);
                    enet_interrupt_enable(ENET_DMA_INT_RIE);
                    netif_set_up(netif);
                    netif_set_link_up(netif);
                }
                
                g_lwipdev.netif_state = 1;
                g_lwipdev.link_status = LWIP_LINK_ON;

                printf("ETH链路插入\r\n");
            }
        }
        vTaskDelay(100);
    }
}

/*
*********************************************************************************************************
*    函 数 名: ENET_IRQHandler
*    功能说明: 以太网中断服务函数.
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void ENET_IRQHandler(void)
{
    portBASE_TYPE xHigherPriorityTaskWoken = pdFALSE;

    /* 接收中断 */
    if(SET == enet_interrupt_flag_get(ENET_DMA_INT_FLAG_RS)){ 
        /* 发送信号量给lwip的底层接收 */
        xSemaphoreGiveFromISR(g_rx_semaphore, &xHigherPriorityTaskWoken);
    }

    /* clear the enet DMA Rx interrupt pending bits */
    enet_interrupt_flag_clear(ENET_DMA_INT_FLAG_RS_CLR);
    enet_interrupt_flag_clear(ENET_DMA_INT_FLAG_NI_CLR);

    /* switch tasks if necessary */
    if(pdFALSE != xHigherPriorityTaskWoken){
        portEND_SWITCHING_ISR(xHigherPriorityTaskWoken);
    }
}


/*
*********************************************************************************************************
*    函 数 名: lwip_get_mac_addr
*    功能说明: 获取网卡MAC地址
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
uint8_t *lwip_get_mac_addr(void)
{
    static uint8_t temp[20] = {0};
    
    sprintf((char*)temp,"%02x-%02x-%02x-%02x-%02x-%02x",g_lwipdev.mac[0],
                                                        g_lwipdev.mac[1],
                                                        g_lwipdev.mac[2],
                                                        g_lwipdev.mac[3],
                                                        g_lwipdev.mac[4],
                                                        g_lwipdev.mac[5]);
    
    return temp;
}

/*
*********************************************************************************************************
*    函 数 名: lwip_updata_remote_network_infor
*    功能说明: 更新远端参数
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
void lwip_updata_remote_network_infor(__lwip_dev *lwipx)
{
    static uint8_t sg_last_domename[128] = {0};
    struct remote_ip *remote = NULL;
    int    ret     = 0;
    int    ip[4]   = {0};
    
    remote = app_get_remote_network_function();
    
    /* 获取远端IP */
    ret = sscanf((char*)remote->inside_iporname,"%d.%d.%d.%d",&ip[0],&ip[1],&ip[2],&ip[3]);
    if(ret != 4)
    {
        /* 内外连接地址是域名 */
        lwipx->iporname = 1;
        if (memcmp(sg_last_domename,remote->inside_iporname,128) != 0) {
            memcpy(sg_last_domename,remote->inside_iporname,128);
            
            lwipx->domename = 0;         // 通过域名获取ip
        }
    }
    else
    {
        lwipx->domename = 0;     
        lwipx->iporname = 0;
        /* 内外连接地址是IP */
        lwipx->remoteip[0]=ip[0];    
        lwipx->remoteip[1]=ip[1];
        lwipx->remoteip[2]=ip[2];
        lwipx->remoteip[3]=ip[3];
    }
    
    /* 获取远端端口 */
    lwipx->remoteport = remote->inside_port;
}

/*
*********************************************************************************************************
*    函 数 名: lwip_start_function
*    功能说明: 网络启动函数
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
int8_t lwip_start_function(void)
{
    if(g_lwipdev.init == 0) {
        lwip_comm_init();
    }
    
    if(g_lwipdev.init == 1) 
	{
        lwip_comm_default_ip_set(&g_lwipdev);        // 设置默认IP等信息

        printf("\nThis device IP: %d.%d.%d.%d\n", g_lwipdev.ip[0],g_lwipdev.ip[1],g_lwipdev.ip[2],g_lwipdev.ip[3]);
        IP4_ADDR(&g_lwip_netif.ip_addr,g_lwipdev.ip[0],g_lwipdev.ip[1],g_lwipdev.ip[2],g_lwipdev.ip[3]);
        IP4_ADDR(&g_lwip_netif.netmask,g_lwipdev.netmask[0],g_lwipdev.netmask[1] ,g_lwipdev.netmask[2],g_lwipdev.netmask[3]);
        IP4_ADDR(&g_lwip_netif.gw,g_lwipdev.gateway[0],g_lwipdev.gateway[1],g_lwipdev.gateway[2],g_lwipdev.gateway[3]);
        memcpy(g_lwip_netif.hwaddr, g_lwipdev.mac, 6);
        enet_mac_address_set(ENET_MAC_ADDRESS0, g_lwip_netif.hwaddr);
        
        g_lwipdev.netif_state = 1;
        enet_enable();
        enet_interrupt_enable(ENET_DMA_INT_NIE);
        enet_interrupt_enable(ENET_DMA_INT_RIE);
        netif_set_up(&g_lwip_netif);
        netif_set_link_up(&g_lwip_netif);
    }
    
    return 0;
}

/*
*********************************************************************************************************
*    函 数 名: lwip_stack_restart_function
*    功能说明: 只刷新协议栈网络参数，不重启ETH硬件
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
int8_t lwip_stack_restart_function(void)
{
    if(g_lwipdev.init == 0) {
        return lwip_comm_init();
    }
    
    lwip_comm_default_ip_set(&g_lwipdev);
    IP4_ADDR(&g_lwip_netif.ip_addr,g_lwipdev.ip[0],g_lwipdev.ip[1],g_lwipdev.ip[2],g_lwipdev.ip[3]);
    IP4_ADDR(&g_lwip_netif.netmask,g_lwipdev.netmask[0],g_lwipdev.netmask[1] ,g_lwipdev.netmask[2],g_lwipdev.netmask[3]);
    IP4_ADDR(&g_lwip_netif.gw,g_lwipdev.gateway[0],g_lwipdev.gateway[1],g_lwipdev.gateway[2],g_lwipdev.gateway[3]);
    
    if(g_lwipdev.link_status == LWIP_LINK_ON)
    {
        g_lwipdev.netif_state = 1;
        netif_set_up(&g_lwip_netif);
        netif_set_link_up(&g_lwip_netif);
    }
    
    return 0;
}

/*
*********************************************************************************************************
*    函 数 名: lwip_stop_function
*    功能说明: 网络停止函数
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
void lwip_stop_function(void)
{
	if(g_lwipdev.init == 1) 
	{
		if(g_lwipdev.netif_state == 1) 
		{
			g_lwipdev.netif_state = 0;
            enet_disable();
            enet_interrupt_disable(ENET_DMA_INT_NIE);
            enet_interrupt_disable(ENET_DMA_INT_RIE);                
            netif_set_down(&g_lwip_netif);
            netif_set_link_down(&g_lwip_netif);
		}
	}
}

