#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
摄像机原生预览助手（图形界面版）—— 纯净 B 方案

双击打开, 只填两样: 设备ID(6位)、通道, 点"开始预览"即自动打开浏览器。
不需要命令行参数, 不需要单独拷 _internal 目录(打包为单文件 exe)。

【修改记录】
    版本号   日期          作者     说明
    V1.0    2026-12-04   zb/zh    新增: tkinter 图形界面, 设备ID/通道选择, 一键启动并打开浏览器;
                                 配置保存到 %LOCALAPPDATA%\\camproxy\\config.json
    V1.1    2026-12-04   zb/zh    上游零数据返回时给浏览器回 502 提示页(不再空白 ERR_EMPTY_RESPONSE),
                                 并在日志中写明设备离线/ID不符/通道错误; 设备ID说明改为 6 位
    V1.2    2026-12-04   zb/zh    A方案: PC 端静态资源缓存(html/js/css/json/图片/字体, TTL 5 分钟),
                                 固件强制 Connection: close 导致每个资源都重建到摄像机的连接, 缓存后第二次起本地直出;
                                 修复双向转发 gather 互相等待: 任一方向结束立即收工(原来每个请求挂到 40s 超时);
                                 响应头 25s 不来则主动断开, 避免页面一直转
    V1.3    2026-12-04   zb/zh    修复点"停止"后端口未释放: stop() 关闭 server socket 并等线程退出,
                                 换通道再点开始不再报 WinError 10048 端口占用; _run 改用局部 loop 变量
    V1.4    2026-12-04   zb/zh    打开浏览器改用根路径 "/": 海康的 "/" 自带跳转到 /doc/index.html,
                                 大华等品牌登录页也在 "/", 不再写死海康路径导致换品牌后 404;
                                 上游返回 >=400 时在日志里打印状态码
