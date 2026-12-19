#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
隧道"设备侧"的 PC 模拟实现 —— 用来在没有 MCU 的情况下验证协议和服务器。

它的行为和 MCU 里的 cam_tunnel_task 一致:
    连服务器 -> 发 AUTH -> 收到新流号的 DATA 就建一路连接 -> DATA 双向搬 -> 目标关连接后发 CLOSE
    -> PING 回 PONG。请求头改写 Host、强制 Connection: close; 摄像机响应头补一行 X-Tunnel-Target

用法(先起服务器):
    python tunnel_mock_device.py --target www.baidu.com --target-port 80

然后把浏览器指向服务器的 web 端口, 看到的就是 target 的页面。
换成真实摄像机时, --target 填摄像机内网 IP 即可。

2026-12-03:
    1) 服务器 2026-11-28 起不再发 OPEN 帧, 带新流号的 DATA 直接触发建链(与固件一致), 原来只认 OPEN
    2) 请求头强制 Connection: close(与固件一致), 否则摄像机按 HTTP/1.1 长连接不关连接, 这一路永远收不到 EOF、
       回不完 CLOSE
    3) --target-tag 给摄像机响应头补 X-Tunnel-Target(如 "1@192.168.1.108"), 用来验证服务器的静态缓存分区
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
HEAD_MAX = 8192


def log(msg):
    print("[%s] %s" % (time.strftime("%H:%M:%S"), msg), flush=True)


async def read_frame(reader):
    try:
        hdr = await reader.readexactly(HEADER.size)
    except (asyncio.IncompleteReadError, ConnectionResetError):
        return None
    ftype, sid, length = HEADER.unpack(hdr)
    payload = b""
    if length:
        try:
            payload = await reader.readexactly(length)
        except (asyncio.IncompleteReadError, ConnectionResetError):
            return None
    return ftype, sid, payload


