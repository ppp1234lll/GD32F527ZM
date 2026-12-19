/*
*********************************************************************************************************
*    函 数 名: 4G 内网穿透隧道客户端(摄像机 Web 页面透传)
*    功能说明: cam_tunnel.c
*    形    参: V2.1
*    返 回 值: 隧道任务: 设备经 4G(ECM) 常驻连接隧道服务器, 把 PC 助手的 raw 连接透传到目标摄像机/本机 web
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-11-28   zb/zh    新增(参考 testUSB 例程 tunnel_task.c): 沿用例程帧协议与服务器脚本;
*                                      增加真实摄像机 TCP 透传(绑定有线网卡)、Host 改写、视频流/抓图/大文件过滤、
*                                      全非阻塞轮询、按连接限制接收窗口、断线重连与状态统计
*        V1.1    2026-11-28   zb/zh    支持转发到本机 web: 目标为 127.x.x.x 时走 lwIP 回环、不绑有线网卡,
*                                      用于"远程登录单片机自身页面"; 0.x.x.x 目标判为非法
*        V1.2    2026-11-28   zb/zh    收到未知 sid 的 DATA 时自动建链(不依赖 OPEN 帧, 现场实测 OPEN 会丢);
*                                      增加 TUN_DEBUG_LOG 诊断开关
*        V1.3    2026-11-28   zb/zh    新增转发模式: 本机 web / 摄像机二选一(同一时间只转发一个目标)
*        V1.4    2026-11-28   zb/zh    修复隧道用几次后整体堵死: tun_flush 改为每次只递交不超过一个 MSS
*                                      (原来整段递交, 堆碎片化后 netconn_write 一直 ERR_MEM, 数据与 PONG 永远
*                                      发不出); 增加发送停滞看门狗(20s 无进展重建隧道)、每秒诊断状态行
*        V1.5    2026-11-30   zb/zh    增加接收停滞看门狗(接收缓冲残留半个帧 10s 凑不齐即重建隧道, 字节流失步时不再等
*                                      服务器 60s 心跳超时); 诊断补充原始收包字节/等帧不全/非法帧头打印
*        V1.6    2026-11-30   zb/zh    转发目标不再二选一: 同时转发本机 web 与"摄像头参数"页已配置 IP 的各摄像机(最多 6 台),
*                                      服务器按浏览器端口区分目标, 流号 sid 高 3 位 = 目标序号(0-本机 1~6-摄像机 1~6);
*                                      目标 IP/端口每次建链时读取, 改摄像机配置不用重连隧道; 新增摄像机连通性探测
*                                      (非阻塞 TCP 连 web 端口, 每 10s 一轮), 供网页"隧道状态"提示"摄像机IP不通"
*        V1.7    2026-11-30   zb/zh    转发前先判断摄像机网络: 删除本文件自建的 TCP 探测, 改为直接取程序已有的摄像机
*                                      检测结果(com_report_get_camera_status); 已是"网络故障"的不连接、直接回"网络故障"页;
*                                      连接失败或超时同样回"网络故障"页; 未配置的位置回"未配置"提示
*        V1.8    2026-11-30   zb/zh    去掉与 app 层重复的实现: 取摄像机 IP/是否配置改用现成的 app_get_camera_function(),
*                                      取端口改用 app_get_camera_port_function(), 不再直接访问 carema_t;
*                                      TUN_SID_TGT_MAX 直接取 CAM_TUNNEL_CAM_MAX
*        V1.9    2026-11-30   zb/zh    周期 alive 行后打印各任务栈水位线(剩余不足 TUN_STACK_LOW_WORDS 字的任务),
*                                      用于定位"queue.c 断言后卡死"(任务栈溢出踩坏堆内信号量)
*        V1.10   2026-11-30   zb/zh    隧道服务器 8080 端口(目标 0)改为按保存的转发目标转发(tunnel_param_t.mode: 0-本机web
*                                      1~6-摄像机N, 同一时间只转一个): 收到请求头后才决定目标(新增 LS_DEFER 状态);
*                                      路径 /__tunnel/ 始终由本机应答"远程切换页"(选了摄像机后仍能切回本机 web);
*                                      8081~8086 固定摄像机 1~6 的逻辑不变
*        V1.11   2026-11-30   zb/zh    按最终方案收回: 一次只转发一个通道、只走 8080 一个端口——删除 V1.10 自行加入的
*                                      "远程切换页"(/__tunnel/ 及 LS_DEFER 延迟建链), 建链时直接连保存的转发目标;
*                                      不再按流号高 3 位区分目标(删除 TUN_SID_TGT_SHIFT), 服务器 8081~8086 端口同步删除
*        V1.12   2026-11-30   zb/zh    修复多路并发下载时响应被截断(大华 web 页面白屏): 多路共用隧道发送环形缓冲, 后面的链路被
*                                      前面的链路挡住(背压)时 link_poll 的 30s 空闲判断仍按旧时间戳计时, 误判为摄像机无数据
*                                      而 link_close; 现背压期间(有待发数据/发送缓冲放不下)刷新该路活动时间; 响应头因发送
*                                      缓冲满排不进去时不再关闭该路, 改为下一轮先于正文发出
*        V1.13   2026-11-30   zb/zh    修复大华登录页白屏: 关键字 "preview" 误拦了文件名带 "Preview" 的脚本包(登录页与预览页代码
*                                      打在同一文件), 现路径以 /static/ 开头的静态资源不做关键字过滤(另有 2MB 上限与内容类型检查)
*        V1.14   2026-12-03   zb/zh    修复经 4G 隧道打开/刷新大华页面慢:
*                                      1) 隧道 TCP 在途上限由 6*MSS 放大到 TUNNEL_TCP_SND_WND(32*MSS, lwipopts.h)并关闭 Nagle:
*                                         所有浏览器连接复用这一条 TCP, 在途 8.76KB / 4G 往返约 100ms 只有约 60KB/s(实测 58KB/s,
*                                         并发再多也不涨); 尾段不足一个 MSS 时 Nagle 还要等一个往返才发
*                                      2) link_pump 每轮连续读摄像机数据(原来每 5ms 只读 1 个 pbuf), 轮询后立即 tun_flush
*                                      3) 摄像机响应头补一行 X-Tunnel-Target(转发目标序号@IP), 供隧道服务器按目标区分
*                                         静态资源缓存空间(配合 tunnel_server.py 的静态资源缓存/ETag, 刷新页面不再重下静态文件)
*        V1.15   2026-12-03   zb/zh    修复 V1.14 的 X-Tunnel-Target 插入位置错误(上板后页面空白):
*                                      原实现插在空行首字节处, 新头会粘在最后一个头字段末尾(Content-Type 变成
*                                      "text/htmlX-Tunnel-Target: ..."), 浏览器按未知类型处理导致整页空白, 且多出的
*                                      CRLF 挤进正文使正文少 2 字节; 改为插在空行 CRLF 之前(head_end+2)
*        V1.16   2026-12-03   zb/zh    1) 代码类静态资源(.js/.css/.map/字体/图标)不做关键字过滤: 大华的模块名带
*                                      RTSP/Preview(如 /module/WebsocketServerRTSP.js)会被 "rtsp" 误拦, 登录页模块
*                                      加载失败后点"登录"没反应
*                                      2) js/css/字体响应补 Cache-Control: max-age=600(摄像机原来一律 no-cache 且多数无
*                                      ETag/Last-Modified, 浏览器每次刷新都经 4G 全量重下); 刷新时走浏览器缓存。
*                                      只改这三类, 页面/图片/接口不动(抓图等仍按原样透传)
*        V1.17   2026-12-04   zb/zh    1) 隧道改为全量透传: 取消请求路径(含查询参数)关键字拦截、请求体 256KB 上限、
*                                      WebSocket/分块上传拦截、响应 video/ 与 multipart 类型检查、响应 2MB
*                                      上限与正文累计 2MB 截断, 视频预览/抓图/回放/大文件一律转发
*                                      2) WebSocket 升级请求的 Connection 改写为 Upgrade 并保留 Upgrade 等全部
*                                      头字段, 升级后双向帧按正文透传; 请求头超 1536B 缓冲时原样放行, 不再
*                                      回 400 丢弃 URL 里的参数
*        V1.18   2026-12-04   zb/zh    A 方案配套: WebSocket 长连接空闲超时从 30s 提到 120s(与 T113 一致),
*                                      101 Switching Protocols 响应头原样放行(不插 X-Tunnel-Target、不改
*                                      Cache-Control), 支撑大华 /rtspoverwebsocket 视频预览长连接
*        V1.19   2026-12-04   zb/zh    B 方案: raw 四层透传(sid bit15=1), 服务器 raw 端口 + PC 端口映射助手,
*                                      海康 WebComponents/大华插件直连摄像机原生 WEB 页; raw 流不解析 HTTP 头、
*                                      不回 HTTP 错误页, 空闲 5 分钟; 配合 tunnel_server.py V1.3
*        V2.0    2026-12-04   zb/zh    纯净 B 方案: 删除 8080 HTTP 隧道/HTTP 头改写/静态缓存头/错误页, 只处理 raw 流;
*                                      AUTH payload 改为 token|设备6位ID(平台编号), 服务器按 ID 区分 10000 台;
*                                      raw 目标从 sid bit12~14 取(0-本机web 1~6-摄像机N), 不再用保存的转发目标
*        V2.1    2026-12-04   zb/zh    传输提速(配合 tunnel_server.py V2.1 / PC 助手 V1.5):
*                                      1) 发送方向压缩: 摄像机 -> 服务器方向的 DATA 帧经 tun_deflate.c 压成 DATA_Z 帧(type 7),
*                                         服务器用 zlib 解开再转给 PC 助手, 4G 上行只传压缩后的字节(js/css 约原来的 1/3)。
*                                         连上后发 CAPS(type 8, "Z1") 询问, 服务器回 CAPS_ACK(type 9, "Z1") 才启用; 旧服务器不回 => 明文。
*                                         不可压缩的流(视频流等)按路自动旁路: 每路探测 8KB, 压缩后仍超过输入的 85% 则后面
*                                         112KB 原样发, 之后再探测。TUN_TX_COMPRESS=0 可整体关闭(不发 CAPS, 恒为明文)
*                                      2) 诊断: [TUNNEL] alive 行增加 60s 内收发字节/峰值速率、压缩量、隧道 TCP 拥塞窗口/
*                                         在途/重传超时、lwIP 堆、USB 单通道每秒收发包数与"单个 1ms 帧内最多包数",
*                                         上板后据此判断剩余瓶颈在 4G 链路还是 USB 分时驱动(判读见 02.修改记录 V3.82)
*        V2.2    2026-12-05   zb/zh    configUSE_TUNNEL_LOG=0 时整体屏蔽本文件 printf(串口只留给平台报文):
*                                      连接/断开/alive 统计/重连原因全部不再输出, snprintf 与协议行为不受影响
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************

【拓扑】(纯净 B: 无 HTTP 隧道, 浏览器不直连服务器)
    浏览器/插件 --HTTP--> PC 助手 127.0.0.1:<本地端口> --raw TCP--> 服务器:9090
        --隧道(TCP长连接, 经 4G ECM 网卡)--> 本机 --> 本机 web :80(回环) 或 有线口 --> 摄像机1~6:web端口

【帧格式】(与 Tools/tunnel/tunnel_server.py V2.0 完全一致) 固定 5 字节头 + payload, 大端序
    [0]     type
    [1:3]   stream_id   uint16: bit15=1 raw 流; bit12~14=目标通道(0-本机web,1~6-摄像机N); bit0~11=流序号
    [3:5]   payload_len uint16

    type=1 AUTH   payload="token|6位设备ID"  建链后第一帧(设备 -> 服务器)
    type=2 OPEN   payload 空                服务器要求新开一路(一条浏览器连接 = 一路)
    type=3 DATA   payload=字节流
    type=4 CLOSE  payload 空                关闭这一路
    type=5 PING   payload 空                服务器 -> 设备, 保活(每 15s)
    type=6 PONG   payload 空                设备 -> 服务器
    type=7 DATA_Z payload=raw_len(2)+adler32(4)+原始deflate字节   V2.1 压缩数据(设备 -> 服务器), 每帧自带同步刷空块,
              服务器解出的 raw_len 字节即这一帧的正文, adler32 不符则断开该设备并对其关闭压缩
    type=8 CAPS   payload="Z1"              V2.1 设备 -> 服务器, AUTH 之后发, 表示支持发送方向压缩
    type=9 CAPS_ACK payload="Z1"或"Z0"      V2.1 服务器 -> 设备, "Z1"=同意压缩(设备才开始发 DATA_Z), 其它=保持明文

【实现要点】
    1) 只用一个任务串行处理所有 netconn(LWIP_NETCONN_FULLDUPLEX=0 时同一 netconn 不能被两个任务
       同时读写), 所有连接均为非阻塞, 靠 vTaskDelay(TUN_POLL_MS) 轮询, 任何一步都不会长时间阻塞。
    2) 摄像机可能断电/不通, 所以连接摄像机也用非阻塞 connect 轮询, 连接期间照常回 PONG、照常
       处理其它路; 否则一次 connect 重传(约 25s)会把整条隧道卡住。
    3) 每个浏览器连接只承载一个 HTTP 请求: 请求头改写 Host 为摄像机地址、普通请求强制 Connection: close,
       响应结束(摄像机关连接)后发 CLOSE。摄像机登录由浏览器与摄像机直接完成, 本机不参与。
       WebSocket 升级请求改为 Connection: Upgrade, 摄像机回 101 之后的双向帧按正文一直透传。
    4) V1.17 起不做任何内容过滤: 请求路径(含 ? 后的全部查询参数)、请求头、请求体与响应类型/大小
       一律转发, 视频预览/抓图/回放/大文件/MJPEG/WebSocket 都不拦截; 仅剩内存与并发类限制
       (TUN_HEAD_MAX 头缓冲、CAM_TUNNEL_MAX_STREAMS 并发路数)。请求头超过缓冲时已缓冲部分原样放行。
    5) 接收窗口: lwIP 只能全局配置 TCP_WND, 4G 上行慢时每路摄像机连接都会在协议栈里压满一个窗口的数据,
       会耗尽 pbuf 池影响平台通信。这里把每条连接的窗口压小(见 conn_limit_rcv_wnd), 多出来的数据由 TCP 流控
       挡在摄像机侧。
    6) 发送在途上限: 所有浏览器连接复用同一条隧道 TCP, 吞吐 <= 该连接在途上限 / 4G 往返时延。lwIP 的在途上限
       TCP_SND_BUF 是全局的且只有 6*MSS(约 60KB/s), 所以连接建立后只给隧道连接放大到 TUNNEL_TCP_SND_WND
       (见 conn_set_snd_wnd), 同时关闭 Nagle。
    7) 转发前先判断摄像机网络: 不另做探测, 直接取程序已有的检测结果 com_report_get_camera_status()
       (Ping/端口扫描/RTSP/ONVIF 检测都把结果写在 det_set_camera_status(), 网线断开也算故障)。
       已是"网络故障"的摄像机再有请求进来时不连接、直接回"网络故障"页, 浏览器不用干等;
       状态正常才发起连接, 连接失败或超时同样回"网络故障"页。
    8) 一次只转发一个通道, 只走 8080 一个端口: 每一路都按保存的转发目标(tunnel_param_t.mode: 0-本机 web,
       1~6-摄像机 N)连接, 目标每次建链时读取; 改目标只能在设备网页"4G隧道"页操作(转给摄像机时设备网页
       要在局域网里登录)。
    9) 摄像机响应头补一行 X-Tunnel-Target(序号@IP): 大华等摄像机的静态资源都是 no-cache 且没有 ETag, 浏览器
       每次刷新都要全量重下; 隧道服务器据这一行按转发目标分缓存空间, 给静态资源补 ETag 并回 304
       (见 Tools/tunnel/tunnel_server.py), 刷新页面时静态文件不再经 4G 重传。
*/
#include "appconfig.h"      /* 先取 configUSE_ECM_COMM, 决定本文件是否参与编译 */

#if (configUSE_ECM_COMM == 1)   /* 隧道依赖 USB ECM 网卡, 其它 4G 方案下不编译 */

