#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
4G 内网穿透隧道 —— 服务器侧(公网云服务器上运行)

【为什么需要它】
    4G 卡实测拿到的是运营商 CGNAT 私网地址(10.161.163.26), 外网无法主动连入。
    所以由设备主动连本服务器, 服务器再把浏览器的请求塞进这条隧道转发给摄像机。

【拓扑】
    浏览器 --HTTP--> 本服务器:8080 --隧道(TCP长连接)--> 设备 --TCP--> 摄像机:80

【转发目标】(2026-11-30)
    一次只转发一个通道, 浏览器统一走 8080 这一个端口; 转给设备自身的 web 还是哪一台摄像机,
    由设备网页"4G隧道"页保存的"转发目标"决定, 本服务器不需要知道(原来的 8081~8086 多端口方案已删除)。
    流号 sid 的约定: 高 3 位恒为 0(保留, 兼容旧固件), 低 13 位 = 本服务器分配的流序号(1 起递增)。

【帧格式】(设备 <-> 服务器), 固定 5 字节头 + payload, 大端序
    [0]     type
    [1:3]   stream_id   uint16(高 3 位恒为 0)
    [3:5]   payload_len uint16

    type=1 AUTH   payload=token 字符串      建链后第一帧
    type=2 OPEN   payload 空                服务器要求新开一路到摄像机(设备侧仍支持; 2026-11-28 起不再发送)
    type=3 DATA   payload=字节流            带未知 sid 的 DATA 会让设备自动建链
    type=4 CLOSE  payload 空                关闭这一路
    type=5 PING   payload 空                服务器 -> 设备, 保活
    type=6 PONG   payload 空                设备 -> 服务器

【MCU 侧要做的】
    1) 一条到服务器的 TCP 长连接, 连上先发 AUTH
    2) 收 OPEN: 用 stream_id 作 key, 建一条到摄像机的 TCP
    3) 收 DATA: 写进对应摄像机的连接; 摄像机有数据就发 DATA 回去
    4) 收 CLOSE 或对端断开: 关掉这一路
    5) 收到 PING 回 PONG

【用法】
    python tunnel_server.py --tunnel-port 7100 --web-port 8080 \\
        --token test123 --web-user admin --web-pass 你的密码

    然后用浏览器打开 http://<服务器公网IP>:8080/ —— 转给设备自身的 Web 界面还是摄像机, 由设备网页
    "4G隧道"页保存的"转发目标"决定。
    (--camera-host/--camera-port/--camera-port-base 三个参数已废弃, 仅为兼容旧启动脚本而保留, 传了也不起作用)

    2026-11-28 修改: 不再发送 OPEN 帧。现场实测 4G 模块->单片机方向对"紧挨着发送的两个小包"
    会丢第一个(OPEN + DATA), 而单独一包 DATA 稳定; 设备收到未知 sid 的 DATA 会自动建链。

【浏览器侧认证】
    不给 --web-user/--web-pass 时完全透传, 谁连上 8080 端口谁就能看摄像机。
    给了就先在服务器这一侧校验 HTTP Basic(浏览器会弹一次登录框), 通不过直接 401,
    请求根本不会送进隧道。公网部署必须给。
    (摄像机自己的登录框照旧由摄像机处理, 两套凭据互不影响)

【静态资源缓存】(2026-12-03)
    大华等摄像机的 js/css/图片全部是 "Cache-Control: no-cache" 且没有 ETag/Last-Modified, 浏览器每次刷新
    都得把这些文件完整重下一遍, 全部经 4G 传, 这是"刷新很慢"的主要原因。现在:
      1) 设备回的响应头里带 X-Tunnel-Target(转发目标 序号@IP, 固件 cam_tunnel.c V1.14 起有; 老固件没有);
         转发目标不同的同名文件内容不同, 缓存按它分开空间, 改了转发目标不会串
      2) GET 的静态请求(.js/.css/图片/字体等, 见 STATIC_EXT), 响应 200 时在服务器留一份, 并给响应头补 ETag
      3) 浏览器下次带 If-None-Match 来: 缓存里还是这一份就直接回 304, 请求不进隧道、不占 4G;
         没带(新浏览器/缓存被清)就从服务器直接回完整内容, 同样不进隧道
      4) 缓存条目超过 --static-cache-ttl 秒后, 下次请求重新经隧道取一遍(摄像机固件升级、改配置后自动跟上);
         老固件的响应没有 X-Tunnel-Target, 条目最多复用 --static-cache-legacy-ttl 秒(默认 300), 改了转发目标
         最多这么久后也会刷新
      5) 默认保留摄像机原来的 no-cache: 浏览器每次刷新都来问一次(304 只有几十字节, 服务器到浏览器这一段很快),
         不经 4G。确认不会经常换摄像机后可加 --static-max-age 86400, 浏览器在这段时间内连问都不问
      6) POST(RPC2)、html 页面、视频/大文件不缓存, 照旧走隧道; --static-cache off 关闭本功能
    缓存只在内存里, 重启服务后第一次访问要重新经隧道取一遍。

【排障日志】(2026-11-28)
    每条流结束时打印一行 "stream N <原因>: <请求行> up=下行到设备的字节数 down=回给浏览器的字节数 用时"。
    up 是浏览器->设备, down 是设备->浏览器; down 明显小于页面大小就是设备侧回传没发完。
    静态缓存另有 "cache miss/hit/304/expired" 行。

【并发流上限】(2026-11-28)
    --max-streams(默认 6, 与设备侧 CAM_TUNNEL_MAX_STREAMS 一致): 同时进隧道的浏览器连接数, 多出的在服务器排队,
    有流结束再放行; 排队超过 300s 回 503(2026-11-30: 原 60s。摄像机 web 首页一次请求十几个 MB 级脚本, 浏览器同时开 6 条
    连接, 4G 上行慢时排在后面的连接要等 2 分钟以上, 60s 就回 503 会让页面缺脚本而白屏)。
    由静态缓存直接应答的请求不占并发名额。

