#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
4G 隧道服务器（纯净 B 方案：raw 四层透传 + 多设备）

【端口】只有两个：
    7100  设备隧道长连接（10000 台都连这一个，AUTH 报 token + 设备ID）
    9090  PC 助手 raw 入口（握手报 设备ID + 目标通道，之后纯双向搬字节）
    8080  HTTP 隧道已删除。浏览器不直连本服务器，只访问 PC 助手的本地端口。

【帧协议】固定 5 字节头 + payload，大端序：
    [0] type: 1=AUTH 2=OPEN(兼容保留) 3=DATA 4=CLOSE 5=PING 6=PONG
    [1:3] stream_id uint16
    [3:5] payload_len uint16
    AUTH payload = "token|device_id"（device_id = 设备 6 位编号）

【raw sid 编码】
    bit15      = 1（raw 流，设备端跳过 HTTP 解析）
    bit12 ~ 14 = 目标通道 0~7（0=本机web，1~6=摄像机1~6）
    bit0  ~ 11 = 流序号 1~4095（每台设备独立计数）

【raw 客户端握手】连上 9090 后先发 7 字节：
    设备ID(6 字节 ASCII 设备编号) + 目标通道(1 字节)
    服务器据此找设备、编 sid；握手后所有字节原样转发，不解析 HTTP、不缓存。

【修改记录】
    版本号   日期          作者     说明
    V1.0    2026-11-28   zb/zh    初版: HTTP 隧道服务器
    V1.1    2026-12-03   zb/zh    静态缓存与 ETag/304
    V1.2    2026-12-04   zb/zh    /__preview 无插件预览页
    V1.3    2026-12-04   zb/zh    raw 四层流入口 + sid bit15
    V2.0    2026-12-04   zb/zh    纯净 B 方案: 删除 8080 HTTP 隧道/静态缓存/预览页,
                                  改为多设备会话表 + 9090 握手(设备ID/目标) + sid 目标位