#include "main.h"
#include "./Task/inc/cam_tunnel.h"
#include "./Task/inc/tun_deflate.h"   /* V2.1: 发送方向压缩器 */
#include "usb_ecm.h"
#include "lwip/priv/tcp_priv.h"     /* 仅用于 conn_limit_rcv_wnd() 访问 pcb 窗口字段 */
#include "lwip/stats.h"             /* 诊断打印堆用量/分配失败次数(lwipopts.h 只打开了 mem/pbuf 统计) */

/* ---------------- 协议常量 ---------------- */
#define FRAME_AUTH               1
#define FRAME_OPEN               2
#define FRAME_DATA               3
#define FRAME_CLOSE              4
#define FRAME_PING               5
#define FRAME_PONG               6
#define FRAME_DATA_Z             7     /* V2.1: 压缩数据(设备 -> 服务器) */
#define FRAME_CAPS               8     /* V2.1: 能力声明(设备 -> 服务器) */
#define FRAME_CAPS_ACK           9     /* V2.1: 能力确认(服务器 -> 设备) */

#define TUN_HDR_LEN              5
#define TUN_PAYLOAD_MAX          4096   /* 服务器 read_frame 允许的最大 payload(设备 -> 服务器) */
#define TUN_WEB_CHUNK_MAX        2048   /* 服务器单帧最多发送的字节数(WEB_CHUNK), 浏览器 -> 设备 */
#define TUN_TXQ_SIZE             8192   /* 隧道发送环形缓冲(能同时放下 2 个最大帧) */
#define TUN_HEAD_MAX             1536   /* 每路请求头/响应头缓冲 */
#define TUN_CHUNK                2048   /* 摄像机 -> 浏览器, 单个数据帧最多携带的字节数 */
#define TUN_RX_SEG_MAX           1600   /* 单次 recv 的 pbuf 最大长度(= PBUF_POOL_BUFSIZE) */

#define TUN_LINK_WND             (4 * TCP_MSS)  /* 每路摄像机连接的接收窗口上限 */
#define TUN_TUN_WND              (6 * TCP_MSS)  /* 隧道连接的接收窗口上限 */
#define TUN_SND_WND              TUNNEL_TCP_SND_WND   /* 隧道连接的在途数据上限(定义与说明见 lwipopts.h) */

#define TUN_CONNECT_MS           10000    /* 连接隧道服务器超时 */
#define TUN_LINK_CONNECT_MS      5000     /* 连接摄像机超时 */
#define TUN_LINK_IDLE_MS         30000    /* 单路无数据超时(普通 HTTP) */
#define TUN_WS_IDLE_MS           120000   /* WebSocket 长连接空闲超时: 与 T113 一致, 视频静默期不被 30s 误断 */
#define TUN_RAW_IDLE_MS          300000   /* raw 四层透传空闲超时: 插件可能连上但长时间不取流, 5 分钟无字节才断 */
#define TUN_HALF_OPEN_MS         45000    /* 隧道这么久收不到任何数据(服务器 15s 一次 PING)判定半开 */
#define TUN_AUTH_FAIL_MS         3000     /* 连上后这么快被服务器断开: 视为令牌错误 */
#define TUN_RETRY_MS             5000     /* 连接失败后的重试间隔 */
#define TUN_RETRY_SLOW_MS        30000    /* 连续失败后的重试间隔 */
#define TUN_RETRY_SLOW_NUM       5
#define TUN_POLL_MS              5        /* 任务轮询周期 */
#define TUN_FLUSH_ROUNDS         8        /* 每轮最多向隧道 TCP 递交的 MSS 分块数 */
#define TUN_PUMP_MAX_PBUF        16       /* 每轮每路最多从摄像机读出的 pbuf 个数(实际由发送缓冲空余背压) */
#define TUN_TX_STALL_MS          20000    /* 发送缓冲里的数据这么久没有任何进展: 判定堵死, 重建隧道 */
#define TUN_RX_STALL_MS          10000    /* 接收缓冲里残留的半个帧这么久凑不齐: 判定字节流失步, 重建隧道 */
#define TUN_LOG_MS               60000    /* 周期状态打印间隔 */
#define TUN_SID_TGT_MAX          CAM_TUNNEL_CAM_MAX   /* 目标序号上限(1~6 = 摄像机 1~6), 与摄像机台数同一来源 */
#define TUN_STACK_LOW_WORDS      150      /* 栈水位线诊断: 任务栈历史最小剩余低于这么多字(600B)才打印; IDLE 固定剩 97 字属正常不报 */

/* ---------------- 发送方向压缩(V2.1, 算法见 tun_deflate.c) ---------------- */
/* 总开关: 置 1 时连上服务器后发 CAPS 询问, 服务器回 CAPS_ACK "Z1" 才把摄像机 -> 服务器方向的 DATA 帧压成 DATA_Z 帧;
 * 置 0 则不发 CAPS, 恒为明文(V2.0 行为, 服务器和 PC 助手都不用动) */
#define TUN_TX_COMPRESS          1
#define TUN_LZ_MIN_CHUNK         64       /* 小于这么多字节的分片不压缩: 帧头+块头尾的开销比省下的还多, 原样发 */
#define TUN_LZ_PROBE_BYTES       8192u    /* 每路压缩探测窗口: 累计输入这么多字节后看一次压缩比 */
#define TUN_LZ_BAD_PCT           85u      /* 压缩后(含帧开销)超过输入的这个百分比(视频流等) => 该路判为不可压缩 */
#define TUN_LZ_RAW_RUN           114688u  /* 判为不可压缩后, 这么多字节内原样发送(不耗 CPU), 之后重新探测 */
#define TUN_LZ_PRE_MAX           (TUN_HDR_LEN + 6u + TD_OUT_MAX)   /* 一个 DATA_Z 帧最坏情况占用发送缓冲的字节数 */

#if (TUN_CHUNK > TD_IN_MAX)
#error "TUN_CHUNK must not exceed TD_IN_MAX (tun_deflate.h): single-frame compression input limit"
#endif

/* 诊断打印开关: 1-打印帧收发/每路连接结果/释放原因, 用于定位隧道问题; 平时设 0 */
#define TUN_DEBUG_LOG            0

/* configUSE_TUNNEL_LOG=0 时把本文件所有 printf 变成空操作: 串口只留给平台报文,
   隧道自身的连接/断开/统计(alive)/重连原因全部不再输出。注意 snprintf 不受影响 */
#if (configUSE_TUNNEL_LOG == 0)
#undef printf
#define printf(...) ((void)0)
#pragma clang diagnostic push                 /* printf 置空后统计变量只剩赋值, 屏蔽"赋值未使用"告警 */
#pragma clang diagnostic ignored "-Wunused-but-set-variable"
#endif

#define TUN_MS(x)                pdMS_TO_TICKS(x)

/* V1.17: 不再有过滤关键字表, 摄像机 WEB 界面的所有请求(含视频流)一律透传,
 * 见 link_req_head_process() / link_rsp_head_process() */

/* ---------------- 每路连接 ---------------- */
#define LS_CONNECTING            1    /* 正在连接摄像机 */
#define LS_CONNECTED             2    /* 摄像机已连接 */
#define LS_CLOSING               3    /* 正在收尾(发完错误页/CLOSE 帧后释放) */

#define PH_REQ_HEAD              0    /* 还在缓冲浏览器请求头 */
#define PH_REQ_BODY              1    /* 请求头已交给摄像机, 后续数据直接透传 */
#define PH_RSP_HEAD              2    /* 正在缓冲摄像机响应头 */
#define PH_STREAM                3    /* 响应头已放行, 正文直接透传 */

typedef struct
{
    struct netconn *conn;        /* 到摄像机的连接, NULL 表示该路空闲 */
    struct pbuf    *pend;        /* 还没转完的摄像机数据(发送缓冲满时挂着) */
    uint32_t       tick;         /* 最近活动时刻 */
    uint32_t       total;        /* 本路已转发(摄像机 -> 浏览器)字节数 */
    uint16_t       sid;          /* 隧道流号 */
    uint16_t       head_len;     /* 请求头/响应头已缓冲字节数 */
    uint16_t       wlen;         /* wbuf 中待写入摄像机的字节数 */
    uint16_t       woff;         /* wbuf 已写入偏移 */
    uint16_t       pend_off;     /* pend 链表中已转发的字节偏移 */
    uint8_t        st;           /* LS_xxx */
    uint8_t        phase;        /* PH_xxx */
    uint8_t        is_ws;        /* 本路是 WebSocket 升级: 101 头原样放行, 空闲判据用 120s */
    uint8_t        raw;          /* 本路是 raw 四层透传(sid bit15=1): 不碰 HTTP 头, 双向只搬字节 */
    uint8_t        tgt;          /* 转发目标序号: 0-本机 web, 1~6-摄像机 1~6(从 sid bit12~14 取) */
    uint8_t        tip[4];       /* 该路的转发目标 IP(建链时从 app 层读取) */
    uint16_t       tport;        /* 该路的转发目标端口 */
    uint16_t       err_code;     /* 收尾时要发给浏览器的 HTTP 错误码(400/403/413/502/503/504), 0-无 */
    uint32_t       lz_in;        /* V2.1 压缩探测: 本轮累计输入字节 */
    uint32_t       lz_out;       /* V2.1 压缩探测: 本轮累计输出字节(含帧开销) */
    uint32_t       lz_raw_left;  /* V2.1 >0: 该路已判为不可压缩, 还有这么多字节要原样发送, 用完后重新探测 */
    /* 浏览器 -> 摄像机 的待写入数据: 能放下"改写后的整个请求头 + 同一帧里跟在其后的正文" */
    uint8_t        wbuf[TUN_WEB_CHUNK_MAX + TUN_HEAD_MAX + 80];
    uint8_t        req[TUN_HEAD_MAX];         /* 浏览器请求头 */
    uint8_t        rsp[TUN_HEAD_MAX];         /* 摄像机响应头 */
} cam_tunnel_link_t;

/* 纯 CPU 读写的多路状态与请求/响应头缓冲，迁入 TCMSRAM(.RAM_D1) 释放 AHB SRAM */
__attribute__((section(".RAM_D1"))) static cam_tunnel_link_t s_links[CAM_TUNNEL_MAX_STREAMS];

/* ---------------- 隧道状态 ---------------- */
static struct netconn *s_tconn;             /* 到服务器的长连接 */
static volatile cam_tunnel_state_e s_state; /* 对外显示的状态 */
static volatile uint8_t s_reload;           /* 网页改了参数: 要求断开重连 */
static uint8_t  s_auth_fail;                /* 最近一次断开是否疑似令牌错误 */
static uint32_t s_connect_tick;             /* 发起连接的时刻 */
static uint32_t s_auth_tick;                /* AUTH 发出的时刻 */
static uint32_t s_last_rx;                  /* 最近一次收到服务器数据 */
static uint32_t s_retry_tick;               /* 允许再次重连的时刻 */
static uint32_t s_log_tick;                 /* 周期打印 */
static uint32_t s_fail_count;               /* 连续连接失败次数 */
static uint32_t s_blocked;                  /* 累计拦截次数 */
static uint32_t s_bytes;                    /* 累计双向转发字节 */
static tunnel_param_t s_param;              /* 当前使用的参数(每次重连时从 app 层取) */
static char s_auth_payload[64];             /* AUTH 帧 payload: "token|12位芯片UID" */

/* 收帧缓冲: 5 字节头 + 最大 payload + 一个网段, 保证最大帧总能凑齐 */
static uint8_t  s_rx[TUN_HDR_LEN + TUN_PAYLOAD_MAX + TUN_RX_SEG_MAX];
static uint16_t s_rx_len;

/* 发送环形缓冲: 一次 netconn_write 写不完的数据留在这里, 下一轮继续写 */
static uint8_t  s_txq[TUN_TXQ_SIZE];
static uint16_t s_txh;                      /* 写位置 */
static uint16_t s_txt;                      /* 读位置 */
static uint32_t s_tx_tick;                  /* 发送缓冲最近一次有数据写进 TCP 的时刻 */
static uint32_t s_tx_wb;                    /* 累计"协议栈暂时收不下"次数(诊断) */
static uint32_t s_frame_tick;               /* 接收缓冲最近一次成功拆出一帧的时刻 */

static uint8_t  s_msg[512];                 /* 拼 HTTP 错误响应用 */
static uint8_t  s_head_tmp[TUN_HEAD_MAX + 80];   /* 请求头改写结果 */

/* ---------------- V2.1 发送方向压缩状态 ---------------- */
static td_t     s_td;                       /* 压缩器(约 130KB, 静态分配在 AHB SRAM): 整条隧道方向共用, 各路数据交替进入同一个历史 */
static uint8_t  s_lz_buf[TD_OUT_MAX];       /* 压缩输出暂存 */
static uint8_t  s_lz_on;                    /* 1: 服务器已回 CAPS_ACK "Z1", 可以发 DATA_Z 帧 */
static uint32_t s_lz_in;                    /* 累计: 送进压缩器的原始字节 */
static uint32_t s_lz_out;                   /* 累计: 压缩后发出的字节(不含帧头) */

/* ---------------- 诊断: 隧道 TCP 两个方向的字节数与峰值速率 ---------------- */
static uint32_t s_rx_bytes;                 /* 累计: 服务器 -> 设备(隧道 TCP 收到的字节, 含帧头) */
static uint32_t s_tx_bytes;                 /* 累计: 设备 -> 服务器(写进隧道 TCP 的字节, 含帧头) */
static uint32_t s_rate_sec_tick;            /* 当前统计秒的起点 */
static uint32_t s_rate_sec_tx;              /* 当前统计秒起点时的发送字节 */
static uint32_t s_rate_peak_kb;             /* 周期内单秒最高发送速率(KB/s) */

/* USB 主机驱动的收包统计(定义在 CherryUSB port/dwc2/usb_hc_dwc2.c): 设备侧 USB 只有一个主机通道、收发分时,
 * 这几个数用来判断"单个 1ms 帧内实际发了几个 64 字节包", 从而区分瓶颈在 4G 链路还是 USB 驱动 */
extern volatile uint32_t g_dwc2_in_pkts;    /* bulk IN 完成的包数(4G 模块 -> 单片机) */
extern volatile uint32_t g_dwc2_in_bytes;
extern volatile uint32_t g_dwc2_out_pkts;   /* bulk OUT 完成的包数(单片机 -> 4G 模块) */
extern volatile uint32_t g_dwc2_out_bytes;
extern volatile uint32_t g_dwc2_out_nak;    /* bulk OUT 被模块 NAK 的次数(每次至少损失一个 1ms 帧) */
extern volatile uint32_t g_dwc2_max_pkts_frame; /* 单个 1ms 帧内完成的最多的包数(收+发, 开机以来) */
extern volatile uint32_t g_dwc2_out_wait_max;   /* bulk OUT 等待主机通道的最长时间(ms, 开机以来) */

/* ---------------- 摄像机网络状态(转发前判断 + 网页"隧道状态"提示"摄像机IP不通"的依据) ---------------- */
/* 不自行探测: 取程序已有的摄像机检测结果 com_report_get_camera_status(), 见 cam_net_state() */

/* ---------------- 小工具 ---------------- */

static uint32_t tun_now(void)
{
    return (uint32_t)xTaskGetTickCount();
}

/* 从 t0 时刻到现在经过的毫秒数(诊断计时用) */
static uint32_t tun_elapsed_ms(uint32_t t0)
{
    return (uint32_t)(((uint32_t)(tun_now() - t0)) * 1000UL / configTICK_RATE_HZ);
}

static uint8_t ci_lower(uint8_t c)
{
    return (uint8_t)(((c >= 'A') && (c <= 'Z')) ? (c + 32) : c);
}