【每路独立写任务】(2026-12-03)
    原来设备连接的读循环里对浏览器 await drain(): 某个浏览器收得慢, 整条隧道的读循环都被它卡住, 其它流和 PONG
    处理一起停。现在设备回的数据只放进该路自己的队列, 写浏览器由该路自己的任务做; 队列里压超过
    STREAM_QUEUE_MAX 字节(浏览器收得比 4G 还慢)就关掉这一路。

【无插件预览页】(2026-12-04, 对应 main Doc/05 方案 A)
    浏览器访问 /__preview 由本服务器直接回一个轻量页面, 不进隧道、不占并发名额。
    页面用 <img> 走摄像机自带的 HTTP 接口取流(海康 ISAPI 抓图 / MJPEG 长流), 不依赖
    WebComponents 插件 —— 插件是浏览器本地进程、连摄像机内网 IP, HTTP 隧道转不了。
    用法: 先在新标签页打开本服务器根路径并登录摄像机一次(让浏览器缓存 HTTP 凭据),
    再把设备"4G隧道"页的转发目标设为对应摄像机, 最后打开 /__preview。
    抓图 1fps 最省流量; 640x480 JPEG 单帧 20~50KB, 4G 上行 60~80KB/s, 只能低帧率单路。

【raw 四层流 / 原生插件页】(2026-12-04, 对应 main Doc/05 方案 B)
    --raw-port(默认 9090)收 PC 助手 camera_proxy_client.py 的裸 TCP 连接, 每路分配
    sid = 序号 | 0x8000。设备固件 V1.19+ 认 bit15 为 raw 流: 不解析 HTTP 头、不改写 Host、
    不插 X-Tunnel-Target, 双向只搬字节。PC 浏览器访问 http://127.0.0.1:9090/doc/index.html
    时, 海康 WebComponents / 大华 Web 插件取流走的就是这条本地端口 -> 隧道 -> 摄像机链路。
    代价: 访问端必须运行 PC 助手; 浏览器/插件看到的摄像机地址变成 127.0.0.1:<本地端口>。

【修改记录】
    版本号   日期          作者     说明
    V1.0    2026-11-28   zb/zh    正式发布: 4G 隧道服务器, 帧协议 AUTH/OPEN/DATA/CLOSE/PING/PONG
    V1.1    2026-12-03   zb/zh    静态资源缓存与 ETag/304, 每路独立写任务, 并发排队放宽到 300s
    V1.2    2026-12-04   zb/zh    新增 /__preview 无插件预览页(ISAPI 抓图/MJPEG 长流); 抓图/取流接口不缓存
    V1.3    2026-12-04   zb/zh    B 方案: 新增 --raw-port(默认 9090)四层透传入口 + Stream.raw, sid bit15=1;
                                  配合固件 V1.19 与 PC 助手 camera_proxy_client.py, 供原生插件页取流
