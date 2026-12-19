#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
4G 隧道端到端自测（不需要 MCU 和真实摄像机，PC 上一条命令跑完整条链路）

在本机同时起四个角色: 假摄像机(线程 HTTP, 带验证器/分块/无长度等各种响应) + 回显服务(通道 0, 模拟插件私有协议)
    + tunnel_server.py + tunnel_mock_device.py(设备侧模拟器), 再用 camera_proxy_gui.py 里的 ProxyServer 当 PC 助手。
覆盖: 透传逐字节一致、压缩/明文、新旧固件与新旧服务器的组合、校验出错自动降级、--no-compress、
      PC 助手缓存(命中/304/持久化/长连接逐请求/强制刷新/并发/清空)、非 HTTP 协议、错误提示页、连接建立关闭压力。

用法(在哪个目录执行都行):
    python selftest_e2e.py                    全部跑一遍, 退出码 0 = 全部通过
    python selftest_e2e.py --stress 300       收尾的压力轮数改成 300(默认 50, 0 = 不做)
    python selftest_e2e.py --old-server <旧版 tunnel_server.py 的路径>
                                              额外验证"新固件 + 旧服务器"兼容(例如指定 备份 目录里的 V2.0)
需要 Python 3.9+ (只用标准库)。占用本机端口 18080/18081/17100/19090/17101/19092/19091, 被占用会直接报错退出。

注意: 子进程的 stdout 必须有人读(下面的 Proc 类带读线程)。管道写满又没人读时, 子进程里的 print() 会一直阻塞,
      表现为"隧道无故卡住"——这是曾经踩过的坑, 不是服务器的问题。

【修改记录】
    版本号   日期          作者     说明
    V1.0    2026-12-05   zb/zh    新增: 配合固件 V3.82 / 服务器 V2.1 / PC 助手 V1.5 的传输提速改动做回归
