#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
隧道"设备侧"的 PC 模拟实现 —— 用来在没有 MCU 的情况下验证协议和服务器。

它的行为和将来 MCU 里要写的 tunnel_task 完全一致:
    连服务器 -> 发 AUTH -> 收 OPEN 建一路连接 -> DATA 双向搬 -> CLOSE 关闭 -> PING 回 PONG

用法(先起服务器):
    python tunnel_mock_device.py --target www.baidu.com --target-port 80

然后把浏览器指向服务器的 web 端口, 看到的就是 target 的页面。
换成真实摄像机时, --target 填摄像机内网 IP 即可。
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
    def __init__(self, host, port, token, target, target_port):
        self.host = host
        self.port = port
        self.token = token
        self.target = target
        self.target_port = target_port
        self.writer = None
        self.lock = asyncio.Lock()
        self.links = {}     # stream_id -> (reader, writer)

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
            return
        self.links[sid] = (reader, writer)
        log("stream %d: connected to %s:%d" % (sid, self.target, self.target_port))
        asyncio.create_task(self.pump_target(sid, reader))

    async def pump_target(self, sid, reader):
        """目标(camera) -> 服务器"""
        try:
            while True:
                data = await reader.read(2048)
                if not data:
                    break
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
        try:
            link[1].close()
        except RuntimeError:
            pass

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
                await self.open_link(sid)

            elif ftype == FRAME_DATA:
                link = self.links.get(sid)
                if link is None:
                    continue
                try:
                    link[1].write(payload)
                    await link[1].drain()
                except (ConnectionResetError, RuntimeError):
                    await self.send(FRAME_CLOSE, sid)
                    self.close_link(sid)

            elif ftype == FRAME_CLOSE:
                self.close_link(sid)

            elif ftype == FRAME_PING:
                await self.send(FRAME_PONG, sid)

        for sid in list(self.links):
            self.close_link(sid)


async def main():
    parser = argparse.ArgumentParser(description="隧道设备侧模拟器")
    parser.add_argument("--host", default="127.0.0.1", help="隧道服务器地址")
    parser.add_argument("--port", type=int, default=7000, help="隧道服务器端口")
    parser.add_argument("--token", default="change-me")
    parser.add_argument("--target", default="www.baidu.com", help="要代理的目标(摄像机 IP)")
    parser.add_argument("--target-port", type=int, default=80)
    args = parser.parse_args()

    dev = Device(args.host, args.port, args.token, args.target, args.target_port)
    log("device side: server %s:%d, target %s:%d"
        % (args.host, args.port, args.target, args.target_port))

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