/* 在 buf[from..len) 中不区分大小写查找 ASCII 串 pat(pat 必须是小写), 返回起始偏移, 找不到返回 len */
static uint16_t mem_find_ci(const uint8_t *buf, uint16_t len, const char *pat, uint16_t from)
{
    uint16_t plen = (uint16_t)strlen(pat);
    uint16_t i, j;

    if((plen == 0) || (len < plen) || (from > (uint16_t)(len - plen)))
    {
        return len;
    }
    for(i = from; i <= (uint16_t)(len - plen); i++)
    {
        for(j = 0; j < plen; j++)
        {
            if(ci_lower(buf[i + j]) != (uint8_t)pat[j])
            {
                break;
            }
        }
        if(j == plen)
        {
            return i;
        }
    }
    return len;
}

/* 从 from 开始查找空行 "\r\n\r\n"(头结束), 返回其偏移, 找不到返回 len */
static uint16_t find_blank_line(const uint8_t *buf, uint16_t len, uint16_t from)
{
    uint16_t i;

    if(len < 4)
    {
        return len;
    }
    if(from > (uint16_t)(len - 4))
    {
        from = (uint16_t)(len - 4);
    }
    for(i = from; i <= (uint16_t)(len - 4); i++)
    {
        if((buf[i] == '\r') && (buf[i + 1] == '\n') && (buf[i + 2] == '\r') && (buf[i + 3] == '\n'))
        {
            return i;
        }
    }
    return len;
}

static uint16_t put_str(uint8_t *dst, uint16_t pos, const char *s)
{
    while(*s != 0)
    {
        dst[pos++] = (uint8_t)(*s++);
    }
    return pos;
}

static uint16_t put_u32(uint8_t *dst, uint16_t pos, uint32_t v)
{
    char t[10];
    uint8_t n = 0;

    do
    {
        t[n++] = (char)('0' + (v % 10));
        v /= 10;
    } while(v > 0);
    while(n > 0)
    {
        dst[pos++] = (uint8_t)t[--n];
    }
    return pos;
}

/*
*********************************************************************************************************
*    函 数 名: conn_limit_rcv_wnd
*    功能说明: 把一条已建立连接的接收窗口限制在 win 字节
*    形    参: nc - netconn  win - 窗口上限
*    返 回 值: 无
*    说    明: lwIP 2.2 没有按连接设置窗口的接口(只有全局 TCP_WND)。tcp_recved() 每次读走数据都会把窗口
*              重新放大到 TCP_WND, 所以每读一次都要重新压一次; 并主动发一个带新窗口的 ACK, 否则小窗口下
*              发送端等到窗口不足一个报文时会停住, 而窗口更新又没有机会带出去。必须在核心锁内改 pcb。
*********************************************************************************************************
*/
static void conn_limit_rcv_wnd(struct netconn *nc, uint16_t win)
{
    struct tcp_pcb *pcb;
    uint32_t t0 = tun_now();

    LOCK_TCPIP_CORE();
    pcb = nc->pcb.tcp;
    if((pcb != NULL) && (pcb->state == ESTABLISHED))
    {
        if(pcb->rcv_wnd > win)
        {
            pcb->rcv_wnd = win;
        }
        if(pcb->rcv_ann_wnd > win)
        {
            pcb->rcv_ann_wnd = win;
        }
        /* 读走数据后立即通告新窗口(tcp_recved 只在放大超过阈值时才主动发) */
        pcb->flags |= TF_ACK_NOW;
        (void)tcp_output(pcb);
    }
    UNLOCK_TCPIP_CORE();
    if(TUN_DEBUG_LOG != 0)
    {
        uint32_t ms = tun_elapsed_ms(t0);   /* 含等锁时间, 在锁外打印 */
        if(ms > 50)
        {
            printf("[TUNNEL] core lock %lums\r\n", (unsigned long)ms);
        }
    }
}

/*
*********************************************************************************************************
*    函 数 名: conn_set_snd_wnd
*    功能说明: 把一条已建立连接的"在途数据上限"(发送缓冲)设为 win 字节, 并关闭 Nagle
*    形    参: nc - netconn(已连接, 尚未写入数据)  win - 在途上限(<= 65535)
*    返 回 值: 无
*    说    明: lwIP 每条连接已递交未确认的数据不超过 pcb->snd_buf(初值 TCP_SND_BUF), 吞吐 <= snd_buf / 往返时延。
*              隧道的所有浏览器连接复用同一条 TCP, 4G 往返约 100ms 时 6*MSS 只有约 60KB/s, 所以只给隧道连接放大
*              (其它连接仍用 TCP_SND_BUF)。ssthresh 同步放大, 让慢启动一直涨到在途上限(初值只有 TCP_SND_BUF)。
*              关闭 Nagle: 否则不足一个 MSS 的尾段要等前一段被确认(一个 4G 往返)才发出。
*              snd_buf 是 16 位字段, win 必须 <= 65535; 对应的发送队列 pbuf 个数上限 TCP_SND_QUEUELEN 见 lwipopts.h。
*              必须在核心锁内改 pcb。
*********************************************************************************************************
*/
static void conn_set_snd_wnd(struct netconn *nc, uint32_t win)
{
    struct tcp_pcb *pcb;

    LOCK_TCPIP_CORE();
    pcb = nc->pcb.tcp;
    if((pcb != NULL) && (pcb->state == ESTABLISHED) && (win <= 65535UL))
    {
        if(pcb->snd_buf <= TCP_SND_BUF)
        {
            pcb->snd_buf = (u16_t)(win - (TCP_SND_BUF - pcb->snd_buf));  /* 已递交未确认的部分保持已占用 */
        }
        if(pcb->ssthresh < win)
        {
            pcb->ssthresh = (tcpwnd_size_t)win;
        }
        tcp_nagle_disable(pcb);
    }
    UNLOCK_TCPIP_CORE();
}

/*
*********************************************************************************************************
*    函 数 名: conn_connect_done
*    功能说明: 查询非阻塞 connect 是否完成
*    形    参: nc - netconn
*    返 回 值: 1-已完成(err 为结果, ERR_OK 表示连上) 0-仍在连接
*********************************************************************************************************
*/
static uint8_t conn_connect_done(struct netconn *nc, err_t *err)
{
    uint8_t done;

    LOCK_TCPIP_CORE();
    done = (uint8_t)(nc->state != NETCONN_CONNECT);
    *err = ERR_OK;
    if(done && (nc->pcb.tcp == NULL))
    {
        /* 失败: lwIP 已释放 pcb, 错误码留在 pending_err(这里只读不清) */
        *err = (nc->pending_err != ERR_OK) ? nc->pending_err : ERR_CONN;
    }
    UNLOCK_TCPIP_CORE();
    return done;
}

/*
*********************************************************************************************************
*    函 数 名: wired_netif_index
*    功能说明: 取有线网卡在 lwIP 中的序号(供 netconn_bind_if 使用)
*    形    参: 无
*    返 回 值: 网卡序号(1 起), 0 表示未加入协议栈
*********************************************************************************************************
*/
static uint8_t wired_netif_index(void)
{
    uint8_t idx;

    LOCK_TCPIP_CORE();
    idx = netif_get_index(&g_lwip_netif);
    UNLOCK_TCPIP_CORE();
    return idx;
}

/*
*********************************************************************************************************
*    函 数 名: conn_close
*    功能说明: 关闭并释放一条 netconn(连接中/已连接/已被对端复位 均可)
*    形    参: nc - netconn
*    返 回 值: 无
*    说    明: connect 进行中时 netconn_close 返回 ERR_CONN, 随后的 netconn_delete 会走关闭流程,
*              所以两者都要调用, 不能只调其中一个(否则 pcb 泄漏)。
*********************************************************************************************************
*/
static void conn_close(struct netconn *nc)
{
    if(nc != NULL)
    {
        (void)netconn_close(nc);
        (void)netconn_delete(nc);
    }
}

/*
*********************************************************************************************************
*    函 数 名: tun_target_get
*    功能说明: 取第 tgt 个转发目标的 IP 与端口
*    形    参: tgt - 目标序号  ip[4]/port - 结果
*    返 回 值: 1-目标有效 0-该序号没有可用目标(摄像机未配置)
*    说    明: 0 = 本机 web(固定 127.0.0.1:80); 1~6 = 摄像机 1~6, 走 app 层已有的摄像机参数接口
*              (app_get_camera_function 判断是否配置并取 IP, app_get_camera_port_function 取端口)。每次建链时读取,
*              所以改摄像机配置后立即生效, 不需要重连隧道; 端口未填按 80。
*              序号来源: raw 流 sid 的 bit12~14(PC 助手握手指定), 与网页保存值无关
*********************************************************************************************************
*/
static uint8_t tun_target_get(uint8_t tgt, uint8_t ip[4], uint16_t *port)
{
    if(tgt == 0)
    {
        ip[0] = 127;
        ip[1] = 0;
        ip[2] = 0;
        ip[3] = 1;
        *port = 80;
        return 1;
    }
    if(tgt > TUN_SID_TGT_MAX)
    {
        return 0;
    }
    if(app_get_camera_function(ip, (uint8_t)(tgt - 1)) != 0)
    {
        return 0;                   /* 该位置未配置摄像机: app 层接口在 IP 全 0 时返回非 0 */
    }
    *port = (uint16_t)app_get_camera_port_function((uint8_t)(tgt - 1));
    if(*port == 0)
    {
        *port = 80;
    }
    return 1;
}

/*
*********************************************************************************************************
*    函 数 名: conn_bind_wired
*    功能说明: 把一条连接限定从有线网卡发出(源地址绑有线口 IP + 绑网卡序号)
*    形    参: conn - netconn
*    返 回 值: 1-成功 0-有线口未就绪或绑定失败
*    说    明: lwIP 2.2 的 tcp pcb 带 netif_idx, 选路和收包都限定在这块网卡, 不依赖摄像机与有线口同网段,
*              也不受"默认网卡是谁"影响
*********************************************************************************************************
*/
static uint8_t conn_bind_wired(struct netconn *conn)
{
    if((netif_is_up(&g_lwip_netif) == 0) || ip4_addr_isany_val(*netif_ip4_addr(&g_lwip_netif)))
    {
        return 0;
    }
    if(netconn_bind(conn, netif_ip_addr4(&g_lwip_netif), 0) != ERR_OK)
    {
        return 0;
    }
    return (uint8_t)((netconn_bind_if(conn, wired_netif_index()) == ERR_OK) ? 1 : 0);
}

/*
*********************************************************************************************************
*    函 数 名: cam_net_state
*    功能说明: 取第 idx 台摄像机(0 起)的网络状态: 直接读程序已有的检测结果, 不自行探测
*    形    参: idx - 摄像机序号 0~5
*    返 回 值: CAM_TUNNEL_CAM_UNKNOWN-未配置 / CAM_TUNNEL_CAM_OK-网络正常(含延时/丢包) / CAM_TUNNEL_CAM_FAIL-网络故障
*    说    明: com_report_get_camera_status() 返回 0-无IP 1-正常 2-故障 4-延时 5-丢包(网线断开按故障), 由 Ping/
*              端口扫描/RTSP/ONVIF 检测经 det_set_camera_status() 写入。延时/丢包说明网络可达, 照常转发。
*********************************************************************************************************
*/
static uint8_t cam_net_state(uint8_t idx)
{
    uint8_t st = com_report_get_camera_status(idx);

    if(st == NET_STATUS_NO_IP)
    {
        return CAM_TUNNEL_CAM_UNKNOWN;
    }
    return (uint8_t)((st == NET_STATUS_FAULT) ? CAM_TUNNEL_CAM_FAIL : CAM_TUNNEL_CAM_OK);
}

/* ---------------- 隧道发送环形缓冲 ---------------- */

static uint16_t txq_count(void)
{
    return (uint16_t)((s_txh - s_txt + TUN_TXQ_SIZE) % TUN_TXQ_SIZE);
}

static uint16_t txq_free(void)
{
    return (uint16_t)(TUN_TXQ_SIZE - 1 - txq_count());
}

static void txq_put(const uint8_t *d, uint16_t len)
{
    while(len > 0)
    {
        s_txq[s_txh] = *d++;
        s_txh = (uint16_t)((s_txh + 1) % TUN_TXQ_SIZE);
        len--;
    }
}

/*
*********************************************************************************************************
*    函 数 名: tun_frame_pre
*    功能说明: 把一帧排进发送缓冲, payload 前面再带一段固定前缀 pre(V2.1 DATA_Z 帧用: raw_len + adler32)
*    形    参: type/sid - 帧类型与流号  pre/prelen - 前缀(可为空)  payload/len - 数据
*    返 回 值: ERR_OK / ERR_WOULDBLOCK(缓冲放不下, 调用者稍后重试) / ERR_CLSD / ERR_VAL
*********************************************************************************************************
*/
static err_t tun_frame_pre(uint8_t type, uint16_t sid, const uint8_t *pre, uint16_t prelen,
                           const uint8_t *payload, uint16_t len)
{
    uint8_t hdr[TUN_HDR_LEN];

    if(s_tconn == NULL)
    {
        return ERR_CLSD;
    }
    if((uint32_t)(len + prelen) > TUN_PAYLOAD_MAX)
    {
        return ERR_VAL;
    }
    if(txq_free() < (uint16_t)(TUN_HDR_LEN + prelen + len))
    {
        return ERR_WOULDBLOCK;
    }
    hdr[0] = type;
    hdr[1] = (uint8_t)(sid >> 8);
    hdr[2] = (uint8_t)(sid & 0xFF);
    hdr[3] = (uint8_t)((len + prelen) >> 8);
    hdr[4] = (uint8_t)((len + prelen) & 0xFF);
    txq_put(hdr, TUN_HDR_LEN);
    if((prelen > 0) && (pre != NULL))
    {
        txq_put(pre, prelen);
    }
    if((len > 0) && (payload != NULL))
    {
        txq_put(payload, len);
    }
    s_bytes += (uint32_t)(TUN_HDR_LEN + prelen + len);
    return ERR_OK;
}

/* 把一帧排进发送缓冲。ERR_WOULDBLOCK: 缓冲放不下, 调用者稍后重试 */
static err_t tun_frame(uint8_t type, uint16_t sid, const uint8_t *payload, uint16_t len)
{
    return tun_frame_pre(type, sid, NULL, 0, payload, len);
}

/*
*********************************************************************************************************
*    函 数 名: tun_flush
*    功能说明: 把发送缓冲里的数据尽量写进隧道 TCP(非阻塞, 写不完留着下一轮)
*    形    参: 无
*    返 回 值: ERR_OK - 正常(含暂时写不进)  其它 - 隧道已断
*    说    明: 每次只交给 lwIP 不超过一个 MSS 的连续数据。netconn_write(NETCONN_COPY) 要在堆上申请一块
*              与本次写入长度相等的连续空间, 以前一次递交整段(最长 8KB): 堆被按不同大小反复切分后,
*              拿不出大块连续空间, tcp_write 一直返回 ERR_MEM(非阻塞下表现为 ERR_WOULDBLOCK), 发送缓冲
*              里的数据永远发不出去, 连 PONG 也堵在后面。按 MSS 分块后堆上的分配块大小统一。
*********************************************************************************************************
*/
static err_t tun_flush(void)
{
    err_t err = ERR_OK;
    uint8_t round;

    if((txq_count() == 0) || (s_tconn == NULL))
    {
        s_tx_tick = tun_now();          /* 空闲: 停滞看门狗重新计时 */
        return ERR_OK;
    }
    for(round = 0; (round < TUN_FLUSH_ROUNDS) && (err == ERR_OK) && (s_txt != s_txh); round++)
    {
        size_t done = 0;
        uint16_t n;

        /* 只取连续的一段, 回绕部分下一次再写; 单次不超过一个 MSS */
        n = (s_txt < s_txh) ? (uint16_t)(s_txh - s_txt) : (uint16_t)(TUN_TXQ_SIZE - s_txt);
        if(n > TCP_MSS)
        {
            n = TCP_MSS;
        }
        {
            uint32_t t0 = tun_now();
            err = netconn_write_partly(s_tconn, &s_txq[s_txt], n, NETCONN_COPY, &done);
            if(TUN_DEBUG_LOG != 0)
            {
                uint32_t ms = tun_elapsed_ms(t0);
                if(ms > 50)
                {
                    printf("[TUNNEL] tun write slow %lums n=%u done=%u err=%d\r\n",
                           (unsigned long)ms, (unsigned)n, (unsigned)done, (int)err);
                }
            }
        }
        if(err == ERR_WOULDBLOCK)
        {
            s_tx_wb++;                 /* 诊断: 协议栈暂时收不下(发送缓冲满或堆分配失败) */
            return ERR_OK;
        }
        if(err != ERR_OK)
        {
            return err;
        }
        if(done == 0)
        {
            return ERR_OK;
        }
        s_txt = (uint16_t)((s_txt + (uint16_t)done) % TUN_TXQ_SIZE);
        s_tx_bytes += (uint32_t)done;       /* 诊断: 实际写进隧道 TCP 的字节 */
        s_tx_tick = tun_now();
    }
    return err;
}

