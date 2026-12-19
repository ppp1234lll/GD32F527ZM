#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
PC 本地端口映射助手 —— 让海康/大华原生 WEB 预览页(浏览器插件)经 4G 隧道访问摄像机

【为什么需要它】
  海康 WebComponents / 大华 Web3.0 插件是浏览器本地程序, 它不通过页面所在的 HTTP 连接取流,
  而是自己连摄像机 IP:80(以及 8000/554 等私有端口)。HTTP 反代转不了这些裸 TCP 连接。
  本助手在 PC 上监听 127.0.0.1:<local-port>, 把收到的裸字节通过隧道服务器的 --raw-port
  传到设备, 设备再连摄像机。浏览器/插件访问 http://127.0.0.1:<local-port>/ 即可。

【配合】
  - 服务器: tunnel_server.py 加 --raw-port 9090 (默认已开)
  - 设备:   4G 隧道页"转发目标"设为该摄像机, 固件 cam_tunnel.c V1.19+ (识别 sid bit15)
  - 本脚本: python3 camera_proxy_client.py --server 47.95.22.96 --server-port 9090

【用法示例】
  python3 camera_proxy_client.py                       # 默认 127.0.0.1:9090 -> 47.95.22.96:9090
  python3 camera_proxy_client.py --local-port 9091     # 本地改 9091
  python3 camera_proxy_client.py --local-port 80       # 监听 80(需管理员), 浏览器直接开 http://127.0.0.1/

  然后浏览器打开 http://127.0.0.1:9090/doc/index.html#/preview (海康原生页)
  地址里的 127.0.0.1:9090 替代了原来的摄像机 IP:80。

【修改记录】
    版本号   日期          作者     说明
    V1.0    2026-12-04   zb/zh    新增: PC 本地端口映射, 供原生插件页经 4G 隧道取流
"""

import argparse
import asyncio
import socket
import sys
import time

BUFSIZE = 8192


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


async def handle_local(reader, writer, server_host, server_port):
    peer = writer.get_extra_info("peername")
    try:
        remote_reader, remote_writer = await asyncio.open_connection(server_host, server_port)
    except OSError as exc:
        log("connect server %s:%d failed: %r" % (server_host, server_port, exc))
        writer.close()
        return
    log("connected %s -> %s:%d" % (peer, server_host, server_port))
    await asyncio.gather(
        pipe(reader, remote_writer, "up"),
        pipe(remote_reader, writer, "down"),
    )
    log("closed %s" % (peer,))


async def main():
    parser = argparse.ArgumentParser(description="摄像机 WEB 原生预览 PC 端口映射助手")
    parser.add_argument("--listen", default="127.0.0.1", help="本地监听地址(默认 127.0.0.1)")
    parser.add_argument("--local-port", type=int, default=9090, help="本地端口(默认 9090)")
    parser.add_argument("--server", default="47.95.22.96", help="隧道服务器公网 IP")
    parser.add_argument("--server-port", type=int, default=9090, help="服务器 raw 端口(默认 9090)")
    args = parser.parse_args()

    async def accept(reader, writer):
        await handle_local(reader, writer, args.server, args.server_port)

    srv = await asyncio.start_server(accept, args.listen, args.local_port)
    log("listening %s:%d -> %s:%d (raw tunnel)" %
        (args.listen, args.local_port, args.server, args.server_port))
    log("open browser: http://%s:%d/doc/index.html" %
        ("127.0.0.1" if args.listen == "127.0.0.1" else args.listen, args.local_port))
    async with srv:
        await srv.serve_forever()


if __name__ == "__main__":
    try:
        asyncio.run(main())
    except KeyboardInterrupt:
        pass
