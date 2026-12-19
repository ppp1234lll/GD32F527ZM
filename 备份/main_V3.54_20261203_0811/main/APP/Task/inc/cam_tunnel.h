/*
*********************************************************************************************************
*    函 数 名: 4G 内网穿透隧道客户端(摄像机 Web 页面透传)
*    功能说明: cam_tunnel.h
*    形    参: V1.7
*    返 回 值: 提供隧道任务入口、参数变更通知、运行状态与摄像机网络状态查询接口
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-11-28   zb/zh    新增: 设备经 4G(ECM) 连接隧道服务器, 把浏览器 HTTP 请求透传到有线侧摄像机,
*                                      默认过滤视频流/抓图/大文件; 帧格式与 Tools/tunnel/tunnel_server.py 一致
*        V1.1    2026-11-28   zb/zh    补充转发目标说明: cam_ip=127.0.0.1 转发到单片机自身 web(回环), 否则转发摄像机
*        V1.2    2026-11-28   zb/zh    转发目标改由 tunnel_param_t.mode 决定(本机/摄像机二选一)
*        V1.3    2026-11-30   zb/zh    转发目标自动: 本机 web + 已配置 IP 的全部摄像机(最多 6 台), 服务器按浏览器端口区分;
*                                      新增摄像机连通状态查询 cam_tunnel_get_cam_state()(供网页提示"摄像机IP不通")
*        V1.4    2026-11-30   zb/zh    摄像机网络状态改为直接取程序已有的检测结果(不再自行探测); 转发前先判断,
*                                      网络故障的摄像机不转发、直接回"网络故障"页
*        V1.5    2026-11-30   zb/zh    转发目标说明更新: 8080 端口按保存的目标(tunnel_param_t.mode)转发, 路径 /__tunnel/ 为
*                                      远程切换页; 8081~8086 固定摄像机 1~6
*        V1.6    2026-11-30   zb/zh    按最终方案收回: 只走 8080 一个端口、一次只转一个通道, 删除远程切换页与 8081~8086 说明
*        V1.7    2026-11-30   zb/zh    拦截关键字表补充说明: /static/ 开头的静态资源不做关键字过滤("preview" 会误拦大华登录页脚本包)
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/
#ifndef _CAM_TUNNEL_H_
#define _CAM_TUNNEL_H_

#include <stdint.h>

/* ---------------- 可调参数 ---------------- */

/* 转发目标说明:
 *   目标 0        单片机自身 web(固定 127.0.0.1:80, 走 lwIP 回环, 需 LWIP_NETIF_LOOPBACK=1)
 *   目标 1~6      摄像机 1~6: 取网页"摄像头参数""摄像机账号"页保存的 IP 与 HTTP 端口, IP 未配置(0.x.x.x)的
 *                 位置不转发。改摄像机配置后下一次访问即生效, 不用重连隧道。
 * 隧道服务器只开 8080 一个端口: 一次只转发一个通道, 按保存的转发目标(tunnel_param_t.mode, 在网页"4G隧道"页
 *                 下拉选择并保存)转给本机 web 或摄像机 N; 原来的 8081~8086 多端口方案已删除。
 * tunnel_param_t 的 cam_ip/cam_port 已不再使用, 仅为保持存储结构大小而保留。 */

/* 可转发的摄像机台数(= app.h 中 carema_t 的 ip[6][4]) */
#define CAM_TUNNEL_CAM_MAX            6

/* 同时转发的浏览器连接数。浏览器对同一主机最多 6 条并发连接, 取 6 可避免页面资源被拒 */
#define CAM_TUNNEL_MAX_STREAMS          6

/* 单路响应(摄像机 -> 浏览器)允许的最大字节数, 超过即拦截并断开该路。0 表示不限制(不建议) */
#define CAM_TUNNEL_MAX_RESP_BYTES       (2u * 1024u * 1024u)