/* ---------------- HTTP 错误页 ---------------- */

static const char s_body_400[] = "400 Bad Request: header too long.\r\n";
static const char s_body_403[] =
    "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>403</title></head><body>"
    "<h3>403 Forbidden by device</h3>"
    "<p>Request rejected.</p></body></html>";   /* V1.17: 设备不再按内容拦截, 保留错误页兼容旧调用 */
static const char s_body_413[] = "413 Payload Too Large.\r\n";
static const char s_body_502[] = "502 Camera unreachable (device wired LAN).\r\n";
static const char s_body_503[] = "503 Device busy: too many tunnel streams.\r\n";
static const char s_body_504[] = "504 Camera response timeout.\r\n";

/* 内部错误码(HTTP 状态行都是 502, 正文不同): 摄像机网络故障 / 该位置未配置摄像机 */
#define CODE_CAM_NET             601
#define CODE_CAM_NOCFG           602

/* "网络故障"页: 中文用 UTF-8 转义写, 与源码文件编码无关; 中间拼摄像机编号 */
static const char s_body_camnet_a[] =
    "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>"
    "\xE7\xBD\x91\xE7\xBB\x9C\xE6\x95\x85\xE9\x9A\x9C"                       /* 网络故障 */
    "</title></head><body><h3>"
    "\xE7\xBD\x91\xE7\xBB\x9C\xE6\x95\x85\xE9\x9A\x9C"                       /* 网络故障 */
    "</h3><p>"
    "\xE6\x91\x84\xE5\x83\x8F\xE6\x9C\xBA";                                  /* 摄像机 */
static const char s_body_camnet_b[] =
    " "
    "\xE7\xBD\x91\xE7\xBB\x9C\xE4\xB8\x8D\xE9\x80\x9A\xEF\xBC\x8C"            /* 网络不通， */
    "\xE6\x9C\xAC\xE6\xAC\xA1\xE8\xAF\xB7\xE6\xB1\x82\xE6\xB2\xA1\xE6\x9C\x89\xE8\xBD\xAC\xE5\x8F\x91\xE3\x80\x82"  /* 本次请求没有转发。 */
    "</p><p>"
    "\xE8\xAF\xB7\xE6\xA3\x80\xE6\x9F\xA5\xE6\x91\x84\xE5\x83\x8F\xE6\x9C\xBA\xE4\xBE\x9B\xE7\x94\xB5\xE3\x80\x81"  /* 请检查摄像机供电、 */
    "\xE7\xBD\x91\xE7\xBA\xBF\xE5\x92\x8C" " IP "                            /* 网线和 IP */
    "\xE8\xAE\xBE\xE7\xBD\xAE\xEF\xBC\x8C"                                   /* 设置， */
    "\xE6\x81\xA2\xE5\xA4\x8D\xE5\x90\x8E\xE5\x88\xB7\xE6\x96\xB0\xE9\xA1\xB5\xE9\x9D\xA2\xE3\x80\x82"          /* 恢复后刷新页面。 */
    "</p></body></html>";
static char s_body_buf[400];     /* 拼带摄像机编号的正文用 */

/* 拼带摄像机编号的正文: "网络故障"页(网络不通) 或 未配置提示, 返回正文长度 */
static uint16_t cam_body_build(uint8_t tgt, uint8_t net_fault)
{
    uint16_t pos = 0;
    uint8_t *b = (uint8_t *)s_body_buf;

    if(net_fault != 0)
    {
        pos = put_str(b, pos, s_body_camnet_a);
        pos = put_u32(b, pos, tgt);
        pos = put_str(b, pos, s_body_camnet_b);
    }
    else
    {
        pos = put_str(b, pos, "502 Camera ");
        pos = put_u32(b, pos, tgt);
        pos = put_str(b, pos, " is not configured on the device web page.\r\n");
    }
    return pos;
}

/*
*********************************************************************************************************
*    函 数 名: http_error_frame
*    功能说明: 生成一条完整的 HTTP 错误响应并排进隧道发送缓冲(给浏览器看)
*    形    参: sid - 隧道流号  code - 400/403/413/502/503/504 或内部码 CODE_CAM_NET/CODE_CAM_NOCFG
*              tgt - 转发目标序号(内部码的正文里显示摄像机编号用)
*    返 回 值: ERR_OK / ERR_WOULDBLOCK(缓冲满, 稍后重试)
*********************************************************************************************************
*/
static err_t http_error_frame(uint16_t sid, uint16_t code, uint8_t tgt)
{
    const char *status;
    const char *ctype = "text/plain";
    const char *body = s_body_502;
    uint32_t blen;

    switch(code)
    {
        case 400: status = "400 Bad Request";            body = s_body_400; break;
        case 403: status = "403 Forbidden";              body = s_body_403; ctype = "text/html; charset=utf-8"; break;
        case 413: status = "413 Payload Too Large";      body = s_body_413; break;
        case 503: status = "503 Service Unavailable";    body = s_body_503; break;
        case 504: status = "504 Gateway Timeout";        body = s_body_504; break;
        case CODE_CAM_NET:   status = "502 Bad Gateway"; ctype = "text/html; charset=utf-8"; break;
        case CODE_CAM_NOCFG: status = "502 Bad Gateway"; break;
        default:  status = "502 Bad Gateway";            body = s_body_502; break;
    }
    if((code == CODE_CAM_NET) || (code == CODE_CAM_NOCFG))
    {
        blen = cam_body_build(tgt, (uint8_t)((code == CODE_CAM_NET) ? 1 : 0));
        body = s_body_buf;
    }
    else
    {
        blen = (uint32_t)strlen(body);
    }
    {
        uint16_t pos = 0;
        pos = put_str(s_msg, pos, "HTTP/1.1 ");
        pos = put_str(s_msg, pos, status);
        pos = put_str(s_msg, pos, "\r\nContent-Type: ");
        pos = put_str(s_msg, pos, ctype);
        pos = put_str(s_msg, pos, "\r\nCache-Control: no-store\r\nContent-Length: ");
        pos = put_u32(s_msg, pos, blen);
        pos = put_str(s_msg, pos, "\r\nConnection: close\r\n\r\n");
        memcpy(&s_msg[pos], body, blen);
        pos = (uint16_t)(pos + blen);

        return tun_frame(FRAME_DATA, sid, s_msg, pos);
    }
}

/* ---------------- 每路连接 ---------------- */

static cam_tunnel_link_t *link_find(uint16_t sid)
{
    uint8_t i;

    for(i = 0; i < CAM_TUNNEL_MAX_STREAMS; i++)
    {
        if((s_links[i].conn != NULL) && (s_links[i].sid == sid))
        {
            return &s_links[i];
        }
    }
    return NULL;
}

static void link_release(cam_tunnel_link_t *lk)
{
    if(TUN_DEBUG_LOG != 0)
    {
        printf("[TUNNEL] sid=%u release st=%u total=%u\r\n",
               (unsigned)lk->sid, (unsigned)lk->st, (unsigned)lk->total);
    }
    if(lk->pend != NULL)
    {
        pbuf_free(lk->pend);
    }
    conn_close(lk->conn);
    memset(lk, 0, sizeof(*lk));
    lk->conn = NULL;
}

/* 这一路失败: 给浏览器回 code 错误页后关闭 */
static void link_fail(cam_tunnel_link_t *lk, uint16_t code)
{
    if(code == 403)
    {
        s_blocked++;
    }
    lk->err_code = code;
    lk->head_len = 0;
    lk->wlen = 0;
    lk->st = LS_CLOSING;
}

/* 连不上转发目标: 摄像机给"网络故障"页, 本机 web 给普通 502 */
static void link_net_fail(cam_tunnel_link_t *lk)
{
    link_fail(lk, (uint16_t)((lk->tgt != 0) ? CODE_CAM_NET : 502));
}

/* 正常收尾: 把剩余响应头数据放行后发 CLOSE */
static void link_close(cam_tunnel_link_t *lk)
{
    if(lk->phase != PH_RSP_HEAD)
    {
        lk->head_len = 0;
    }
    lk->wlen = 0;
    lk->st = LS_CLOSING;
}

/*
*********************************************************************************************************
*    函 数 名: link_to_camera
*    功能说明: 浏览器 -> 摄像机: 交给该路一段数据(最多 TUN_WEB_CHUNK_MAX 字节)
*    形    参: lk - 该路连接  data/len - 数据
*    返 回 值: 0-已接收(或该路已进入收尾) 1-暂存区放不下, 调用者稍后重试(这一段不能丢)
*    说    明: 摄像机未连上或一次写不完时暂存在 wbuf, 由 link_flush() 续写
*********************************************************************************************************
*/
static uint8_t link_to_camera(cam_tunnel_link_t *lk, const uint8_t *data, uint16_t len)
{
    size_t done = 0;
    err_t err;

    if(len == 0)
    {
        return 0;
    }
    if(lk->st == LS_CLOSING)
    {
        return 0;               /* 这一路已在收尾, 后续浏览器数据不再转发 */
    }
    if((lk->st != LS_CONNECTED) || (lk->wlen != 0))
    {
        /* 摄像机还在连接中 / 已有暂存数据: 追加到暂存区(缓冲已按最坏情况留足, 一定放得下) */
        if((uint32_t)(lk->wlen + len) > sizeof(lk->wbuf))
        {
            link_fail(lk, 502);
            return 0;
        }
        memcpy(&lk->wbuf[lk->wlen], data, len);
        lk->wlen = (uint16_t)(lk->wlen + len);
        return 0;
    }
    lk->tick = tun_now();
    err = netconn_write_partly(lk->conn, data, len, NETCONN_COPY, &done);
    if(err == ERR_WOULDBLOCK)
    {
        done = 0;
    }
    else if(err != ERR_OK)
    {
        link_fail(lk, 502);
        return 0;
    }
    if(done < len)
    {
        lk->wlen = (uint16_t)(len - done);
        lk->woff = 0;
        memcpy(lk->wbuf, data + done, lk->wlen);
    }
    return 0;
}

/* 把暂存的浏览器数据继续写往摄像机 */
static void link_flush(cam_tunnel_link_t *lk)
{
    size_t done = 0;
    err_t err;

    if((lk->wlen == 0) || (lk->st != LS_CONNECTED))
    {
        return;
    }
    err = netconn_write_partly(lk->conn, &lk->wbuf[lk->woff], (size_t)(lk->wlen - lk->woff),
                               NETCONN_COPY, &done);
    if(TUN_DEBUG_LOG != 0)
    {
        printf("[TUNNEL] sid=%u wr %u/%u done=%u err=%d\r\n",
               (unsigned)lk->sid, (unsigned)(lk->wlen - lk->woff), (unsigned)lk->wlen,
               (unsigned)done, (int)err);
    }
    if(err == ERR_WOULDBLOCK)
    {
        return;
    }
    if(err != ERR_OK)
    {
        link_fail(lk, 502);
        return;
    }
    lk->woff = (uint16_t)(lk->woff + done);
    if(lk->woff >= lk->wlen)
    {
        lk->wlen = 0;
        lk->woff = 0;
    }
    lk->tick = tun_now();
}

/*
*********************************************************************************************************
*    函 数 名: head_field
*    功能说明: 在 HTTP 头(到 head_end 为止, 不含最后的空行)中查找名为 name(小写)的字段
*    形    参: buf/head_end - 头数据  name - 小写字段名  skip_first - 1 表示第一行是请求行要跳过
*              vpos/vlen - 找到时返回值的偏移与长度(已去除首尾空白)
*    返 回 值: 1-找到 0-没找到
*********************************************************************************************************
*/
static uint8_t head_field(const uint8_t *buf, uint16_t head_end, const char *name, uint8_t skip_first,
                          uint16_t *vpos, uint16_t *vlen)
{
    uint16_t pos = 0;
    uint16_t nlen = (uint16_t)strlen(name);

    if(skip_first)
    {
        while((pos < head_end) && !((buf[pos] == '\r') && (buf[pos + 1] == '\n')))
        {
            pos++;
        }
        pos = (uint16_t)(pos + 2);
    }
    while(pos < head_end)
    {
        uint16_t e = pos;
        uint16_t c;

        while((e < head_end) && !((buf[e] == '\r') && (buf[e + 1] == '\n')))
        {
            e++;
        }
        /* 本行为 [pos, e), 冒号前是字段名 */
        for(c = pos; (c < e) && (buf[c] != ':'); c++)
        {
        }
        if((c < e) && ((uint16_t)(c - pos) == nlen))
        {
            uint8_t match = 1;
            uint16_t k;
            for(k = 0; k < nlen; k++)
            {
                if(ci_lower(buf[pos + k]) != (uint8_t)name[k])
                {
                    match = 0;
                    break;
                }
            }
            if(match)
            {
                uint16_t v = (uint16_t)(c + 1);
                uint16_t ve = e;
                while((v < ve) && ((buf[v] == ' ') || (buf[v] == '\t')))
                {
                    v++;
                }
                while((ve > v) && ((buf[ve - 1] == ' ') || (buf[ve - 1] == '\t')))
                {
                    ve--;
                }
                *vpos = v;
                *vlen = (uint16_t)(ve - v);
                return 1;
            }
        }
        pos = (uint16_t)(e + 2);
    }
    return 0;
}

/* 当前行是否就是 head_field 找到的那个字段(用值的位置落在行内判断) */
static uint8_t line_is_field(const uint8_t *buf, uint16_t head_end, const char *name, uint16_t l, uint16_t le)
{
    uint16_t vpos = 0, vlen = 0;

    (void)vlen;
    return (uint8_t)(head_field(buf, head_end, name, 1, &vpos, &vlen) && (vpos > l) && (vpos <= le));
}

