#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
隧道"设备侧"的 PC 模拟实现 —— 没有 MCU 时用来验证协议、服务器和 PC 助手。
行为与 MCU 里的 cam_tunnel_task(V2.1, 纯净 B) 一致:
    连服务器 -> AUTH(token|设备ID) -> [CAPS Z1] -> 收到新流号的 DATA 就连目标 -> DATA 双向搬
    -> 目标关连接后发 CLOSE -> PING 回 PONG。raw 流不改写任何字节。

用法(先起服务器, 例如端口 7100/9090):
    python tunnel_mock_device.py --device 0B2CC1 --target 1=127.0.0.1:8080 --target 0=127.0.0.1:8081
    可选: --compress 0            不声明压缩(模拟 V2.0 旧固件, 恒为明文)
          --up-kbps 600           限制"设备 -> 服务器"方向的发往服务器的字节速率, 模拟 4G 上行
          --corrupt-every 50      每 50 个压缩帧故意改坏一个校验字节(测服务器降级)
          --host/--port/--token   服务器地址、设备隧道端口、token

【修改记录】
    版本号   日期          作者     说明
    V1.0    2026-12-03   zb/zh    HTTP 隧道时代的设备模拟(改写 Host/Connection、补 X-Tunnel-Target)
    V2.0    2026-12-05   zb/zh    按纯净 B 重写为 raw 四层透传 + 多目标(sid bit12~14); 新增发送方向压缩
                                 (zlib 原始 deflate, 每帧 Z_SYNC_FLUSH, 与固件 tun_deflate.c 输出同格式)、
                                 不可压缩流按路旁路、上行限速、故意校验出错(测服务器自动降级)