class Device:
    def __init__(self, host, port, token, target, target_port, target_tag=""):
        self.host = host
        self.port = port
        self.token = token
        self.target = target
        self.target_port = target_port
        self.target_tag = target_tag
        self.writer = None
        self.lock = asyncio.Lock()
        self.links = {}     # stream_id -> dict(reader, writer, 请求头/响应头的累积与完成标志)
        self.stats = {"open": 0, "close": 0, "up": 0, "down": 0}

    async def send(self, ftype, sid=0, payload=b""):
        async with self.lock:
            self.writer.write(HEADER.pack(ftype, sid, len(payload)) + payload)
            await self.writer.drain()

    async def open_link(self, sid):
        try:
            reader, writer = await asyncio.open_connection(self.target, self.target_port)
        except OSError as exc:
            log("stream %d: connect %s:%d failed: %r"
                % (sid, self.target, self.target_port, exc))
            await self.send(FRAME_CLOSE, sid)
            return None
        self.links[sid] = {"r": reader, "w": writer, "req": b"", "req_done": False,
                           "rsp": b"", "rsp_done": False}
        self.stats["open"] += 1
        log("stream %d: connected to %s:%d" % (sid, self.target, self.target_port))
        asyncio.create_task(self.pump_target(sid, reader))
        return self.links[sid]

    def rewrite_request(self, link, data):
        """请求头收全后改写: 去掉 Host/Connection, 换成摄像机的 Host + Connection: close。头没收全返回 None"""
        buf = link["req"] + data
        i = buf.find(b"\r\n\r\n")
        if i < 0:
            if len(buf) > HEAD_MAX:       # 头太长: 不改写, 原样放行
                link["req_done"] = True
                return buf
            link["req"] = buf
            return None
        lines = buf[:i].split(b"\r\n")
        keep = [l for l in lines[1:]
                if l.partition(b":")[0].strip().lower() not in (b"host", b"connection", b"proxy-connection")]
        link["req_done"] = True
        return (b"\r\n".join([lines[0]] + keep +
                             [b"Host: %s:%d" % (self.target.encode(), self.target_port), b"Connection: close"])
                + b"\r\n\r\n" + buf[i + 4:])

    def add_tag(self, link, data):
        """响应头收全后在空行前插一行 X-Tunnel-Target"""
        buf = link["rsp"] + data
        i = buf.find(b"\r\n\r\n")
        if i < 0:
            if len(buf) > HEAD_MAX:       # 头太长: 不加, 原样放行
                link["rsp_done"] = True
                return buf
            link["rsp"] = buf
            return None
        link["rsp_done"] = True
        return buf[:i + 2] + b"X-Tunnel-Target: " + self.target_tag.encode() + b"\r\n" + buf[i + 2:]

    async def pump_target(self, sid, reader):
        """目标(camera) -> 服务器"""
        link = self.links.get(sid)
        try:
            while True:
                data = await reader.read(2048)
                if not data:
                    break
                if link is not None:
                    if not link["rsp_done"]:
                        if self.target_tag:
                            data = self.add_tag(link, data)
                        else:
                            link["rsp_done"] = True
                        if data is None:
                            continue
                self.stats["down"] += len(data)
                await self.send(FRAME_DATA, sid, data)
        except (ConnectionResetError, asyncio.IncompleteReadError):
            pass
        finally:
            await self.send(FRAME_CLOSE, sid)
            self.close_link(sid)

    def close_link(self, sid):
        link = self.links.pop(sid, None)
        if link is None:
            return
        self.stats["close"] += 1
        try:
            link["w"].close()
        except RuntimeError:
            pass

    async def on_data(self, sid, payload):
        link = self.links.get(sid)
        if link is None:
            # 没收到 OPEN 就来了 DATA: 服务器总是先 OPEN 再 DATA 的旧约定已取消, 现在新流号直接建链
            link = await self.open_link(sid)
            if link is None:
                return
        try:
            if not link["req_done"]:
                payload = self.rewrite_request(link, payload)
                if payload is None:
                    return
            link["w"].write(payload)
            await link["w"].drain()
            self.stats["up"] += len(payload)
        except (ConnectionResetError, RuntimeError, OSError):
            await self.send(FRAME_CLOSE, sid)
            self.close_link(sid)

    async def run(self):
        self.reader, self.writer = await asyncio.open_connection(self.host, self.port)
        log("connected to tunnel server %s:%d" % (self.host, self.port))
        await self.send(FRAME_AUTH, 0, self.token.encode())

        while True:
            frame = await read_frame(self.reader)
            if frame is None:
                log("tunnel closed")
                break
            ftype, sid, payload = frame

            if ftype == FRAME_OPEN:
                if sid not in self.links:
                    await self.open_link(sid)

            elif ftype == FRAME_DATA:
                await self.on_data(sid, payload)

            elif ftype == FRAME_CLOSE:
                self.close_link(sid)

            elif ftype == FRAME_PING:
                await self.send(FRAME_PONG, sid)

        for sid in list(self.links):
            self.close_link(sid)

    async def report(self):
        while True:
            await asyncio.sleep(30)
            log("stats: links open=%d closed=%d, browser->camera=%d B, camera->browser=%d B, active=%d"
                % (self.stats["open"], self.stats["close"], self.stats["up"], self.stats["down"], len(self.links)))


async def main():
    parser = argparse.ArgumentParser(description="隧道设备侧模拟器")
    parser.add_argument("--host", default="127.0.0.1", help="隧道服务器地址")
    parser.add_argument("--port", type=int, default=7000, help="隧道服务器端口")
    parser.add_argument("--token", default="change-me")
    parser.add_argument("--target", default="www.baidu.com", help="要代理的目标(摄像机 IP)")
    parser.add_argument("--target-port", type=int, default=80)
    parser.add_argument("--target-tag", default="",
                        help="摄像机响应头里补的 X-Tunnel-Target 值, 如 1@192.168.1.108(空则不补, 相当于老固件)")
    args = parser.parse_args()

    dev = Device(args.host, args.port, args.token, args.target, args.target_port, args.target_tag)
    log("device side: server %s:%d, target %s:%d, tag=%r"
        % (args.host, args.port, args.target, args.target_port, args.target_tag))
    asyncio.ensure_future(dev.report())

    while True:
        try:
            await dev.run()
        except Exception as exc:            # 不能只抓 OSError: 部署时要保证进程不退出
            log("tunnel error: %r" % (exc,))
        log("reconnect in 3s ...")
        await asyncio.sleep(3)


if __name__ == "__main__":
    try:
        asyncio.run(main())
    except KeyboardInterrupt:
        pass