"""
import argparse
import hashlib
import http.server
import json
import os
import random
import shutil
import socket
import socketserver
import subprocess
import sys
import threading
import time

PY = sys.executable
TUN = os.path.dirname(os.path.abspath(__file__))    # tunnel_server.py / tunnel_mock_device.py / camera_proxy_gui.py 都在这里
OLD_SERVER = ""                 # --old-server: 旧版 tunnel_server.py; 指定了才做"新固件 + 旧服务器"那一项
WORK = os.path.join(os.environ.get("TEMP", "."), "tunnel_selftest_%d" % os.getpid())
CACHE = os.path.join(WORK, "cache")

CAM_PORT, ECHO_PORT = 18080, 18081
S_TUNNEL, S_RAW = 17100, 19090            # 新服务器
O_TUNNEL, O_RAW = 17101, 19092            # 旧服务器(V2.0)
HELPER = 19091
TOKEN = "test-token"

sys.path.insert(0, TUN)
import camera_proxy_gui as gui            # noqa: E402

LOCK = threading.Lock()
COUNTS = {}                                # (方法, 路径, 查询串) -> 摄像机收到次数; ("304",..) 为条件请求命中
SEEN = []                                  # 摄像机收到的请求头
STATE = {"main": 1, "status": 1}           # 可变内容(测"内容变了要能拿到新的")
LOGS = []


# ---------------- 假摄像机的内容 ----------------
def js_body(tag, n=300 * 1024):
    rng = random.Random(12345 + tag)
    out = bytearray()
    while len(out) < n:
        out += ("var fn_%d = function(a, b) { return (a * %d + b) %% 97; }; // module %d text, module %d text\n"
                % (rng.randrange(1000), rng.randrange(100), rng.randrange(50), rng.randrange(50))).encode("utf-8")
    return bytes(out[:n])


def css_body(n=60 * 1024):
    rng = random.Random(99)
    out = bytearray()
    while len(out) < n:
        out += (".cls%d { margin:%dpx; padding:%dpx; color:#%06x; font-family: \"Microsoft YaHei\", Arial; }\n"
                % (rng.randrange(999), rng.randrange(40), rng.randrange(40), rng.randrange(1 << 24))).encode("ascii")
    return bytes(out[:n])


HTML = ("<!doctype html><html><head><meta charset='utf-8'><title>Camera</title>"
        "<link rel='stylesheet' href='/doc/style.css'></head><body>"
        "<script src='/doc/main.js'></script><div id='v'></div></body></html>").encode("utf-8")
JS = js_body(1)
CSS = css_body()
PNG = b"\x89PNG\r\n\x1a\n" + random.Random(7).randbytes(20 * 1024)
BIN = random.Random(8).randbytes(300 * 1024)
PAGE = b"<html><body>pretty url page</body></html>"
CHUNKED_BODY = b"chunk-one;chunk-two;chunk-three;"
NOLEN_BODY = b"no length here, until close"


def route(path, query, method):
    """返回 (状态码, 正文, 类型, 附加头) 或 None(404)"""
    if path == "/":
        return 302, b"", "text/plain", {"Location": "/doc/index.html"}
    if path == "/doc/index.html":
        return 200, HTML, "text/html; charset=utf-8", {
            "ETag": '"idx-1"', "Last-Modified": "Thu, 03 Dec 2026 08:00:00 GMT", "Cache-Control": "no-cache"}
    if path == "/doc/main.js":
        return 200, js_body(STATE["main"]), "application/javascript", {
            "ETag": '"js-%d"' % STATE["main"], "Cache-Control": "no-cache"}
    if path == "/doc/style.css":
        return 200, CSS, "text/css", {"Cache-Control": "no-cache"}
    if path == "/doc/other.js":
        return 200, js_body(777, 40 * 1024), "application/javascript", {"ETag": '"other-1"'}
    if path == "/api/status.json":
        return 200, json.dumps({"ok": True, "ver": STATE["status"]}).encode(), "application/json", {
            "ETag": '"st-%d"' % STATE["status"], "Cache-Control": "no-cache"}
    if path == "/img/logo.png":
        return 200, PNG, "image/png", {"ETag": '"png-1"'}
    if path == "/big.bin":
        return 200, BIN, "application/octet-stream", {"ETag": '"bin-1"'}
    if path == "/page":
        return 200, PAGE, "text/html; charset=utf-8", {"ETag": '"page-1"'}
    if path == "/dyn.js":
        if query != "v=9":
            return 404, b"", "text/plain", {}
        return 200, b"var v=9;" + js_body(9, 2000), "application/javascript", {"ETag": '"dyn-9"'}
    if path == "/head":
        return 200, b"h" * 100, "text/plain", {}
    if path == "/slow":
        time.sleep(1.0)
        return 200, b"slow", "text/plain", {}
    return None


class Cam(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, fmt, *args):
        pass

    def date_time_string(self, timestamp=None):
        return "Thu, 03 Dec 2026 08:00:00 GMT"      # 固定 Date: 便于逐字节比对

    def do_GET(self):
        self.route("GET")

    def do_HEAD(self):
        self.route("HEAD")

    def do_POST(self):
        self.route("POST")

    def route(self, method):
        try:
            self._route(method)
        except (ConnectionResetError, BrokenPipeError, ConnectionAbortedError):
            self.close_connection = True

    def _route(self, method):
        n = int(self.headers.get("Content-Length") or 0)
        body_in = self.rfile.read(n) if n > 0 else b""
        path, _, query = self.path.partition("?")
        with LOCK:
            COUNTS[(method, path, query)] = COUNTS.get((method, path, query), 0) + 1
            SEEN.append((method, self.path, {k.lower(): v for k, v in self.headers.items()}))
        if path == "/chunked" and method == "GET":
            self.send_response(200)
            self.send_header("Content-Type", "text/plain")
            self.send_header("Transfer-Encoding", "chunked")
            self.end_headers()
            for part in (b"chunk-one;", b"chunk-two;", b"chunk-three;"):
                self.wfile.write(("%x\r\n" % len(part)).encode() + part + b"\r\n")
            self.wfile.write(b"0\r\n\r\n")
            return
        if path == "/nolen":
            self.send_response(200)
            self.send_header("Content-Type", "text/plain")
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.write(NOLEN_BODY)
            self.close_connection = True
            return
        if path == "/post":
            self.send_response(200)
            self.send_header("Content-Type", "application/octet-stream")
            self.send_header("Content-Length", str(len(body_in)))
            self.end_headers()
            if method != "HEAD":
                self.wfile.write(body_in)
            return
        item = route(path, query, method)
        if item is None:
            self.send_response(404)
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        status, body, ctype, extra = item
        etag = extra.get("ETag")
        inm = self.headers.get("If-None-Match")
        if (status == 200) and etag and inm and (etag in inm):
            with LOCK:
                COUNTS[("304", path, query)] = COUNTS.get(("304", path, query), 0) + 1
            self.send_response(304)
            for k, v in extra.items():
                self.send_header(k, v)
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        self.send_response(status)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        for k, v in extra.items():
            self.send_header(k, v)
        self.end_headers()
        if method != "HEAD":
            self.wfile.write(body)


class Echo(socketserver.BaseRequestHandler):
    """通道 0: 连上先说话, 之后原样回显(模拟插件私有协议)"""

    def handle(self):
        self.request.sendall(b"HELLO\n")
        while True:
            data = self.request.recv(4096)
            if not data:
                break
            self.request.sendall(data)


class EchoServer(socketserver.ThreadingTCPServer):
    allow_reuse_address = True
    daemon_threads = True


# ---------------- 子进程与端口 ----------------
class Proc:
    def __init__(self, args):
        env = dict(os.environ)
        env["PYTHONIOENCODING"] = "utf-8"
        env["PYTHONUNBUFFERED"] = "1"
        self.p = subprocess.Popen([PY, "-u"] + args, cwd=TUN, stdout=subprocess.PIPE,
                                  stderr=subprocess.STDOUT, env=env)
        self.lines = []
        self.lock = threading.Lock()
        # 必须有这个读线程: 子进程 stdout 接的是管道, 没人读的话日志写满管道缓冲后 print() 会一直阻塞,
        # 子进程(服务器)的事件循环就整个卡死了
        threading.Thread(target=self._reader, daemon=True).start()

    def _reader(self):
        for raw in self.p.stdout:
            line = raw.decode("utf-8", "replace").rstrip()
            with self.lock:
                self.lines.append(line)

    def text(self):
        with self.lock:
            return "\n".join(self.lines)

    def count(self, s):
        with self.lock:
            return sum(1 for line in self.lines if s in line)

    def last_with(self, s):
        with self.lock:
            hits = [line for line in self.lines if s in line]
        return hits[-1] if hits else ""

    def stop(self):
        try:
            self.p.kill()
        except Exception:
            pass
        self.p.wait()


def port_open(port):
    try:
        s = socket.create_connection(("127.0.0.1", port), timeout=0.5)
        s.close()
        return True
    except OSError:
        return False


def wait_for(fn, timeout, what):
    end = time.time() + timeout
    while time.time() < end:
        try:
            if fn():
                return
        except Exception:
            pass
        time.sleep(0.1)
    raise AssertionError("等待超时: " + what)


def count_of(method, path, query=""):
    with LOCK:
        return COUNTS.get((method, path, query), 0)


def last_seen(path):
    with LOCK:
        for m, p, h in reversed(SEEN):
            if p == path:
                return h
    return {}


# ---------------- HTTP 客户端(原始 socket) ----------------
def rq(method, path, extra="", body=None, keep=True):
    head = "%s %s HTTP/1.1\r\nHost: 127.0.0.1\r\nUser-Agent: e2e\r\n%s" % (method, path, extra)
    head += "Connection: keep-alive\r\n" if keep else "Connection: close\r\n"
    if body is not None:
        head += "Content-Length: %d\r\n" % len(body)
    return head.encode("ascii") + b"\r\n" + (body or b"")


def _read_to(s, buf, want):
    while len(buf) < want:
        data = s.recv(65536)
        if not data:
            raise EOFError("连接提前关闭: %d/%d 字节" % (len(buf), want))
        buf += data
    return buf


def read_response(s, buf, no_body=False):
    """返回 (状态码, 头(小写), 正文, 剩余字节)"""
    while b"\r\n\r\n" not in buf:
        data = s.recv(65536)
        if not data:
            raise EOFError("没收到响应头, 已收到 %r" % buf[:200])
        buf += data
    head, buf = buf.split(b"\r\n\r\n", 1)
    lines = head.split(b"\r\n")
    status = int(lines[0].split()[1])
    hd = {}
    for line in lines[1:]:
        k, _, v = line.partition(b":")
        hd[k.decode("latin-1").strip().lower()] = v.decode("latin-1").strip()
    if no_body or (100 <= status < 200) or status in (204, 304):
        return status, hd, b"", buf
    if "chunked" in hd.get("transfer-encoding", "").lower():
        while b"\r\n0\r\n\r\n" not in buf:
            data = s.recv(65536)
            if not data:
                raise EOFError("分块响应没结束")
            buf += data
        raw, buf = buf.split(b"\r\n0\r\n\r\n", 1)
        return status, hd, dechunk(raw), buf
    cl = int(hd["content-length"])
    buf = _read_to(s, buf, cl)
    return status, hd, buf[:cl], buf[cl:]


def dechunk(raw):
    out = bytearray()
    while raw:
        i = raw.index(b"\r\n")
        size = int(raw[:i].split(b";")[0], 16)
        if size == 0:
            break
        out += raw[i + 2:i + 2 + size]
        raw = raw[i + 2 + size + 2:]
    return bytes(out)


class Session:
    """一条浏览器长连接"""

    def __init__(self, port=HELPER, timeout=60):
        self.s = socket.create_connection(("127.0.0.1", port), timeout=timeout)
        self.buf = b""

    def req(self, raw, no_body=False, to_eof=False):
        self.s.sendall(raw)
        if to_eof:                       # 没有长度的响应: 头之后一直读到对端关闭
            while b"\r\n\r\n" not in self.buf:
                data = self.s.recv(65536)
                if not data:
                    raise EOFError("没收到响应头")
                self.buf += data
            head, self.buf = self.buf.split(b"\r\n\r\n", 1)
            status = int(head.split(b"\r\n")[0].split()[1])
            body = self.eof(10.0)          # eof() 返回的已包含头之后先到的那部分
            self.buf = b""
            return status, {}, body
        st, hd, body, self.buf = read_response(self.s, self.buf, no_body)
        return st, hd, body

    def eof(self, timeout=5.0):
        """读到对端关闭为止, 返回剩余字节"""
        self.s.settimeout(timeout)
        try:
            while True:
                data = self.s.recv(65536)
                if not data:
                    break
                self.buf += data
        except socket.timeout:
            pass
        return self.buf

    def close(self):
        try:
            self.s.close()
        except Exception:
            pass


def direct(raw):
    """直接问假摄像机, 读到关闭(请求需带 Connection: close)"""
    s = socket.create_connection(("127.0.0.1", CAM_PORT), timeout=60)
    s.sendall(raw)
    out = bytearray()
    while True:
        data = s.recv(65536)
        if not data:
            break
        out += data
    s.close()
    return bytes(out)


def tunnel(raw, devid="0B2CC1", target=1, port=S_RAW, timeout=90):
    """自己握手的 raw 口客户端(不经助手), 读到关闭"""
    s = socket.create_connection(("127.0.0.1", port), timeout=timeout)
    s.sendall(devid.encode() + bytes([target]))
    s.sendall(raw)
    out = bytearray()
    try:
        while True:
            data = s.recv(65536)
            if not data:
                break
            out += data
    except socket.timeout:
        pass
    s.close()
    return bytes(out)


# ---------------- 助手 ----------------
def start_proxy(devid="0B2CC1", target=1, sport=S_RAW):
    p = gui.ProxyServer(lambda m: LOGS.append(m), CACHE)
    p.start("127.0.0.1", HELPER, "127.0.0.1", sport, devid, target)
    wait_for(lambda: port_open(HELPER), 10, "助手监听 %d" % HELPER)
    return p


def stop_proxy(p):
    p.stop()
    wait_for(lambda: not port_open(HELPER), 10, "助手释放端口")


def helper_get(path, extra="", keep=True):
    s = Session()
    try:
        st, hd, body = s.req(rq("GET", path, extra, keep=keep))
        return st, hd, body
    finally:
        s.close()


# ---------------- 断言 ----------------
RESULTS = []


def check(cond, msg):
    RESULTS.append((bool(cond), msg))
    print("  [%s] %s" % ("通过" if cond else "失败", msg), flush=True)


def sha(b):
    return hashlib.sha256(b).hexdigest()[:16]


def main():
    global OLD_SERVER
    ap = argparse.ArgumentParser(description="4G 隧道端到端自测(假摄像机 + 服务器 + 模拟设备 + PC 助手)")
    ap.add_argument("--old-server", default="", help="旧版 tunnel_server.py 的路径; 指定后额外验证'新固件 + 旧服务器'")
    ap.add_argument("--stress", type=int, default=50, help="收尾压力轮数(默认 50, 0 = 不做)")
    args = ap.parse_args()
    OLD_SERVER = args.old_server
    if OLD_SERVER and not os.path.isfile(OLD_SERVER):
        print("--old-server 指定的文件不存在: %s" % OLD_SERVER)
        return 2

    busy = [p for p in (CAM_PORT, ECHO_PORT, S_TUNNEL, S_RAW, O_TUNNEL, O_RAW, HELPER) if port_open(p)]
    if busy:
        print("端口被占用, 先关掉占用它们的程序再跑: %s" % busy)
        return 2
    os.makedirs(CACHE, exist_ok=True)
    print("自测对象: %s\n临时目录: %s" % (TUN, WORK), flush=True)
    httpd = http.server.ThreadingHTTPServer(("127.0.0.1", CAM_PORT), Cam)
    httpd.daemon_threads = True
    threading.Thread(target=httpd.serve_forever, daemon=True).start()
    echo = EchoServer(("127.0.0.1", ECHO_PORT), Echo)
    threading.Thread(target=echo.serve_forever, daemon=True).start()

    srv = Proc([os.path.join(TUN, "tunnel_server.py"), "--tunnel-port", str(S_TUNNEL),
                "--raw-port", str(S_RAW), "--token", TOKEN])
    old_srv = mock = proxy = None
    try:
        wait_for(lambda: port_open(S_RAW), 20, "服务器 raw 口")
        check(srv.count("tx compression (device -> server): ON") == 1, "服务器 V2.1 启动, 压缩开关为 ON")

        def start_mock(port, device="0B2CC1", extra=(), proc=None, marker="authenticated"):
            nonlocal mock
            if mock is not None:
                mock.stop()
            mock = Proc([os.path.join(TUN, "tunnel_mock_device.py"), "--port", str(port), "--token", TOKEN,
                         "--device", device, "--target", "1=127.0.0.1:%d" % CAM_PORT,
                         "--target", "0=127.0.0.1:%d" % ECHO_PORT] + list(extra))
            proc = proc or srv
            before = proc.count(marker)
            wait_for(lambda: proc.count(marker) > before, 25, "设备 %s 上线" % device)
            time.sleep(0.3)
            return before

        # ================= T10a: 压缩路径逐字节一致 =================
        print("\n== T10a 新固件(压缩) + 新服务器: 透传逐字节一致", flush=True)
        start_mock(S_TUNNEL, extra=["--compress", "1"])
        check(srv.count("caps 'Z1' -> 'Z1'") >= 1, "服务器答复 CAPS_ACK Z1(协商成功)")
        for path in ("/doc/main.js", "/big.bin", "/api/status.json?t=1", "/img/logo.png", "/"):
            want = direct(rq("GET", path, keep=False))
            got = tunnel(rq("GET", path, keep=False))
            check(got == want, "%s 隧道原文 == 直连 (%d 字节, sha %s)" % (path, len(want), sha(want)))
        n_stats = mock.count("stats:")
        wait_for(lambda: mock.count("stats:") > n_stats, 15, "mock 统计行")
        line = mock.last_with("stats:")
        print("       " + line)
        import re
        m = re.search(r"raw (\d+) B, on wire (\d+) B \([\d.]+%\), zframes=(\d+)", line)
        check(m and int(m.group(1)) > 500000 and int(m.group(3)) > 50 and 0 < int(m.group(2)) < int(m.group(1)) * 0.9,
              "线上字节数明显少于原始字节数(压缩生效): %s" % (line.split("stats:")[-1].strip(),))

        # ================= 助手: 缓存与透传 =================
        print("\n== T1 助手首次加载: 各种响应类型都正确", flush=True)
        proxy = start_proxy()
        for path in ("/doc/main.js", "/doc/index.html", "/doc/style.css", "/api/status.json?t=1",
                     "/img/logo.png", "/big.bin", "/page", "/dyn.js?v=9", "/head"):
            want = direct(rq("GET", path, keep=False))
            st, hd, body = helper_get(path)
            wbody = want.split(b"\r\n\r\n", 1)[1]
            check(st == 200 and body == wbody, "GET %s -> %d, 正文 %d 字节一致" % (path, st, len(body)))
        st, hd, body = helper_get("/", keep=False)
        check(st == 302 and hd.get("location") == "/doc/index.html", "GET / -> 302 跳转保留")
        st, hd, body = helper_get("/nope")
        check(st == 404 and body == b"", "GET /nope -> 404")

        # POST(带 Expect: 100-continue 与 5KB 请求体)
        payload = bytes(random.Random(3).randbytes(5000))
        s = Session()
        st, hd, body = s.req(rq("POST", "/post", "Expect: 100-continue\r\nContent-Type: application/octet-stream\r\n",
                                body=payload))
        check(st == 200 and body == payload, "POST 5KB 请求体 + Expect 原样到达并回显")
        check("expect" not in last_seen("/post"), "助手上路前去掉了 Expect(避免等 100 Continue 卡住)")
        # HEAD
        st, hd, body = s.req(rq("HEAD", "/head"), no_body=True)
        check(st == 200 and body == b"" and hd.get("content-length") == "100", "HEAD 只有头没有正文")
        # 分块响应: 透传, 之后同一连接继续可用
        st, hd, body = s.req(rq("GET", "/chunked"))
        check(st == 200 and body == CHUNKED_BODY, "分块响应正文正确拼出")
        st2, hd2, body2 = s.req(rq("GET", "/head"))
        check(st2 == 200 and body2 == b"h" * 100, "分块响应后同一连接还能继续请求(裸透传)")
        s.close()

        # 没有长度的响应: 读到关闭
        s = Session()
        st, hd, body = s.req(rq("GET", "/nolen"), to_eof=True)
        check(st == 200 and body == NOLEN_BODY, "无 Content-Length 响应读到关闭, 正文正确")
        s.close()

        # ================= T2: 缓存命中 / 条件请求 =================
        print("\n== T2 第二次访问: 静态资源本地直出, 其它走条件请求", flush=True)
        c0 = count_of("GET", "/doc/main.js")
        st, hd, body = helper_get("/doc/main.js")
        check(body == JS and hd.get("content-length") == str(len(JS)), "main.js 第二次内容正确")
        check(count_of("GET", "/doc/main.js") == c0, "main.js 没有回源(摄像机请求数不变)")
        check("no-store" in hd.get("cache-control", ""), "缓存响应带 Cache-Control: no-store(浏览器不自己存)")
        check("etag" not in hd and "last-modified" not in hd, "缓存响应不带 ETag/Last-Modified")
        check(proxy.st["hits"] >= 1, "助手统计到命中")

        c0 = count_of("GET", "/doc/style.css")
        helper_get("/doc/style.css")
        helper_get("/doc/style.css")
        check(count_of("GET", "/doc/style.css") == c0, "style.css 没有验证器也按扩展名缓存 24 小时(两次都不回源)")

        c304 = count_of("304", "/api/status.json", "t=1")
        st, hd, body = helper_get("/api/status.json?t=1")
        check(body == b'{"ok": true, "ver": 1}'
              and count_of("304", "/api/status.json", "t=1") == c304 + 1, "status.json 带查询串: 条件请求得到 304, 用缓存正文")
        check('"st-1"' in last_seen("/api/status.json?t=1").get("if-none-match", ""), "助手发出的条件请求带 If-None-Match")

        c0 = count_of("GET", "/head")
        helper_get("/head")
        check(count_of("GET", "/head") == c0 + 1, "无扩展名无验证器: 不缓存")

        # ================= T3: 长连接逐请求 =================
        print("\n== T3 同一条长连接上连发多个请求", flush=True)
        s = Session()
        c_main = count_of("GET", "/doc/main.js")
        c304 = count_of("304", "/doc/index.html")
        st, _, body = s.req(rq("GET", "/doc/main.js"))
        check(body == JS and count_of("GET", "/doc/main.js") == c_main, "  1 main.js 命中缓存(不回源)")
        st, _, body = s.req(rq("GET", "/doc/index.html"))
        check(body == HTML and count_of("304", "/doc/index.html") == c304 + 1, "  2 index.html 条件请求 304, 正文来自缓存")
        st, _, body = s.req(rq("GET", "/doc/style.css"))
        check(body == CSS, "  3 style.css 正文正确")
        st, _, body = s.req(rq("POST", "/post", body=b"x" * 3000))
        check(body == b"x" * 3000, "  4 POST 回源")
        st, _, body = s.req(rq("GET", "/img/logo.png"))
        check(body == PNG, "  5 logo.png 条件请求后正文正确")
        st, _, body = s.req(rq("GET", "/big.bin"))
        check(body == BIN, "  6 big.bin(不可压缩大文件)正文正确")
        st, _, body = s.req(rq("HEAD", "/doc/main.js"), no_body=True)
        check(body == b"" and count_of("GET", "/doc/main.js") == c_main, "  7 HEAD 命中缓存的 main.js(不回源)")
        st, _, body = s.req(rq("GET", "/doc/main.js", "Range: bytes=0-9\r\n"))
        check(count_of("GET", "/doc/main.js") == c_main + 1, "  8 带 Range 的请求绕过缓存回源")
        s.close()

        # ================= T4/T5: 内容变化 =================
        print("\n== T4/T5 内容变了必须能拿到新的", flush=True)
        STATE["status"] = 2
        st, hd, body = helper_get("/api/status.json?t=1")
        check(body == b'{"ok": true, "ver": 2}', "status.json 内容变化: 条件请求拿到 200 新内容")
        STATE["status"] = 1
        helper_get("/api/status.json?t=1")            # 换回 v1, 缓存同步更新
        STATE["main"] = 2
        st, hd, body = helper_get("/doc/main.js")
        check(body == JS, "main.js 仍在新鲜期内: 不回源, 仍是旧内容(设计如此, 24 小时)")
        st, hd, body = helper_get("/doc/main.js", "Cache-Control: no-cache\r\nPragma: no-cache\r\n")
        check(body == js_body(2), "Ctrl+F5(请求带 no-cache): 绕过缓存拿到新内容")
        st, hd, body = helper_get("/doc/main.js")
        check(body == js_body(2), "强制刷新后缓存已覆盖为新内容")
        STATE["main"] = 1
        helper_get("/doc/main.js", "Cache-Control: no-cache\r\n")
        st, hd, body = helper_get("/dyn.js?v=9")
        st2, hd2, body2 = helper_get("/dyn.js?v=9")
        check(body2 == b"var v=9;" + js_body(9, 2000), "带查询串的 js 不按新鲜期直出(每次确认), 内容正确")

        # ================= T6: 持久化 =================
        print("\n== T6 重开程序后缓存还在", flush=True)
        c0 = count_of("GET", "/doc/main.js")
        stop_proxy(proxy)
        proxy = start_proxy()
        st, hd, body = helper_get("/doc/main.js")
        check(body == JS and count_of("GET", "/doc/main.js") == c0, "新进程从磁盘加载缓存, 直接命中")
        check(len(os.listdir(CACHE)) > 0, "缓存目录有 %d 个文件" % len(os.listdir(CACHE)))

        # ================= T7: 过期后重新确认 =================
        print("\n== T7 新鲜期过后改为条件请求", flush=True)
        stop_proxy(proxy)
        gui.STATIC_TTL = 0.4
        proxy = start_proxy()
        helper_get("/doc/other.js")
        c0, c304 = count_of("GET", "/doc/other.js"), count_of("304", "/doc/other.js")
        st, hd, body = helper_get("/doc/other.js")
        check(count_of("GET", "/doc/other.js") == c0, "新鲜期内不回源")
        time.sleep(0.6)
        st, hd, body = helper_get("/doc/other.js")
        check(body == js_body(777, 40 * 1024) and count_of("304", "/doc/other.js") == c304 + 1,
              "过期后发条件请求, 304, 仍用缓存正文")
        gui.STATIC_TTL = 24 * 3600.0

        # 清空缓存
        proxy.clear_cache()
        n, size = proxy.cache.stats()
        c0 = count_of("GET", "/doc/main.js")
        st, hd, body = helper_get("/doc/main.js")
        check(n == 0 and count_of("GET", "/doc/main.js") == c0 + 1, "清空缓存后重新回源")

        # 同一个 URL 两个连接同时首次请求(两路同时写同一个缓存条目)
        proxy.clear_cache()
        out = {}

        def par(tag):
            try:
                out[tag] = helper_get("/doc/main.js")[2]
            except Exception as exc:          # noqa: BLE001
                out[tag] = exc
        ts = [threading.Thread(target=par, args=(i,)) for i in range(2)]
        for t in ts:
            t.start()
        for t in ts:
            t.join(60)
        check(all(out.get(i) == JS for i in range(2)), "两个连接同时首次请求同一 URL: 内容都正确")
        st, hd, body = helper_get("/doc/main.js")
        check(body == JS, "并发写入后再取: 内容正确")
        tmps = [f for f in os.listdir(CACHE) if not f.endswith(".bin")]
        check(not tmps, "缓存目录没有残留的临时文件 %s" % tmps)
        stop_proxy(proxy)
        proxy.clear_cache()                   # 没在运行时也能清
        check(os.listdir(CACHE) == [], "停止状态下清空缓存: 目录已空")

        # ================= 压力: 反复建立/关闭连接 =================
        if args.stress > 0:
            print("\n== 压力: %d 轮「连接建立/关闭 + 四类请求」" % args.stress, flush=True)
            old_head, old_body = gui.UPSTREAM_HEAD_TIMEOUT, gui.BODY_TIMEOUT
            gui.UPSTREAM_HEAD_TIMEOUT, gui.BODY_TIMEOUT = 3.0, 3.0    # 真卡住时 3 秒就暴露, 不用等 25 秒
            proxy = start_proxy()
            sfail = []
            t_max = 0.0
            try:
                for i in range(args.stress):
                    t0 = time.perf_counter()
                    try:
                        s = Session()
                        st, hd, body = s.req(rq("GET", "/chunked"))
                        if body != CHUNKED_BODY:
                            sfail.append((i, "chunked", st, body[:60]))
                        st2, hd2, body2 = s.req(rq("GET", "/head"))
                        if body2 != b"h" * 100:
                            sfail.append((i, "head-after-chunked", st2, body2[:60]))
                        s.close()
                        s = Session()
                        st, hd, body = s.req(rq("GET", "/nolen"), to_eof=True)
                        if not (st == 200 and body == NOLEN_BODY):
                            sfail.append((i, "nolen", st, body[:60]))
                        s.close()
                        st, hd, body = helper_get("/big.bin")
                        if body != BIN:
                            sfail.append((i, "big.bin", st, len(body)))
                        st, hd, body = helper_get("/api/status.json?t=%d" % i)
                        if body != b'{"ok": true, "ver": 1}':
                            sfail.append((i, "status", st, body[:60]))
                    except Exception as exc:           # noqa: BLE001
                        sfail.append((i, "exception", repr(exc)[:120]))
                    t_max = max(t_max, time.perf_counter() - t0)
            finally:
                gui.UPSTREAM_HEAD_TIMEOUT, gui.BODY_TIMEOUT = old_head, old_body
                stop_proxy(proxy)
            check(not sfail, "%d 轮 0 失败, 最慢一轮 %.2fs%s"
                  % (args.stress, t_max, "" if not sfail else "  失败样例: %r" % (sfail[:5],)))

        # ================= T8: 非 HTTP 协议 =================
        print("\n== T8 插件私有协议(非 HTTP)不再固定等 1.5 秒", flush=True)
        proxy = start_proxy(target=0)

        def timed_recv(s, n, what):
            s.settimeout(10.0)
            try:
                data = s.recv(n)
            except socket.timeout:
                check(False, what + ": 10 秒没收到数据")
                return b""
            return data

        s = Session()
        t0 = time.perf_counter()
        first = timed_recv(s.s, 64, "服务器先说话的协议")
        t_serve_first = time.perf_counter() - t0
        s.s.sendall(b"ping")
        echo1 = timed_recv(s.s, 64, "回显")
        s.close()
        s = Session()
        t0 = time.perf_counter()
        s.s.sendall(b"\x00\x01hello")
        data = b""
        try:
            while len(data) < 6:
                data += timed_recv(s.s, 64, "二进制首包")
        except Exception:
            pass
        t_client_first = time.perf_counter() - t0
        s.close()
        stop_proxy(proxy)
        check(first == b"HELLO\n" and echo1 == b"ping", "服务器先说话的协议: 收到首包并回显")
        check(bool(first) and t_serve_first < 3.5, "  首包等待 %.2fs(探测上限 2s + 链路)" % t_serve_first)
        check(data[:6] == b"HELLO\n" and t_client_first < 1.5, "客户端先发二进制: %.3fs 即收到回应" % t_client_first)

        # ================= T9: 设备离线 / 服务器不可达 =================
        print("\n== T9 错误提示页", flush=True)
        proxy = start_proxy(devid="ZZZZZZ")
        st, hd, body = helper_get("/", keep=False)
        stop_proxy(proxy)
        check(st == 502 and "设备没有返回任何数据".encode("utf-8") in body, "设备不在线: 502 提示页说明原因")
        proxy = start_proxy(sport=S_RAW + 7)
        st, hd, body = helper_get("/", keep=False)
        stop_proxy(proxy)
        check(st == 502 and "连不上隧道服务器".encode("utf-8") in body, "服务器连不上: 502 提示页")

        # ================= T10b: 旧固件 + 新服务器 =================
        print("\n== T10b 旧固件(不声明压缩) + 新服务器", flush=True)
        caps0 = srv.count("caps 'Z1' -> 'Z1'")
        start_mock(S_TUNNEL, extra=["--compress", "0"])
        check(srv.count("caps 'Z1' -> 'Z1'") == caps0, "旧固件不发 CAPS, 服务器不解压")
        want = direct(rq("GET", "/doc/main.js", keep=False))
        check(tunnel(rq("GET", "/doc/main.js", keep=False)) == want, "明文透传逐字节一致")
        check(mock.count("compression ON") == 0, "mock 侧压缩保持关闭")

        # ================= 限时对比: 模拟 4G 上行 600kbps =================
        print("\n== 限时对比: 上行 600kbps 下取 300KB 的 main.js", flush=True)
        want = direct(rq("GET", "/doc/main.js", keep=False))
        import re

        def timed_fetch():
            """取一次 main.js, 返回 (是否逐字节一致, 用时, 摄像机原始字节, 线上字节)"""
            st0 = mock.count("stats:")
            t0 = time.perf_counter()
            got = tunnel(rq("GET", "/doc/main.js", keep=False))
            dt = time.perf_counter() - t0
            wait_for(lambda: mock.count("stats:") > st0, 15, "mock 统计行")
            m = re.search(r"cam->PC raw (\d+) B, on wire (\d+) B", mock.last_with("stats:"))
            return got == want, dt, int(m.group(1)), int(m.group(2))

        start_mock(S_TUNNEL, extra=["--compress", "0", "--up-kbps", "600"])
        ok_p, t_plain, raw_p, wire_p = timed_fetch()
        check(ok_p, "明文: 逐字节一致")
        start_mock(S_TUNNEL, extra=["--compress", "1", "--up-kbps", "600"])
        ok_c, t_comp, raw_c, wire_c = timed_fetch()
        check(ok_c, "压缩: 逐字节一致")
        print("       明文: 线上 %d KB, 用时 %.2fs  ->  压缩: 线上 %d KB, 用时 %.2fs  (线上字节数为原来的 %.0f%%, 快 %.1f 倍)"
              % (wire_p // 1024, t_plain, wire_c // 1024, t_comp, 100.0 * wire_c / max(wire_p, 1),
                 t_plain / max(t_comp, 0.001)))
        check(wire_c < wire_p * 0.5 and t_comp < t_plain * 0.7, "压缩后线上字节数和用时都明显下降")

        # ================= T11: 校验失败自动降级 =================
        print("\n== T11 压缩帧校验出错: 服务器自动让该设备退回明文", flush=True)
        start_mock(S_TUNNEL, device="0B2CC2", extra=["--compress", "1", "--corrupt-every", "3"])
        ok = False
        for i in range(10):
            got = tunnel(rq("GET", "/doc/main.js", keep=False), devid="0B2CC2", timeout=30)
            if got == want:
                ok = True
                print("       第 %d 次尝试拿到完整正确的内容" % (i + 1))
                break
            time.sleep(4.0)
        check(ok, "出错 3 次后设备退回明文, 之后数据完整正确")
        check(srv.count("compression OFF for this device until server restart") >= 1, "服务器日志记录了降级")
        check(mock.count("caps ack b'Z0'") >= 1, "设备重连后收到 CAPS_ACK Z0")

        # ================= T12: 新固件 + 旧服务器(可选) =================
        if not OLD_SERVER:
            print("\n== T12 新固件 + 旧服务器: 未指定 --old-server, 跳过", flush=True)
        else:
            print("\n== T12 新固件(声明压缩) + 旧服务器: %s" % OLD_SERVER, flush=True)
            old_srv = Proc([OLD_SERVER, "--tunnel-port", str(O_TUNNEL), "--raw-port", str(O_RAW), "--token", TOKEN])
            wait_for(lambda: port_open(O_RAW), 20, "旧服务器 raw 口")
            start_mock(O_TUNNEL, extra=["--compress", "1"], proc=old_srv)
            time.sleep(0.5)
            disc0 = old_srv.count("disconnected")
            got = tunnel(rq("GET", "/doc/main.js", keep=False), port=O_RAW)
            check(got == want, "旧服务器忽略 CAPS, 明文透传逐字节一致")
            check(mock.count("caps ack") == 0, "旧服务器不回 CAPS_ACK, 设备保持明文")
            time.sleep(1.0)
            check(old_srv.count("disconnected") == disc0, "旧服务器没有因为未知帧断开设备")
            old_srv.stop()

        # ================= T13: 新服务器 --no-compress =================
        print("\n== T13 新服务器带 --no-compress(全局关闭)", flush=True)
        srv.stop()
        wait_for(lambda: not port_open(S_RAW), 10, "旧的新服务器实例退出")
        srv = Proc([os.path.join(TUN, "tunnel_server.py"), "--tunnel-port", str(S_TUNNEL),
                    "--raw-port", str(S_RAW), "--token", TOKEN, "--no-compress"])
        wait_for(lambda: port_open(S_RAW), 20, "服务器 raw 口")
        check(srv.count("tx compression (device -> server): OFF") == 1, "服务器启动日志显示压缩关闭")
        start_mock(S_TUNNEL, extra=["--compress", "1"])
        check(mock.count("caps ack b'Z0'") >= 1, "设备收到 Z0")
        check(tunnel(rq("GET", "/doc/main.js", keep=False)) == want, "明文透传逐字节一致")
    finally:
        if mock is not None:
            mock.stop()
        srv.stop()
        if old_srv is not None:
            old_srv.stop()
        if proxy is not None:
            proxy.stop()
        httpd.shutdown()
        echo.shutdown()

    bad = [m for ok, m in RESULTS if not ok]
    print("\n==== 端到端自测: %d 项, 失败 %d 项 ====" % (len(RESULTS), len(bad)), flush=True)
    for m in bad:
        print("  失败: " + m)
    if bad and LOGS:
        print("\n---- 助手日志(最后 60 行, 排查用) ----")
        for line in LOGS[-60:]:
            print("  " + line)
    shutil.rmtree(WORK, ignore_errors=True)        # 缓存等临时文件不留
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