"""

import argparse
import asyncio
import struct
import time
import zlib

FRAME_AUTH = 1
FRAME_OPEN = 2
FRAME_DATA = 3
FRAME_CLOSE = 4
FRAME_PING = 5
FRAME_PONG = 6
FRAME_DATA_Z = 7
FRAME_CAPS = 8
FRAME_CAPS_ACK = 9

HEADER = struct.Struct(">BHH")
CHUNK = 2048                       # 与固件 TUN_CHUNK 一致: 每个压缩帧的原始输入上限
LZ_MIN_CHUNK = 64                  # 小于这么多字节不压缩(与固件一致)
LZ_PROBE = 8192                    # 每路探测窗口
LZ_RAW_RUN = 114688                # 判为不可压缩后的原样发送长度
LZ_BAD = 0.85
UP_BURST = 16384                    # 上行限速的突发额度(字节): 相当于模块/TCP 发送缓冲能先一口气吃下的量


def log(msg):
    print("[%s] %s" % (time.strftime("%H:%M:%S"), msg), flush=True)


async def read_frame(reader):
    try:
        hdr = await reader.readexactly(HEADER.size)
    except (asyncio.IncompleteReadError, ConnectionResetError, OSError):
        return None
    ftype, sid, length = HEADER.unpack(hdr)
    payload = b""
    if length:
        try:
            payload = await reader.readexactly(length)
        except (asyncio.IncompleteReadError, ConnectionResetError, OSError):
            return None
    return ftype, sid, payload


class Link:
    """一条 raw 流: PC 助手的一条连接 = 到目标的一条 TCP 连接"""

    def __init__(self, sid, reader, writer):
        self.sid = sid
        self.r = reader
        self.w = writer
        self.lz_in = 0
        self.lz_out = 0
        self.raw_left = 0


class Device:
    def __init__(self, args):
        self.args = args
        self.host = args.host
        self.port = args.port
        self.token = args.token
        self.targets = {}
        for item in args.target or []:
            idx, _, hp = item.partition("=")
            self.targets[int(idx)] = hp
        self.writer = None
        self.lock = asyncio.Lock()
        self.links = {}
        self.lz_on = False            # 收到 CAPS_ACK Z1
        self.co = zlib.compressobj(6, zlib.DEFLATED, -15)   # 整条方向共用的压缩器(与固件同一个实例等价)
        self.zframes = 0
        self.rate_tokens = 0.0        # 上行限速令牌桶: 当前可立即发出的字节数
        self.rate_last = 0.0
        self.stats = {"open": 0, "close": 0, "up": 0, "raw_down": 0, "wire_down": 0}

    async def send_frame(self, ftype, sid=0, payload=b""):
        """发一帧; 上行限速按"设备 -> 服务器"方向实际发出的字节计(ACK/PONG 之类的小帧也计)。
        限速是带突发的令牌桶: 桶里先攒着 UP_BURST 字节额度(相当于模块/TCP 发送缓冲的一次性突发),
        用完后按 --up-kbps 的速率排队。不做突发的话每帧都要睡一次, Windows 定时器精度 15ms 会把结果严重拉偏"""
        data = HEADER.pack(ftype, sid, len(payload)) + payload
        async with self.lock:
            if ftype in (FRAME_DATA_Z, FRAME_DATA) and self.args.up_kbps > 0:
                rate = self.args.up_kbps * 125.0          # 字节/秒
                now = time.monotonic()
                self.rate_tokens = min(UP_BURST, self.rate_tokens + (now - self.rate_last) * rate)
                self.rate_tokens -= len(data)
                if self.rate_tokens < 0:
                    await asyncio.sleep(-self.rate_tokens / rate)
                    self.rate_tokens = 0.0
                self.rate_last = time.monotonic()
            self.writer.write(data)
            await self.writer.drain()

    async def open_link(self, sid):
        tgt = (sid >> 12) & 0x07
        hp = self.targets.get(tgt)
        if hp is None:
            log("stream %04X: target %d not configured, close" % (sid, tgt))
            await self.send_frame(FRAME_CLOSE, sid)
            return None
        try:
            thost, tport = hp.rsplit(":", 1)
            reader, writer = await asyncio.open_connection(thost, int(tport))
        except (OSError, ValueError) as exc:
            log("stream %04X: connect %s failed: %r" % (sid, hp, exc))
            await self.send_frame(FRAME_CLOSE, sid)
            return None
        lk = Link(sid, reader, writer)
        self.links[sid] = lk
        self.stats["open"] += 1
        asyncio.create_task(self.pump_target(sid, reader))
        return lk

    async def pump_target(self, sid, reader):
        """目标(摄像机) -> 服务器。压缩开启且这一路压得动时发 DATA_Z, 否则发普通 DATA"""
        lk = self.links.get(sid)
        try:
            while True:
                data = await reader.read(CHUNK)
                if not data:
                    break
                if lk is None:
                    continue
                self.stats["raw_down"] += len(data)
                if self.lz_on and lk.raw_left == 0 and len(data) >= LZ_MIN_CHUNK:
                    payload = self.co.compress(data) + self.co.flush(zlib.Z_SYNC_FLUSH)
                    raw_len = len(data)
                    frame = (struct.pack(">HI", raw_len, zlib.adler32(data) & 0xFFFFFFFF) + payload)
                    self.zframes += 1
                    if self.args.corrupt_every and (self.zframes % self.args.corrupt_every == 0):
                        bad = bytearray(frame)
                        bad[3] ^= 0xFF                     # 改坏 adler32 的一个字节
                        frame = bytes(bad)
                        log("stream %04X: frame #%d sent with a wrong checksum on purpose"
                            % (sid, self.zframes))
                    await self.send_frame(FRAME_DATA_Z, sid, frame)
                    self.stats["wire_down"] += len(frame)
                    lk.lz_in += raw_len
                    lk.lz_out += len(frame)
                    if lk.lz_in >= LZ_PROBE:
                        if lk.lz_out > lk.lz_in * LZ_BAD:
                            lk.raw_left = LZ_RAW_RUN
                            log("stream %04X: incompressible (%.0f%%), send raw for %d bytes"
                                % (sid, 100.0 * lk.lz_out / lk.lz_in, LZ_RAW_RUN))
                        lk.lz_in = 0
                        lk.lz_out = 0
                else:
                    if lk.raw_left:
                        lk.raw_left = max(0, lk.raw_left - len(data))
                    await self.send_frame(FRAME_DATA, sid, data)
                    self.stats["wire_down"] += len(data)
        except (ConnectionResetError, asyncio.IncompleteReadError, OSError):
            pass
        finally:
            await self.send_frame(FRAME_CLOSE, sid)
            self.close_link(sid)

    def close_link(self, sid):
        lk = self.links.pop(sid, None)
        if lk is None:
            return
        self.stats["close"] += 1
        try:
            lk.w.close()
        except RuntimeError:
            pass

    async def on_data(self, sid, payload):
        lk = self.links.get(sid)
        if lk is None:
            lk = await self.open_link(sid)
            if lk is None:
                return
        lk.w.write(payload)
        await lk.w.drain()
        self.stats["up"] += len(payload)

    async def run(self):
        self.reader, self.writer = await asyncio.open_connection(self.host, self.port)
        log("connected to tunnel server %s:%d as device %s (compress=%s, up_kbps=%s)"
            % (self.host, self.port, self.args.device, self.args.compress, self.args.up_kbps))
        await self.send_frame(FRAME_AUTH, 0, ("%s|%s" % (self.token, self.args.device)).encode())
        if self.args.compress:
            await self.send_frame(FRAME_CAPS, 0, b"Z1")
        while True:
            frame = await read_frame(self.reader)
            if frame is None:
                log("tunnel closed")
                break
            ftype, sid, payload = frame
            if ftype == FRAME_DATA:
                await self.on_data(sid, payload)
            elif ftype == FRAME_OPEN:
                if sid not in self.links:
                    await self.open_link(sid)
            elif ftype == FRAME_CLOSE:
                self.close_link(sid)
            elif ftype == FRAME_PING:
                await self.send_frame(FRAME_PONG, sid)
            elif ftype == FRAME_CAPS_ACK:
                self.lz_on = payload.strip() == b"Z1"
                log("server caps ack %r -> compression %s"
                    % (payload, "ON" if self.lz_on else "OFF"))
        for sid in list(self.links):
            self.close_link(sid)

    async def report(self):
        last = 0
        while True:
            await asyncio.sleep(10)
            wire = self.stats["wire_down"]
            log("stats: links open=%d closed=%d active=%d | PC->cam %d B | cam->PC raw %d B, on wire %d B (%.1f%%), zframes=%d, 10s rate=%.1f KB/s"
                % (self.stats["open"], self.stats["close"], len(self.links), self.stats["up"],
                   self.stats["raw_down"], wire, (100.0 * wire / self.stats["raw_down"]) if self.stats["raw_down"] else 0.0,
                   self.zframes, (wire - last) / 10.0 / 1024.0))
            last = wire


async def main():
    parser = argparse.ArgumentParser(description="隧道设备侧模拟器(纯净 B, raw + 压缩)")
    parser.add_argument("--host", default="127.0.0.1", help="隧道服务器地址")
    parser.add_argument("--port", type=int, default=7100, help="服务器设备隧道端口")
    parser.add_argument("--token", default="change-me")
    parser.add_argument("--device", default="0B2CC1", help="设备 6 位编号")
    parser.add_argument("--target", action="append", help="目标通道=主机:端口, 可重复, 如 1=192.168.1.108:80")
    parser.add_argument("--compress", type=int, default=1, help="1=声明支持压缩(新固件), 0=不发 CAPS(旧固件)")
    parser.add_argument("--up-kbps", type=int, default=0, help="设备->服务器方向限速 kbps(0=不限), 模拟 4G 上行")
    parser.add_argument("--corrupt-every", type=int, default=0, help="每 N 个压缩帧故意错一个校验字节(0=不出错)")
    args = parser.parse_args()

    dev = Device(args)
    asyncio.get_running_loop().create_task(dev.report())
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