"""

import asyncio
import json
import os
import sys
import threading
import time
import webbrowser
import tkinter as tk
from tkinter import ttk, messagebox

BUFSIZE = 8192
HANDSHAKE_LEN = 7
DEFAULT_SERVER = "47.95.22.96"
DEFAULT_SERVER_PORT = 9090
DEFAULT_LOCAL_PORT = 9090
CFG_DIR = os.path.join(os.environ.get("LOCALAPPDATA", os.path.expanduser("~")), "camproxy")
CFG_FILE = os.path.join(CFG_DIR, "config.json")

CHANNELS = ["本机web", "摄像机1", "摄像机2", "摄像机3", "摄像机4", "摄像机5", "摄像机6"]

# ---------- 静态资源缓存(V1.2) ----------
# 固件 cam_tunnel.c 强制 Connection: close, 浏览器每个资源都要重建一次到摄像机的连接,
# 首页几十个资源累积几十秒。这里在 PC 端缓存 GET 的静态资源, 第二次起直接本地返回。
CACHE_TTL = 300.0                      # 缓存有效期(秒)
CACHE_ITEM_MAX = 2 * 1024 * 1024       # 单条上限
CACHE_TOTAL_MAX = 64 * 1024 * 1024     # 总量上限
CACHE_TYPES = ("javascript", "ecmascript", "css", "json", "image/", "font",
               "svg", "text/html", "text/plain", "xml", "wasm")


def cache_ok(ctype, clen):
    """响应是否值得缓存: 200 + 有长度 + 未超单条上限 + 静态类型"""
    if not ctype or clen <= 0 or clen > CACHE_ITEM_MAX:
        return False
    return any(t in ctype for t in CACHE_TYPES)


def parse_resp_head(h):
    """解析响应头 -> (状态码, content-type 小写, content-length) ; 非 HTTP 返回 None"""
    if not h.startswith(b"HTTP/"):
        return None
    lines = h.split(b"\r\n")
    code = 0
    try:
        code = int(lines[0].split(b" ")[1])
    except (IndexError, ValueError):
        pass
    ctype, clen = "", -1
    for line in lines[1:]:
        key, _, val = line.partition(b":")
        k = key.strip().lower()
        if k == b"content-type":
            ctype = val.strip().decode("latin-1").lower()
        elif k == b"content-length":
            try:
                clen = int(val.strip())
            except ValueError:
                clen = -1
    return code, ctype, clen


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


async def pipe(reader, writer):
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


class ProxyServer:
    """后台线程里跑 asyncio, GUI 主线程只负责界面"""

    def __init__(self, on_log):
        self.on_log = on_log
        self.loop = None
        self.thread = None
        self.srv = None
        self.running = False
        self.cache = {}          # (target, 去参路径) -> (时间, content-type, body)
        self.cache_bytes = 0

    def _cache_put(self, key, ctype, body):
        """存一条缓存, 超出总量上限时按时间淘汰最旧的(同一 event loop 线程内调用, 无需加锁)"""
        old = self.cache.pop(key, None)
        if old is not None:
            self.cache_bytes -= len(old[2])
        self.cache[key] = (time.time(), ctype, body)
        self.cache_bytes += len(body)
        if self.cache_bytes > CACHE_TOTAL_MAX:
            for k in sorted(self.cache, key=lambda x: self.cache[x][0]):
                if self.cache_bytes <= CACHE_TOTAL_MAX:
                    break
                e = self.cache.pop(k, None)
                if e is not None:
                    self.cache_bytes -= len(e[2])
        self.on_log("已缓存 %s (%.1f KB), 共 %d 条 %.1f MB"
                    % (key[1], len(body) / 1024.0, len(self.cache),
                       self.cache_bytes / 1048576.0))

    def start(self, listen, lport, server, sport, devid, target):
        if self.running:
            return
        self.running = True
        self.thread = threading.Thread(target=self._run,
                                       args=(listen, lport, server, sport, devid, target),
                                       daemon=True)
        self.thread.start()

    def _run(self, listen, lport, server, sport, devid, target):
        loop = asyncio.new_event_loop()     # 用局部变量: stop() 之后 self.loop 可能已指向新线程
        self.loop = loop
        asyncio.set_event_loop(loop)

        def http_error(writer, title, detail):
            """给浏览器回一个明确的错误页, 代替空响应(ERR_EMPTY_RESPONSE)"""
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
            try:
                writer.write(head + html)
            except Exception:
                pass

        async def handle(reader, writer):
            peer = writer.get_extra_info("peername")
            state = {"http": False, "down": 0}

            # ---- 先收请求头: 能命中缓存就不回源, 省掉一次"到摄像机的完整建链" ----
            head = b""
            try:
                while b"\r\n\r\n" not in head and len(head) < 8192:
                    chunk = await asyncio.wait_for(reader.read(BUFSIZE), 1.5)
                    if not chunk:
                        break
                    head += chunk
            except (asyncio.TimeoutError, ConnectionResetError, OSError):
                pass

            ckey = None
            if head.startswith(b"GET ") and b"\r\n\r\n" in head:
                state["http"] = True
                try:
                    path = head.split(b"\r\n", 1)[0].split(b" ")[1]
                    ckey = (target, path.split(b"?")[0].decode("latin-1"))
                except (IndexError, UnicodeDecodeError):
                    ckey = None

            if ckey is not None:
                ent = self.cache.get(ckey)
                if ent is not None and (time.time() - ent[0]) < CACHE_TTL:
                    ctype, body = ent[1], ent[2]
                    self.on_log("缓存命中 %s (%.1f KB) 通道=%s"
                                % (ckey[1], len(body) / 1024.0, CHANNELS[target]))
                    try:
                        writer.write(("HTTP/1.1 200 OK\r\nContent-Type: %s\r\n"
                                      "Content-Length: %d\r\nCache-Control: no-store\r\n"
                                      "Connection: close\r\n\r\n"
                                      % (ctype, len(body))).encode("latin-1") + body)
                        await writer.drain()
                    except (ConnectionResetError, OSError):
                        pass
                    try:
                        writer.close()
                    except Exception:
                        pass
                    return

            try:
                rr, rw = await asyncio.open_connection(server, sport)
            except OSError as exc:
                self.on_log("连接服务器失败: %r" % exc)
                http_error(writer, "连不上隧道服务器",
                           "无法连接 %s:%d, 请检查网络和服务器防火墙。" % (server, sport))
                try:
                    writer.close()
                except Exception:
                    pass
                return

            hs = devid.encode("ascii", "ignore")[:6].ljust(6, b" ") + bytes([target])
            rw.write(hs)
            try:
                await rw.drain()
            except (ConnectionResetError, OSError):
                rw.close()
                try:
                    writer.close()
                except Exception:
                    pass
                return
            self.on_log("预览已连接: %s -> %s target=%s" % (peer, server, CHANNELS[target]))

            if head:                                 # 预读到的请求头/正文先发过去
                rw.write(head)
                try:
                    await rw.drain()
                except (ConnectionResetError, OSError):
                    pass

            sn = {"head": b"", "ctype": None, "clen": -1, "body": b"", "bad": False}

            async def up():
                try:
                    while True:
                        data = await reader.read(BUFSIZE)
                        if not data:
                            break
                        if not state["http"] and data[:4] in (b"GET ", b"POST", b"HEAD"):
                            state["http"] = True
                        rw.write(data)
                        await rw.drain()
                except (ConnectionResetError, BrokenPipeError,
                        asyncio.IncompleteReadError, OSError):
                    pass

            async def down():
                while True:
                    try:
                        if state["http"] and sn["ctype"] is None and not sn["bad"]:
                            # 响应头迟迟不来: 别让浏览器一直挂着
                            data = await asyncio.wait_for(rr.read(BUFSIZE), 25.0)
                        else:
                            data = await rr.read(BUFSIZE)
                    except asyncio.TimeoutError:
                        self.on_log("上游 25s 无响应, 断开 %s"
                                    % ((ckey[1] if ckey else "-"),))
                        break
                    except (ConnectionResetError, BrokenPipeError,
                            asyncio.IncompleteReadError, OSError):
                        break
                    if not data:
                        break
                    state["down"] += len(data)
                    try:
                        writer.write(data)
                        await writer.drain()
                    except (ConnectionResetError, BrokenPipeError, OSError):
                        break
                    if sn["bad"]:
                        continue
                    if sn["ctype"] is None:
                        sn["head"] += data
                        if b"\r\n\r\n" in sn["head"]:
                            h, b = sn["head"].split(b"\r\n\r\n", 1)
                            sn["head"] = b""
                            info = parse_resp_head(h)
                            if info is None:
                                sn["bad"] = True
                            else:
                                code, ctype, clen = info
                                if code == 200 and ckey is not None and cache_ok(ctype, clen):
                                    sn["ctype"], sn["clen"] = ctype, clen
                                    sn["body"] = b
                                else:
                                    sn["bad"] = True
                                    if code >= 400:
                                        self.on_log("上游 HTTP %d %s (路径不存在或设备品牌不同)"
                                                    % (code, ckey[1] if ckey else "-"))
                        elif len(sn["head"]) > 16384:
                            sn["bad"] = True
                    else:
                        sn["body"] += data
                        if len(sn["body"]) > CACHE_ITEM_MAX:
                            sn["bad"] = True

            # 任一方向结束就必须立即收工: 原来用 gather 要等客户端也发 EOF,
            # 而浏览器要等响应收完才关连接, 于是每个请求都挂到超时(实测 40s)
            tasks = [asyncio.ensure_future(up()), asyncio.ensure_future(down())]
            done, pending = await asyncio.wait(tasks, return_when=asyncio.FIRST_COMPLETED)
            for t in pending:
                t.cancel()
            if pending:
                await asyncio.gather(*pending, return_exceptions=True)

            if ckey is not None and sn["ctype"] is not None and not sn["bad"] \
                    and len(sn["body"]) == sn["clen"]:
                self._cache_put(ckey, sn["ctype"], sn["body"])

            if state["down"] == 0:
                if not state["http"]:
                    # 上游立刻断开时浏览器首包可能还没到, 稍等一下再判断
                    await asyncio.sleep(0.3)
                self.on_log("通道无数据返回: 设备 %s %s 不可达(设备离线/ID不符/通道错误)"
                            % (devid, CHANNELS[target]))
                if state["http"]:
                    http_error(writer, "设备没有返回任何数据",
                               "隧道已连到服务器, 但设备 %s 的「%s」没有返回数据。"
                               % (devid, CHANNELS[target]))
            else:
                self.on_log("预览结束: %s 下行 %d 字节" % (peer, state["down"]))

            try:
                rw.close()
            except Exception:
                pass
            try:
                writer.close()
            except Exception:
                pass

        try:
            self.srv = loop.run_until_complete(
                asyncio.start_server(handle, listen, lport))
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
            try:
                loop.close()
            except Exception:
                pass
            self.running = False

    def stop(self):
        """停止监听并真正释放端口。
        原来只 loop.stop() 不关 server socket, 端口一直被占, 换通道后点开始就
        bind 失败 WinError 10048; 这里先关 server 再停 loop, 最后等线程退出。"""
        loop, srv = self.loop, self.srv
        self.running = False
        if loop is not None and not loop.is_closed():
            async def _shutdown():
                if srv is not None:
                    srv.close()
                    try:
                        await srv.wait_closed()
                    except Exception:
                        pass
            try:
                asyncio.run_coroutine_threadsafe(_shutdown(), loop).result(timeout=3)
            except Exception:
                pass
            try:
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


class App:
    def __init__(self, root):
        self.root = root
        self.proxy = ProxyServer(self.log)
        self.cfg = load_cfg()

        root.title("摄像机原生预览助手")
        root.geometry("560x460")
        root.minsize(520, 420)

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
        self.btn_stop.pack(side="left")

        self.var_status = tk.StringVar(value="就绪")
        ttk.Label(frm, textvariable=self.var_status, foreground="#1a73e8").grid(
            row=6, column=0, columnspan=2, sticky="w")

        self.txt = tk.Text(frm, height=12, wrap="word")
        self.txt.grid(row=7, column=0, columnspan=2, sticky="nsew", pady=(8, 0))
        frm.rowconfigure(7, weight=1)
        frm.columnconfigure(1, weight=1)

        self.log("填写设备ID和通道, 点「开始预览」。浏览器会自动打开。")

    def log(self, msg):
        line = "[%s] %s\n" % (time.strftime("%H:%M:%S"), msg)

        def append():
            self.txt.insert("end", line)
            self.txt.see("end")
        try:
            self.root.after(0, append)
        except Exception:
            pass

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


def main():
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