/*
*********************************************************************************************************
*    函 数 名: link_req_head_process
*    功能说明: 浏览器请求头改写: 路径(含查询参数)与全部头字段原样保留, 只把 Host 改成摄像机地址,
*              Connection 改成 close(普通请求)或 Upgrade(WebSocket 升级请求), 然后交给摄像机
*    形    参: lk - 该路连接(请求头在 lk->req, 长度 lk->head_len)  head_end - 空行偏移
*    返 回 值: 无(V1.17 起不再拦截任何请求; 仅请求行格式错误/头缓冲不足时回 400)
*********************************************************************************************************
*/
static void link_req_head_process(cam_tunnel_link_t *lk, uint16_t head_end)
{
    const uint8_t *p = lk->req;
    uint16_t pos, e, sp1, sp2, path_s, path_e, out = 0;
    uint16_t vpos = 0, vlen = 0;
    uint8_t is_ws;

    /* ---- 请求行: METHOD SP PATH SP VERSION ---- */
    for(e = 0; (e < head_end) && !((p[e] == '\r') && (p[e + 1] == '\n')); e++)
    {
    }
    sp1 = e;
    for(pos = 0; (pos < e) && (p[pos] != ' '); pos++)
    {
    }
    if(pos < e)
    {
        sp1 = pos;
        for(pos = (uint16_t)(sp1 + 1); (pos < e) && (p[pos] != ' '); pos++)
        {
        }
    }
    if(sp1 >= e)
    {
        link_fail(lk, 400);
        return;
    }
    sp2 = (pos < e) ? pos : e;
    path_s = (uint16_t)(sp1 + 1);
    path_e = sp2;

    /* 代理形式的绝对地址 http://host/path 改成路径 */
    if((uint16_t)(path_e - path_s) > 7)
    {
        uint16_t k = mem_find_ci(&p[path_s], (uint16_t)(path_e - path_s), "://", 0);
        if(k < (uint16_t)(path_e - path_s))
        {
            k = (uint16_t)(path_s + k + 3);
            while((k < path_e) && (p[k] != '/'))
            {
                k++;
            }
            path_s = (k < path_e) ? k : path_e;
        }
    }

    /* V1.17: 请求路径(含 ? 后的全部查询参数)不再做关键字过滤, 请求体大小、WebSocket、分块上传
     * 也不再检查, 摄像机 WEB 界面的所有请求(含视频预览/抓图/回放/大文件)一律转发。
     * 只判断是不是 WebSocket 升级: 是则把 Connection 改写成 Upgrade, 否则按普通请求改写成 close。 */
    is_ws = (uint8_t)(head_field(p, head_end, "upgrade", 1, &vpos, &vlen) ? 1 : 0);
    lk->is_ws = is_ws;   /* 记到本路: 101 响应头不改写, 空闲判据用 120s */

    /* ---- 重组请求头: 请求行 + 除 Host/Connection 外的全部字段 + 新 Host + Connection ---- */
    if(path_s != (uint16_t)(sp1 + 1))
    {
        memcpy(s_head_tmp, p, (size_t)(sp1 + 1));            /* METHOD + 空格 */
        out = (uint16_t)(sp1 + 1);
        memcpy(&s_head_tmp[out], &p[path_s], (size_t)(path_e - path_s));
        out = (uint16_t)(out + (path_e - path_s));
        out = put_str(s_head_tmp, out, " HTTP/1.1\r\n");
    }
    else
    {
        memcpy(s_head_tmp, p, (size_t)(e + 2));
        out = (uint16_t)(out + e + 2);
    }
    pos = (uint16_t)(e + 2);
    while(pos < head_end)
    {
        uint16_t le = pos, c;
        while((le < head_end) && !((p[le] == '\r') && (p[le + 1] == '\n')))
        {
            le++;
        }
        for(c = pos; (c < le) && (p[c] != ':'); c++)
        {
        }
        if((c < le) && !line_is_field(p, head_end, "host", pos, le) &&
           !line_is_field(p, head_end, "connection", pos, le) &&
           !line_is_field(p, head_end, "proxy-connection", pos, le))
        {
            if((uint16_t)(out + (le - pos) + 2 + 64) > sizeof(s_head_tmp))
            {
                link_fail(lk, 400);
                return;
            }
            memcpy(&s_head_tmp[out], &p[pos], (size_t)(le - pos + 2));
            out = (uint16_t)(out + le - pos + 2);
        }
        pos = (uint16_t)(le + 2);
    }
    out = put_str(s_head_tmp, out, "Host: ");
    out = put_u32(s_head_tmp, out, lk->tip[0]);
    s_head_tmp[out++] = '.';
    out = put_u32(s_head_tmp, out, lk->tip[1]);
    s_head_tmp[out++] = '.';
    out = put_u32(s_head_tmp, out, lk->tip[2]);
    s_head_tmp[out++] = '.';
    out = put_u32(s_head_tmp, out, lk->tip[3]);
    if(lk->tport != 80)
    {
        s_head_tmp[out++] = ':';
        out = put_u32(s_head_tmp, out, lk->tport);
    }
    if(is_ws != 0)
    {
        /* WebSocket: Upgrade/Sec-WebSocket-* 等字段已原样保留, 连接改成 Upgrade; 摄像机回 101 后,
         * 浏览器与摄像机之间的双向帧在 PH_STREAM / 非 PH_REQ_HEAD 阶段按正文原样透传 */
        out = put_str(s_head_tmp, out, "\r\nConnection: Upgrade\r\n\r\n");
    }
    else
    {
        out = put_str(s_head_tmp, out, "\r\nConnection: close\r\n\r\n");
    }

    (void)link_to_camera(lk, s_head_tmp, out);
    if((lk->st != LS_CLOSING) && (lk->head_len > (uint16_t)(head_end + 4)))
    {
        /* 同一批数据里紧跟在请求头后面的正文 */
        (void)link_to_camera(lk, &p[head_end + 4], (uint16_t)(lk->head_len - head_end - 4));
    }
    lk->head_len = 0;
    lk->phase = (lk->st == LS_CLOSING) ? PH_REQ_BODY : PH_RSP_HEAD;
}

/* 摄像机响应头(空行在 head_end 处)里补一行 X-Tunnel-Target: 序号@IP。隧道服务器按它划分静态资源缓存空间:
 * 改了转发目标(本机web / 摄像机N / 摄像机 IP)后同一个路径的内容不同, 不能混用。缓冲放不下就不加 */
static void link_rsp_add_target(cam_tunnel_link_t *lk, uint16_t head_end)
{
    uint8_t line[48];
    uint16_t n = 0;
    uint16_t at;

    n = put_str(line, n, "X-Tunnel-Target: ");
    n = put_u32(line, n, lk->tgt);
    n = put_str(line, n, "@");
    n = put_u32(line, n, lk->tip[0]);
    line[n++] = '.';
    n = put_u32(line, n, lk->tip[1]);
    line[n++] = '.';
    n = put_u32(line, n, lk->tip[2]);
    line[n++] = '.';
    n = put_u32(line, n, lk->tip[3]);
    n = put_str(line, n, "\r\n");
    if(((uint32_t)lk->head_len + n) > sizeof(lk->rsp))
    {
        return;
    }
    /* head_end 指向头结束空行 "\r\n\r\n" 的第一个 CR, at 要跳过前一个头字段结尾的 CRLF(见下):
     * 若把新行插在 head_end 处, 它会粘在最后一个头字段后面, 例如 Content-Type 变成
     * "text/htmlX-Tunnel-Target: 3@...", 浏览器按未知类型处理 -> 页面空白; 同时多出的 CRLF 还会
     * 挤进正文, 让 Content-Length 少 2 字节。所以插在 head_end+2(空行 CRLF 之前) */
    at = (uint16_t)(head_end + 2);
    memmove(&lk->rsp[at + n], &lk->rsp[at], (size_t)(lk->head_len - at));
    memcpy(&lk->rsp[at], line, n);
    lk->head_len = (uint16_t)(lk->head_len + n);
}

/*
*********************************************************************************************************
*    函 数 名: link_rsp_fix_cache
*    功能说明: 静态代码/字体响应(js/css/font): 把摄像机的 Cache-Control: no-cache 换成 max-age=600
*    形    参: lk - 该路连接  head_end - 空行偏移(改写后按新长度更新)
*    返 回 值: 无
*    说    明: 大华的 js/css 都是 no-cache 且多数没有 ETag/Last-Modified, 浏览器每次刷新都经 4G 全量重下,
*              这是"刷新慢"的主要原因。改写成 10 分钟缓存后, 刷新时这些文件直接走浏览器缓存, 4G 上只剩
*              页面和小接口。摄像机升级页面后用 Ctrl+F5 强制刷新即可。只改静态类型, 页面/接口不动。
*********************************************************************************************************
*/
static void link_rsp_fix_cache(cam_tunnel_link_t *lk, uint16_t *head_end)
{
    static const char new_line[] = "Cache-Control: max-age=600\r\n";
    uint16_t vpos = 0, vlen = 0, line_s, line_e, i, n = (uint16_t)(sizeof(new_line) - 1);
    uint16_t old_len;
    uint8_t is_static = 0;

    if(!head_field(lk->rsp, *head_end, "content-type", 0, &vpos, &vlen))
    {
        return;
    }
    if((mem_find_ci(&lk->rsp[vpos], vlen, "javascript", 0) < vlen) ||
       (mem_find_ci(&lk->rsp[vpos], vlen, "ecmascript", 0) < vlen) ||
       (mem_find_ci(&lk->rsp[vpos], vlen, "text/css", 0) < vlen) ||
       (mem_find_ci(&lk->rsp[vpos], vlen, "font", 0) < vlen))
    {
        is_static = 1;
    }
    if(is_static == 0)
    {
        return;
    }
    if(!head_field(lk->rsp, *head_end, "cache-control", 0, &vpos, &vlen))
    {
        return;                              /* 没有 Cache-Control 不动(避免把接口缓存住) */
    }
    if(mem_find_ci(&lk->rsp[vpos], vlen, "max-age", 0) < vlen)
    {
        return;                              /* 已经是长缓存 */
    }
    if((mem_find_ci(&lk->rsp[vpos], vlen, "no-cache", 0) >= vlen) &&
       (mem_find_ci(&lk->rsp[vpos], vlen, "no-store", 0) >= vlen))
    {
        return;                              /* 不是禁用缓存的就不动 */
    }

    /* 找到该字段所在整行的起止 [line_s, line_e) */
    line_s = vpos;
    while(line_s >= 2)
    {
        if((lk->rsp[line_s - 2] == '\r') && (lk->rsp[line_s - 1] == '\n'))
        {
            break;
        }
        line_s--;
    }
    line_e = (uint16_t)(vpos + vlen);
    while(((uint16_t)(line_e + 1) < lk->head_len) &&
          !((lk->rsp[line_e] == '\r') && (lk->rsp[line_e + 1] == '\n')))
    {
        line_e++;
    }
    if((uint16_t)(line_e + 1) >= lk->head_len)
    {
        return;
    }
    line_e = (uint16_t)(line_e + 2);         /* 含 CRLF */
    old_len = (uint16_t)(line_e - line_s);
    if(((uint32_t)lk->head_len - old_len + n) > sizeof(lk->rsp))
    {
        return;
    }
    memmove(&lk->rsp[line_s + n], &lk->rsp[line_e], (size_t)(lk->head_len - line_e));
    memcpy(&lk->rsp[line_s], new_line, n);
    lk->head_len = (uint16_t)(lk->head_len - old_len + n);
    *head_end = (uint16_t)(*head_end - old_len + n);
}

/*
*********************************************************************************************************
*    函 数 名: link_rsp_head_process
*    功能说明: 摄像机响应头处理: 补 X-Tunnel-Target / 静态资源缓存头, 然后切到正文透传
*    形    参: lk - 该路连接(响应头在 lk->rsp)  head_end - 空行偏移
*    返 回 值: 无(V1.17 起不再按 Content-Type/Content-Length 拦截任何响应)
*    说    明: video/、multipart/x-mixed-replace、无 Content-Length 的持续视频流与大文件响应
*              全部放行, 正文也不再按累计字节数截断(见 link_pump_step); V1.18 起 WebSocket 的
*              101 响应头原样放行, 不插 X-Tunnel-Target、不改 Cache-Control
*********************************************************************************************************
*/
static void link_rsp_head_process(cam_tunnel_link_t *lk, uint16_t head_end)
{
    if(lk->is_ws != 0)
    {
        /* T113 ivsbox-web 2026-10-30 实测: 往 101 响应里补 HTTP 头会让 WebSocket 视频起不来,
         * 这里按同样做法原样放行, 只切到正文透传相位 */
        lk->phase = PH_STREAM;
        return;
    }
    link_rsp_fix_cache(lk, &head_end);
    link_rsp_add_target(lk, head_end);
    lk->phase = PH_STREAM;
}

/* 把 lk->pend 中的摄像机数据转成 DATA 帧(压缩开启时压成 DATA_Z 帧)。返回 1-已全部转完 0-发送缓冲满, 其余下次继续 */
static uint8_t link_forward(cam_tunnel_link_t *lk)
{
    struct pbuf *q;
    uint16_t skip = lk->pend_off;

    for(q = lk->pend; q != NULL; q = q->next)
    {
        uint16_t off;
        if(skip >= q->len)
        {
            skip = (uint16_t)(skip - q->len);
            continue;
        }
        for(off = skip; off < q->len; )
        {
            uint16_t n = (uint16_t)(q->len - off);
            if(n > TUN_CHUNK)
            {
                n = TUN_CHUNK;
            }
            if((s_lz_on != 0) && (lk->lz_raw_left == 0) && (n >= TUN_LZ_MIN_CHUNK))
            {
                /* V2.1 压缩发送。压缩会改写压缩器的历史状态, 做了就不能撤回, 所以必须先确认发送缓冲放得下
                 * 最坏情况的整帧(压缩后的数据不一定比原短), 再调 td_compress() */
                uint32_t clen;
                uint8_t pre[6];
                uint32_t adler;

                if(txq_free() < TUN_LZ_PRE_MAX)
                {
                    lk->pend_off = (uint16_t)(lk->pend_off + (off - skip));
                    return 0;
                }
                clen = td_compress(&s_td, (const uint8_t *)q->payload + off, n, s_lz_buf);
                adler = td_adler32(1, (const uint8_t *)q->payload + off, n);
                pre[0] = (uint8_t)(n >> 8);
                pre[1] = (uint8_t)(n & 0xFF);
                pre[2] = (uint8_t)(adler >> 24);
                pre[3] = (uint8_t)(adler >> 16);
                pre[4] = (uint8_t)(adler >> 8);
                pre[5] = (uint8_t)(adler & 0xFF);
                if(tun_frame_pre(FRAME_DATA_Z, lk->sid, pre, (uint16_t)sizeof(pre), s_lz_buf, (uint16_t)clen) != ERR_OK)
                {
                    return 0;             /* 上面的空间检查保证不会走到这里 */
                }
                s_lz_in += n;
                s_lz_out += clen;
                lk->lz_in += n;
                lk->lz_out += clen + TUN_HDR_LEN + (uint16_t)sizeof(pre);
                if(lk->lz_in >= TUN_LZ_PROBE_BYTES)
                {
                    if((lk->lz_out * 100u) > (lk->lz_in * TUN_LZ_BAD_PCT))
                    {
                        lk->lz_raw_left = TUN_LZ_RAW_RUN;    /* 压不动(视频流等): 后面一段原样发, 省下压缩的 CPU */
                    }
                    lk->lz_in = 0;
                    lk->lz_out = 0;
                }
            }
            else
            {
                if(tun_frame(FRAME_DATA, lk->sid, (const uint8_t *)q->payload + off, n) != ERR_OK)
                {
                    lk->pend_off = (uint16_t)(lk->pend_off + (off - skip));
                    return 0;
                }
                if(lk->lz_raw_left != 0)
                {
                    lk->lz_raw_left = (lk->lz_raw_left > n) ? (lk->lz_raw_left - n) : 0;
                }
            }
            lk->total += n;
            lk->pend_off = (uint16_t)(lk->pend_off + n);
            off = (uint16_t)(off + n);
        }
        skip = 0;
    }
    pbuf_free(lk->pend);
    lk->pend = NULL;
    lk->pend_off = 0;
    return 1;
}

/* 收尾处理: 依次把错误页(如果有)/剩余响应头/CLOSE 帧排进发送缓冲, 全部排完才释放 */
static void link_closing_poll(cam_tunnel_link_t *lk)
{
    err_t err;

    if(s_tconn == NULL)
    {
        link_release(lk);
        return;
    }
    if(lk->err_code != 0)
    {
        /* raw 四层流不回 HTTP 错误页: 对端是插件/裸 TCP 客户端, 错误页会被当成业务数据。
         * 只发 CLOSE 让服务器关掉这一路, 浏览器端会收到连接断开 */
        if(lk->raw == 0)
        {
            err = http_error_frame(lk->sid, lk->err_code, lk->tgt);
            if(err != ERR_OK)
            {
                return;
            }
        }
        lk->err_code = 0;
    }
    if(lk->head_len != 0)
    {
        err = tun_frame(FRAME_DATA, lk->sid, lk->rsp, lk->head_len);
        if(err != ERR_OK)
        {
            return;
        }
        lk->total += lk->head_len;
        lk->head_len = 0;
    }
    if(tun_frame(FRAME_CLOSE, lk->sid, NULL, 0) != ERR_OK)
    {
        return;
    }
    link_release(lk);
}

/* 放行已缓冲的响应头(缓冲不超过 TUN_CHUNK, 一帧发完)。返回 1-成功 0-发送缓冲满 */
static uint8_t link_send_rsp_head(cam_tunnel_link_t *lk)
{
    if(tun_frame(FRAME_DATA, lk->sid, lk->rsp, lk->head_len) != ERR_OK)
    {
        return 0;
    }
    lk->total += lk->head_len;
    lk->head_len = 0;
    return 1;
}

