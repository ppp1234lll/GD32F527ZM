# -*- coding: utf-8 -*-
"""
net.py —— TCP 服务器/客户端与分帧

设备是 TCP 客户端：上电后主动连接平台地址（默认 6012 端口）。
因此测试工具通常以“TCP 服务器（平台模拟）”方式工作。
"""

from __future__ import annotations

import queue
import socket
import threading
import time
from dataclasses import dataclass, field
from typing import Dict, List, Optional, Tuple

from protocol import FrameSplitter


def addr_text(addr) -> str:
    if not addr:
        return "-"
    if isinstance(addr, tuple) and len(addr) >= 2:
        return "%s:%s" % (addr[0], addr[1])
    return str(addr)


@dataclass
class _Client:
    sock: socket.socket
    addr: tuple
    splitter: FrameSplitter = field(default_factory=FrameSplitter)
    lock: threading.Lock = field(default_factory=threading.Lock)
    alive: bool = True


class TcpServer:
    """多客户端 TCP 服务器；所有事件投递到 queue.Queue 供 GUI/CLI 消费。"""

    def __init__(self, events: "queue.Queue") -> None:
        self.events = events
        self._listen: Optional[socket.socket] = None
        self._thread: Optional[threading.Thread] = None
        self._clients: Dict[tuple, _Client] = {}
        self._lock = threading.Lock()
        self._running = False

    @property
    def running(self) -> bool:
        return self._running

    def client_list(self) -> List[tuple]:
        with self._lock:
            return list(self._clients.keys())

    def start(self, host: str = "0.0.0.0", port: int = 6012) -> None:
        if self._running:
            return
        try:
            s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
            s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            s.bind((host, port))
            s.listen(8)
            s.settimeout(0.5)
        except OSError as exc:
            self.events.put(("server_error", "监听 %s:%s 失败：%s" % (host, port, exc)))
            return
        self._listen = s
        self._running = True
        self._thread = threading.Thread(target=self._accept_loop, name="tcp-accept", daemon=True)
        self._thread.start()
        self.events.put(("server_started", (host, port)))

    def stop(self) -> None:
        if not self._running and self._listen is None:
            return
        self._running = False
        if self._listen is not None:
            try:
                self._listen.close()
            except OSError:
                pass
            self._listen = None
        with self._lock:
            clients = list(self._clients.values())
            self._clients.clear()
        for c in clients:
            c.alive = False
            try:
                c.sock.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass
            try:
                c.sock.close()
            except OSError:
                pass
        self.events.put(("server_stopped", None))

    def send(self, addr: tuple, data: bytes) -> bool:
        with self._lock:
            c = self._clients.get(addr)
        if not c or not c.alive:
            return False
        try:
            with c.lock:
                c.sock.sendall(data)
            self.events.put(("sent", (addr, data)))
            return True
        except OSError as exc:
            c.alive = False
            self.events.put(("client_disconnected", addr))
            return False

    def broadcast(self, data: bytes) -> int:
        n = 0
        with self._lock:
            addrs = list(self._clients.keys())
        for addr in addrs:
            if self.send(addr, data):
                n += 1
        return n

    def _accept_loop(self) -> None:
        while self._running and self._listen is not None:
            try:
                sock, addr = self._listen.accept()
            except socket.timeout:
                continue
            except OSError:
                break
            sock.settimeout(0.5)
            c = _Client(sock=sock, addr=addr)
            with self._lock:
                self._clients[addr] = c
            self.events.put(("client_connected", addr))
            threading.Thread(target=self._client_loop, args=(c,), name="tcp-client", daemon=True).start()

    def _client_loop(self, c: _Client) -> None:
        while self._running and c.alive:
            try:
                data = c.sock.recv(4096)
            except socket.timeout:
                continue
            except OSError:
                break
            if not data:
                break
            for frame in c.splitter.feed(data):
                self.events.put(("frame", (c.addr, frame)))
        c.alive = False
        with self._lock:
            self._clients.pop(c.addr, None)
        try:
            c.sock.close()
        except OSError:
            pass
        self.events.put(("client_disconnected", c.addr))


class TcpClient:
    """可选：工具作为客户端连接某个 TCP 服务端（调试用）。"""

    def __init__(self, events: "queue.Queue") -> None:
        self.events = events
        self._sock: Optional[socket.socket] = None
        self._thread: Optional[threading.Thread] = None
        self._running = False
        self._peer: Optional[tuple] = None
        self._send_lock = threading.Lock()
        self._splitter = FrameSplitter()

    @property
    def running(self) -> bool:
        return self._running

    @property
    def peer(self):
        return self._peer

    def connect(self, host: str, port: int, timeout: float = 5.0) -> None:
        if self._running:
            return
        try:
            s = socket.create_connection((host, port), timeout=timeout)
            s.settimeout(0.5)
        except OSError as exc:
            self.events.put(("client_error", "连接 %s:%s 失败：%s" % (host, port, exc)))
            return
        self._sock = s
        self._peer = s.getpeername()
        self._running = True
        self._thread = threading.Thread(target=self._recv_loop, name="tcp-client", daemon=True)
        self._thread.start()
        self.events.put(("client_connected", self._peer))

    def disconnect(self) -> None:
        self._running = False
        if self._sock is not None:
            try:
                self._sock.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass
            try:
                self._sock.close()
            except OSError:
                pass
            self._sock = None
        self.events.put(("client_disconnected", self._peer))

    def send(self, data: bytes) -> bool:
        if self._sock is None:
            return False
        try:
            with self._send_lock:
                self._sock.sendall(data)
            self.events.put(("sent", (self._peer, data)))
            return True
        except OSError:
            self.disconnect()
            return False

    def _recv_loop(self) -> None:
        while self._running and self._sock is not None:
            try:
                data = self._sock.recv(4096)
            except socket.timeout:
                continue
            except OSError:
                break
            if not data:
                break
            for frame in self._splitter.feed(data):
                self.events.put(("frame", (self._peer, frame)))
        self.disconnect()


# ---------------------------------------------------------------------------
# 本机地址
# ---------------------------------------------------------------------------

def local_ipv4_list() -> List[str]:
    ips = {"127.0.0.1"}
    try:
        host = socket.gethostname()
        for info in socket.getaddrinfo(host, None, socket.AF_INET):
            ips.add(info[4][0])
    except OSError:
        pass
    # 通过 UDP connect 获取默认出口地址，不会真正发包
    try:
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        s.settimeout(0.2)
        s.connect(("8.8.8.8", 80))
        ips.add(s.getsockname()[0])
        s.close()
    except OSError:
        pass
    return sorted(ip for ip in ips if not ip.startswith("169.254."))