"""

import argparse
import asyncio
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

RAW_FLAG = 0x8000                 # sid bit15: raw 流
TGT_SHIFT = 12                    # sid bit12~14: 目标通道
TGT_MASK = 0x07
SEQ_MAX = 0x0FFF                  # 低 12 位序号 1~4095

MAX_STREAMS = 6                   # 每台设备同时最多 6 路（与固件 CAM_TUNNEL_MAX_STREAMS 一致）
WAIT_MAX = 300.0                  # 排队等待上限
PING_INTERVAL = 15.0
PING_TIMEOUT = 60.0
HANDSHAKE_LEN = 7                 # 6 字节设备ID(平台6位编号) + 1 字节目标
HANDSHAKE_TIMEOUT = 10.0
QUEUE_MAX = 4 * 1024 * 1024       # 单路服务器内最多缓存字节

devices = {}                      # device_id -> DeviceSession


def log(msg):
    print("[%s] %s" % (time.strftime("%H:%M:%S"), msg), flush=True)


async def read_exact(reader, n):
    if n == 0:
        return b""
    try:
        return await reader.readexactly(n)
    except (asyncio.IncompleteReadError, ConnectionResetError, OSError):
        return None


async def read_frame(reader):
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


async def send_frame(dev, ftype, sid=0, payload=b""):
    if dev is None or dev.writer is None:
        return
    async with dev.lock:
        dev.writer.write(HEADER.pack(ftype, sid, len(payload)) + payload)
        try:
            await dev.writer.drain()
        except (ConnectionResetError, RuntimeError, OSError):
            pass


class DeviceSession:
    """一台设备的一条隧道连接"""

    def __init__(self, devid, writer, peer):
        self.devid = devid
        self.writer = writer
        self.peer = peer
        self.lock = asyncio.Lock()
        self.last_pong = time.time()
        self.streams = {}                       # sid -> RawStream
        self.sem = asyncio.Semaphore(MAX_STREAMS)
        self.seq = 0

    def alloc_sid(self, target):
        self.seq = (self.seq % SEQ_MAX) + 1
        return RAW_FLAG | ((target & TGT_MASK) << TGT_SHIFT) | self.seq


class RawStream:
    """一条 raw 流：一个 PC 助手连接 = 设备侧一条到目标的连接"""

    def __init__(self, sid, writer, dev, target):
        self.sid = sid
        self.writer = writer
        self.dev = dev
        self.target = target
        self.up = 0
        self.down = 0
        self.t0 = time.time()
        self.finishing = False
        self.queued = 0
        self.q = asyncio.Queue()
        self.task = asyncio.ensure_future(self._run())

    def feed(self, data):
        if self.finishing or not data:
            return
        self.down += len(data)
        self.queued += len(data)
        self.q.put_nowait(data)
        if self.queued > QUEUE_MAX:
            log("stream %d client too slow (queued %d), closing" % (self.sid, self.queued))
            asyncio.ensure_future(stream_close(self.dev, self.sid, "client too slow"))

    async def _run(self):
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
            asyncio.ensure_future(stream_close(self.dev, self.sid, "client write failed"))
        finally:
            try:
                self.writer.close()
            except RuntimeError:
                pass

    def finish(self, ended):
        if self.finishing:
            return
        self.finishing = True
        self.q.put_nowait(None)

    def abort(self):
        self.finishing = True
        if asyncio.current_task() is not self.task:
            self.task.cancel()

    def summary(self, why):
        log("stream %d %s: target=%d up=%d down=%d %.1fs"
            % (self.sid, why, self.target, self.up, self.down, time.time() - self.t0))


async def stream_close(dev, sid, why, notify=True):
    st = dev.streams.pop(sid, None)
    if st is None:
        return
    st.abort()
    st.summary(why)
    if notify:
        await send_frame(dev, FRAME_CLOSE, sid)


# --------------------------------------------------------------------------
# 设备侧: 7100 长连接
# --------------------------------------------------------------------------
async def handle_device(reader, writer, token):
    peer = writer.get_extra_info("peername")
    log("device connected from %s" % (peer,))

    frame = await read_frame(reader)
    if frame is None:
        writer.close()
        return
    ftype, _, payload = frame
    if ftype != FRAME_AUTH:
        log("device auth failed (no AUTH), drop")
        writer.close()
        return

    text = payload.decode("utf-8", "ignore").strip()
    if "|" in text:
        tok, devid = text.split("|", 1)
        devid = devid.strip().upper()
    else:
        tok, devid = text, ""
    if tok != token:
        log("device auth failed (bad token), drop")
        writer.close()
        return
    if not devid:
        devid = "OLD-%s:%s" % (peer[0], peer[1])
        log("WARNING: device %s uses old AUTH (no device id)" % devid)

    old = devices.get(devid)
    if old is not None:
        log("device %s re-login, closing old session" % devid)
        old.writer.close()

    dev = DeviceSession(devid, writer, peer)
    devices[devid] = dev
    log("device %s authenticated" % devid)

    try:
        while True:
            frame = await read_frame(reader)
            if frame is None:
                break
            ftype, sid, data = frame

            if ftype == FRAME_DATA:
                st = dev.streams.get(sid)
                if st is not None:
                    st.feed(data)

            elif ftype == FRAME_CLOSE:
                st = dev.streams.get(sid)
                if st is not None:
                    dev.streams.pop(sid, None)
                    st.finish(ended=True)
                    st.summary("device CLOSE")

            elif ftype == FRAME_PONG:
                dev.last_pong = time.time()

    except (ConnectionResetError, ValueError, OSError, asyncio.IncompleteReadError) as exc:
        log("device %s loop error: %r" % (devid, exc))
    finally:
        writer.close()
        if devices.get(devid) is dev:
            log("device %s disconnected, close %d stream(s)" % (devid, len(dev.streams)))
            for sid in list(dev.streams):
                await stream_close(dev, sid, "device gone", notify=False)
            devices.pop(devid, None)
        else:
            log("stale device session %s closed" % devid)


async def device_keepalive():
    while True:
        await asyncio.sleep(PING_INTERVAL)
        now = time.time()
        for devid, dev in list(devices.items()):
            if now - dev.last_pong > PING_TIMEOUT:
                log("device %s keepalive timeout, closing tunnel" % devid)
                try:
                    dev.writer.close()
                except RuntimeError:
                    pass
                continue
            await send_frame(dev, FRAME_PING, 0)


# --------------------------------------------------------------------------
# raw 侧: 9090，PC 助手连入
# --------------------------------------------------------------------------
async def handle_raw_client(reader, writer):
    peer = writer.get_extra_info("peername")

    try:
        hs = await asyncio.wait_for(read_exact(reader, HANDSHAKE_LEN), HANDSHAKE_TIMEOUT)
    except asyncio.TimeoutError:
        hs = None
    if hs is None or len(hs) != HANDSHAKE_LEN:
        log("raw handshake failed from %s" % (peer,))
        writer.close()
        return

    devid = hs[:6].decode("ascii", "ignore").strip()
    target = hs[6]
    if not devid or target > 6:
        log("raw handshake invalid from %s (id=%r target=%d)" % (peer, devid, target))
        writer.close()
        return

    dev = devices.get(devid)
    if dev is None:
        log("raw client %s: device %s offline" % (peer, devid))
        writer.close()
        return

    try:
        await asyncio.wait_for(dev.sem.acquire(), WAIT_MAX)
    except asyncio.TimeoutError:
        log("raw client %s: wait timeout" % (peer,))
        writer.close()
        return
    dev = devices.get(devid)
    if dev is None:
        dev.sem.release()
        writer.close()
        return

    sid = dev.alloc_sid(target)
    st = RawStream(sid, writer, dev, target)
    dev.streams[sid] = st
    log("raw stream %d opened: device=%s target=%d client=%s" % (sid, devid, target, peer))

    try:
        while True:
            data = await reader.read(4096)
            if not data:
                break
            st.up += len(data)
            await send_frame(dev, FRAME_DATA, sid, data)
    except (ConnectionResetError, asyncio.IncompleteReadError, OSError):
        pass
    finally:
        cur = devices.get(devid)
        if cur is not None:
            try:
                await stream_close(cur, sid, "raw client EOF")
            finally:
                cur.sem.release()
        else:
            st.abort()


# --------------------------------------------------------------------------
async def main():
    parser = argparse.ArgumentParser(description="4G 隧道服务器 - 纯净 B 方案(raw 四层透传 + 多设备)")
    parser.add_argument("--tunnel-port", type=int, default=7100, help="设备隧道端口(默认 7100)")
    parser.add_argument("--raw-port", type=int, default=9090, help="PC 助手 raw 入口(默认 9090, 0=不开启)")
    parser.add_argument("--token", default="change-me", help="设备鉴权 token")
    parser.add_argument("--max-streams", type=int, default=MAX_STREAMS,
                        help="每台设备并发流上限(默认 %d)" % MAX_STREAMS)
    parser.add_argument("--device-timeout", type=int, default=60,
                        help="设备心跳超时秒数(默认 60)")
    args = parser.parse_args()

    global PING_TIMEOUT
    PING_TIMEOUT = max(10, args.device_timeout)

    tunnel_srv = await asyncio.start_server(
        lambda r, w: handle_device(r, w, args.token),
        "0.0.0.0", args.tunnel_port)

    raw_srv = None
    if args.raw_port > 0:
        raw_srv = await asyncio.start_server(handle_raw_client, "0.0.0.0", args.raw_port)

    log("PURE-B tunnel: device port %d, raw port %d, max streams %d/device"
        % (args.tunnel_port, args.raw_port, max(1, args.max_streams)))
    log("HTTP tunnel (8080) REMOVED. Browser must use PC helper on 127.0.0.1:<local-port>")

    asyncio.create_task(device_keepalive())

    if raw_srv is not None:
        async with tunnel_srv, raw_srv:
            await asyncio.gather(tunnel_srv.serve_forever(), raw_srv.serve_forever())
    else:
        async with tunnel_srv:
            await tunnel_srv.serve_forever()


if __name__ == "__main__":
    try:
        asyncio.run(main())
    except KeyboardInterrupt:
        pass