/*
*********************************************************************************************************
*    函 数 名: link_pump_step
*    功能说明: 摄像机 -> 浏览器: 读摄像机数据(最多一个 pbuf)并转进隧道
*    形    参: lk - 该路连接  now - 当前 tick
*    返 回 值: 1-这一步处理了数据, 可以接着读  0-暂时没数据 / 被背压挡住 / 该路已进入收尾
*    说    明: 隧道发送缓冲放不下一帧时先不读, 由 TCP 流控挡住摄像机, 避免数据堆在协议栈里
*********************************************************************************************************
*/
static uint8_t link_pump_step(cam_tunnel_link_t *lk, uint32_t now)
{
    struct pbuf *p = NULL;
    uint16_t before, pos;

    /* 响应头已检查放行但上一轮因发送缓冲满没发出去: 必须先发头再发正文, 发不出就等下一轮 */
    if((lk->phase == PH_STREAM) && (lk->head_len != 0))
    {
        if(!link_send_rsp_head(lk))
        {
            lk->tick = now;
            return 0;
        }
    }
    if(lk->pend != NULL)
    {
        if(!link_forward(lk))
        {
            /* 发送缓冲满被挡住: 是本机背压, 不是摄像机没数据, 刷新活动时间, 否则会被
             * TUN_LINK_IDLE_MS 误判为空闲而提前关闭(多路并发时后面的链路被前面的链路挡住) */
            lk->tick = now;
            return 0;
        }
    }
    if(txq_free() < (uint16_t)(TUN_HDR_LEN + TUN_CHUNK))
    {
        lk->tick = now;   /* 同上: 背压期间不算空闲 */
        return 0;         /* 背压: 下一轮再读 */
    }
    err_t err = netconn_recv_tcp_pbuf(lk->conn, &p);
    if(err == ERR_WOULDBLOCK)
    {
        return 0;
    }
    if((err != ERR_OK) || (p == NULL))
    {
        /* 摄像机关闭了连接 / 连接被复位 */
        if(TUN_DEBUG_LOG != 0)
        {
            printf("[TUNNEL] sid=%u recv err=%d p=%p phase=%u total=%u\r\n",
                   (unsigned)lk->sid, (int)err, (void *)p, (unsigned)lk->phase, (unsigned)lk->total);
        }
        if((lk->phase == PH_RSP_HEAD) && (lk->total == 0) && (lk->head_len == 0))
        {
            link_fail(lk, 502);
        }
        else
        {
            link_close(lk);
        }
        return 0;
    }
    conn_limit_rcv_wnd(lk->conn, TUN_LINK_WND);
    lk->tick = now;
    if((TUN_DEBUG_LOG != 0) && (lk->total == 0))
    {
        printf("[TUNNEL] sid=%u rsp pbuf=%u phase=%u\r\n",
               (unsigned)lk->sid, (unsigned)p->tot_len, (unsigned)lk->phase);
    }

    if((lk->raw == 0) && (lk->phase == PH_RSP_HEAD))
    {
        if((uint32_t)lk->head_len + p->tot_len > TUN_HEAD_MAX)
        {
            /* 响应头太长没法完整检查: 已缓冲的部分直接放行, 这个 pbuf 走正文通路 */
            lk->phase = PH_STREAM;
            if(!link_send_rsp_head(lk))
            {
                lk->pend = p;
                lk->pend_off = 0;
                return 0;
            }
        }
        else
        {
            struct pbuf *q;
            before = lk->head_len;
            for(q = p; q != NULL; q = q->next)
            {
                memcpy(&lk->rsp[lk->head_len], q->payload, q->len);
                lk->head_len = (uint16_t)(lk->head_len + q->len);
            }
            pbuf_free(p);
            pos = find_blank_line(lk->rsp, lk->head_len, (uint16_t)((before > 3) ? (before - 3) : 0));
            if(pos >= lk->head_len)
            {
                return 1;             /* 头还没收全: 接着读 */
            }
            link_rsp_head_process(lk, pos);
            if(lk->st == LS_CLOSING)
            {
                return 0;
            }
            /* 头排不进发送缓冲时不能关闭(会截断), 留到下一轮先于正文发出 */
            (void)link_send_rsp_head(lk);
            lk->tick = now;
            return 1;
        }
    }

    /* 正文: 转成 DATA 帧(发不完挂在 pend 上下次继续)。
     * V1.17: 不再按累计字节数截断, 视频流/大文件可一直透传到摄像机关连接或浏览器断开 */
    lk->pend = p;
    lk->pend_off = 0;
    (void)link_forward(lk);
    return 1;
}

/*
*********************************************************************************************************
*    函 数 名: link_pump
*    功能说明: 摄像机 -> 浏览器: 一轮里连续读摄像机数据并转进隧道, 直到没数据 / 被背压 / 用完本轮额度
*    形    参: lk - 该路连接  now - 当前 tick
*    返 回 值: 无(出错/结束时该路进入收尾或已释放)
*    说    明: 原来每轮(TUN_POLL_MS=5ms)每路只读 1 个 pbuf(一个 TCP 报文约 1460 字节), 单路吞吐被轮询节拍
*              卡在约 290KB/s; 隧道在途上限放大后这里会成为短板, 改为连续读。实际读多少由隧道发送缓冲
*              (TUN_TXQ_SIZE)的空余背压, 数据不会堆在协议栈里
*********************************************************************************************************
*/
static void link_pump(cam_tunnel_link_t *lk, uint32_t now)
{
    uint8_t n;

    for(n = 0; (n < TUN_PUMP_MAX_PBUF) && (lk->st != LS_CLOSING); n++)
    {
        if(link_pump_step(lk, now) == 0)
        {
            break;
        }
    }
}

/*
*********************************************************************************************************
*    函 数 名: link_connect_target
*    功能说明: 按该路的目标(lk->tgt / tip / tport)发起非阻塞连接: 本机 web 走回环; 摄像机先判断已有检测结果,
*              网络故障的直接回"网络故障"页, 否则绑有线网卡后连接
*    形    参: lk - 该路连接(调用前置 st = LS_CONNECTING, 目标已取好)
*    返 回 值: 无(失败时回错误页并进入收尾)
*    说    明: 由 link_open 调用
*********************************************************************************************************
*/
static void link_connect_target(cam_tunnel_link_t *lk)
{
    ip_addr_t cam;
    err_t err;

    lk->tick = tun_now();
    if((lk->tip[0] == 0) || (lk->tport == 0))
    {
        link_fail(lk, CODE_CAM_NOCFG);   /* 目标序号非法 / 该位置未配置摄像机 */
        return;
    }
    if(lk->tip[0] == 127)
    {
        /* 本机 web: HTTP 服务绑 IPADDR_ANY:80, 走 lwIP 回环, 不绑有线网卡——
         * 有线口没接摄像机也能远程登录; 依赖 lwipopts.h 的 LWIP_NETIF_LOOPBACK=1 */
    }
    else
    {
        /* 转发前先判断摄像机网络(取程序已有的 Ping 等检测结果): 已是"网络故障"的不再连接, 直接回"网络故障"页 */
        if(cam_net_state((uint8_t)(lk->tgt - 1)) == CAM_TUNNEL_CAM_FAIL)
        {
            printf("[TUNNEL] stream %u target %u network fault, not forwarded\r\n",
                   (unsigned)lk->sid, (unsigned)lk->tgt);
            link_fail(lk, CODE_CAM_NET);
            return;
        }
        if(conn_bind_wired(lk->conn) == 0)
        {
            link_fail(lk, CODE_CAM_NET);     /* 有线口未就绪: 摄像机一定不通 */
            return;
        }
    }
    IP4_ADDR(&cam, lk->tip[0], lk->tip[1], lk->tip[2], lk->tip[3]);
    err = netconn_connect(lk->conn, &cam, lk->tport);
    if(TUN_DEBUG_LOG != 0)
    {
        printf("[TUNNEL] open sid=%u tgt=%u connect ret=%d\r\n", (unsigned)lk->sid, (unsigned)lk->tgt, (int)err);
    }
    if(err == ERR_OK)
    {
        lk->st = LS_CONNECTED;
    }
    else if(err != ERR_INPROGRESS)
    {
        /* 非阻塞 connect 正常返回 ERR_INPROGRESS(表示已发起); 其它值均为立即失败 */
        printf("[TUNNEL] stream %u target %u connect start fail err=%d\r\n", (unsigned)lk->sid, (unsigned)lk->tgt, (int)err);
        link_net_fail(lk);
    }
}

/*
*********************************************************************************************************
*    函 数 名: link_on_browser_data
*    功能说明: 浏览器 -> 摄像机: 收到一段 DATA(请求头先缓冲到空行为止)
*    形    参: lk - 该路连接  data/len - 数据
*    返 回 值: 0-已处理 1-暂存区满, 稍后重试(调用者不能丢这一帧)
*********************************************************************************************************
*/
static uint8_t link_on_browser_data(cam_tunnel_link_t *lk, const uint8_t *data, uint16_t len)
{
    uint16_t copy, pos, prev;

    if(len == 0)
    {
        return 0;
    }
    if((lk->raw != 0) || (lk->phase != PH_REQ_HEAD))
    {
        /* raw 流: 浏览器/插件发来的就是裸字节(HTTP 请求、RTSP、私有协议), 不缓冲、不改写, 直接转给摄像机 */
        return link_to_camera(lk, data, len);
    }
    /* 先缓冲请求头 */
    copy = (uint16_t)(TUN_HEAD_MAX - lk->head_len);
    if(copy > len)
    {
        copy = len;
    }
    prev = lk->head_len;
    memcpy(&lk->req[lk->head_len], data, copy);
    lk->head_len = (uint16_t)(lk->head_len + copy);
    pos = find_blank_line(lk->req, lk->head_len, (uint16_t)((prev > 3) ? (prev - 3) : 0));
    if(TUN_DEBUG_LOG != 0)
    {
        printf("[TUNNEL] sid=%u hdr len=%u phase=%u head=%u pos=%u tail=%02X%02X%02X%02X src=%02X%02X%02X%02X%02X%02X%02X%02X\r\n",
               (unsigned)lk->sid, (unsigned)len, (unsigned)lk->phase, (unsigned)lk->head_len,
               (unsigned)pos,
               (unsigned)lk->req[lk->head_len - 4], (unsigned)lk->req[lk->head_len - 3],
               (unsigned)lk->req[lk->head_len - 2], (unsigned)lk->req[lk->head_len - 1],
               (unsigned)data[0], (unsigned)data[1], (unsigned)data[2], (unsigned)data[3],
               (unsigned)data[4], (unsigned)data[5], (unsigned)data[6], (unsigned)data[7]);
    }
    if(pos < lk->head_len)
    {
        link_req_head_process(lk, pos);
        if(len > copy)
        {
            /* 请求头刚好填满缓冲: 同一帧里跟在请求头后面的正文也要交给摄像机 */
            (void)link_to_camera(lk, &data[copy], (uint16_t)(len - copy));
        }
        return 0;
    }
    if(len > copy)
    {
        /* V1.17: 请求头超过 TUN_HEAD_MAX(长 URL/长 Cookie)不再回 400 丢弃: 已缓冲部分原样交给摄像机,
         * 同一帧剩余字节与后续帧按正文透传, 保证 URL 里的全部参数都能到达摄像机。
         * 这种情形只少了 Host/Connection 改写(摄像机 web 一般不校验 Host)。 */
        (void)link_to_camera(lk, lk->req, lk->head_len);
        lk->head_len = 0;
        lk->phase = PH_RSP_HEAD;
        (void)link_to_camera(lk, &data[copy], (uint16_t)(len - copy));
    }
    return 0;
}

/*
*********************************************************************************************************
*    函 数 名: link_poll
*    功能说明: 轮询一路连接: 连接完成检测 / 超时 / 暂存数据续写 / 收尾 / 读摄像机数据
*    形    参: lk - 该路连接  now - 当前 tick
*    返 回 值: 无
*********************************************************************************************************
*/
static void link_poll(cam_tunnel_link_t *lk, uint32_t now)
{
    err_t err = ERR_OK;

    if(lk->st == LS_CLOSING)
    {
        link_closing_poll(lk);
        return;
    }
    if(lk->st == LS_CONNECTING)
    {
        if(!conn_connect_done(lk->conn, &err))
        {
            if((uint32_t)(now - lk->tick) >= TUN_MS(TUN_LINK_CONNECT_MS))
            {
                printf("[TUNNEL] stream %u target %u connect timeout\r\n", (unsigned)lk->sid, (unsigned)lk->tgt);
                link_net_fail(lk);
                return;
            }
            return;
        }
        if(err != ERR_OK)
        {
            printf("[TUNNEL] stream %u target %u connect fail err=%d\r\n", (unsigned)lk->sid, (unsigned)lk->tgt, (int)err);
            link_net_fail(lk);
            return;
        }
        lk->st = LS_CONNECTED;
        lk->tick = now;
        if(TUN_DEBUG_LOG != 0)
        {
            printf("[TUNNEL] sid=%u established\r\n", (unsigned)lk->sid);
        }
        conn_limit_rcv_wnd(lk->conn, TUN_LINK_WND);
    }
    if((uint32_t)(now - lk->tick) >= TUN_MS((lk->raw != 0) ? TUN_RAW_IDLE_MS :
                                           ((lk->is_ws != 0) ? TUN_WS_IDLE_MS : TUN_LINK_IDLE_MS)))
    {
        if((lk->raw == 0) && (lk->total == 0) && (lk->head_len == 0))
        {
            link_fail(lk, 504);
        }
        else
        {
            link_close(lk);
        }
        return;
    }
    link_flush(lk);
    if(lk->st == LS_CLOSING)
    {
        return;
    }
    link_pump(lk, now);
}

/*
*********************************************************************************************************
*    函 数 名: link_open
*    功能说明: 服务器要求新开一路: 分配槽位并(非阻塞)连接摄像机
*    形    参: sid - 隧道流号
*    返 回 值: 无
*    说    明: 纯净 B: 每一路都转给 sid 指定的目标: 0-本机 web(127.0.0.1:80),
*              1~6-摄像机 1~6(IP/端口取自 app 层摄像机配置, 每次建链时读取)
*********************************************************************************************************
*/
static void link_open(uint16_t sid)
{
    cam_tunnel_link_t *lk = NULL;
    struct netconn *conn;
    uint8_t i;

    if(link_find(sid) != NULL)
    {
        return;                     /* 重复 OPEN */
    }
    for(i = 0; i < CAM_TUNNEL_MAX_STREAMS; i++)
    {
        if(s_links[i].conn == NULL)
        {
            lk = &s_links[i];
            break;
        }
    }
    conn = (lk != NULL) ? netconn_new(NETCONN_TCP) : NULL;
    if(conn == NULL)
    {
        (void)http_error_frame(sid, 503, 0);
        (void)tun_frame(FRAME_CLOSE, sid, NULL, 0);
        return;
    }
    memset(lk, 0, sizeof(*lk));
    lk->conn = conn;
    lk->sid = sid;
    /* V2.0 纯净 B: sid bit15=1(raw 流), bit12~14=目标通道(0-本机web,1~6-摄像机N), bit0~11=流序号 */
    lk->raw = (uint8_t)((sid & 0x8000U) != 0 ? 1 : 0);
    lk->phase = PH_STREAM;                  /* 纯净 B: 没有 HTTP 请求头阶段 */
    lk->tick = tun_now();

    netconn_set_nonblocking(conn, 1);

    /* 目标从 sid 取(PC 助手握手时指定), 不再用保存的转发目标; 摄像机未配置时 tip 全 0 */
    lk->tgt = (uint8_t)((sid >> 12) & 0x07U);
    if(lk->tgt > TUN_SID_TGT_MAX)
    {
        lk->tgt = 0;
    }
    (void)tun_target_get(lk->tgt, lk->tip, &lk->tport);
    lk->st = LS_CONNECTING;
    link_connect_target(lk);
}

/* ---------------- 隧道侧 ---------------- */

