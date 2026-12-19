#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
摄像机原生预览助手（图形界面版）—— 纯净 B 方案 + 传输提速

双击打开, 只填两样: 设备ID(6位)、通道, 点"开始预览"即自动打开浏览器。
不需要命令行参数, 不需要单独拷 _internal 目录(打包为单文件 exe)。

【为什么慢、怎么提速】(V1.5)
    网页的 js/css/图片要全部经设备 4G 上行传过来, 现场上行只有 60~80KB/s, 几 MB 的页面要传好几分钟。
    助手在 PC 上做两件事:
      1) 持久缓存: 首次下载过的 js/css/字体存到磁盘(%LOCALAPPDATA%\\camproxy\\cache), 24 小时内再打开直接从
         磁盘出, 一个字节都不走 4G; 有 ETag/Last-Modified 的其它资源每次只发一个很小的条件请求, 摄像机回 304
         就不用重传正文。重开程序、重启电脑缓存都在(点"清空缓存"可手动清)。
      2) 长连接逐请求处理: 浏览器的一条 HTTP 长连接上会连发几十个请求, 以前只有第一个请求会走缓存逻辑,
         后面的全部原样过 4G; 现在每个请求都单独判断命中/回源。
    首次打开仍然要受 4G 上行限制(固件 V3.82 + 服务器 V2.1 的隧道压缩大约能快 3 倍), 第二次起是秒开。

【缓存规则】
      .js/.mjs/.css/.map/.woff/.woff2/.ttf/.eot/.otf 且 URL 不带查询串: 新鲜 24 小时, 期内直接用, 不问摄像机。
      其它资源(含 .json/.html/图片/无扩展名接口): 只有摄像机给了 ETag 或 Last-Modified 才缓存, 且每次都
      先条件请求。POST/带请求体/Range/升级(WebSocket)/分块传输/摄像机要求 no-store 或 private/带 Set-Cookie
      的响应一律不缓存、原样透传。浏览器按 Ctrl+F5(请求带 no-cache)时绕过缓存重新取并覆盖。
      摄像机升级固件后若页面资源对不上: 点"清空缓存"再刷新。

【修改记录】
    版本号   日期          作者     说明
    V1.0    2026-12-04   zb/zh    新增: tkinter 图形界面, 设备ID/通道选择, 一键启动并打开浏览器;
                                 配置保存到 %LOCALAPPDATA%\\camproxy\\config.json
    V1.1    2026-12-04   zb/zh    上游零数据返回时给浏览器回 502 提示页(不再空白 ERR_EMPTY_RESPONSE),
                                 并在日志中写明设备离线/ID不符/通道错误; 设备ID说明改为 6 位
    V1.2    2026-12-04   zb/zh    PC 端静态资源缓存(html/js/css/json/图片/字体, TTL 5 分钟),
                                 固件强制 Connection: close 导致每个资源都重建到摄像机的连接, 缓存后第二次起本地直出;
                                 修复双向转发 gather 互相等待; 响应头 25s 不来则主动断开
    V1.3    2026-12-04   zb/zh    修复点"停止"后端口未释放; _run 改用局部 loop 变量
    V1.4    2026-12-04   zb/zh    打开浏览器改用根路径 "/"; 上游返回 >=400 时在日志里打印状态码
    V1.5    2026-12-05   zb/zh    传输提速: 缓存改为磁盘持久缓存 + 新鲜度/条件请求(304)规则, 状态栏实时显示
                                 下行速率/累计流量/缓存命中; 新增"清空缓存"按钮; 浏览器一条长连接上的每个
                                 请求都走缓存判断(原来只有第一个); 非 HTTP 首包 2 秒内判出并立即透传
                                 (原来固定等 1.5 秒, 插件私有协议每个连接都慢一拍); 上游空闲 20 秒自动释放,
                                 不占设备的 6 路并发名额