/* 单路请求体(浏览器 -> 摄像机)允许的最大 Content-Length, 超过返回 413(避免经 4G 上传大文件) */
#define CAM_TUNNEL_MAX_REQ_BODY         (256u * 1024u)

/* 请求路径关键字表(不区分大小写): 命中任意一项即拒绝该请求(403), 不再去访问摄像机。
 * 用于拦截视频预览/抓图/回放下载等大流量接口, 需要放行某类页面时删除对应项即可。
 * 注意: 关键字是"路径中包含"匹配, 填得太宽会误拦配置页面。
 * 路径以 /static/ 开头的静态资源不做此过滤(大华登录页脚本包文件名带 "Preview", 会被 "preview" 误拦), 由响应大小上限兜底。 */
#define CAM_TUNNEL_BLOCK_KEYS {                     \
    "httpPreview",      /* 海康 ISAPI 预览 */      \
    "/picture",         /* 海康/大华 抓图 */        \
    "snapshot",         /* 大华 snapshot.cgi */     \
    "web_capture",      /* 大华 抓图 */             \
    "mjpeg",            /* MJPEG 流 */              \
    "video.cgi",        /* 大华 video.cgi */        \
    "mj-cgi",           /* 大华 媒体接口 */         \
    "rtpStream",        /* 海康 RTP 流 */           \
    "media.server",     /* 海康 媒体服务 */         \
    "rtsp",                                           \
    "/sdp",                                           \
    ".mp4", ".avi", ".mkv", ".dav",                  \
    "preview",          /* 预览页面 */              \
    "playback",         /* 回放页面 */              \
    "recordFind",       /* 录像检索 */              \
    "/live",            /* 直播页面 */              \
}

/* 隧道运行状态(cam_tunnel_get_state 返回值) */
typedef enum
{
    CAM_TUNNEL_ST_OFF = 0,      /* 参数 enable=0, 未启用 */
    CAM_TUNNEL_ST_WAIT_NET,     /* 等待 4G(ECM) 网卡就绪 */
    CAM_TUNNEL_ST_CONNECTING,   /* 正在连接隧道服务器 */
    CAM_TUNNEL_ST_CONNECTED,    /* 隧道已建立 */
    CAM_TUNNEL_ST_AUTH_FAIL,    /* 服务器拒绝(令牌不一致), 正在重试 */
    CAM_TUNNEL_ST_RETRY,        /* 连接失败, 等待重试 */
} cam_tunnel_state_e;

/* ---------------- 接口 ---------------- */

/* 隧道任务入口(由 start.c 创建) */
void cam_tunnel_task(void *pvParameters);

/* 参数被网页修改后调用: 隧道任务会断开当前连接并按新参数重连(任意任务上下文可调用) */
void cam_tunnel_reload(void);

/* 当前运行状态 */
cam_tunnel_state_e cam_tunnel_get_state(void);

/* 运行统计: blocked-累计拦截次数, bytes-累计双向转发字节数, streams-当前并发路数(可为 NULL) */
void cam_tunnel_get_stat(uint32_t *blocked, uint32_t *bytes, uint8_t *streams);

/* 摄像机连通状态(cam_tunnel_get_cam_state 返回值) */
#define CAM_TUNNEL_CAM_UNKNOWN       0   /* 未探测 / 该位置未配置摄像机 */
#define CAM_TUNNEL_CAM_OK            1   /* 摄像机 web 端口可连 */
#define CAM_TUNNEL_CAM_FAIL          2   /* 摄像机 IP 不通 */

/* 摄像机连通状态: idx = 摄像机序号 0~5(对应网页"摄像头参数"页的摄像机 1~6), 返回 CAM_TUNNEL_CAM_xxx。
 * 不自行探测, 直接取程序已有的摄像机检测结果(Ping/端口扫描/RTSP/ONVIF 经 det_set_camera_status() 写入,
 * 网线断开按故障)。转发前据此判断: 故障的摄像机不连接、直接给浏览器回"网络故障"页 */
uint8_t cam_tunnel_get_cam_state(uint8_t idx);

#endif