/* 处理一帧。返回 1 表示暂时不能继续取帧(某路暂存区满), 负数表示隧道不可用 */
static int8_t tunnel_handle_frame(uint8_t type, uint16_t sid, const uint8_t *payload, uint16_t len)
{
    cam_tunnel_link_t *lk;

    if(TUN_DEBUG_LOG != 0)
    {
        printf("[TUNNEL] rx t=%u sid=%u len=%u\r\n", (unsigned)type, (unsigned)sid, (unsigned)len);
    }

    switch(type)
    {
    case FRAME_OPEN:
        link_open(sid);
        break;

    case FRAME_DATA:
        lk = link_find(sid);
        if(lk == NULL)
        {
            /* 没收到 OPEN 就来了 DATA(OPEN 帧可能在链路上丢失): 直接用这块数据建链。
             * 服务器总是"先 OPEN 再 DATA", 所以这里的 sid 一定是新的。 */
            if(TUN_DEBUG_LOG != 0)
            {
                printf("[TUNNEL] sid=%u no-open, auto open\r\n", (unsigned)sid);
            }
            link_open(sid);
            lk = link_find(sid);
        }
        if((lk != NULL) && (lk->st != LS_CLOSING))
        {
            if(lk->wlen != 0)
            {
                return 1;           /* 上次的数据还没写进摄像机, 等一会再处理这一帧 */
            }
            lk->tick = tun_now();
            if(link_on_browser_data(lk, payload, len) != 0)
            {
                return 1;
            }
        }
        break;

    case FRAME_CLOSE:
        lk = link_find(sid);
        if(lk != NULL)
        {
            link_release(lk);      /* 浏览器已断开, 直接释放, 不必再回 CLOSE */
        }
        break;

    case FRAME_PING:
        (void)tun_frame(FRAME_PONG, sid, NULL, 0);
        break;

    case FRAME_CAPS_ACK:
        /* V2.1: 服务器对压缩的答复。"Z1" 才启用; "Z0"/旧服务器不回 => 保持明文 */
        if((s_lz_on == 0) && (len >= 2) && (payload[0] == 'Z') && (payload[1] == '1'))
        {
            td_init(&s_td);
            s_lz_on = 1;
            printf("[TUNNEL] tx compression enabled (server %s:%u)\r\n",
                   s_param.host, (unsigned)s_param.port);
        }
        break;

    default:
        break;
    }
    return 0;
}

/* 拆帧。返回 1 表示暂时不能继续(保留未处理的字节), 负数表示帧头非法需要断开重连 */
static int8_t tunnel_dispatch(void)
{
    uint16_t plen, need, rest;
    int8_t r;

    while(s_rx_len >= TUN_HDR_LEN)
    {
        plen = (uint16_t)(((uint16_t)s_rx[3] << 8) | s_rx[4]);
        if(plen > TUN_PAYLOAD_MAX)
        {
            if(TUN_DEBUG_LOG != 0)
            {
                printf("[TUNNEL] bad hdr type=%u sid=%u len=%u rx=%u %02X%02X%02X%02X%02X\r\n",
                       (unsigned)s_rx[0], (unsigned)(((uint16_t)s_rx[1] << 8) | s_rx[2]), (unsigned)plen,
                       (unsigned)s_rx_len, (unsigned)s_rx[0], (unsigned)s_rx[1], (unsigned)s_rx[2],
                       (unsigned)s_rx[3], (unsigned)s_rx[4]);
            }
            return -1;             /* 帧头错乱, 无法重新同步 */
        }
        need = (uint16_t)(TUN_HDR_LEN + plen);
        if(s_rx_len < need)
        {
            if(TUN_DEBUG_LOG != 0)
            {
                /* 诊断: 帧没收全超过 1s 还在等, 多半是字节流已错位; 每秒打印一次 */
                static uint32_t s_wait_tick;
                if((uint32_t)(tun_now() - s_wait_tick) >= TUN_MS(1000))
                {
                    s_wait_tick = tun_now();
                    printf("[TUNNEL] rx wait type=%u sid=%u plen=%u have=%u %02X%02X%02X%02X%02X\r\n",
                           (unsigned)s_rx[0], (unsigned)(((uint16_t)s_rx[1] << 8) | s_rx[2]), (unsigned)plen,
                           (unsigned)s_rx_len, (unsigned)s_rx[0], (unsigned)s_rx[1], (unsigned)s_rx[2],
                           (unsigned)s_rx[3], (unsigned)s_rx[4]);
                }
            }
            return 0;              /* 还没收全 */
        }
        r = tunnel_handle_frame(s_rx[0], (uint16_t)(((uint16_t)s_rx[1] << 8) | s_rx[2]),
                                &s_rx[TUN_HDR_LEN], plen);
        if(r != 0)
        {
            return r;              /* 1: 稍后继续处理这一帧 */
        }
        rest = (uint16_t)(s_rx_len - need);
        if(rest > 0)
        {
            memmove(s_rx, &s_rx[need], rest);
        }
        s_rx_len = rest;
        s_frame_tick = tun_now();
    }
    return 0;
}

/* 读隧道连接: 返回非 ERR_OK 表示隧道已断 */
static err_t tunnel_pump_rx(void)
{
    struct pbuf *p = NULL;
    struct pbuf *q;
    err_t err;
    uint32_t now = tun_now();

    while((uint16_t)(sizeof(s_rx) - s_rx_len) >= TUN_RX_SEG_MAX)
    {
        err = netconn_recv_tcp_pbuf(s_tconn, &p);
        if(err == ERR_WOULDBLOCK)
        {
            return ERR_OK;
        }
        if(err != ERR_OK)
        {
            return err;            /* ERR_CLSD / ERR_RST: 服务器断开 */
        }
        if(p == NULL)
        {
            return ERR_CLSD;       /* 对端正常关闭 */
        }
        if(TUN_DEBUG_LOG != 0)
        {
            /* 诊断: 每次从隧道 TCP 读到的 pbuf 长度与前 12 字节(用于核对字节流是否重复/错位) */
            uint16_t k;
            printf("[TRX] p=%p tot=%u:", (void *)p, (unsigned)p->tot_len);
            for(k = 0; (k < 12) && (k < p->tot_len); k++)
            {
                printf("%02X", (unsigned)pbuf_get_at(p, k));
            }
            printf("\r\n");
        }
        if(p->tot_len > TUN_RX_SEG_MAX)
        {
            pbuf_free(p);
            return ERR_BUF;        /* 不可能发生(单次 recv 一个网段), 保险起见断开 */
        }
        for(q = p; q != NULL; q = q->next)
        {
            memcpy(&s_rx[s_rx_len], q->payload, q->len);
            s_rx_len = (uint16_t)(s_rx_len + q->len);
        }
        s_bytes += p->tot_len;
        s_rx_bytes += p->tot_len;           /* 诊断: 隧道 TCP 收到的字节 */
        pbuf_free(p);
        conn_limit_rcv_wnd(s_tconn, TUN_TUN_WND);
        s_last_rx = now;
        if(tunnel_dispatch() < 0)
        {
            return ERR_VAL;
        }
    }
    return ERR_OK;
}

static void link_all_release(void)
{
    uint8_t i;

    for(i = 0; i < CAM_TUNNEL_MAX_STREAMS; i++)
    {
        if(s_links[i].conn != NULL)
        {
            link_release(&s_links[i]);
        }
    }
}

static void tunnel_cleanup(void)
{
    link_all_release();
    conn_close(s_tconn);
    s_tconn = NULL;
    s_rx_len = 0;
    s_txh = 0;
    s_txt = 0;
    s_tx_tick = tun_now();
    s_frame_tick = tun_now();
    s_lz_on = 0;                 /* 压缩状态随隧道连接走: 重连后重新协商、历史从头开始 */
}

/* 连接失败后的等待时间(连续失败越多次等越久) */
static uint32_t tunnel_retry_delay(void)
{
    return TUN_MS((s_fail_count >= TUN_RETRY_SLOW_NUM) ? TUN_RETRY_SLOW_MS : TUN_RETRY_MS);
}

/*
*********************************************************************************************************
*    函 数 名: tunnel_connect_start
*    功能说明: 发起到隧道服务器的连接(绑定 4G ECM 网卡, 非阻塞 connect)
*    形    参: 无(从 app 层取最新参数到 s_param)
*    返 回 值: 无(失败时 s_tconn 仍为 NULL 并设置重试时间)
*********************************************************************************************************
*/
static void tunnel_connect_start(uint32_t now)
{
    struct netconn *conn;
    ip4_addr_t ip4;
    ip_addr_t ip;
    err_t err;
    uint8_t ifidx;

    s_fail_count++;
    s_retry_tick = (uint32_t)(now + tunnel_retry_delay());
    s_state = CAM_TUNNEL_ST_RETRY;

    /* 从 app 层取最新参数(网页可能刚改过) */
    taskENTER_CRITICAL();
    memcpy(&s_param, app_get_tunnel_param_function(), sizeof(s_param));
    taskEXIT_CRITICAL();
    s_param.host[sizeof(s_param.host) - 1] = 0;
    s_param.token[sizeof(s_param.token) - 1] = 0;
    if((s_param.host[0] == 0) || (s_param.port == 0) || (s_param.token[0] == 0))
    {
        printf("[TUNNEL] param invalid (host/port/token empty)\r\n");
        return;
    }

    /* 域名解析可能耗时, 只在发起连接时做一次 */
    if(ip4addr_aton((const char *)s_param.host, &ip4) == 0)
    {
        err = netconn_gethostbyname((const char *)s_param.host, &ip);
        if(err != ERR_OK)
        {
            printf("[TUNNEL] resolve %s fail err=%d\r\n", s_param.host, (int)err);
            return;
        }
    }
    else
    {
        ip_addr_copy_from_ip4(ip, ip4);
    }
    conn = netconn_new(NETCONN_TCP);
    if(conn == NULL)
    {
        printf("[TUNNEL] netconn_new fail\r\n");
        return;
    }
    netconn_set_nonblocking(conn, 1);
    /* 明确绑定 4G ECM 网卡: 隧道必须走 4G, 不能落到有线网关 */
    ifidx = usb_ecm_get_netif_index();
    if(ifidx != 0)
    {
        (void)netconn_bind_if(conn, ifidx);
    }
    err = netconn_connect(conn, &ip, s_param.port);
    if((err != ERR_OK) && (err != ERR_INPROGRESS))
    {
        printf("[TUNNEL] connect %s:%u fail err=%d\r\n", ipaddr_ntoa(&ip), (unsigned)s_param.port, (int)err);
        conn_close(conn);
        return;
    }
    s_tconn = conn;
    s_connect_tick = now;
    s_state = CAM_TUNNEL_ST_CONNECTING;
}

/* 隧道 connect 完成: 发 AUTH。返回 1-隧道已断开(已清理) */
static uint8_t tunnel_connected(uint32_t now)
{
    err_t err = ERR_OK;

    if(!conn_connect_done(s_tconn, &err))
    {
        if((uint32_t)(now - s_connect_tick) < TUN_MS(TUN_CONNECT_MS))
        {
            return 0;
        }
        printf("[TUNNEL] connect timeout\r\n");
        err = ERR_TIMEOUT;
    }
    if(err != ERR_OK)
    {
        printf("[TUNNEL] connect fail err=%d\r\n", (int)err);
        tunnel_cleanup();
        s_retry_tick = (uint32_t)(now + tunnel_retry_delay());
        s_state = CAM_TUNNEL_ST_RETRY;
        return 1;
    }
    conn_limit_rcv_wnd(s_tconn, TUN_TUN_WND);
    conn_set_snd_wnd(s_tconn, TUN_SND_WND);    /* 在途上限放大 + 关闭 Nagle: 见函数说明 */
    /* 纯净 B: AUTH 带设备 6 位 ID(平台编号), 服务器按 ID 区分; token 仍存 FLASH, 公共参数可统一 */
    {
        struct device_param *dev = (struct device_param *)app_get_device_param_function();
        uint32_t dev_id = (dev != NULL) ? (dev->id.i & 0x00FFFFFFUL) : 0U;
        snprintf(s_auth_payload, sizeof(s_auth_payload), "%s|%06lX", s_param.token, (unsigned long)dev_id);
    }
    (void)tun_frame(FRAME_AUTH, 0, (const uint8_t *)s_auth_payload, (uint16_t)strlen(s_auth_payload));
#if (TUN_TX_COMPRESS != 0)
    /* V2.1: 声明"支持发送方向压缩", 紧跟 AUTH 发出。服务器同意会回 CAPS_ACK "Z1"(见 tunnel_handle_frame) */
    (void)tun_frame(FRAME_CAPS, 0, (const uint8_t *)"Z1", 2);
#endif
    (void)tun_flush();
    s_auth_tick = now;
    s_last_rx = now;
    s_log_tick = now;
    s_frame_tick = now;           /* 接收停滞看门狗从连上开始计时 */
    s_fail_count = 0;
    s_auth_fail = 0;
    s_state = CAM_TUNNEL_ST_CONNECTED;
    {
        /* 统计当前已配置(可转发)的摄像机台数, 只用于日志 */
        uint8_t n = 0, k, tip[4];
        uint16_t tport;
        for(k = 0; k < CAM_TUNNEL_CAM_MAX; k++)
        {
            if(tun_target_get((uint8_t)(k + 1), tip, &tport) != 0)
            {
                n++;
            }
        }
        printf("[TUNNEL] connected %s:%u, forward local web + %u camera(s)\r\n",
               s_param.host, (unsigned)s_param.port, (unsigned)n);
    }
    return 0;
}

/* 隧道断开: 统一清理并安排重连 */
static void tunnel_down(uint32_t now, int err)
{
    /* 连上后极短时间内被断开: 多半是令牌不对被服务器拒绝 */
    s_auth_fail = (uint8_t)((s_state == CAM_TUNNEL_ST_CONNECTED) &&
                            ((uint32_t)(now - s_auth_tick) < TUN_MS(TUN_AUTH_FAIL_MS)));
    printf("[TUNNEL] down err=%d%s\r\n", err, (s_auth_fail != 0) ? " (auth rejected? check token)" : "");
    s_fail_count++;
    s_retry_tick = (uint32_t)(now + tunnel_retry_delay());
    tunnel_cleanup();
    s_state = CAM_TUNNEL_ST_RETRY;
}

/*
*********************************************************************************************************
*    函 数 名: tun_stack_report
*    功能说明: 栈水位线诊断: 打印历史最小剩余不足 TUN_STACK_LOW_WORDS 字的任务(随 alive 行每 60s 一次)
*    形    参: 无
*    返 回 值: 无
*    注    意: 任务栈溢出会踩坏 FreeRTOS 堆里紧挨着的信号量/队列, 表现为 queue.c 断言后卡死;
*              这里提前把"快满了"的任务报出来, 按任务名加大对应栈即可
*********************************************************************************************************
*/
static void tun_stack_report(void)
{
    UBaseType_t n = uxTaskGetNumberOfTasks();
    TaskStatus_t *st = (TaskStatus_t *)pvPortMalloc(n * sizeof(TaskStatus_t));

    if(st == NULL)
    {
        return;
    }
    n = uxTaskGetSystemState(st, n, NULL);
    for(UBaseType_t k = 0; k < n; k++)
    {
        if((st[k].usStackHighWaterMark < TUN_STACK_LOW_WORDS) && (strcmp(st[k].pcTaskName, "IDLE") != 0))
        {
            printf("[STACK] %s free=%u words\r\n", st[k].pcTaskName,
                   (unsigned)st[k].usStackHighWaterMark);
        }
    }
    vPortFree(st);
}

/*
*********************************************************************************************************
*    函 数 名: tun_rate_sample
*    功能说明: 发送速率采样: 每满 1 秒算一次这一秒发进隧道 TCP 的字节, 留下周期内峰值
*    形    参: now - 当前 tick
*    返 回 值: 无
*********************************************************************************************************
*/
static void tun_rate_sample(uint32_t now)
{
    if((uint32_t)(now - s_rate_sec_tick) >= TUN_MS(1000))
    {
        uint32_t kb = (s_tx_bytes - s_rate_sec_tx) >> 10;

        if(kb > s_rate_peak_kb)
        {
            s_rate_peak_kb = kb;
        }
        s_rate_sec_tx = s_tx_bytes;
        s_rate_sec_tick = now;
    }
}

