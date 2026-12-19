#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
PC 本地端口映射助手 —— 纯净 B 方案专用（配合 tunnel_server.py V2.0 + 固件 V2.0）

【作用】
  海康 WebComponents / 大华插件是浏览器本地程序, 它直连摄像机 IP:80(以及 8000/554 等私有端口),
  不通过页面所在的 HTTP 连接取流。本助手在 PC 上监听 127.0.0.1:<本地端口>, 让插件以为摄像机就在本机;
  收到的裸 TCP 字节经隧道服务器 9090 端口、设备固件透传到目标摄像机。

【握手】
  连上服务器 9090 后先发 7 字节: 设备ID(6 字节 ASCII 设备编号) + 目标通道(1 字节)。
  服务器据此找设备、把目标编进 sid bit12~14。之后所有字节原样双向转发。

【用法】
  camera_proxy_client.py --device 1A2B3C4D5E6F --target 1
  camera_proxy_client.py --device 1A2B3C4D5E6F --target 2 --local-port 9091

  浏览器打开: http://127.0.0.1:9090/doc/index.html#/preview

【修改记录】
    版本号   日期          作者     说明
    V1.0    2026-12-04   zb/zh    新增: PC 本地端口映射, 供原生插件页经 4G 隧道取流
    V2.0    2026-12-04   zb/zh    纯净 B: 加 --device/--target, 连服务器后先发 13 字节握手;
                                  不再连服务器 8080(已删除), 所有请求走 raw 9090
"""

import argparse
import asyncio
import sys
import time

BUFSIZE = 8192
HANDSHAKE_LEN = 7


def log(msg):
    print("[%s] %s" % (time.strftime("%H:%M:%S"), msg), flush=True)


async def pipe(reader, writer, tag):
    """单向转发: reader 读到什么就写给 writer"""
    try:
        while True:
            data = await reader.read(BUFSIZE)
            if not data:
                break
            writer.write(data)
            await writer.drain()
    except (ConnectionResetError, BrokenPipeError, asyncio.IncompleteReadError, OSError):
        pass
    finally:
        try:
            writer.close()
        except RuntimeError:
            pass


def target_name(t):
    return "本机web" if t == 0 else ("摄像机%d" % t)


async def handle_local(reader, writer, server_host, server_port, device_id, target):
    peer = writer.get_extra_info("peername")
    try:
        remote_reader, remote_writer = await asyncio.open_connection(server_host, server_port)
    except OSError as exc:
        log("connect server %s:%d failed: %r" % (server_host, server_port, exc))
        writer.close()
        return

    # 纯净 B 握手: 设备ID(12 字节 ASCII, 不足右侧补空格) + 目标通道(1 字节)
    hs = device_id.encode("ascii", "ignore")[:6].ljust(6, b" ") + bytes([target])
    remote_writer.write(hs)
    try:
        await remote_writer.drain()
    except (ConnectionResetError, OSError):
        remote_writer.close()
        writer.close()
        return

    log("connected %s -> %s:%d device=%s target=%s"
        % (peer, server_host, server_port, device_id, target_name(target)))
    await asyncio.gather(
        pipe(reader, remote_writer, "up"),
        pipe(remote_reader, writer, "down"),
    )
    log("closed %s" % (peer,))


async def main():
    parser = argparse.ArgumentParser(description="摄像机原生预览 PC 端口映射助手(纯净 B)")
    parser.add_argument("--listen", default="127.0.0.1", help="本地监听地址(默认 127.0.0.1)")
    parser.add_argument("--local-port", type=int, default=9090, help="本地端口(默认 9090)")
    parser.add_argument("--server", default="47.95.22.96", help="隧道服务器公网 IP")
    parser.add_argument("--server-port", type=int, default=9090, help="服务器 raw 端口(默认 9090)")
    parser.add_argument("--device", required=True, help="设备 ID: 6 位设备编号(必填)")
    parser.add_argument("--target", type=int, default=1, choices=range(0, 7),
                        metavar="0~6", help="目标通道: 0-本机web 1~6-摄像机N(默认 1)")
    args = parser.parse_args()

    devid = args.device.strip().upper().replace(" ", "")
    if len(devid) != 6:
        parser.error("--device 必须是 6 位设备编号, 当前: %r" % args.device)

    async def accept(reader, writer):
        await handle_local(reader, writer, args.server, args.server_port, devid, args.target)

    srv = await asyncio.start_server(accept, args.listen, args.local_port)
    log("listening %s:%d -> %s:%d device=%s target=%s"
        % (args.listen, args.local_port, args.server, args.server_port, devid, target_name(args.target)))
    log("open browser: http://127.0.0.1:%d/doc/index.html#/preview" % args.local_port)
    async with srv:
        await srv.serve_forever()


if __name__ == "__main__":
    try:
        asyncio.run(main())
    except KeyboardInterrupt:
        pass