"""

import argparse
import asyncio
import base64
import hmac
import secrets
import struct
import time
from collections import OrderedDict

FRAME_AUTH = 1
FRAME_OPEN = 2
FRAME_DATA = 3
FRAME_CLOSE = 4
FRAME_PING = 5
FRAME_PONG = 6

HEADER = struct.Struct(">BHH")
HEADER_LEN = HEADER.size          # 5
MAX_PAYLOAD = 4096

# 全局状态: 只服务一台设备(够用, 多设备按 token 区分即可扩展)
device_writer = None
device_lock = None
streams = {}          # stream_id -> Stream
sstats = {}           # stream_id -> [up字节, down字节, 打开时刻, 请求行]
stream_sem = None     # 并发流上限(同时压进设备的浏览器连接数, 多出的排队等待)
MAX_STREAMS = 6
WAIT_MAX = 300.0      # 排队最多等这么久, 超时回 503(原 60s, 见文件头【并发流上限】)
last_pong = 0.0

PING_INTERVAL = 15.0
PING_TIMEOUT = 60.0

# 浏览器侧 Basic 认证(留 None 表示不校验)
WEB_USER = None
WEB_PASS = None

WEB_HEAD_MAX = 8192        # 最多读这么多字节去找 HTTP 头结束
WEB_HEAD_TIMEOUT = 15.0    # 等浏览器请求头的时间(所有请求都先读请求头: 认证和静态缓存都要看)
WEB_CHUNK = 2048           # 转发初始数据时的分片大小(必须 <= 设备侧 MAX_PAYLOAD)

STREAM_QUEUE_MAX = 4 * 1024 * 1024   # 单路"设备 -> 浏览器"在服务器里最多压这么多字节, 超过关掉这一路

SEQ_BITS = 13              # 流号低 13 位为序号, 高 3 位恒为 0(原为转发目标序号, 多端口方案删除后不再使用)
SEQ_MAX = (1 << SEQ_BITS) - 1
next_seq = 0

# ---- 静态资源缓存 ----
TARGET_HDR = b"x-tunnel-target"      # 设备在摄像机响应头里补的一行: 转发目标 序号@IP
STATIC_EXT = (b".js", b".css", b".png", b".jpg", b".jpeg", b".gif", b".ico", b".svg", b".cur",
              b".woff", b".woff2", b".ttf", b".eot", b".otf", b".swf", b".bmp", b".webp", b".map")
# 这些响应类型不缓存: 页面/接口数据可能随登录状态或摄像机状态变化, 视频本来就被设备拦
NO_CACHE_TYPES = (b"text/html", b"application/json", b"application/xml", b"text/xml",
                  b"video/", b"multipart", b"text/event-stream")

# ---- 无插件预览页(见文件头【无插件预览页】) ----
PREVIEW_PATH = b"/__preview"
_PREVIEW_HTML = r"""<!DOCTYPE html>
<html lang="zh-CN">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>4G隧道 - 无插件预览</title>
<style>
:root{color-scheme:dark}
body{margin:0;background:#101418;color:#e8eaed;font:14px/1.5 system-ui,-apple-system,"Microsoft YaHei",sans-serif}
.wrap{max-width:760px;margin:0 auto;padding:24px}
h1{font-size:20px;margin:0 0 12px}
.tip{background:#1b2733;border:1px solid #2a3d50;border-radius:8px;padding:12px;margin-bottom:16px;color:#9fc5e8}
.row{display:flex;gap:10px;align-items:center;margin:8px 0;flex-wrap:wrap}
label{min-width:76px;color:#9aa0a6}
input,select{background:#1f2429;color:#e8eaed;border:1px solid #3c4043;border-radius:6px;padding:7px 9px;flex:1;min-width:120px}
input.sm{flex:0 0 78px}
button{background:#1a73e8;color:#fff;border:0;border-radius:6px;padding:9px 18px;cursor:pointer}
button.stop{background:#5f6368}
img{width:100%;background:#000;border:1px solid #3c4043;border-radius:8px;min-height:120px;margin-top:14px}
#status{color:#f9ab00;margin-top:8px;min-height:20px}
</style>
</head>
<body>
<div class="wrap">
<h1>4G隧道 - 无插件视频预览</h1>
<div class="tip">先在新标签页打开本服务器根目录并登录摄像机一次(浏览器缓存凭据), 并确认设备"4G隧道"页的转发目标已设为该摄像机。本页只走摄像机自带 HTTP 接口, 不需要浏览器插件。</div>
<div class="row"><label>模式</label><select id="mode"><option value="snap">抓图轮询(省流量, 1~2fps)</option><option value="mjpeg">MJPEG 长流(连续, 更费流量)</option></select></div>
<div class="row"><label>通道</label><input class="sm" id="ch" value="1"><label>帧率</label><select id="fps"><option value="0.5">0.5 fps</option><option value="1" selected>1 fps</option><option value="2">2 fps</option></select></div>
<div class="row"><label>抓图路径</label><input id="snap" value="/ISAPI/Streaming/channels/{ch}/picture"></div>
<div class="row"><label>MJPEG路径</label><input id="mjpeg" value="/ISAPI/Streaming/channels/{ch}/httpPreview"></div>
<div class="row"><label></label><button id="go">开始预览</button><button id="stop" class="stop">停止</button></div>
<img id="view" alt="video">
<div id="status"></div>
</div>
<script>
var timer=null;
function $(id){return document.getElementById(id);}
function safe(p){if(!p||p[0]!=='/'||p.slice(0,2)==='//'){alert('路径必须以 / 开头, 且不能以 // 开头');return false;}return true;}
function url(p){var q=(p.indexOf('?')>=0?'&':'?');return p+q+'t='+Date.now();}
function start(){
  stop(true);
  var ch=$('ch').value.trim()||'1',mode=$('mode').value;
  var p=$('snap').value.trim().replace(/\{ch\}/g,ch),m=$('mjpeg').value.trim().replace(/\{ch\}/g,ch);
  if(!safe(mode==='mjpeg'?m:p))return;
  var img=$('view');
  img.onerror=function(){$('status').textContent='取流失败: 检查摄像机登录、转发目标、通道与路径';};
  if(mode==='mjpeg'){
    img.src=url(m);$('status').textContent='MJPEG 长流已启动(占用 1 路并发)';
  }else{
    var fps=parseFloat($('fps').value)||1;
    img.src=url(p);
    timer=setInterval(function(){img.src=url(p);},Math.round(1000/fps));
    $('status').textContent='抓图轮询 '+fps+' fps';
  }
}
function stop(silent){
  if(timer){clearInterval(timer);timer=null;}
  $('view').onerror=null;$('view').src='';
  if(!silent)$('status').textContent='已停止';
}
$('go').onclick=start;$('stop').onclick=function(){stop(false);};
</script>
</body>
</html>
"""
PREVIEW_PAGE = _PREVIEW_HTML.encode("utf-8")


def alloc_sid():
    """为一个新浏览器连接分配流号: 低 13 位 = 下一个序号(1~8191 循环), 高 3 位为 0"""
    global next_seq
    next_seq = (next_seq % SEQ_MAX) + 1
    return next_seq


def _basic_ok(head):
    """从已读到的 HTTP 头里取 Authorization, 校验 Basic 凭据"""
    for line in head.split(b"\r\n")[1:]:
        if not line:
            break
        name, _, value = line.partition(b":")
        if name.strip().lower() != b"authorization":
            continue
        scheme, _, token = value.strip().partition(b" ")
        if scheme.lower() != b"basic":
            return False
        try:
            raw = base64.b64decode(token.strip()).decode("utf-8", "ignore")
        except Exception:
            return False
        user, _, pwd = raw.partition(":")
        return (hmac.compare_digest(user.encode(), WEB_USER.encode()) and
                hmac.compare_digest(pwd.encode(), WEB_PASS.encode()))
    return False


def parse_head(data):
    """解析一段已读到的 HTTP 头(请求头/响应头通用)。头还没收全返回 None。
    返回 (首行, [(小写字段名, 原始字段行)])"""
    i = data.find(b"\r\n\r\n")
    if i < 0:
        return None
    lines = data[:i].split(b"\r\n")
    flds = []
    for line in lines[1:]:
        if not line:
            continue
        name, _, _value = line.partition(b":")
        flds.append((name.strip().lower(), line))
    return lines[0], flds


def parse_request_head(data):
    """解析浏览器请求头。返回 (method, target, {小写字段名: 值}), 头没收全/格式不对返回 None"""
    parsed = parse_head(data)
    if parsed is None:
        return None
    first, flds = parsed
    parts = first.split(b" ")
    if len(parts) < 3:
        return None
    return parts[0].upper(), parts[1], {k: v.partition(b":")[2].strip() for k, v in flds}


def head_value(flds, name):
    for k, line in flds:
        if k == name:
            return line.partition(b":")[2].strip()
    return None


def etag_matches(if_none_match, etag):
    """If-None-Match 里是否列了这个 ETag(支持逗号分隔与弱比较 W/ 前缀; * 匹配任意)"""
    val = if_none_match.strip()
    if val == b"*":
        return True
    for one in val.split(b","):
        one = one.strip()
        if one.startswith(b"W/"):
            one = one[2:]
        if one == etag:
            return True
    return False


async def read_exact(reader, n):
    """读满 n 字节, 连接断开返回 None"""
    if n == 0:
        return b""
    try:
        return await reader.readexactly(n)
    except (asyncio.IncompleteReadError, ConnectionResetError):
        return None


async def read_frame(reader):
    """读一帧, 返回 (type, stream_id, payload); 连接断开返回 None"""
    hdr = await read_exact(reader, HEADER_LEN)
    if hdr is None:
        return None
    ftype, sid, length = HEADER.unpack(hdr)
    if length > MAX_PAYLOAD:
        raise ValueError("payload too large: %d" % length)
    payload = await read_exact(reader, length)
    if payload is None:
        return None
    return ftype, sid, payload


async def send_frame(writer, ftype, sid=0, payload=b""):
    """发一帧给设备"""
    if writer is None:
        return
    async with device_lock:
        writer.write(HEADER.pack(ftype, sid, len(payload)) + payload)
        try:
            await writer.drain()
        except (ConnectionResetError, RuntimeError):
            pass


def log(msg):
    print("[%s] %s" % (time.strftime("%H:%M:%S"), msg), flush=True)


def _acc(sid, data, down=False):
    """累计一条流的字节数, 并记下请求行(只记第一次收到的数据)"""
    st = sstats.get(sid)
    if st is None or not data:
        return
    st[1 if down else 0] += len(data)
    if not st[3]:
        st[3] = data.split(b"\r\n")[0][:70].decode("latin-1")
        log("stream %d %s" % (sid, st[3]))


def _log_stream(sid, why):
    """一条流结束时汇总: 谁结束的、请求是什么、两个方向各发了多少"""
    st = sstats.pop(sid, None)
    if st is not None:
        log("stream %d %s: up=%d down=%d %.1fs"
            % (sid, why, st[0], st[1], time.time() - st[2]))


# --------------------------------------------------------------------------
# 静态资源缓存(见文件头【静态资源缓存】)
# --------------------------------------------------------------------------
class StaticCache:
    def __init__(self, enabled, ttl, legacy_ttl, max_age, total_mb, item_mb):
        self.enabled = enabled
        self.ttl = ttl                    # 条目多久内直接复用(秒), 超过后下次请求重新经隧道取
        self.legacy_ttl = legacy_ttl      # 响应里没有 X-Tunnel-Target(老固件)的条目: 同上, 上限更短
        self.max_age = max_age            # >0 时给静态响应加 Cache-Control: max-age=N(默认 0 = 保留原来的 no-cache)
        self.total_max = total_mb * 1024 * 1024
        self.item_max = item_mb * 1024 * 1024
        self.entries = OrderedDict()      # (命名空间, target) -> [响应头, 正文, etag, 存入时刻, 是否老固件]
        self.total = 0
        self.pending = 0                  # 正在累积的正文总字节(还没进 entries)
        self.inflight = {}                # key -> Future: 这个文件正在经隧道取, 后来者等它取完直接用缓存
        self.cur_ns = "-"                 # 当前转发目标的命名空间: 最近一次响应头里的 X-Tunnel-Target
        self.stats = {"miss": 0, "hit": 0, "not_modified": 0, "expired": 0, "stored": 0, "dropped": 0, "joined": 0}

    def wanted(self, method, target, hdrs):
        """这个请求是不是"可能可以由缓存回答"的静态请求"""
        if not self.enabled or method != b"GET":
            return False
        if (b"content-length" in hdrs) or (b"transfer-encoding" in hdrs) or (b"range" in hdrs):
            return False
        path = target.split(b"?", 1)[0].lower()
        if b".." in path:
            return False
        # 抓图/取流接口不缓存: 部分厂商路径带 .jpg 后缀, 缓存后画面不再更新(2026-12-04)
        if (b"/isapi/" in path) or (b"/cgi-bin/" in path):
            return False
        return path.endswith(STATIC_EXT)

    def _cache_control(self):
        if self.max_age > 0:
            return b"Cache-Control: max-age=%d\r\n" % self.max_age
        return b""

    async def _answer(self, key, target, hdrs, writer):
        """缓存里有这个文件就直接应答(304 或 200), 返回 True; 没有或已过期返回 False"""
        ent = self.entries.get(key)
        if ent is None:
            return False
        head, body, etag, ts, legacy = ent
        if time.time() - ts > (self.legacy_ttl if legacy else self.ttl):
            self._drop(key)
            self.stats["expired"] += 1
            log("cache expired %s %s" % (key[0], target.decode("latin-1")[:70]))
            return False
        self.entries.move_to_end(key)
        cc = self._cache_control()
        try:
            if etag_matches(hdrs.get(b"if-none-match", b""), etag):
                self.stats["not_modified"] += 1
                writer.write(b"HTTP/1.1 304 Not Modified\r\nETag: " + etag + b"\r\n" + cc +
                             b"Connection: close\r\n\r\n")
            else:
                self.stats["hit"] += 1
                writer.write(head + body)
            await writer.drain()
        except (ConnectionResetError, RuntimeError, OSError):
            pass
        writer.close()
        return True

    async def serve(self, target, hdrs, writer):
        """浏览器来要静态资源。返回 (是否已由缓存应答, 在途 future):
          已应答 -> (True, None)
          没命中且没有别的请求在取 -> (False, fut): 调用方去隧道取, 取完(或失败)调 settle(fut, 存下了没有)
          没命中但同一个文件正有别的请求在取 -> 等它取完(最多 WAIT_MAX 秒)再答一次 -> (是否答了, None)"""
        key = (self.cur_ns, target)
        if await self._answer(key, target, hdrs, writer):
            return True, None
        fut = self.inflight.get(key)
        if fut is None:
            fut = asyncio.get_event_loop().create_future()
            self.inflight[key] = fut
            self.stats["miss"] += 1
            return False, fut
        self.stats["joined"] += 1
        try:
            await asyncio.wait_for(asyncio.shield(fut), WAIT_MAX)
        except asyncio.TimeoutError:
            log("cache join timeout %s" % target.decode("latin-1")[:70])
        except Exception:
            pass
        return await self._answer(key, target, hdrs, writer), None

    def settle(self, fut, stored):
        """在途取数的那个请求有了结果(存下了/没存下), 叫醒等它的请求"""
        if fut is not None and not fut.done():
            fut.set_result(stored)
        for k, f in list(self.inflight.items()):
            if f is fut:
                del self.inflight[k]

    def on_response_head(self, stream, head):
        """一路流收到了完整的响应头(head 含末尾空行)。返回真正要发给浏览器的响应头"""
        parsed = parse_head(head)
        if parsed is None:
            return head
        first, flds = parsed
        tag = head_value(flds, TARGET_HDR)
        if tag:
            ns = tag.decode("latin-1")[:64]
            if ns != self.cur_ns:
                log("cache target: %s (was %s)" % (ns, self.cur_ns))
                self.cur_ns = ns
        if not self.enabled or not stream.cacheable:
            return head
        # 只缓存 200、不带压缩/分段/Cookie、类型属于静态资源的响应
        if not first.startswith(b"HTTP/") or first[9:12] != b"200":
            return head
        for name in (b"content-encoding", b"transfer-encoding", b"content-range", b"set-cookie"):
            if head_value(flds, name) is not None:
                return head
        ctype = (head_value(flds, b"content-type") or b"").lower()
        if ctype.startswith(NO_CACHE_TYPES):
            return head
        length = None
        cl = head_value(flds, b"content-length")
        if cl is not None:
            if not cl.isdigit() or int(cl) > self.item_max:
                return head
            length = int(cl)
        if length is None or length > self.item_max or self.pending + length > 32 * 1024 * 1024:
            return head
        # 重组响应头: 状态行 + 原字段(去掉原有的 ETag; 设了 max-age 还去掉原来的缓存相关字段) + Connection/ETag
        skip = (b"etag", b"connection")
        if self.max_age > 0:
            skip += (b"cache-control", b"pragma", b"expires")
        lines = [first] + [line for k, line in flds if k not in skip]
        lines.append(b"Connection: close")
        cc = self._cache_control()
        if cc:
            lines.append(cc[:-2])
        etag = b'"' + secrets.token_hex(12).encode() + b'"'
        lines.append(b"ETag: " + etag)
        new_head = b"\r\n".join(lines) + b"\r\n\r\n"
        stream.cap = {"key": (self.cur_ns, stream.target), "head": new_head, "etag": etag,
                      "chunks": [], "size": 0, "length": length, "legacy": tag is None}
        self.pending += length
        return new_head

    def on_response_body(self, stream, data):
        cap = stream.cap
        if cap is None:
            return
        if cap["size"] + len(data) > self.item_max:
            self._give_up(stream)
            return
        cap["chunks"].append(data)
        cap["size"] += len(data)

    def _give_up(self, stream):
        if stream.cap is not None:
            self.pending -= stream.cap["length"]
            stream.cap = None

    def on_response_end(self, stream, ended):
        """这一路的响应不会再有数据了。
        ended=True: 设备发来 CLOSE, 正常结束; False: 设备断线/浏览器没收到完就断了, 不存;
        None: 浏览器先关了连接(收完就关是常态), 只有正文字数已经等于 Content-Length 才算完整"""
        cap = stream.cap
        if cap is None:
            return False
        stream.cap = None
        self.pending -= cap["length"]
        if ended is None:
            ended = (cap["length"] is not None and cap["size"] == cap["length"])
        if not ended or cap["size"] != cap["length"]:
            self.stats["dropped"] += 1
            return False
        key = cap["key"]
        old = self.entries.pop(key, None)
        if old is not None:
            self.total -= len(old[0]) + len(old[1])
        body = b"".join(cap["chunks"])
        self.entries[key] = [cap["head"], body, cap["etag"], time.time(), cap["legacy"]]
        self.total += len(cap["head"]) + len(body)
        self.stats["stored"] += 1
        log("cache stored %s %s (%d bytes, %d entries / %.1f MB)"
            % (key[0], key[1].decode("latin-1")[:70], len(body), len(self.entries), self.total / 1048576.0))
        while self.total > self.total_max and self.entries:
            k, v = self.entries.popitem(last=False)
            self.total -= len(v[0]) + len(v[1])
        return True

    def _drop(self, key):
        v = self.entries.pop(key, None)
        if v is not None:
            self.total -= len(v[0]) + len(v[1])


static_cache = None


# --------------------------------------------------------------------------
# 一路流: 一条浏览器连接 = 设备侧的一条连接
# --------------------------------------------------------------------------
class Stream:
    def __init__(self, sid, writer, method, target, cacheable, fut=None, raw=False):
        self.sid = sid
        self.writer = writer
        self.method = method
        self.target = target
        self.cacheable = cacheable      # 请求是静态请求(能不能存还要看响应)
        self.fut = fut                  # 静态请求经隧道取数时登记的在途 future(见 StaticCache.serve)
        self.raw = raw                  # raw 四层流: 设备回的字节直接写给客户端, 不做 HTTP 响应头解析/缓存
        self.cap = None                 # 不为 None: 正在为静态缓存累积正文
        self.head = b""                 # 还没收全的响应头
        self.head_done = False
        self.finishing = False
        self.q = asyncio.Queue()
        self.queued = 0
        self.task = asyncio.ensure_future(self._run())

    def _push(self, data):
        self.queued += len(data)
        self.q.put_nowait(data)
        if self.queued > STREAM_QUEUE_MAX:
            # 浏览器收得比 4G 还慢: 关掉这一路, 不让它拖累设备侧发送缓冲
            log("stream %d browser too slow (queued %d), closing" % (self.sid, self.queued))
            asyncio.ensure_future(stream_close(self.sid, "browser too slow"))

    def feed(self, data):
        """设备回了一段数据(在设备连接的读循环里调用, 这里不等浏览器)"""
        if self.finishing or not data:
            return
        if self.raw:
            self._push(data)            # 裸字节直接回插件/客户端, 不解析 HTTP 头、不做缓存
            return
        if not self.head_done:
            self.head += data
            i = self.head.find(b"\r\n\r\n")
            if i < 0:
                if len(self.head) < WEB_HEAD_MAX:
                    return                     # 响应头还没收全: 先攒着
                self.head_done = True          # 响应头过长: 不做缓存, 原样放行
                self._push(self.head)
                self.head = b""
                return
            head, rest = self.head[:i + 4], self.head[i + 4:]
            self.head = b""
            self.head_done = True
            self._push(static_cache.on_response_head(self, head))
            if rest:
                static_cache.on_response_body(self, rest)
                self._push(rest)
            return
        static_cache.on_response_body(self, data)
        self._push(data)

    def finish(self, ended):
        """这一路的响应结束了: 排一个结束标记, 写任务把前面的数据发完才关浏览器连接。
        ended=True 设备发来 CLOSE(正常结束); False 设备断线"""
        if self.finishing:
            return
        self.finishing = True
        static_cache.settle(self.fut, static_cache.on_response_end(self, ended))
        self.q.put_nowait(None)

    def abort(self):
        """浏览器已经不在了(断开/收得太慢): 不再等写任务"""
        if self.finishing:
            return
        self.finishing = True
        # 浏览器收完就关连接是常态, 设备的 CLOSE 可能还在路上: 正文字数已经等于 Content-Length 就算完整
        static_cache.settle(self.fut, static_cache.on_response_end(self, None))
        if asyncio.current_task() is not self.task:
            self.task.cancel()

    async def _run(self):
        """把队列里的数据写给浏览器(每路一个任务, 互不阻塞)"""
        try:
            while True:
                data = await self.q.get()
                if data is None:
                    break
                self.queued -= len(data)
                self.writer.write(data)
                await self.writer.drain()
        except asyncio.CancelledError:
            return
        except (ConnectionResetError, BrokenPipeError, RuntimeError, OSError):
            await stream_close(self.sid, "browser write failed")
        finally:
            try:
                self.writer.close()
            except RuntimeError:
                pass


async def stream_close(sid, why, notify=True):
    """一路流结束: 从表里摘掉, 通知设备关掉对应连接(浏览器先断/收得太慢时用)"""
    st = streams.pop(sid, None)
    if st is None:
        return
    st.abort()
    _log_stream(sid, why)
    if notify:
        await send_frame(device_writer, FRAME_CLOSE, sid)


# --------------------------------------------------------------------------
# 设备侧: 一条隧道连接, 承载所有浏览器的流量
# --------------------------------------------------------------------------
async def handle_device(reader, writer, token):
    global device_writer, device_lock, last_pong

    peer = writer.get_extra_info("peername")
    log("device connected from %s" % (peer,))

    frame = await read_frame(reader)
    if frame is None:
        writer.close()
        return
    ftype, _, payload = frame
    if ftype != FRAME_AUTH or payload.decode("utf-8", "ignore") != token:
        log("device auth failed, drop")
        writer.close()
        return

    device_writer = writer
    device_lock = asyncio.Lock()
    last_pong = time.time()
    log("device authenticated")

    try:
        while True:
            frame = await read_frame(reader)
            if frame is None:
                break
            ftype, sid, payload = frame

            if ftype == FRAME_DATA:
                _acc(sid, payload, down=True)
                st = streams.get(sid)
                if st is not None:
                    st.feed(payload)        # 只入队, 写浏览器由该路自己的任务做

            elif ftype == FRAME_CLOSE:
                _log_stream(sid, "device CLOSE")
                st = streams.pop(sid, None)
                if st is not None:
                    st.finish(ended=True)

            elif ftype == FRAME_PONG:
                last_pong = time.time()

    except (ConnectionResetError, ValueError, OSError, asyncio.IncompleteReadError) as exc:
        log("device loop error: %r" % (exc,))
    finally:
        writer.close()

        # 只有"当前"这条设备连接才能清全局状态:
        # 盒子断线重连时, 旧连接的 finally 晚于新连接执行, 否则会把新隧道打断
        if device_writer is writer:
            log("device disconnected, close %d stream(s)" % len(streams))
            for sid in list(streams):
                await stream_close(sid, "device gone", notify=False)
            device_writer = None
            device_lock = None
        else:
            log("stale device connection closed")


async def device_keepalive():
    """定期给设备发 PING, 超时没 PONG 就判定链路已死"""
    while True:
        await asyncio.sleep(PING_INTERVAL)
        if device_writer is None:
            continue
        if time.time() - last_pong > PING_TIMEOUT:
            log("device keepalive timeout, closing tunnel")
            try:
                device_writer.close()
            except RuntimeError:
                pass
            continue
        await send_frame(device_writer, FRAME_PING, 0)
        # 掉电/断网时 write 不一定报错, 靠上面的超时兜底

    # 注: 4G 换基站/休眠时 TCP 可能"假死", keepalive 是必须的


# --------------------------------------------------------------------------
# 浏览器侧: 每个 HTTP 连接映射成一个 stream
# --------------------------------------------------------------------------
async def pie_browser(reader, sid, initial=b""):
    """浏览器 -> 设备; initial 是读请求头时已经预读走的字节, 要先补发"""
    try:
        for off in range(0, len(initial), WEB_CHUNK):
            if device_writer is None:
                return
            chunk = initial[off:off + WEB_CHUNK]
            _acc(sid, chunk)
            await send_frame(device_writer, FRAME_DATA, sid, chunk)

        while True:
            data = await reader.read(2048)
            if not data:
                break
            if device_writer is None:
                break
            _acc(sid, data)
            await send_frame(device_writer, FRAME_DATA, sid, data)
    except (ConnectionResetError, asyncio.IncompleteReadError):
        pass


# --------------------------------------------------------------------------
# raw 四层流: PC 助手连 --raw-port, 端口映射到摄像机 IP:80, 供浏览器插件直连
# --------------------------------------------------------------------------
RAW_SID_FLAG = 0x8000       # sid 最高位: 1 = raw 流(设备端据此跳过 HTTP 解析)


async def handle_raw_client(reader, writer):
    """一条裸 TCP 客户端连接 = 一路 raw 流; 不做 HTTP 认证/缓存, 纯双向搬字节"""
    peer = writer.get_extra_info("peername")
    if device_writer is None:
        await _reply(writer, b"503 Service Unavailable", b"device offline\n")
        log("raw client hit but device offline (%s)" % (peer,))
        return
    try:
        await asyncio.wait_for(stream_sem.acquire(), WAIT_MAX)
    except asyncio.TimeoutError:
        writer.close()
        log("raw client wait timeout (%s)" % (peer,))
        return
    if device_writer is None:
        stream_sem.release()
        writer.close()
        return

    sid = alloc_sid() | RAW_SID_FLAG
    streams[sid] = Stream(sid, writer, b"", b"", False, raw=True)
    sstats[sid] = [0, 0, time.time(), b"raw tcp"]
    log("raw stream %d opened (client %s)" % (sid, peer))
    try:
        while True:
            data = await reader.read(4096)
            if not data:
                break
            if device_writer is None:
                break
            _acc(sid, data)
            await send_frame(device_writer, FRAME_DATA, sid, data)
    except (ConnectionResetError, asyncio.IncompleteReadError, OSError):
        pass
    finally:
        try:
            await stream_close(sid, "raw client EOF")
        finally:
            stream_sem.release()


async def read_web_head(reader):
    """读到 HTTP 头结束(\r\n\r\n)为止; 返回已读到的字节, 失败返回 b''"""
    buf = b""
    try:
        while b"\r\n\r\n" not in buf and len(buf) < WEB_HEAD_MAX:
            chunk = await asyncio.wait_for(reader.read(1024), WEB_HEAD_TIMEOUT)
            if not chunk:
                break
            buf += chunk
    except (asyncio.TimeoutError, ConnectionResetError, asyncio.IncompleteReadError):
        pass
    return buf


async def _reply(writer, code, body, extra=b""):
    """给浏览器回一个简短的 HTTP 应答后关闭连接"""
    writer.write(b"HTTP/1.1 " + code + b"\r\n" + extra +
                 b"Content-Length: %d\r\nConnection: close\r\n\r\n" % len(body) + body)
    try:
        await writer.drain()
    except (ConnectionResetError, RuntimeError):
        pass
    writer.close()


async def handle_browser(reader, writer):
    """一个浏览器连接 = 一路流(只有 8080 一个端口, 转给谁由设备侧保存的转发目标决定)。
    静态资源且缓存里有: 直接在这里应答, 不进隧道"""
    peer = writer.get_extra_info("peername")

    # 先读请求头(原来只在开了 Basic 认证时读): 认证、静态缓存都要看
    pending = await read_web_head(reader)
    if not pending:
        writer.close()
        return

    if WEB_USER is not None and not _basic_ok(pending):
        await _reply(writer, b"401 Unauthorized", b"401 Unauthorized\n",
                     b"WWW-Authenticate: Basic realm=\"tunnel\"\r\n")
        log("browser auth failed (%s)" % (peer,))
        return

    req = parse_request_head(pending)
    method, target, cacheable, fut = b"", b"", False, None
    if req is not None:
        method, target, hdrs = req
        if target.split(b"?", 1)[0] == PREVIEW_PATH:
            await _reply(writer, b"200 OK", PREVIEW_PAGE,
                         b"Content-Type: text/html; charset=utf-8\r\n"
                         b"Cache-Control: no-store\r\n")
            return
        cacheable = static_cache.wanted(method, target, hdrs)
        if cacheable:
            served, fut = await static_cache.serve(target, hdrs, writer)
            if served:
                return

    if device_writer is None:
        static_cache.settle(fut, False)
        await _reply(writer, b"503 Service Unavailable", b"device offline\n")
        log("browser hit but device offline")
        return

    # 并发流上限: 每一路在设备侧都占一份 lwIP 发送队列(堆), 全部同时压进去会把设备堆耗尽,
    # 表现为页面被截断、超时。超出上限的浏览器连接在这里排队, 有流结束再放行。
    t0 = time.time()
    try:
        await asyncio.wait_for(stream_sem.acquire(), WAIT_MAX)
    except asyncio.TimeoutError:
        static_cache.settle(fut, False)
        await _reply(writer, b"503 Service Unavailable",
                     b"device busy: too many browser connections, retry later\n")
        log("browser wait timeout (%s), %d active" % (peer, len(streams)))
        return
    if time.time() - t0 > 0.05:
        log("stream waited %.1fs (browser %s)" % (time.time() - t0, peer))
    if device_writer is None:
        stream_sem.release()
        static_cache.settle(fut, False)
        await _reply(writer, b"503 Service Unavailable", b"device offline\n")
        log("browser hit but device offline")
        return

    sid = alloc_sid()

    streams[sid] = Stream(sid, writer, method, target, cacheable, fut)
    sstats[sid] = [0, 0, time.time(), ""]
    log("stream %d opened (browser %s)" % (sid, peer))

    # 2026-11-28: OPEN 帧不再发送。实测 4G 模块->单片机方向对"紧挨着的两个小包"会丢第一个
    # (OPEN 5 字节 + DATA 紧随其后), 而单独发一包 DATA 从不出错; OPEN 本身是冗余的 ——
    # 设备收到带新 sid 的第一块 DATA 会自动建链。设备端仍保留 OPEN 处理, 兼容旧服务器。
    # await send_frame(device_writer, FRAME_OPEN, sid)

    try:
        await pie_browser(reader, sid, pending)
    finally:
        # 走到这里说明浏览器关了连接: 响应带 Connection: close, 浏览器收完就关; 或者它中途取消了。
        # 摘掉这一路并让设备释放对应的摄像机连接(设备已经回完并 CLOSE 过的话这里什么都不做)
        try:
            await stream_close(sid, "browser EOF")
        finally:
            stream_sem.release()


# --------------------------------------------------------------------------
async def main():
    parser = argparse.ArgumentParser(description="4G 内网穿透隧道服务器")
    parser.add_argument("--tunnel-port", type=int, default=7000, help="设备隧道端口")
    parser.add_argument("--web-port", type=int, default=8080,
                        help="浏览器访问端口(唯一的转发端口: 转给设备本机 web 还是摄像机由设备侧决定)")
    parser.add_argument("--token", default="change-me", help="设备鉴权 token")
    parser.add_argument("--camera-host", default="", help="(已废弃, 兼容旧脚本; 转发目标由设备侧决定)")
    parser.add_argument("--camera-port", type=int, default=0, help="(已废弃, 兼容旧脚本; 转发目标由设备侧决定)")
    parser.add_argument("--camera-port-base", type=int, default=8081,
                        help="(已废弃, 兼容旧脚本; 多端口方案已删除, 传了也不起作用)")
    parser.add_argument("--web-user", default="", help="浏览器访问用户名(留空则不校验, 公网部署务必填)")
    parser.add_argument("--web-pass", default="", help="浏览器访问密码")
    parser.add_argument("--raw-port", type=int, default=9090,
                        help="raw 四层流端口(PC 助手连这个端口, 传裸 TCP 到设备/摄像机; 0=不开启)")
    parser.add_argument("--max-streams", type=int, default=MAX_STREAMS,
                        help="同时进隧道的浏览器连接上限, 超出的在服务器排队(默认 %d)" % MAX_STREAMS)
    parser.add_argument("--static-cache", default="on", choices=["on", "off"],
                        help="静态资源(js/css/图片)缓存与 ETag/304: on-开启(默认), off-关闭(每次都经隧道取)")
    parser.add_argument("--static-cache-ttl", type=int, default=3600,
                        help="缓存条目多少秒内直接复用, 超过后下次请求重新经隧道取(默认 3600)")
    parser.add_argument("--static-cache-legacy-ttl", type=int, default=300,
                        help="老固件(响应里没有 X-Tunnel-Target)的条目最多复用多少秒(默认 300)")
    parser.add_argument("--static-max-age", type=int, default=0,
                        help="给静态响应加 Cache-Control: max-age=N 秒, 浏览器这段时间内不再来问(默认 0 = 每次都回服务器确认)")
    parser.add_argument("--static-cache-mb", type=int, default=64, help="静态缓存总上限 MB(默认 64)")
    parser.add_argument("--static-cache-item-mb", type=int, default=4, help="单个文件缓存上限 MB(默认 4)")
    args = parser.parse_args()

    global WEB_USER, WEB_PASS, stream_sem, static_cache
    WEB_USER = args.web_user or None
    WEB_PASS = args.web_pass or ""
    stream_sem = asyncio.Semaphore(max(1, args.max_streams))
    static_cache = StaticCache(args.static_cache == "on", max(1, args.static_cache_ttl),
                               max(1, args.static_cache_legacy_ttl), max(0, args.static_max_age),
                               max(1, args.static_cache_mb), max(1, args.static_cache_item_mb))

    tunnel_srv = await asyncio.start_server(
        lambda r, w: handle_device(r, w, args.token),
        "0.0.0.0", args.tunnel_port)

    # 浏览器只开一个端口(8080): 一次只转发一个通道, 转给设备本机 web 还是摄像机由设备侧保存的转发目标决定
    try:
        web_srv = await asyncio.start_server(handle_browser, "0.0.0.0", args.web_port)
    except OSError as exc:
        raise SystemExit("cannot listen on port %d: %r" % (args.web_port, exc))

    raw_srv = None
    if args.raw_port > 0:
        try:
            raw_srv = await asyncio.start_server(handle_raw_client, "0.0.0.0", args.raw_port)
        except OSError as exc:
            raise SystemExit("cannot listen on raw port %d: %r" % (args.raw_port, exc))

    log("tunnel port %d, max streams %d" % (args.tunnel_port, max(1, args.max_streams)))
    log("browser port %d: http://<server-ip>:%d/" % (args.web_port, args.web_port))
    if raw_srv is not None:
        log("raw port %d: PC helper maps 127.0.0.1:<local> -> camera IP:80" % args.raw_port)
    if static_cache.enabled:
        log("static cache: on, ttl %ds, max-age %ds, %d MB (responses without %s: ttl %ds)"
            % (static_cache.ttl, static_cache.max_age, args.static_cache_mb,
               TARGET_HDR.decode(), static_cache.legacy_ttl))
    else:
        log("static cache: off")

    if WEB_USER is None:
        log("WARNING: --web-user 未设置, 任何能连上这个端口的人都能访问设备和摄像机")
    else:
        log("browser auth: user=%s" % WEB_USER)

    asyncio.create_task(device_keepalive())

    if raw_srv is not None:
        async with tunnel_srv, web_srv, raw_srv:
            await asyncio.gather(tunnel_srv.serve_forever(), web_srv.serve_forever(), raw_srv.serve_forever())
    else:
        async with tunnel_srv, web_srv:
            await asyncio.gather(tunnel_srv.serve_forever(), web_srv.serve_forever())


if __name__ == "__main__":
    try:
        asyncio.run(main())
    except KeyboardInterrupt:
        pass