/* 窗口内平均速率(KB/s), 先除后乘避免 32 位溢出 */
static uint32_t tun_rate_avg(uint32_t bytes, uint32_t ms)
{
    if(bytes < 4000000UL)
    {
        return ((bytes * 1000UL) >> 10) / ms;
    }
    return ((bytes >> 10) * 1000UL) / ms;
}

/*
*********************************************************************************************************
*    函 数 名: tun_alive_report
*    功能说明: 周期诊断行(每 TUN_LOG_MS 一次): 并发路数、本周期隧道收发量与峰值速率、压缩量、隧道 TCP 状态、USB 分时情况
*    形    参: 无
*    返 回 值: 无
*    说    明: 判读要点见 02.修改记录 V3.82。瓶颈判读靠 tx 峰值速率与 usb out 每秒包数/maxpf 两个数
*********************************************************************************************************
*/
static void tun_alive_report(void)
{
    static uint32_t s_last_tick, s_last_rx, s_last_tx, s_last_uin, s_last_uout, s_last_upk;
    uint32_t blk = 0, bytes = 0, ms, rx, tx, uin, uout, upk;
    uint8_t n = 0, i, raw = 0;
    u32_t cwnd = 0, ssthresh = 0, snd_buf = 0, rto = 0;
    uint16_t unacked = 0, unsent = 0;

    ms = tun_elapsed_ms(s_last_tick);
    if(ms == 0)
    {
        ms = 1;
    }
    rx = s_rx_bytes - s_last_rx;
    tx = s_tx_bytes - s_last_tx;
    uin = g_dwc2_in_bytes - s_last_uin;
    uout = g_dwc2_out_bytes - s_last_uout;
    upk = g_dwc2_out_pkts - s_last_upk;
    s_last_tick = tun_now();
    s_last_rx = s_rx_bytes;
    s_last_tx = s_tx_bytes;
    s_last_uin = g_dwc2_in_bytes;
    s_last_uout = g_dwc2_out_bytes;
    s_last_upk = g_dwc2_out_pkts;
    cam_tunnel_get_stat(&blk, &bytes, &n);
    LOCK_TCPIP_CORE();
    if((s_tconn != NULL) && (s_tconn->pcb.tcp != NULL))
    {
        struct tcp_pcb *pcb = s_tconn->pcb.tcp;
        struct tcp_seg *seg;

        cwnd = (u32_t)pcb->cwnd;
        ssthresh = (u32_t)pcb->ssthresh;
        snd_buf = pcb->snd_buf;
        rto = pcb->rto;
        for(seg = pcb->unacked; seg != NULL; seg = seg->next)
        {
            unacked++;
        }
        for(seg = pcb->unsent; seg != NULL; seg = seg->next)
        {
            unsent++;
        }
    }
    UNLOCK_TCPIP_CORE();
    for(i = 0; i < CAM_TUNNEL_MAX_STREAMS; i++)
    {
        if((s_links[i].conn != NULL) && (s_links[i].lz_raw_left != 0))
        {
            raw++;
        }
    }
    printf("[TUNNEL] alive streams=%u bytes=%lu | %lus rx=%luKB(%luKB/s) tx=%luKB(%luKB/s) peak=%luKB/s"
           " | lz on=%u in=%lu out=%lu raw=%u"
           " | cwnd=%u ss=%u sndbuf=%u una=%u uns=%u rto=%u"
           " | usb in=%luKB out=%luKB %lupk/s maxpf=%lu nak=%lu wait=%lu"
           " | mem=%lu/%u err=%lu\r\n",
           (unsigned)n, (unsigned long)bytes, (unsigned long)(ms / 1000UL),
           (unsigned long)(rx >> 10), (unsigned long)tun_rate_avg(rx, ms),
           (unsigned long)(tx >> 10), (unsigned long)tun_rate_avg(tx, ms), (unsigned long)s_rate_peak_kb,
           (unsigned)s_lz_on, (unsigned long)s_lz_in, (unsigned long)s_lz_out, (unsigned)raw,
           (unsigned)cwnd, (unsigned)ssthresh, (unsigned)snd_buf, (unsigned)unacked, (unsigned)unsent, (unsigned)rto,
           (unsigned long)(uin >> 10), (unsigned long)(uout >> 10), (unsigned long)((upk * 1000UL) / ms),
           (unsigned long)g_dwc2_max_pkts_frame, (unsigned long)g_dwc2_out_nak, (unsigned long)g_dwc2_out_wait_max,
           (unsigned long)lwip_stats.mem.used, (unsigned)lwip_stats.mem.avail, (unsigned long)lwip_stats.mem.err);
    s_rate_peak_kb = 0;
    tun_stack_report();
}

/*
*********************************************************************************************************
*    函 数 名: cam_tunnel_task
*    功能说明: 隧道任务主循环
*    形    参: pvParameters - 未用到
*    返 回 值: 无
*********************************************************************************************************
*/
void cam_tunnel_task(void *pvParameters)
{
    tunnel_param_t *param;
    err_t err;
    uint32_t now;
    uint8_t i;

    (void)pvParameters;
    s_tconn = NULL;
    s_state = CAM_TUNNEL_ST_OFF;
    memset(s_links, 0, sizeof(s_links));
    memset(&s_param, 0, sizeof(s_param));

    vTaskDelay(TUN_MS(3000));      /* 等 4G 模块上电枚举 */

    for(;;)
    {
        if(s_reload != 0)
        {
            /* 网页改了参数: 断开当前隧道, 下一轮按新参数重连 */
            s_reload = 0;
            if(s_tconn != NULL)
            {
                printf("[TUNNEL] param changed, reconnect\r\n");
                tunnel_cleanup();
            }
            s_retry_tick = 0;
            s_fail_count = 0;
        }
        param = app_get_tunnel_param_function();
        if(param->enable == 0)
        {
            if(s_tconn != NULL)
            {
                printf("[TUNNEL] disabled\r\n");
                tunnel_cleanup();
            }
            s_state = CAM_TUNNEL_ST_OFF;
            vTaskDelay(TUN_MS(1000));
            continue;
        }
        now = tun_now();

        if(s_tconn == NULL)
        {
            /* ---- 未连接: 等待 4G 网卡与重试间隔 ---- */
            if(usb_ecm_link_ready() == 0)
            {
                s_state = CAM_TUNNEL_ST_WAIT_NET;
            }
            else if((int32_t)(now - s_retry_tick) >= 0)
            {
                tunnel_connect_start(now);
            }
            vTaskDelay(TUN_MS(TUN_POLL_MS));
            continue;
        }

        if(s_state == CAM_TUNNEL_ST_CONNECTING)
        {
            if(tunnel_connected(now))
            {
                vTaskDelay(TUN_MS(TUN_POLL_MS));
                continue;
            }
            if(s_state == CAM_TUNNEL_ST_CONNECTING)
            {
                vTaskDelay(TUN_MS(TUN_POLL_MS));
                continue;
            }
        }

        /* ---- 已连接: 收发 ---- */
        err = tunnel_pump_rx();
        if(err == ERR_OK)
        {
            err = tun_flush();
        }
        if(err != ERR_OK)
        {
            tunnel_down(tun_now(), (int)err);
            vTaskDelay(TUN_MS(TUN_POLL_MS));
            continue;
        }
        now = tun_now();
        if((s_txt != s_txh) && ((uint32_t)(now - s_tx_tick) >= TUN_MS(TUN_TX_STALL_MS)))
        {
            /* 发送缓冲里的数据长时间写不进 TCP(协议栈堆分配失败等): 与其整条隧道死掉, 不如断开重建 */
            printf("[TUNNEL] tx stuck %us (txq=%u), reconnect\r\n",
                   (unsigned)(TUN_TX_STALL_MS / 1000), (unsigned)txq_count());
            tunnel_down(now, ERR_TIMEOUT);
            vTaskDelay(TUN_MS(TUN_POLL_MS));
            continue;
        }
        if((s_rx_len != 0) && ((uint32_t)(now - s_frame_tick) >= TUN_MS(TUN_RX_STALL_MS)))
        {
            /* 接收缓冲里残留的半个帧长时间凑不齐: 正常的 TCP 重传几秒内一定到齐, 凑不齐说明字节流已错位,
             * 后面的帧(含 PING)全部堵住无法处理。与其等服务器 60s 判心跳超时, 不如主动断开重建 */
            printf("[TUNNEL] rx stuck %us (rx=%u hdr=%02X%02X%02X%02X%02X), reconnect\r\n",
                   (unsigned)(TUN_RX_STALL_MS / 1000), (unsigned)s_rx_len,
                   (unsigned)s_rx[0], (unsigned)s_rx[1], (unsigned)s_rx[2], (unsigned)s_rx[3], (unsigned)s_rx[4]);
            tunnel_down(now, ERR_TIMEOUT);
            vTaskDelay(TUN_MS(TUN_POLL_MS));
            continue;
        }
        if((uint32_t)(now - s_last_rx) >= TUN_MS(TUN_HALF_OPEN_MS))
        {
            /* 4G 上 FIN 经常传不过来: 45s 一个字节都没收到就主动断开重连 */
            printf("[TUNNEL] no data %us, half-open, reconnect\r\n", (unsigned)(TUN_HALF_OPEN_MS / 1000));
            tunnel_cleanup();
            s_retry_tick = 0;
            s_fail_count = 0;
            s_auth_fail = 0;
            s_state = CAM_TUNNEL_ST_RETRY;
            vTaskDelay(TUN_MS(TUN_POLL_MS));
            continue;
        }

        for(i = 0; i < CAM_TUNNEL_MAX_STREAMS; i++)
        {
            if(s_links[i].conn != NULL)
            {
                link_poll(&s_links[i], now);
            }
        }

        /* 上面刚从摄像机读到并排进发送缓冲的数据立即写进隧道 TCP, 不等到下一轮(少一个轮询周期的延迟) */
        err = tun_flush();
        if(err != ERR_OK)
        {
            tunnel_down(tun_now(), (int)err);
            vTaskDelay(TUN_MS(TUN_POLL_MS));
            continue;
        }

        tun_rate_sample(now);
        if((uint32_t)(now - s_log_tick) >= TUN_MS(TUN_LOG_MS))
        {
            s_log_tick = now;
            tun_alive_report();
        }
        if(TUN_DEBUG_LOG != 0)
        {
            /* 诊断: 每秒一行, 任务若卡住这行会停; 堆/pbuf 用量用于判断资源是否被耗尽 */
            static uint32_t s_dbg_tick;
            if((uint32_t)(now - s_dbg_tick) >= TUN_MS(1000))
            {
                uint32_t loop_t0 = tun_now();
                u16_t sndbuf = 0;
                s_dbg_tick = now;
                LOCK_TCPIP_CORE();
                if((s_tconn != NULL) && (s_tconn->pcb.tcp != NULL))
                {
                    sndbuf = s_tconn->pcb.tcp->snd_buf;
                }
                UNLOCK_TCPIP_CORE();
                printf("[TUNNEL] dbg txq=%u rx=%u sndbuf=%u heap=%lu/%u(max=%lu,err=%lu) wb=%lu\r\n",
                       (unsigned)txq_count(), (unsigned)s_rx_len, (unsigned)sndbuf,
                       (unsigned long)lwip_stats.mem.used, (unsigned)lwip_stats.mem.avail,
                       (unsigned long)lwip_stats.mem.max, (unsigned long)lwip_stats.mem.err,
                       (unsigned long)s_tx_wb);
                for(i = 0; i < CAM_TUNNEL_MAX_STREAMS; i++)
                {
                    if(s_links[i].conn != NULL)
                    {
                        printf("[TUNNEL] dbg link%u sid=%u st=%u ph=%u head=%u wlen=%u off=%u total=%lu pend=%u age=%lus\r\n",
                               (unsigned)i, (unsigned)s_links[i].sid, (unsigned)s_links[i].st,
                               (unsigned)s_links[i].phase, (unsigned)s_links[i].head_len,
                               (unsigned)s_links[i].wlen, (unsigned)s_links[i].woff,
                               (unsigned long)s_links[i].total, (unsigned)s_links[i].pend_off,
                               (unsigned long)tun_elapsed_ms(s_links[i].tick) / 1000UL);
                    }
                }
                if(tun_elapsed_ms(loop_t0) > 50)
                {
                    printf("[TUNNEL] dbg printf slow %lums\r\n", (unsigned long)tun_elapsed_ms(loop_t0));
                }
            }
        }
        vTaskDelay(TUN_MS(TUN_POLL_MS));
    }
}

/*
*********************************************************************************************************
*    函 数 名: cam_tunnel_reload
*    功能说明: 网页修改隧道参数后调用, 通知隧道任务断开并按新参数重连
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void cam_tunnel_reload(void)
{
    s_reload = 1;
}

/*
*********************************************************************************************************
*    函 数 名: cam_tunnel_get_state
*    功能说明: 读取当前运行状态(网页显示用)
*    形    参: 无
*    返 回 值: cam_tunnel_state_e
*********************************************************************************************************
*/
cam_tunnel_state_e cam_tunnel_get_state(void)
{
    if(s_state == CAM_TUNNEL_ST_RETRY)
    {
        return (s_auth_fail != 0) ? CAM_TUNNEL_ST_AUTH_FAIL : CAM_TUNNEL_ST_RETRY;
    }
    return s_state;
}

/*
*********************************************************************************************************
*    函 数 名: cam_tunnel_get_stat
*    功能说明: 读取运行统计(网页显示用)
*    形    参: blocked - 累计拦截次数  bytes - 累计转发字节  streams - 当前并发路数(可为 NULL)
*    返 回 值: 无
*********************************************************************************************************
*/
void cam_tunnel_get_stat(uint32_t *blocked, uint32_t *bytes, uint8_t *streams)
{
    uint8_t i, n = 0;

    if(blocked != NULL)
    {
        *blocked = s_blocked;
    }
    if(bytes != NULL)
    {
        *bytes = s_bytes;
    }
    for(i = 0; i < CAM_TUNNEL_MAX_STREAMS; i++)
    {
        if(s_links[i].conn != NULL)
        {
            n++;
        }
    }
    if(streams != NULL)
    {
        *streams = n;
    }
}

/*
*********************************************************************************************************
*    函 数 名: cam_tunnel_get_cam_state
*    功能说明: 读取摄像机连通状态(网页"隧道状态"提示"摄像机IP不通"的依据)
*    形    参: idx - 摄像机序号 0~5(对应网页"摄像头参数"页的摄像机 1~6)
*    返 回 值: CAM_TUNNEL_CAM_UNKNOWN-未配置  CAM_TUNNEL_CAM_OK-网络正常  CAM_TUNNEL_CAM_FAIL-网络故障
*    说    明: 直接取程序已有的摄像机检测结果(com_report_get_camera_status), 见 cam_net_state()
*********************************************************************************************************
*/
uint8_t cam_tunnel_get_cam_state(uint8_t idx)
{
    return (idx < CAM_TUNNEL_CAM_MAX) ? cam_net_state(idx) : CAM_TUNNEL_CAM_UNKNOWN;
}

#else   /* configUSE_ECM_COMM != 1: 不启用隧道, 保留接口供网页调用 */

#include "main.h"
#include "./Task/inc/cam_tunnel.h"

void cam_tunnel_task(void *pvParameters)
{
    (void)pvParameters;
    for(;;)
    {
        vTaskDelay(1000);
    }
}

void cam_tunnel_reload(void)
{
}

cam_tunnel_state_e cam_tunnel_get_state(void)
{
    return CAM_TUNNEL_ST_OFF;
}

void cam_tunnel_get_stat(uint32_t *blocked, uint32_t *bytes, uint8_t *streams)
{
    if(blocked != NULL)
    {
        *blocked = 0;
    }
    if(bytes != NULL)
    {
        *bytes = 0;
    }
    if(streams != NULL)
    {
        *streams = 0;
    }
}

uint8_t cam_tunnel_get_cam_state(uint8_t idx)
{
    (void)idx;
    return CAM_TUNNEL_CAM_UNKNOWN;
}

#endif  /* configUSE_ECM_COMM */