"""

import asyncio
import hashlib
import itertools
import json
import os
import sys
import threading
import time
import webbrowser

try:
    import tkinter as tk
    from tkinter import ttk, messagebox
except ImportError:                # 没有桌面的精简环境: 仍可作为模块导入, 只用 ProxyServer(自测脚本需要)
    tk = None

BUFSIZE = 16384
HANDSHAKE_LEN = 7
DEFAULT_SERVER = "47.95.22.96"
DEFAULT_SERVER_PORT = 9090
DEFAULT_LOCAL_PORT = 9090
CFG_DIR = os.path.join(os.environ.get("LOCALAPPDATA", os.path.expanduser("~")), "camproxy")
CFG_FILE = os.path.join(CFG_DIR, "config.json")
CACHE_DIR = os.path.join(CFG_DIR, "cache")

CHANNELS = ["本机web", "摄像机1", "摄像机2", "摄像机3", "摄像机4", "摄像机5", "摄像机6"]

# ---------- 超时 ----------
SNIFF_TIMEOUT = 2.0               # 新连接等第一个字节: 超时视为"服务器先说话"的裸协议, 直接透传
REQ_HEAD_TIMEOUT = 10.0           # 请求头收到一半的等待上限
KEEPALIVE_IDLE = 120.0            # 长连接上等下一个请求的空闲上限
UPSTREAM_HEAD_TIMEOUT = 25.0      # 等摄像机响应头
BODY_TIMEOUT = 60.0               # 正文中相邻两块数据之间的等待上限
UPSTREAM_IDLE = 20.0              # 上游(设备 raw 流)空闲这么久就先关掉, 下次要回源再开

# ---------- 缓存策略 ----------
HEAD_MAX = 32768
CACHE_ITEM_MAX = 16 * 1024 * 1024
CACHE_TOTAL_MAX = 256 * 1024 * 1024
CACHE_MAX_AGE = 30 * 24 * 3600.0
STATIC_TTL = 24 * 3600.0          # 代码类资源新鲜期
STATIC_EXT = (".js", ".mjs", ".css", ".map", ".woff", ".woff2", ".ttf", ".eot", ".otf")
# 回放缓存时不带给浏览器的头: 长度/连接管理类、以及会让浏览器自己也缓存或发条件请求的那些
DROP_HEADERS = ("connection", "keep-alive", "transfer-encoding", "content-length", "cache-control",
                "expires", "etag", "last-modified", "set-cookie", "date", "age", "vary", "pragma",
                "accept-ranges", "content-range")

HTTP_METHODS = (b"GET", b"HEAD", b"POST", b"PUT", b"DELETE", b"OPTIONS", b"PATCH",
                b"PROPFIND", b"PROPPATCH", b"MKCOL", b"COPY", b"MOVE", b"LOCK", b"UNLOCK",
                b"REPORT", b"CONNECT", b"TRACE", b"LINK", b"UNLINK")
CONDITIONAL_REQ = ("if-none-match", "if-modified-since", "if-range", "if-unmodified-since")


class UpstreamClosed(Exception):
    """上游在响应中途断开"""


class UpstreamTimeout(Exception):
    """上游迟迟不回响应头"""


def sniff_http(buf):
    """b"": 还看不出来(None); True: 像 HTTP 请求; False: 不是 HTTP"""
    if not buf:
        return None
    for m in HTTP_METHODS:
        if buf.startswith(m + b" "):
            return True
        if len(buf) <= len(m) and m.startswith(buf):
            return None
    return False


def parse_head(head):
    """HTTP 头(含结尾空行) -> (首行, [(名字小写, 值, 原始行), ...])"""
    lines = head.split(b"\r\n")
    headers = []
    for line in lines[1:]:
        if not line:
            continue
        i = line.find(b":")
        if i <= 0:
            continue
        headers.append((line[:i].decode("latin-1").strip().lower(),
                        line[i + 1:].decode("latin-1").strip(), line))
    return lines[0], headers


def hget(headers, name):
    for n, v, _ in headers:
        if n == name:
            return v
    return None


def strip_header(head, name):
    """从原始头字节里删掉名为 name 的行"""
    lines = head.split(b"\r\n")
    out = [lines[0]] + [l for l in lines[1:]
                        if l.split(b":", 1)[0].decode("latin-1").strip().lower() != name]
    return b"\r\n".join(out)


async def read_head(reader, buf, idle_timeout, mid_timeout, limit=HEAD_MAX):
    """读到 \\r\\n\\r\\n 为止, 返回 (头, 多读出的字节)。空闲超时或对端关闭且没收到半截头: (None, buf);
    头太长抛 ValueError; 头收到一半卡住抛 TimeoutError"""
    got = False
    while True:
        i = buf.find(b"\r\n\r\n")
        if i >= 0:
            return buf[:i + 4], buf[i + 4:]
        if len(buf) > limit:
            raise ValueError("http head too long")
        try:
            data = await asyncio.wait_for(reader.read(BUFSIZE),
                                          mid_timeout if (got or buf) else idle_timeout)
        except (asyncio.TimeoutError, TimeoutError):
            if not (got or buf):
                return None, buf
            raise
        if not data:
            return None, buf
        buf += data
        got = True


def cache_policy(method, url, headers, status):
    """响应能不能缓存。返回 (可缓存, 新鲜期秒数); 新鲜期为 0 表示每次都要先条件请求"""
    if (status != 200) or (method != "GET"):
        return False, 0.0
    names = set(n for n, _, _ in headers)
    if ("set-cookie" in names) or ("content-encoding" in names):
        return False, 0.0
    cc = (hget(headers, "cache-control") or "").lower()
    if ("no-store" in cc) or ("private" in cc):
        return False, 0.0
    path = url.split("?", 1)[0].split("#", 1)[0]
    if ("?" not in url) and path.lower().endswith(STATIC_EXT):
        return True, STATIC_TTL
    if hget(headers, "etag") or hget(headers, "last-modified"):
        return True, 0.0
    return False, 0.0


def error_page(title, detail):
    """给浏览器看的 502 错误页, 代替空响应(ERR_EMPTY_RESPONSE)"""
    html = (
        "<!doctype html><html><head><meta charset='utf-8'>"
        "<title>%s</title></head>"
        "<body style='font-family:Microsoft YaHei;padding:48px;color:#333'>"
        "<h2 style='color:#d93025'>%s</h2>"
        "<p style='font-size:15px'>%s</p>"
        "<p style='color:#666;font-size:13px;line-height:1.8'>"
        "排查顺序:<br>"
        "1. 设备是否已上线(服务器应打印 device XXX authenticated);<br>"
        "2. 设备ID 是否为平台上的 6 位编号;<br>"
        "3. 通道是否选对(摄像机1~6);<br>"
        "4. 设备到目标摄像机是否可达(网页能否打开摄像机)。"
        "</p></body></html>" % (title, title, detail)
    ).encode("utf-8")
    head = ("HTTP/1.1 502 Bad Gateway\r\n"
            "Content-Type: text/html; charset=utf-8\r\n"
            "Content-Length: %d\r\n"
            "Cache-Control: no-store\r\n"
            "Connection: close\r\n\r\n" % len(html)).encode("ascii")
    return head + html


def fs_retry(fn, tries=12, delay=0.02):
    """改名/删文件。Windows 上刚关闭的文件常被杀毒软件或搜索索引短暂占用, 这时改名删除会报
    "拒绝访问", 隔几十毫秒再试就好。返回 True 表示成功"""
    for i in range(tries):
        try:
            fn()
            return True
        except OSError:
            if i == tries - 1:
                return False
            time.sleep(delay)
            delay = min(delay * 1.6, 0.25)
    return False


class DiskCache:
    """静态资源的磁盘缓存: 一个条目一个文件(首行 JSON 元数据 + 正文), 索引常驻内存。
    索引只在助手的事件循环线程里改; 文件读写放到线程池里做, 不卡住其它连接"""

    def __init__(self, path, on_log):
        self.path = path
        self.on_log = on_log
        self.idx = {}                 # key -> 元数据(不含正文; 刚存入还没落盘的条目暂时把正文放在 "_body" 里)
        self.total = 0                # 占用字节数
        self._seq = itertools.count(1)         # 临时文件序号: 每次写入用不同的 .tmp, 并发写也不会互相踩
        self._wlock = threading.Lock()         # 串行化落盘与清空, 保证同一时间只有一个写入在改文件

    @staticmethod
    def key(server, devid, target, url):
        return "%s|%s|%d|%s" % (server, devid, target, url)

    @staticmethod
    def _fname(key):
        return hashlib.sha1(key.encode("utf-8")).hexdigest()[:24] + ".bin"

    @staticmethod
    def _json(meta):
        """写进文件首行的元数据(运行期的内部字段不写)"""
        clean = {k: v for k, v in meta.items() if (k[0] != "_") and (k not in ("file", "size"))}
        return json.dumps(clean, ensure_ascii=False).encode("utf-8")

    def load(self):
        """启动时扫描缓存目录: 坏文件/太久没用的直接删, 超总量按最旧优先淘汰"""
        self.idx.clear()
        self.total = 0
        try:
            os.makedirs(self.path, exist_ok=True)
            names = os.listdir(self.path)
        except OSError:
            return
        now = time.time()
        for name in names:
            p = os.path.join(self.path, name)
            try:
                if not name.endswith(".bin"):
                    raise ValueError("not a cache file")       # 没写完的 .tmp
                with open(p, "rb") as f:
                    line = f.readline(65536)
                meta = json.loads(line.decode("utf-8"))
                size = os.path.getsize(p)
                if size != len(line) + int(meta["body_len"]):
                    raise ValueError("size mismatch")
                if (now - float(meta["stored"])) > CACHE_MAX_AGE:
                    raise ValueError("too old")
                meta["file"] = name
                meta["size"] = size
                self.idx[meta["key"]] = meta
                self.total += size
            except Exception:
                fs_retry(lambda p=p: os.remove(p))
        self._evict()
        self.on_log("缓存: %d 条, %.1f MB (%s)" % (len(self.idx), self.total / 1048576.0, self.path))

    def _evict(self):
        if self.total <= CACHE_TOTAL_MAX:
            return
        for key in sorted(self.idx, key=lambda k: self.idx[k].get("stored", 0)):
            self._drop(key)
            if self.total <= CACHE_TOTAL_MAX * 0.9:
                break

    def _drop(self, key):
        meta = self.idx.pop(key, None)
        if meta is None:
            return
        self.total -= meta.get("size", 0)
        if meta.get("file"):
            fs_retry(lambda: os.remove(os.path.join(self.path, meta["file"])))

    def get(self, key):
        return self.idx.get(key)

    @staticmethod
    def is_fresh(meta):
        return (time.time() - float(meta.get("stored", 0))) < float(meta.get("ttl", 0.0))

    async def body(self, meta):
        """取正文; 文件坏了或长度不对就把这条丢掉, 返回 None"""
        pending = meta.get("_body")
        if pending is not None:
            return pending                 # 刚存入还没落盘: 直接用内存里的
        body = await asyncio.to_thread(self._read_body, meta)
        if body is None:
            self._drop(meta["key"])
        return body

    def _read_body(self, meta):
        try:
            with open(os.path.join(self.path, meta["file"]), "rb") as f:
                f.readline(65536)
                body = f.read()
            if len(body) != int(meta["body_len"]):
                return None
            return body
        except (OSError, KeyError, ValueError):
            return None

    def _write_file(self, meta, body):
        """在线程池里跑: 先写 .tmp 再改名覆盖。返回文件大小; False = 写失败; None = 已被更新的一次写入取代。
        Windows 上刚关闭的文件常被杀毒软件或搜索索引短暂占用, 这时改名会报"拒绝访问", 隔几十毫秒再试就好"""
        with self._wlock:
            if self.idx.get(meta["key"]) is not meta:
                return None                  # 等锁期间这条已被覆盖/清掉/淘汰: 不用再写
            path = os.path.join(self.path, self._fname(meta["key"]))
            tmp = "%s.%d.tmp" % (path, next(self._seq))
            try:
                os.makedirs(self.path, exist_ok=True)
                with open(tmp, "wb") as f:
                    f.write(self._json(meta) + b"\n" + body)
            except OSError as exc:
                self.on_log("缓存写入失败: %r" % (exc,))
                fs_retry(lambda: os.remove(tmp))
                return False
            if not fs_retry(lambda: os.replace(tmp, path)):
                fs_retry(lambda: os.remove(tmp))
                return False
            try:
                return os.path.getsize(path)
            except OSError:
                return len(body)

    def _install(self, meta):
        """放进索引并结算占用(只在事件循环线程里调)"""
        old = self.idx.get(meta["key"])
        if old is not None:
            self.total -= old.get("size", 0)
        size = len(meta["_body"]) + len(self._json(meta)) + 1
        meta["size"] = size
        self.idx[meta["key"]] = meta
        self.total += size
        self._evict()

    async def _store(self, meta, body):
        """先在内存里占位(正文暂留内存), 落盘后再释放: 紧接着来的请求一定看得到新内容"""
        key = meta["key"]
        old = self.idx.get(key)
        meta["_body"] = body
        self._install(meta)
        res = await asyncio.to_thread(self._write_file, meta, body)
        meta.pop("_body", None)
        if res is None:                      # 落盘期间又有更新的一次写入: 以那次为准
            return False
        if res is False:                     # 落盘失败: 恢复成原来的条目(原来没有就删掉)
            self.on_log("缓存没有更新(文件被其它程序占用), 沿用旧内容: %s"
                        % key.split("|", 3)[-1].split("?")[0])
            if self.idx.get(key) is meta:
                if old is not None:
                    self.total += old.get("size", 0) - meta.get("size", 0)
                    self.idx[key] = old
                else:
                    self._drop(key)
            return False
        self.total += res - meta.get("size", 0)
        meta["size"] = res
        meta["file"] = self._fname(key)
        return True

    async def put(self, key, headers, etag, last_modified, body, ttl):
        meta = {"key": key, "stored": time.time(), "ttl": ttl, "body_len": len(body),
                "headers": headers, "etag": etag, "last_modified": last_modified}
        return await self._store(meta, body)

    async def touch(self, key):
        """条件请求得到 304: 把条目重新标记为刚确认过"""
        meta = self.idx.get(key)
        if meta is None:
            return
        body = await self.body(meta)
        if (body is None) or (self.idx.get(key) is not meta):
            return
        fresh = {k: v for k, v in meta.items() if (k[0] != "_") and (k not in ("file", "size"))}
        fresh["stored"] = time.time()
        await self._store(fresh, body)

    def _remove_all(self):
        """在线程池里跑: 等正在落盘的写入结束后, 把目录里的文件全删掉"""
        with self._wlock:
            try:
                names = os.listdir(self.path)
            except OSError:
                return
            for name in names:
                fs_retry(lambda p=os.path.join(self.path, name): os.remove(p))

    async def aclear(self):
        """清空缓存: 索引先清(正在落盘的条目随后发现已被清掉, 不会再写), 文件放到线程里删"""
        self.idx.clear()
        self.total = 0
        await asyncio.to_thread(self._remove_all)
        self.on_log("缓存已清空")

    def stats(self):
        return len(self.idx), self.total


def cached_response(meta, body, method, keep):
    """用缓存的内容拼一个完整的 200 响应"""
    head = b"HTTP/1.1 200 OK\r\n"
    for name, value in meta.get("headers", []):
        head += ("%s: %s\r\n" % (name, value)).encode("latin-1")
    head += b"Cache-Control: no-store\r\nConnection: " + (b"keep-alive" if keep else b"close") + b"\r\n"
    head += ("Content-Length: %d\r\n\r\n" % len(body)).encode("ascii")
    if method == "HEAD":
        return head
    return head + body


class ProxyServer:
    """后台线程里跑 asyncio, GUI 主线程只负责界面"""

    def __init__(self, on_log, cache_dir=CACHE_DIR):
        self.on_log = on_log
        self.loop = None
        self.thread = None
        self.srv = None
        self.running = False
        self.cache = DiskCache(cache_dir, on_log)
        self.server = ""
        self.server_port = 0
        self.devid = ""
        self.target = 1
        self.st = {"down": 0, "up": 0, "hits": 0, "hit_bytes": 0, "miss": 0}
        self._rate_t = time.time()
        self._rate_down = 0
        self.rate_kbs = 0.0

    # ---------- 对外(GUI 线程调用) ----------
    def start(self, listen, lport, server, sport, devid, target):
        if self.running:
            return
        self.running = True
        self.thread = threading.Thread(target=self._run,
                                       args=(listen, lport, server, sport, devid, target),
                                       daemon=True)
        self.thread.start()

    def stop(self):
        """停止监听并真正释放端口: 关 server、停事件循环, 剩下的连接协程由 _run 收尾时统一取消"""
        loop, srv = self.loop, self.srv
        self.running = False
        if loop is not None and not loop.is_closed():
            def _shutdown():
                if srv is not None:
                    srv.close()
            try:
                loop.call_soon_threadsafe(_shutdown)
                loop.call_soon_threadsafe(loop.stop)
            except Exception:
                pass
        if self.thread is not None:
            try:
                self.thread.join(timeout=3)
            except Exception:
                pass
        self.srv = None
        self.thread = None

    def clear_cache(self):
        """GUI 线程调用: 清空磁盘缓存。运行期间索引属于事件循环线程, 所以把清空动作交回循环里做"""
        loop = self.loop
        if (loop is not None) and (not loop.is_closed()) and self.running:
            try:
                asyncio.run_coroutine_threadsafe(self.cache.aclear(), loop).result(timeout=15)
                return
            except Exception:
                pass
        self.cache.idx.clear()            # 没在运行: 只有本线程在用缓存对象
        self.cache.total = 0
        self.cache._remove_all()
        self.on_log("缓存已清空")

    def stats_line(self):
        return (self.st["down"], self.st["up"], self.st["hits"], self.st["miss"], self.rate_kbs,
                self.cache.stats())

    # ---------- 事件循环线程 ----------
    def _run(self, listen, lport, server, sport, devid, target):
        loop = asyncio.new_event_loop()     # 用局部变量: stop() 之后 self.loop 可能已指向新线程
        self.loop = loop
        asyncio.set_event_loop(loop)
        self.server, self.server_port, self.devid, self.target = server, sport, devid, target
        self.st = {"down": 0, "up": 0, "hits": 0, "hit_bytes": 0, "miss": 0}
        try:
            self.cache.load()                 # 同步扫描磁盘: 在开始监听之前做完, 启动日志里能看到缓存条数
        except Exception as exc:
            self.on_log("读取缓存目录失败: %r" % (exc,))

        try:
            self.srv = loop.run_until_complete(
                asyncio.start_server(self._handle, listen, lport))
        except OSError as exc:
            self.on_log("启动失败(端口被占用?): %r" % exc)
            self.running = False
            self.srv = None
            try:
                loop.close()
            except Exception:
                pass
            return

        self.on_log("已就绪: 本机 %s:%d  <->  %s:%d  设备 %s" % (listen, lport, server, sport, devid))
        try:
            loop.run_forever()
        finally:
            srv = self.srv
            if srv is not None:
                try:
                    srv.close()
                except Exception:
                    pass
            self.srv = None
            # 还挂着的连接协程全部取消, 并等它们把 socket 关干净(不留"Task was destroyed"告警)
            try:
                pending = [t for t in asyncio.all_tasks(loop) if not t.done()]
                for t in pending:
                    t.cancel()
                if pending:
                    loop.run_until_complete(asyncio.gather(*pending, return_exceptions=True))
            except Exception:
                pass
            try:
                loop.close()
            except Exception:
                pass
            self.running = False

    def _count_down(self, n):
        """统计下行字节与瞬时速率(每秒更新一次)"""
        self.st["down"] += n
        self._rate_down += n
        now = time.time()
        if now - self._rate_t >= 1.0:
            self.rate_kbs = self._rate_down / (now - self._rate_t) / 1024.0
            self._rate_t = now
            self._rate_down = 0

    # ---------- 上游(服务器 raw 口) ----------
    async def _open_upstream(self):
        try:
            rr, rw = await asyncio.wait_for(
                asyncio.open_connection(self.server, self.server_port), 10.0)
        except (asyncio.TimeoutError, TimeoutError, OSError) as exc:
            self.on_log("连接服务器失败: %r" % (exc,))
            return None
        hs = self.devid.encode("ascii", "ignore")[:6].ljust(6, b" ") + bytes([self.target])
        rw.write(hs)
        try:
            await rw.drain()
        except (ConnectionResetError, OSError):
            try:
                rw.close()
            except Exception:
                pass
            return None
        return {"rr": rr, "rw": rw, "buf": b"", "closed": False, "timer": None}

    def _close_upstream(self, up):
        if up is None:
            return
        up["closed"] = True
        if up.get("timer") is not None:
            try:
                up["timer"].cancel()
            except Exception:
                pass
            up["timer"] = None
        try:
            up["rw"].close()
        except Exception:
            pass

    def _upstream_idle_start(self, up):
        """一次响应结束: 上游闲置 UPSTREAM_IDLE 秒后自动关掉, 把设备的并发名额让出来"""
        if up.get("timer") is not None:
            up["timer"].cancel()
        up["timer"] = asyncio.get_running_loop().call_later(UPSTREAM_IDLE, self._close_upstream, up)

    def _upstream_touch(self, up):
        if up.get("timer") is not None:
            up["timer"].cancel()
            up["timer"] = None

    async def _read_response_head(self, writer, up):
        """读摄像机的响应头。1xx 中间响应原样转给浏览器后继续读。
        返回 (状态码, 头, 原始头字节); 上游一个字节都没回就断了返回 None"""
        first = True
        while True:
            try:
                head, rest = await read_head(up["rr"], up["buf"], UPSTREAM_HEAD_TIMEOUT,
                                             UPSTREAM_HEAD_TIMEOUT, 65536)
            except (asyncio.TimeoutError, TimeoutError):
                raise UpstreamTimeout()
            up["buf"] = rest
            if head is None:
                if first:
                    return None
                raise UpstreamClosed()
            if not head.startswith(b"HTTP/"):
                raise UpstreamClosed()
            try:
                status = int(head.split(b" ", 2)[1])
            except (IndexError, ValueError):
                raise UpstreamClosed()
            if (100 <= status < 200) and (status != 101):
                writer.write(head)            # 100 Continue 之类: 透传, 继续等真正的响应
                await writer.drain()
                first = False
                continue
            return status, parse_head(head)[1], head

    async def _stream_body(self, up, writer, length, parts):
        """按 Content-Length 转发正文; parts 不是 None 时顺便攒一份给缓存"""
        remaining = length
        while remaining > 0:
            if up["buf"]:
                chunk = up["buf"][:remaining]
                up["buf"] = up["buf"][len(chunk):]
            else:
                try:
                    chunk = await asyncio.wait_for(up["rr"].read(min(BUFSIZE, remaining)), BODY_TIMEOUT)
                except (asyncio.TimeoutError, TimeoutError):
                    raise UpstreamClosed()
                if not chunk:
                    raise UpstreamClosed()
            writer.write(chunk)
            await writer.drain()
            self._count_down(len(chunk))
            if parts is not None:
                parts.append(chunk)
            remaining -= len(chunk)

    async def _stream_until_eof(self, up, writer, parts):
        """没有 Content-Length: 读到摄像机关连接为止"""
        if up["buf"]:
            chunk, up["buf"] = up["buf"], b""
            writer.write(chunk)
            await writer.drain()
            self._count_down(len(chunk))
            if parts is not None:
                parts.append(chunk)
        while True:
            chunk = await asyncio.wait_for(up["rr"].read(BUFSIZE), BODY_TIMEOUT)
            if not chunk:
                return
            writer.write(chunk)
            await writer.drain()
            self._count_down(len(chunk))
            if parts is not None:
                parts.append(chunk)

    async def _pipe_raw(self, reader, writer, up, leftover_down=b""):
        """裸字节双向透传: 浏览器 -> 上游 与 上游 -> 浏览器 各一个协程。
        浏览器先关时对上游做半关闭, 再给上游 5 秒把没发完的数据发完; 上游先关则立即收工"""
        rw, rr = up["rw"], up["rr"]
        leftover_up = up["buf"]            # 跟响应头一起读到的首批数据(分块/升级响应), 不能丢
        up["buf"] = b""

        async def c2s():
            try:
                if leftover_down:
                    rw.write(leftover_down)
                    await rw.drain()
                while True:
                    data = await reader.read(BUFSIZE)
                    if not data:
                        break
                    self.st["up"] += len(data)
                    rw.write(data)
                    await rw.drain()
            except Exception:
                pass
            finally:
                try:
                    if rw.can_write_eof():
                        rw.write_eof()
                except Exception:
                    pass

        async def s2c():
            try:
                if leftover_up:
                    writer.write(leftover_up)
                    await writer.drain()
                    self._count_down(len(leftover_up))
                while True:
                    data = await rr.read(BUFSIZE)
                    if not data:
                        break
                    writer.write(data)
                    await writer.drain()
                    self._count_down(len(data))
            except Exception:
                pass

        t_up = asyncio.create_task(c2s())
        t_down = asyncio.create_task(s2c())
        try:
            await asyncio.wait([t_up, t_down], return_when=asyncio.FIRST_COMPLETED)
            if t_down.done():
                t_up.cancel()                     # 上游已经关了: 浏览器这边没有再等的意义
            else:
                try:                              # 浏览器先关: 上游最多再发 5 秒
                    await asyncio.wait_for(asyncio.shield(t_down), 5.0)
                except Exception:
                    t_down.cancel()
        except asyncio.CancelledError:
            t_up.cancel()
            t_down.cancel()
            raise
        finally:
            self._close_upstream(up)

    # ---------- 浏览器连接 ----------
    async def _send_error(self, writer, title, detail):
        try:
            writer.write(error_page(title, detail))
            await writer.drain()
        except Exception:
            pass

    async def _handle(self, reader, writer):
        peer = writer.get_extra_info("peername")
        up = None                  # 上游 raw 流(按需打开, 一条浏览器连接最多一条)
        buf = b""                  # 浏览器连接上多读出来的字节
        try:
            # ---- 先等第一个字节: 判断是 HTTP 还是插件私有协议 ----
            kind = None
            while kind is None:
                try:
                    data = await asyncio.wait_for(reader.read(BUFSIZE), SNIFF_TIMEOUT)
                except (asyncio.TimeoutError, TimeoutError):
                    data = None                # 迟迟不发: 当成"服务器先说话"的裸协议
                if data is None:
                    if not buf:
                        break
                    kind = False
                elif not data:
                    return                      # 对端连上就关了
                else:
                    buf += data
                    kind = sniff_http(buf)
            if kind is not True:
                # 非 HTTP(海康插件等私有协议): 原样双向透传, 不做任何解析
                up = await self._open_upstream()
                if up is None:
                    await self._send_error(writer, "连不上隧道服务器",
                                           "无法连接 %s:%d, 请检查网络和服务器防火墙。" % (self.server, self.server_port))
                    return
                self.on_log("透传连接 %s(非 HTTP 协议)" % (peer,))
                await self._pipe_raw(reader, writer, up, buf)
                up = None
                return

            # ---- HTTP: 一条长连接上逐个请求处理 ----
            served = 0
            while True:
                try:
                    head, rest = await read_head(reader, buf, 0.0 if buf else KEEPALIVE_IDLE, REQ_HEAD_TIMEOUT)
                except (asyncio.TimeoutError, TimeoutError):
                    break                          # 请求头收到一半卡住
                if head is None:
                    break                          # 浏览器关了连接, 或长连接空闲太久
                buf = rest
                line, headers = parse_head(head)
                if (sniff_http(line) is not True) or (len(line.split(b" ")) < 3):
                    break
                method = line.split(b" ")[0].decode("latin-1")
                url = line.split(b" ")[1].decode("latin-1")
                version = line.split(b" ")[2]
                conn = (hget(headers, "connection") or "").lower()
                if version == b"HTTP/1.0":
                    req_keep = "keep-alive" in conn
                else:
                    req_keep = "close" not in conn

                # 带分块请求体 / WebSocket 升级 / CONNECT: 不再解析, 后面全部透传
                if hget(headers, "transfer-encoding") or hget(headers, "upgrade") or (method == "CONNECT"):
                    up = await self._open_upstream()
                    if up is None:
                        await self._send_error(writer, "连不上隧道服务器",
                                               "无法连接 %s:%d, 请检查网络和服务器防火墙。" % (self.server, self.server_port))
                        return
                    up["rw"].write(head)
                    try:
                        await up["rw"].drain()
                    except Exception:
                        return
                    self.on_log("透传 %s %s(升级/分块)" % (method, url.split("?")[0]))
                    await self._pipe_raw(reader, writer, up, buf)
                    up = None
                    return

                # ---- 缓存判断(只对没有请求体、不带 Range 和条件头的 GET/HEAD) ----
                try:
                    body_len = int(hget(headers, "content-length") or 0)
                except ValueError:
                    body_len = 0
                force = "no-cache" in ((hget(headers, "cache-control") or "") + (hget(headers, "pragma") or "")).lower()
                usable = (method in ("GET", "HEAD")) and (body_len == 0) and \
                    not hget(headers, "range") and not any(hget(headers, n) for n in CONDITIONAL_REQ)
                key, ent = None, None
                if usable:
                    key = DiskCache.key(self.server, self.devid, self.target, url)
                    ent = self.cache.get(key)
                    if (ent is not None) and (not force) and self.cache.is_fresh(ent):
                        body = await self.cache.body(ent)
                        if body is not None:
                            writer.write(cached_response(ent, body, method, req_keep))
                            await writer.drain()
                            served += 1
                            self.st["hits"] += 1
                            self.st["hit_bytes"] += len(body)
                            self.on_log("缓存命中 %s (%.1f KB)" % (url.split("?")[0], len(body) / 1024.0))
                            if not req_keep:
                                break
                            continue
                        ent = None
                    if (ent is not None) and not (ent.get("etag") or ent.get("last_modified")):
                        ent = None                  # 过期又没法条件请求: 当作没缓存, 重新完整取

                # ---- 回源 ----
                self.st["miss"] += 1
                out = strip_header(head, "expect") if hget(headers, "expect") else head
                if (ent is not None) and (method == "GET"):
                    cond = b""
                    if ent.get("etag"):
                        cond += b"If-None-Match: " + ent["etag"].encode("latin-1") + b"\r\n"
                    if ent.get("last_modified"):
                        cond += b"If-Modified-Since: " + ent["last_modified"].encode("latin-1") + b"\r\n"
                    out = out[:-2] + cond + b"\r\n"
                resp = None
                for attempt in (0, 1):
                    if (up is None) or up["closed"]:
                        self._close_upstream(up)
                        up = await self._open_upstream()
                        if up is None:
                            if served == 0:
                                await self._send_error(writer, "连不上隧道服务器",
                                                       "无法连接 %s:%d, 请检查网络和服务器防火墙。" % (self.server, self.server_port))
                            return
                    self._upstream_touch(up)
                    try:
                        up["rw"].write(out)
                        await up["rw"].drain()
                    except Exception:
                        self._close_upstream(up)
                        up = None
                        if attempt == 0 and usable:
                            continue
                        return
                    self.st["up"] += len(out)
                    if body_len:
                        # 请求体原样转给摄像机
                        remaining = body_len
                        if buf:
                            chunk = buf[:remaining]
                            buf = buf[len(chunk):]
                            up["rw"].write(chunk)
                            await up["rw"].drain()
                            self.st["up"] += len(chunk)
                            remaining -= len(chunk)
                        while remaining > 0:
                            data = await reader.read(min(BUFSIZE, remaining))
                            if not data:
                                return
                            up["rw"].write(data)
                            await up["rw"].drain()
                            self.st["up"] += len(data)
                            remaining -= len(data)
                    try:
                        resp = await self._read_response_head(writer, up)
                    except UpstreamTimeout:
                        self.on_log("上游 %ds 无响应, 断开 %s" % (int(UPSTREAM_HEAD_TIMEOUT), url.split("?")[0]))
                        return
                    except UpstreamClosed:
                        resp = None
                    if resp is None:
                        # 上游一个字节都没回就断了: 多半是设备离线/ID 不符, 或摄像机把空闲连接关了(重试一次)
                        self._close_upstream(up)
                        up = None
                        if attempt == 0 and usable:
                            continue
                        if served == 0:
                            await self._send_error(writer, "设备没有返回任何数据",
                                                   "隧道已连到服务器, 但设备 %s 的「%s」没有返回数据。"
                                                   % (self.devid, CHANNELS[self.target]))
                            self.on_log("通道无数据返回: 设备 %s %s 不可达(设备离线/ID不符/通道错误)"
                                        % (self.devid, CHANNELS[self.target]))
                        return
                    break

                status, rheaders, raw_head = resp
                if status >= 400:
                    self.on_log("上游 HTTP %d %s" % (status, url.split("?")[0]))
                resp_close = ("close" in (hget(rheaders, "connection") or "").lower())
                try:
                    clen = int(hget(rheaders, "content-length"))
                except (TypeError, ValueError):
                    clen = None

                # 304: 摄像机说没变, 用缓存的正文
                if (status == 304) and (ent is not None):
                    body = await self.cache.body(ent)
                    if body is not None:
                        await self.cache.touch(key)
                        writer.write(cached_response(ent, body, method, req_keep))
                        await writer.drain()
                        served += 1
                        self.st["hits"] += 1
                        self.st["hit_bytes"] += len(body)
                        self.on_log("未变化(304), 用缓存 %s (%.1f KB)" % (url.split("?")[0], len(body) / 1024.0))
                        if not req_keep:
                            break
                        continue
                    ent = None

                # WebSocket 升级 / 分块响应: 之后全是流, 不再解析
                if (status == 101) or hget(rheaders, "transfer-encoding"):
                    writer.write(raw_head)
                    await writer.drain()
                    self.on_log("透传响应(升级/分块) %s" % url.split("?")[0])
                    self._upstream_touch(up)
                    await self._pipe_raw(reader, writer, up, b"")
                    up = None
                    return

                # ---- 正文 ----
                ok, ttl = cache_policy(method, url, rheaders, status)
                capture = ok and (clen is not None) and (0 < clen <= CACHE_ITEM_MAX) and usable
                parts = [] if capture else None
                writer.write(raw_head)
                await writer.drain()
                truncated = False
                try:
                    if (method != "HEAD") and not (status in (204, 304)):
                        if clen is not None:
                            await self._stream_body(up, writer, clen, parts)
                        else:
                            await self._stream_until_eof(up, writer, parts)
                            resp_close = True               # 靠关连接表示结束: 两边都要关
                except UpstreamClosed:
                    truncated = True                       # 正文中途断了: 不缓存, 关掉浏览器连接
                if capture and not truncated and parts:
                    saved = await self.cache.put(key,
                                                 [(n, v) for n, v, _ in rheaders if n not in DROP_HEADERS],
                                                 hget(rheaders, "etag"), hget(rheaders, "last-modified"),
                                                 b"".join(parts), ttl)
                    if saved:
                        self.on_log("已缓存 %s (%.1f KB, %s)" % (
                            url.split("?")[0], clen / 1024.0,
                            "新鲜 %d 小时" % int(ttl / 3600) if ttl else "每次确认"))
                served += 1
                if truncated or (not req_keep) or resp_close:
                    break
                self._upstream_idle_start(up)               # 等下一个请求期间, 上游闲置久了自动关
        except Exception as exc:                           # 任何没预料到的情况: 关连接, 不拖垮别的连接
            self.on_log("连接处理异常: %r" % (exc,))
        finally:
            self._close_upstream(up)
            try:
                writer.close()
            except Exception:
                pass


class App:
    def __init__(self, root):
        self.root = root
        self.proxy = ProxyServer(self.log)
        self.cfg = load_cfg()

        root.title("摄像机原生预览助手")
        root.geometry("640x520")
        root.minsize(560, 460)

        pad = {"padx": 10, "pady": 6}
        frm = ttk.Frame(root)
        frm.pack(fill="both", expand=True, **pad)

        ttk.Label(frm, text="设备ID (6位)").grid(row=0, column=0, sticky="w")
        self.var_dev = tk.StringVar(value=self.cfg.get("device", ""))
        ttk.Entry(frm, textvariable=self.var_dev, width=24).grid(row=0, column=1, sticky="w")

        ttk.Label(frm, text="通道").grid(row=1, column=0, sticky="w", pady=4)
        self.var_ch = tk.StringVar(value=self.cfg.get("channel", CHANNELS[1]))
        ttk.Combobox(frm, textvariable=self.var_ch, values=CHANNELS, state="readonly",
                     width=21).grid(row=1, column=1, sticky="w")

        ttk.Label(frm, text="服务器").grid(row=2, column=0, sticky="w")
        self.var_srv = tk.StringVar(value=self.cfg.get("server", DEFAULT_SERVER))
        ttk.Entry(frm, textvariable=self.var_srv, width=24).grid(row=2, column=1, sticky="w")

        ttk.Label(frm, text="服务器端口").grid(row=3, column=0, sticky="w")
        self.var_sport = tk.StringVar(value=str(self.cfg.get("server_port", DEFAULT_SERVER_PORT)))
        ttk.Entry(frm, textvariable=self.var_sport, width=10).grid(row=3, column=1, sticky="w")

        ttk.Label(frm, text="本机端口").grid(row=4, column=0, sticky="w")
        self.var_lport = tk.StringVar(value=str(self.cfg.get("local_port", DEFAULT_LOCAL_PORT)))
        ttk.Entry(frm, textvariable=self.var_lport, width=10).grid(row=4, column=1, sticky="w")

        btns = ttk.Frame(frm)
        btns.grid(row=5, column=0, columnspan=2, sticky="w", pady=10)
        self.btn_start = ttk.Button(btns, text="开始预览", command=self.on_start)
        self.btn_start.pack(side="left", padx=(0, 8))
        self.btn_browser = ttk.Button(btns, text="打开浏览器", command=self.open_browser)
        self.btn_browser.pack(side="left", padx=(0, 8))
        self.btn_stop = ttk.Button(btns, text="停止", command=self.on_stop, state="disabled")
        self.btn_stop.pack(side="left", padx=(0, 8))
        self.btn_clear = ttk.Button(btns, text="清空缓存", command=self.on_clear)
        self.btn_clear.pack(side="left")

        self.var_status = tk.StringVar(value="就绪")
        ttk.Label(frm, textvariable=self.var_status, foreground="#1a73e8").grid(
            row=6, column=0, columnspan=2, sticky="w")

        self.var_stat = tk.StringVar(value="下行 0.0 KB/s | 累计 0 KB | 缓存命中 0 / 回源 0 | 缓存 0 条")
        ttk.Label(frm, textvariable=self.var_stat, foreground="#666666").grid(
            row=7, column=0, columnspan=2, sticky="w")

        self.txt = tk.Text(frm, height=12, wrap="word")
        self.txt.grid(row=8, column=0, columnspan=2, sticky="nsew", pady=(8, 0))
        frm.rowconfigure(8, weight=1)
        frm.columnconfigure(1, weight=1)

        self.log("填写设备ID和通道, 点「开始预览」。浏览器会自动打开。")
        self.log("首次打开页面要经 4G 下载, 慢是正常的; 第二次起 js/css 从本机磁盘缓存出。")
        self.root.after(1000, self._tick)

    def log(self, msg):
        line = "[%s] %s\n" % (time.strftime("%H:%M:%S"), msg)

        def append():
            self.txt.insert("end", line)
            self.txt.see("end")
        try:
            self.root.after(0, append)
        except Exception:
            pass

    def _tick(self):
        down, up, hits, miss, rate, (n, size) = self.proxy.stats_line()
        self.var_stat.set("下行 %.1f KB/s | 累计 下行 %d KB / 上行 %d KB | 缓存命中 %d / 回源 %d | 缓存 %d 条 %.1f MB"
                          % (rate, down // 1024, up // 1024, hits, miss, n, size / 1048576.0))
        self.root.after(1000, self._tick)

    def current_target(self):
        return CHANNELS.index(self.var_ch.get())

    def open_browser(self):
        try:
            lport = int(self.var_lport.get())
        except ValueError:
            messagebox.showerror("错误", "本机端口不是数字")
            return
        # 用根路径: 海康的 "/" 本身就是跳转页(自动跳 /doc/index.html),
        # 大华等品牌的登录页也在 "/", 各品牌通用, 不再写死海康的路径
        webbrowser.open("http://127.0.0.1:%d/" % lport)

    def on_start(self):
        if self.proxy.running:
            return
        devid = self.var_dev.get().strip().upper().replace(" ", "")
        if len(devid) != 6:
            messagebox.showerror("错误", "设备ID必须是 6 位(设备编号), 当前 %d 位" % len(devid))
            return
        try:
            lport = int(self.var_lport.get())
            sport = int(self.var_sport.get())
        except ValueError:
            messagebox.showerror("错误", "端口必须是数字")
            return
        server = self.var_srv.get().strip()
        if not server:
            messagebox.showerror("错误", "服务器地址不能为空")
            return

        save_cfg({"device": devid, "channel": self.var_ch.get(), "server": server,
                  "server_port": sport, "local_port": lport})

        self.var_status.set("正在启动...")
        self.proxy.start("127.0.0.1", lport, server, sport, devid, self.current_target())
        self.btn_start.config(state="disabled")
        self.btn_stop.config(state="normal")
        self.root.after(1200, self._after_start)

    def _after_start(self):
        if self.proxy.running:
            self.var_status.set("运行中 — 浏览器已打开预览页")
            self.open_browser()
        else:
            self.var_status.set("启动失败, 看下方日志")
            self.btn_start.config(state="normal")
            self.btn_stop.config(state="disabled")

    def on_stop(self):
        self.proxy.stop()
        self.var_status.set("已停止")
        self.btn_start.config(state="normal")
        self.btn_stop.config(state="disabled")
        self.log("已停止")

    def on_clear(self):
        if messagebox.askyesno("清空缓存", "清空本机缓存的页面资源?\n下一次打开会重新经 4G 下载。"):
            self.proxy.clear_cache()


def load_cfg():
    try:
        with open(CFG_FILE, "r", encoding="utf-8") as f:
            return json.load(f)
    except Exception:
        return {}


def save_cfg(cfg):
    try:
        os.makedirs(CFG_DIR, exist_ok=True)
        with open(CFG_FILE, "w", encoding="utf-8") as f:
            json.dump(cfg, f, ensure_ascii=False, indent=2)
    except Exception:
        pass


def main():
    if tk is None:
        print("这个 Python 没有 tkinter, 无法启动图形界面。请直接双击打包好的"
              "「摄像机原生预览助手.exe」, 或换用带 tkinter 的 Python。")
        input("回车退出...")
        sys.exit(1)
    root = tk.Tk()
    try:
        root.iconbitmap(default="")
    except Exception:
        pass
    App(root)
    root.mainloop()


if __name__ == "__main__":
    if "--selftest" in sys.argv:
        print("SELFTEST OK")
        sys.exit(0)
    main()
