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

【排障日志】(2026-11-28)
    每条流结束时打印一行 "stream N <原因>: <请求行> up=下行到设备的字节数 down=回给浏览器的字节数 用时"。
    up 是浏览器->设备, down 是设备->浏览器; down 明显小于页面大小就是设备侧回传没发完。

【并发流上限】(2026-11-28)
    --max-streams(默认 4): 每一路浏览器连接在设备侧都占一份 lwIP 发送队列(堆内存), 全部同时压进去
    会把单片机的堆耗尽(页面截断、超时)。超出上限的浏览器连接在服务器排队, 有流结束再放行;
    排队超过 300s 回 503(2026-11-30: 原 60s。摄像机 web 首页一次请求十几个 MB 级脚本, 浏览器同时开 6 条连接,
    4G 上行慢时排在后面的连接要等 2 分钟以上, 60s 就回 503 会让页面缺脚本而白屏)。
"""

import argparse
import asyncio
import base64
import hmac
import struct
import time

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
streams = {}          # stream_id -> asyncio.StreamWriter (浏览器侧)
sstats = {}           # stream_id -> [up字节, down字节, 打开时刻, 请求行]
stream_sem = None     # 并发流上限(同时压进设备的浏览器连接数, 多出的排队等待)
MAX_STREAMS = 4
WAIT_MAX = 300.0      # 排队最多等这么久, 超时回 503(原 60s, 见文件头【并发流上限】)
last_pong = 0.0

PING_INTERVAL = 15.0
PING_TIMEOUT = 60.0

# 浏览器侧 Basic 认证(留 None 表示不校验)
WEB_USER = None
WEB_PASS = None

WEB_HEAD_MAX = 8192        # 最多读这么多字节去找 HTTP 头结束
WEB_HEAD_TIMEOUT = 5.0     # 等 HTTP 头的时间
WEB_CHUNK = 2048           # 转发初始数据时的分片大小(必须 <= 设备侧 MAX_PAYLOAD)

SEQ_BITS = 13              # 流号低 13 位为序号, 高 3 位恒为 0(原为转发目标序号, 多端口方案删除后不再使用)
SEQ_MAX = (1 << SEQ_BITS) - 1
next_seq = 0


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
                browser = streams.get(sid)
                if browser is None:
                    continue
                try:
                    browser.write(payload)
                    await browser.drain()
                except (ConnectionResetError, RuntimeError):
                    _log_stream(sid, "browser write failed")
                    streams.pop(sid, None)
                    await send_frame(device_writer, FRAME_CLOSE, sid)

            elif ftype == FRAME_CLOSE:
                _log_stream(sid, "device CLOSE")
                browser = streams.pop(sid, None)
                if browser is not None:
                    try:
                        browser.close()
                    except RuntimeError:
                        pass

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
            for sid, browser in list(streams.items()):
                _log_stream(sid, "device gone")
                try:
                    browser.close()
                except RuntimeError:
                    pass
            streams.clear()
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
    """浏览器 -> 设备; initial 是认证时已经预读走的字节, 要先补发"""
    global device_writer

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
    finally:
        await send_frame(device_writer, FRAME_CLOSE, sid)
        streams.pop(sid, None)
        _log_stream(sid, "browser EOF")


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
    """一个浏览器连接 = 一路流(只有 8080 一个端口, 转给谁由设备侧保存的转发目标决定)"""
    if device_writer is None:
        await _reply(writer, b"503 Service Unavailable", b"device offline\n")
        log("browser hit but device offline")
        return

    peer = writer.get_extra_info("peername")
    pending = b""

    if WEB_USER is not None:
        pending = await read_web_head(reader)

        if not _basic_ok(pending):
            await _reply(writer, b"401 Unauthorized", b"401 Unauthorized\n",
                         b"WWW-Authenticate: Basic realm=\"tunnel\"\r\n")
            log("browser auth failed (%s)" % (peer,))
            return

    # 并发流上限: 每一路在设备侧都占一份 lwIP 发送队列(堆), 全部同时压进去会把设备堆耗尽,
    # 表现为页面被截断、超时。超出上限的浏览器连接在这里排队, 有流结束再放行。
    t0 = time.time()
    try:
        await asyncio.wait_for(stream_sem.acquire(), WAIT_MAX)
    except asyncio.TimeoutError:
        await _reply(writer, b"503 Service Unavailable",
                     b"device busy: too many browser connections, retry later\n")
        log("browser wait timeout (%s), %d active" % (peer, len(streams)))
        return
    if time.time() - t0 > 0.05:
        log("stream waited %.1fs (browser %s)" % (time.time() - t0, peer))
    if device_writer is None:
        stream_sem.release()
        await _reply(writer, b"503 Service Unavailable", b"device offline\n")
        log("browser hit but device offline")
        return

    sid = alloc_sid()

    streams[sid] = writer
    sstats[sid] = [0, 0, time.time(), ""]
    log("stream %d opened (browser %s)" % (sid, peer))

    # 2026-11-28: OPEN 帧不再发送。实测 4G 模块->单片机方向对"紧挨着的两个小包"会丢第一个
    # (OPEN 5 字节 + DATA 紧随其后), 而单独发一包 DATA 从不出错; OPEN 本身是冗余的 ——
    # 设备收到带新 sid 的第一块 DATA 会自动建链。设备端仍保留 OPEN 处理, 兼容旧服务器。
    # await send_frame(device_writer, FRAME_OPEN, sid)

    try:
        await pie_browser(reader, sid, pending)
    finally:
        streams.pop(sid, None)
        try:
            writer.close()
        except RuntimeError:
            pass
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
    parser.add_argument("--max-streams", type=int, default=MAX_STREAMS,
                        help="同时压进设备的浏览器连接上限, 超出的在服务器排队(默认 %d)" % MAX_STREAMS)
    args = parser.parse_args()

    global WEB_USER, WEB_PASS, stream_sem
    WEB_USER = args.web_user or None
    WEB_PASS = args.web_pass or ""
    stream_sem = asyncio.Semaphore(max(1, args.max_streams))

    tunnel_srv = await asyncio.start_server(
        lambda r, w: handle_device(r, w, args.token),
        "0.0.0.0", args.tunnel_port)

    # 浏览器只开一个端口(8080): 一次只转发一个通道, 转给设备本机 web 还是摄像机由设备侧保存的转发目标决定
    try:
        web_srv = await asyncio.start_server(handle_browser, "0.0.0.0", args.web_port)
    except OSError as exc:
        raise SystemExit("cannot listen on port %d: %r" % (args.web_port, exc))

    log("tunnel port %d, max streams %d" % (args.tunnel_port, max(1, args.max_streams)))
    log("browser port %d: http://<server-ip>:%d/" % (args.web_port, args.web_port))

    if WEB_USER is None:
        log("WARNING: --web-user 未设置, 任何能连上这个端口的人都能访问设备和摄像机")
    else:
        log("browser auth: user=%s" % WEB_USER)

    asyncio.create_task(device_keepalive())

    async with tunnel_srv, web_srv:
        await asyncio.gather(tunnel_srv.serve_forever(), web_srv.serve_forever())


if __name__ == "__main__":
    try:
        asyncio.run(main())
    except KeyboardInterrupt:
        pass
