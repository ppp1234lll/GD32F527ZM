# -*- coding: utf-8 -*-
"""
crypto_tester.py —— 加密通信测试工具（平台侧）

功能：
  1. TCP 服务器（模拟平台）：接收设备加密上行帧 -> Base64 解码 -> AES/SM4/RSA 解密
     -> 解析 ASCII / JSON / 二进制协议 -> 自动 ACK。
  2. TCP 客户端模式：连接其它测试服务端。
  3. 离线解析：粘贴 Base64 / Hex / 明文，解密并解析；也可把明文加密成设备上行帧。
  4. 参数配置：与设备网页“加密配置”一一对应，支持预设、JSON 保存、RSA 密钥生成/导入。
  5. 算法自检：AES/SM4/RSA/CRC8/Base64 标准向量。

运行：python crypto_tester.py
"""

from __future__ import annotations

import argparse
import json
import math
import os
import queue
import re
import socket
import sys
import threading
import time
import traceback
from dataclasses import dataclass, field
from datetime import datetime
from pathlib import Path
from typing import Any, Dict, List, Optional, Tuple

try:
    import tkinter as tk
    from tkinter import filedialog, messagebox, ttk
    HAS_TK = True
except Exception:  # pragma: no cover - 无 GUI 环境
    tk = None
    ttk = None
    filedialog = None
    messagebox = None
    HAS_TK = False

# 允许从任意工作目录运行；PyInstaller 冻结时数据在 _MEIPASS，配置放在 exe 旁边
if getattr(sys, "frozen", False):
    BASE_DIR = Path(getattr(sys, "_MEIPASS", Path(sys.executable).resolve().parent))
    CONFIG_PATH = Path(sys.executable).resolve().parent / "config.json"
else:
    BASE_DIR = Path(__file__).resolve().parent
    CONFIG_PATH = BASE_DIR / "config.json"
if str(BASE_DIR) not in sys.path:
    sys.path.insert(0, str(BASE_DIR))

import codec
from codec import (
    ALG_AES, ALG_OFF, ALG_RSA, ALG_SM4, DEFAULT_KEY_HEX, MODE_CBC, MODE_ECB,
    ZERO_IV_HEX, CryptoError, CryptoParams, DecryptResult,
    decrypt_frame, default_params, encrypt_frame,
    generate_rsa_keypair, parse_rsa_pem, rsa_private_key_pem, rsa_public_key_pem,
    selftest_rsa, selftest_vectors, bytes_to_hex,
)
from protocol import (
    ACK_ERROR_NAMES, COMMAND_NAMES, COMMAND_TEMPLATES, ParsedFrame,
    build_ack_frame, build_binary_frame, build_platform_frame,
    format_parsed, hex_dump, parse_frame,
)
from net import TcpClient, TcpServer, addr_text, local_ipv4_list

APP_NAME = "加密通信测试工具"
APP_VERSION = "1.0.0"

# ---------------------------------------------------------------------------
# 主题
# ---------------------------------------------------------------------------
BG = "#eef2f7"
CARD = "#ffffff"
BORDER = "#d8e0ea"
TEXT = "#0f172a"
MUTED = "#64748b"
ACCENT = "#1f6feb"
ACCENT_DARK = "#0b3d91"
GREEN = "#15803d"
RED = "#b91c1c"
AMBER = "#b45309"
NAVY = "#0b2545"

FONT_UI = ("Microsoft YaHei UI", 10)
FONT_UI_SM = ("Microsoft YaHei UI", 9)
FONT_UI_BOLD = ("Microsoft YaHei UI", 10, "bold")
FONT_TITLE = ("Microsoft YaHei UI", 17, "bold")
FONT_MONO = ("Consolas", 9)
FONT_MONO_SM = ("Consolas", 8)


def _now() -> str:
    return datetime.now().strftime("%Y-%m-%d %H:%M:%S.%f")[:-3]


def _fmt_addr(addr) -> str:
    return addr_text(addr)


def _parse_int(text: str, base: int = 16, default: int = 0) -> int:
    text = (text or "").strip()
    if not text:
        return default
    if text.lower().startswith("0x"):
        text = text[2:]
    try:
        return int(text, base)
    except ValueError:
        raise ValueError("无法解析数值：%r" % text)


def _strip_comment_lines(text: str) -> str:
    """去掉示例文件的 '# ' 注释行；ASCII 上报帧以 '##' 开头，必须保留。"""
    lines = [ln for ln in (text or "").splitlines()
             if not (ln.lstrip().startswith("# ") or ln.strip() == "#")]
    return "\n".join(lines).strip()


def _parse_hex_payload(text: str) -> bytes:
    s = re.sub(r"[\s,:_-]+", "", (text or "").strip())
    if s.lower().startswith("0x"):
        s = s[2:]
    if not s:
        return b""
    if len(s) % 2:
        raise ValueError("十六进制载荷字符数必须为偶数")
    try:
        return bytes.fromhex(s)
    except ValueError:
        raise ValueError("载荷包含非十六进制字符")


# ---------------------------------------------------------------------------
# 配置
# ---------------------------------------------------------------------------

def load_config() -> Dict[str, Any]:
    if CONFIG_PATH.exists():
        try:
            return json.loads(CONFIG_PATH.read_text(encoding="utf-8"))
        except Exception:
            pass
    return {}


def save_config(data: Dict[str, Any]) -> None:
    try:
        CONFIG_PATH.write_text(json.dumps(data, ensure_ascii=False, indent=2), encoding="utf-8")
    except OSError:
        pass


# ---------------------------------------------------------------------------
# 记录
# ---------------------------------------------------------------------------

@dataclass
class FrameRecord:
    idx: int
    ts: str
    direction: str          # RX / TX / SYS
    kind: str
    summary: str
    raw: bytes
    plain: bytes = b""
    parsed: Optional[ParsedFrame] = None
    decrypt: Optional[DecryptResult] = None
    error: str = ""
    addr: str = ""
    addr_tuple: Optional[tuple] = None
    note: str = ""

    @property
    def length(self) -> int:
        return len(self.raw)


# ---------------------------------------------------------------------------
# 只读文本组件
# ---------------------------------------------------------------------------

class TextBox(ttk.Frame):
    def __init__(self, master, font=FONT_MONO, height=10, wrap="none", **kwargs):
        super().__init__(master)
        self.text = tk.Text(self, wrap=wrap, font=font, bg="#fbfcfe", fg=TEXT,
                            relief="flat", borderwidth=0, padx=8, pady=6,
                            insertbackground=TEXT, selectbackground="#cfe2ff",
                            height=height, **kwargs)
        ys = ttk.Scrollbar(self, orient="vertical", command=self.text.yview)
        xs = ttk.Scrollbar(self, orient="horizontal", command=self.text.xview)
        self.text.configure(yscrollcommand=ys.set, xscrollcommand=xs.set)
        self.text.grid(row=0, column=0, sticky="nsew")
        ys.grid(row=0, column=1, sticky="ns")
        xs.grid(row=1, column=0, sticky="ew")
        self.rowconfigure(0, weight=1)
        self.columnconfigure(0, weight=1)
        self.text.configure(state="disabled")

    def set(self, content: str) -> None:
        self.text.configure(state="normal")
        self.text.delete("1.0", "end")
        self.text.insert("1.0", content or "")
        self.text.configure(state="disabled")

    def get(self) -> str:
        return self.text.get("1.0", "end-1c")

    def clear(self) -> None:
        self.set("")


def card(master, title: str) -> ttk.LabelFrame:
    return ttk.LabelFrame(master, text="  " + title + "  ", style="Card.TLabelframe", padding=10)


# ---------------------------------------------------------------------------
# 通信页
# ---------------------------------------------------------------------------

class CommTab(ttk.Frame):
    def __init__(self, master, app: "App"):
        super().__init__(master, padding=12)
        self.app = app
        self._build()
        self._refresh_conn_state()

    # ---- UI ----
    def _build(self) -> None:
        self.columnconfigure(0, weight=1)
        self.rowconfigure(1, weight=1)

        # 连接卡片
        conn = card(self, "① 连接")
        conn.grid(row=0, column=0, sticky="ew", pady=(0, 10))
        for c in range(9):
            conn.columnconfigure(c, weight=0)
        conn.columnconfigure(5, weight=1)

        self.mode_var = tk.StringVar()
        self.host_var = tk.StringVar(value=self.app.cfg.get("host", "0.0.0.0"))
        self.port_var = tk.StringVar(value=str(self.app.cfg.get("port", 6012)))

        ttk.Label(conn, text="工作模式", style="Card.TLabel").grid(row=0, column=0, sticky="w", padx=(0, 6))
        self.mode_box = ttk.Combobox(conn, textvariable=self.mode_var, state="readonly", width=20,
                                     values=["TCP 服务器（模拟平台）", "TCP 客户端"])
        self.mode_box.grid(row=0, column=1, sticky="w", padx=(0, 16))
        self.mode_var.set("TCP 客户端" if self.app.cfg.get("mode") == "client"
                          else "TCP 服务器（模拟平台）")

        ttk.Label(conn, text="监听/连接地址", style="Card.TLabel").grid(row=0, column=2, sticky="w", padx=(0, 6))
        ttk.Entry(conn, textvariable=self.host_var, width=18).grid(row=0, column=3, sticky="w", padx=(0, 10))
        ttk.Label(conn, text="端口", style="Card.TLabel").grid(row=0, column=4, sticky="w", padx=(0, 6))
        ttk.Entry(conn, textvariable=self.port_var, width=8).grid(row=0, column=5, sticky="w", padx=(0, 12))

        self.btn_start = ttk.Button(conn, text="启动监听", style="Accent.TButton", command=self.start_link)
        self.btn_start.grid(row=0, column=6, padx=(0, 6))
        self.btn_stop = ttk.Button(conn, text="停止", command=self.stop_link, state="disabled")
        self.btn_stop.grid(row=0, column=7, padx=(0, 12))

        self.conn_state = tk.Label(conn, text="● 未启动", bg=CARD, fg=MUTED,
                                   font=FONT_UI_BOLD)
        self.conn_state.grid(row=0, column=8, sticky="e")

        self.local_ip_label = ttk.Label(conn, text="", style="Muted.TLabel")
        self.local_ip_label.grid(row=1, column=0, columnspan=9, sticky="w", pady=(8, 0))
        self._update_local_ips()

        # 主区域
        paned = ttk.Panedwindow(self, orient=tk.HORIZONTAL)
        paned.grid(row=1, column=0, sticky="nsew")

        # 左：报文流
        left = card(paned, "② 报文流")
        left.columnconfigure(0, weight=1)
        left.rowconfigure(1, weight=1)
        paned.add(left, weight=3)

        bar = ttk.Frame(left, style="Card.TFrame")
        bar.grid(row=0, column=0, sticky="ew", pady=(0, 6))
        self.follow_var = tk.BooleanVar(value=True)
        ttk.Checkbutton(bar, text="自动滚动", variable=self.follow_var).pack(side="left")
        ttk.Checkbutton(bar, text="自动识别算法", variable=self.app.auto_decrypt_var).pack(side="left", padx=(10, 0))
        ttk.Checkbutton(bar, text="自动 ACK", variable=self.app.auto_ack_var).pack(side="left", padx=(10, 0))
        ttk.Button(bar, text="清空", command=self.clear_records).pack(side="right", padx=(6, 0))
        ttk.Button(bar, text="导出…", command=self.export_records).pack(side="right")

        columns = ("time", "dir", "kind", "len", "summary")
        self.tree = ttk.Treeview(left, columns=columns, show="headings", selectmode="browse")
        self.tree.heading("time", text="时间")
        self.tree.heading("dir", text="方向")
        self.tree.heading("kind", text="类型")
        self.tree.heading("len", text="长度")
        self.tree.heading("summary", text="摘要")
        self.tree.column("time", width=86, anchor="w", stretch=False)
        self.tree.column("dir", width=46, anchor="center", stretch=False)
        self.tree.column("kind", width=78, anchor="center", stretch=False)
        self.tree.column("len", width=52, anchor="e", stretch=False)
        self.tree.column("summary", width=380, anchor="w")
        self.tree.tag_configure("RX", foreground="#0b4f9c")
        self.tree.tag_configure("TX", foreground=GREEN)
        self.tree.tag_configure("SYS", foreground=MUTED)
        self.tree.tag_configure("ERR", foreground=RED)
        ys = ttk.Scrollbar(left, orient="vertical", command=self.tree.yview)
        self.tree.configure(yscrollcommand=ys.set)
        self.tree.grid(row=1, column=0, sticky="nsew")
        ys.grid(row=1, column=1, sticky="ns")
        self.tree.bind("<<TreeviewSelect>>", self._on_select)

        # 右：详情
        right = card(paned, "③ 报文详情")
        right.columnconfigure(0, weight=1)
        right.rowconfigure(1, weight=1)
        paned.add(right, weight=3)

        self.detail_title = ttk.Label(right, text="选择左侧报文查看详情", style="Card.TLabel",
                                      font=FONT_UI_BOLD)
        self.detail_title.grid(row=0, column=0, sticky="w", pady=(0, 6))

        self.detail_nb = ttk.Notebook(right)
        self.detail_nb.grid(row=1, column=0, sticky="nsew")
        self.tab_parsed = TextBox(self.detail_nb, font=FONT_UI_SM)
        self.tab_plain = TextBox(self.detail_nb, font=FONT_MONO)
        self.tab_cipher = TextBox(self.detail_nb, font=FONT_MONO)
        self.tab_raw = TextBox(self.detail_nb, font=FONT_MONO)
        self.detail_nb.add(self.tab_parsed, text="解析结果")
        self.detail_nb.add(self.tab_plain, text="明文")
        self.detail_nb.add(self.tab_cipher, text="密文 Hex")
        self.detail_nb.add(self.tab_raw, text="原始 / Base64")

        # 下发
        send = card(self, "④ 下发指令（平台 -> 设备，当前固件为明文 F0F0 帧）")
        send.grid(row=2, column=0, sticky="ew", pady=(10, 0))
        for c in range(12):
            send.columnconfigure(c, weight=0)
        send.columnconfigure(4, weight=1)

        ttk.Label(send, text="指令", style="Card.TLabel").grid(row=0, column=0, sticky="w", padx=(0, 6))
        self.cmd_var = tk.StringVar()
        self.cmd_box = ttk.Combobox(send, textvariable=self.cmd_var, state="readonly", width=30)
        self.cmd_box.grid(row=0, column=1, sticky="w", padx=(0, 12))
        self._cmd_values = []
        for cmd in (0xE1, 0xE2, 0xE3, 0xE4, 0xE7, 0xE8, 0xF5, 0xC5, 0xB1, 0xA8, 0xD9, 0xDC, 0xDD):
            self._cmd_values.append("0x%02X  %s" % (cmd, COMMAND_NAMES.get(cmd, "")))
        self.cmd_box.configure(values=self._cmd_values)
        self.cmd_box.current(0)

        ttk.Label(send, text="设备ID(hex)", style="Card.TLabel").grid(row=0, column=2, sticky="w", padx=(0, 6))
        self.dev_id_var = tk.StringVar(value=self.app.cfg.get("dev_id", "000001"))
        ttk.Entry(send, textvariable=self.dev_id_var, width=9).grid(row=0, column=3, sticky="w", padx=(0, 10))

        self.qn1_var = tk.StringVar(value="0")
        self.qn2_var = tk.StringVar(value="0")
        ttk.Label(send, text="QN1", style="Card.TLabel").grid(row=0, column=4, sticky="e", padx=(0, 4))
        ttk.Entry(send, textvariable=self.qn1_var, width=8).grid(row=0, column=5, sticky="w", padx=(0, 8))
        ttk.Label(send, text="QN2", style="Card.TLabel").grid(row=0, column=6, sticky="e", padx=(0, 4))
        ttk.Entry(send, textvariable=self.qn2_var, width=8).grid(row=0, column=7, sticky="w", padx=(0, 10))

        ttk.Label(send, text="载荷(hex)", style="Card.TLabel").grid(row=0, column=8, sticky="w", padx=(0, 6))
        self.payload_var = tk.StringVar(value="00")
        ttk.Entry(send, textvariable=self.payload_var).grid(row=0, column=9, columnspan=2, sticky="ew", padx=(0, 10))

        ttk.Button(send, text="套用模板", command=self.apply_template).grid(row=0, column=11, padx=(0, 6))
        ttk.Button(send, text="发送", style="Accent.TButton", command=self.send_command).grid(row=0, column=12)

        row2 = ttk.Frame(send, style="Card.TFrame")
        row2.grid(row=1, column=0, columnspan=13, sticky="ew", pady=(8, 0))
        row2.columnconfigure(1, weight=1)
        ttk.Label(row2, text="原始帧(hex)", style="Card.TLabel").grid(row=0, column=0, sticky="w", padx=(0, 6))
        self.raw_hex_var = tk.StringVar()
        ttk.Entry(row2, textvariable=self.raw_hex_var, font=FONT_MONO).grid(row=0, column=1, sticky="ew", padx=(0, 8))
        ttk.Button(row2, text="发送原始", command=self.send_raw).grid(row=0, column=2, padx=(0, 6))
        ttk.Button(row2, text="对选中帧回 ACK", command=self.ack_selected).grid(row=0, column=3, padx=(0, 12))
        self.send_status = ttk.Label(row2, text="", style="Muted.TLabel")
        self.send_status.grid(row=0, column=4, sticky="e")

    def _update_local_ips(self) -> None:
        ips = local_ipv4_list()
        self.local_ip_label.configure(
            text="本机 IPv4：%s    提示：设备网页 → 平台设置 → 服务器1地址 填本机 IP，端口 6012；"
                 "设备是主动连接方，本工具需先启动监听。" % (" / ".join(ips) if ips else "未获取到"))

    # ---- 连接 ----
    def start_link(self) -> None:
        mode = "server" if self.mode_var.get().startswith("TCP 服务器") else "client"
        host = self.host_var.get().strip() or "0.0.0.0"
        try:
            port = int(self.port_var.get().strip())
            if not (1 <= port <= 65535):
                raise ValueError
        except ValueError:
            messagebox.showerror(APP_NAME, "端口必须是 1~65535")
            return

        if mode == "server":
            self.app.server = TcpServer(self.app.events)
            self.app.server.start(host, port)
        else:
            self.app.client = TcpClient(self.app.events)
            self.app.client.connect(host, port)
            self._refresh_conn_state()

    def stop_link(self) -> None:
        if self.app.server:
            self.app.server.stop()
            self.app.server = None
        if self.app.client:
            self.app.client.disconnect()
            self.app.client = None
        self._refresh_conn_state()

    def _refresh_conn_state(self) -> None:
        if self.app.server and self.app.server.running:
            self.conn_state.configure(text="● 监听中", fg=GREEN)
            self.btn_start.configure(state="disabled")
            self.btn_stop.configure(state="normal")
            self.app.set_link_status("监听中，等待设备连接")
        elif self.app.client and self.app.client.running:
            self.conn_state.configure(text="● 已连接", fg=GREEN)
            self.btn_start.configure(state="disabled")
            self.btn_stop.configure(state="normal")
            self.app.set_link_status("已连接 %s" % _fmt_addr(self.app.client.peer))
        else:
            self.conn_state.configure(text="● 未启动", fg=MUTED)
            self.btn_start.configure(state="normal")
            self.btn_stop.configure(state="disabled")
            self.app.set_link_status("未连接")

    # ---- 报文记录 ----
    def add_record(self, rec: FrameRecord) -> None:
        self.app.records.append(rec)
        iid = str(rec.idx)
        tag = rec.direction if rec.direction in ("RX", "TX", "SYS") else "SYS"
        if rec.error:
            tag = "ERR"
        self.tree.insert("", "end", iid=iid, tags=(tag,), values=(
            rec.ts[11:], rec.direction, rec.kind, rec.length, rec.summary))
        if self.follow_var.get():
            self.tree.see(iid)
        self.app.update_counts()

    def clear_records(self) -> None:
        self.tree.delete(*self.tree.get_children())
        self.app.records.clear()
        self.tab_parsed.clear()
        self.tab_plain.clear()
        self.tab_cipher.clear()
        self.tab_raw.clear()
        self.detail_title.configure(text="选择左侧报文查看详情")
        self.app.update_counts()

    def _on_select(self, _event=None) -> None:
        sel = self.tree.selection()
        if not sel:
            return
        try:
            idx = int(sel[0])
        except ValueError:
            return
        if 0 <= idx < len(self.app.records):
            self.show_record(self.app.records[idx])

    def show_record(self, rec: FrameRecord) -> None:
        self.detail_title.configure(
            text="%s  %s  %s  %d 字节" % (rec.ts, rec.direction, rec.kind, rec.length))
        parsed = rec.parsed
        lines: List[str] = []
        if rec.decrypt:
            d = rec.decrypt
            lines.append("解密：%s / %s%s" % (d.alg, d.mode,
                                             "" if d.padding_ok is not False else "（填充异常）"))
            if d.note:
                lines.append("说明：%s" % d.note)
            lines.append("")
        if rec.error:
            lines.append("错误：%s" % rec.error)
            lines.append("")
        if parsed:
            lines.append(format_parsed(parsed))
        else:
            lines.append(rec.summary)
        if rec.note:
            lines.append("")
            lines.append(rec.note)
        self.tab_parsed.set("\n".join(lines))

        if rec.plain:
            text = rec.plain.decode("utf-8", "replace")
            self.tab_plain.set("文本预览：\n%s\n\n十六进制：\n%s" % (text, hex_dump(rec.plain)))
        else:
            self.tab_plain.set("（无明文）")

        cipher = rec.decrypt.cipher if rec.decrypt else b""
        self.tab_cipher.set(hex_dump(cipher) if cipher else "（未加密 / 无密文）")

        raw_lines = []
        if rec.direction == "RX" and rec.decrypt and rec.decrypt.b64:
            raw_lines.append("Base64：")
            raw_lines.append(rec.decrypt.b64)
            raw_lines.append("")
        raw_lines.append("原始字节：")
        raw_lines.append(hex_dump(rec.raw))
        self.tab_raw.set("\n".join(raw_lines))

    def export_records(self) -> None:
        if not self.app.records:
            messagebox.showinfo(APP_NAME, "还没有报文")
            return
        path = filedialog.asksaveasfilename(
            title="导出捕获记录", defaultextension=".txt",
            initialfile="crypto_capture_%s.txt" % datetime.now().strftime("%Y%m%d_%H%M%S"),
            filetypes=[("文本", "*.txt"), ("全部", "*.*")])
        if not path:
            return
        lines: List[str] = []
        lines.append("加密通信测试工具捕获记录  %s" % _now())
        lines.append("参数：%s" % self.app.params.summary())
        lines.append("")
        for rec in self.app.records:
            lines.append("=" * 90)
            lines.append("[%s] %s %s %s %d字节  %s" % (
                rec.ts, rec.direction, rec.kind, _fmt_addr(rec.addr), rec.length, rec.summary))
            if rec.error:
                lines.append("错误: %s" % rec.error)
            if rec.decrypt:
                d = rec.decrypt
                lines.append("解密: %s/%s padding=%s %s" % (d.alg, d.mode, d.padding_ok, d.note))
            if rec.plain:
                lines.append("明文(hex): %s" % rec.plain.hex(" ").upper())
                lines.append("明文(text): %s" % rec.plain.decode("utf-8", "replace"))
            if rec.parsed:
                lines.append(format_parsed(rec.parsed))
            lines.append("原始(hex): %s" % rec.raw.hex(" ").upper())
            lines.append("")
        try:
            Path(path).write_text("\n".join(lines), encoding="utf-8")
            messagebox.showinfo(APP_NAME, "已导出：%s" % path)
        except OSError as exc:
            messagebox.showerror(APP_NAME, "导出失败：%s" % exc)

    # ---- 下发 ----
    def _selected_cmd(self) -> int:
        text = self.cmd_var.get().strip()
        m = re.match(r"0x([0-9A-Fa-f]{2})", text)
        if not m:
            raise ValueError("请选择指令")
        return int(m.group(1), 16)

    def apply_template(self) -> None:
        try:
            cmd = self._selected_cmd()
            dev_id = _parse_int(self.dev_id_var.get(), 16, 1)
        except ValueError as exc:
            messagebox.showerror(APP_NAME, str(exc))
            return
        payload = b""
        if cmd == 0xB1:
            payload = int(time.time()).to_bytes(4, "big")
        elif cmd == 0xA8:
            payload = (dev_id & 0xFFFFFF).to_bytes(3, "big")
        elif cmd in COMMAND_TEMPLATES:
            payload = COMMAND_TEMPLATES[cmd][1]
            if cmd == 0xE8:
                payload = bytes([192, 168, 1, 1])
        self.payload_var.set(payload.hex(" ").upper())
        self.send_status.configure(text="已套用模板：%s" % COMMAND_NAMES.get(cmd, ""))

    def send_command(self) -> None:
        try:
            cmd = self._selected_cmd()
            dev_id = _parse_int(self.dev_id_var.get(), 16, 1)
            qn1 = _parse_int(self.qn1_var.get(), 16, 0) & 0xFFFFFFFF
            qn2 = _parse_int(self.qn2_var.get(), 16, 0) & 0xFFFFFFFF
            payload = _parse_hex_payload(self.payload_var.get())
        except ValueError as exc:
            messagebox.showerror(APP_NAME, str(exc))
            return

        danger = COMMAND_TEMPLATES.get(cmd, ("", b"", False))[2]
        if danger:
            if not messagebox.askyesno(APP_NAME, "0x%02X %s 可能导致设备重启/断链，确认发送？" %
                                       (cmd, COMMAND_NAMES.get(cmd, ""))):
                return
        try:
            frame = build_platform_frame(dev_id, cmd, payload, qn1=qn1, qn2=qn2)
        except ValueError as exc:
            messagebox.showerror(APP_NAME, str(exc))
            return
        if self.app.send_bytes(frame, note="下发 0x%02X %s" % (cmd, COMMAND_NAMES.get(cmd, ""))):
            self.send_status.configure(text="已发送 0x%02X，%d 字节" % (cmd, len(frame)))
        else:
            self.send_status.configure(text="发送失败：未连接设备")
            messagebox.showwarning(APP_NAME, "未连接设备，请先启动监听并等待设备连入")

    def send_raw(self) -> None:
        try:
            data = _parse_hex_payload(self.raw_hex_var.get())
        except ValueError as exc:
            messagebox.showerror(APP_NAME, str(exc))
            return
        if not data:
            messagebox.showwarning(APP_NAME, "请输入原始帧 hex")
            return
        if self.app.send_bytes(data, note="原始帧"):
            self.send_status.configure(text="已发送原始帧 %d 字节" % len(data))
        else:
            self.send_status.configure(text="发送失败：未连接设备")

    def ack_selected(self) -> None:
        sel = self.tree.selection()
        if not sel:
            messagebox.showinfo(APP_NAME, "请先在报文流中选中一帧")
            return
        rec = self.app.records[int(sel[0])]
        if not rec.parsed or rec.parsed.cmd is None:
            messagebox.showwarning(APP_NAME, "选中帧没有可识别的命令字")
            return
        if self.app.send_ack(rec.parsed, rec.addr_tuple, manual=True):
            self.send_status.configure(text="已回 ACK：cmd=0x%02X" % rec.parsed.cmd)


# ---------------------------------------------------------------------------
# 离线解析页
# ---------------------------------------------------------------------------

class OfflineTab(ttk.Frame):
    def __init__(self, master, app: "App"):
        super().__init__(master, padding=12)
        self.app = app
        self._build()

    def _build(self) -> None:
        self.columnconfigure(0, weight=1)
        self.rowconfigure(1, weight=1)

        head = card(self, "① 输入")
        head.grid(row=0, column=0, sticky="ew", pady=(0, 10))
        head.columnconfigure(1, weight=1)
        ttk.Label(head, text="粘贴 Base64 密文、Hex 密文或明文协议帧；工具会按当前参数解密并解析。",
                  style="Card.TLabel").grid(row=0, column=0, columnspan=3, sticky="w")
        ttk.Label(head, text="当前参数：", style="Card.TLabel").grid(row=1, column=0, sticky="w", pady=(6, 0))
        self.param_label = ttk.Label(head, text=self.app.params.summary(), style="Card.TLabel",
                                     font=FONT_UI_BOLD)
        self.param_label.grid(row=1, column=1, sticky="w", pady=(6, 0), padx=(4, 12))
        ttk.Button(head, text="刷新参数", command=self.refresh_param).grid(row=1, column=2, sticky="e")

        body = ttk.Panedwindow(self, orient=tk.HORIZONTAL)
        body.grid(row=1, column=0, sticky="nsew")

        left = card(body, "② 输入内容")
        left.columnconfigure(0, weight=1)
        left.rowconfigure(1, weight=1)
        body.add(left, weight=1)
        self.input = TextBox(left, font=FONT_MONO, height=18)
        self.input.grid(row=1, column=0, sticky="nsew")
        self.input.set("")

        tools = ttk.Frame(left, style="Card.TFrame")
        tools.grid(row=2, column=0, sticky="ew", pady=(8, 0))
        ttk.Button(tools, text="解析 / 解密", style="Accent.TButton",
                   command=self.do_parse).pack(side="left", padx=(0, 6))
        ttk.Button(tools, text="加密为上行帧", command=self.do_encrypt).pack(side="left", padx=(0, 6))
        ttk.Button(tools, text="载入示例", command=self.load_sample).pack(side="left", padx=(0, 6))
        ttk.Button(tools, text="清空", command=self.clear).pack(side="right")

        right = card(body, "③ 结果")
        right.columnconfigure(0, weight=1)
        right.rowconfigure(0, weight=1)
        body.add(right, weight=1)
        self.out = ttk.Notebook(right)
        self.out.grid(row=0, column=0, sticky="nsew")
        self.out_parsed = TextBox(self.out, font=FONT_UI_SM)
        self.out_plain = TextBox(self.out, font=FONT_MONO)
        self.out_cipher = TextBox(self.out, font=FONT_MONO)
        self.out_raw = TextBox(self.out, font=FONT_MONO)
        self.out.add(self.out_parsed, text="解析结果")
        self.out.add(self.out_plain, text="明文")
        self.out.add(self.out_cipher, text="密文 Hex")
        self.out.add(self.out_raw, text="原始 / Base64")

    def refresh_param(self) -> None:
        self.param_label.configure(text=self.app.params.summary())

    def clear(self) -> None:
        self.input.clear()
        for w in (self.out_parsed, self.out_plain, self.out_cipher, self.out_raw):
            w.clear()

    def load_sample(self) -> None:
        samples = sorted((BASE_DIR / "samples").glob("*.txt")) if (BASE_DIR / "samples").exists() else []
        if not samples:
            messagebox.showinfo(APP_NAME, "samples 目录下没有示例文件")
            return
        path = filedialog.askopenfilename(title="选择示例", initialdir=str(BASE_DIR / "samples"),
                                          filetypes=[("文本", "*.txt"), ("全部", "*.*")])
        if not path:
            return
        try:
            text = Path(path).read_text(encoding="utf-8")
            self.input.set(_strip_comment_lines(text))
            self.refresh_param()
        except OSError as exc:
            messagebox.showerror(APP_NAME, str(exc))

    def _read_input(self) -> Tuple[bytes, str]:
        text = self.input.get().strip()
        if not text:
            raise ValueError("请输入内容")
        text = _strip_comment_lines(text)
        compact = re.sub(r"\s+", "", text)
        if re.fullmatch(r"[0-9A-Fa-f]+", compact) and len(compact) % 2 == 0 and len(compact) >= 16:
            return bytes.fromhex(compact), "hex"
        return text.encode("utf-8"), "text"

    def do_parse(self) -> None:
        try:
            raw, fmt = self._read_input()
            # Hex 输入先转成字节，再按“明文/密文”判断
            if fmt == "hex":
                data = raw
                if data.startswith((b"##", b"{", b"\x0f\x0f", b"\xf0\xf0")):
                    plain = data
                    dr = None
                else:
                    dr = decrypt_frame(self.app.params, data, auto=self.app.auto_decrypt_var.get(), force=True)
                    plain = dr.plain
            else:
                text = raw.decode("utf-8", "replace")
                if text.strip().startswith(("##", "{", "0F 0F", "0f 0f")):
                    plain = raw
                    dr = None
                else:
                    dr = decrypt_frame(self.app.params, raw, auto=self.app.auto_decrypt_var.get())
                    plain = dr.plain
            parsed = parse_frame(plain)
        except Exception as exc:
            messagebox.showerror(APP_NAME, "解析失败：\n%s" % exc)
            return

        lines = []
        if dr:
            lines.append("解密：%s / %s%s" % (dr.alg, dr.mode,
                                             "" if dr.padding_ok is not False else "（填充异常）"))
            if dr.note:
                lines.append("说明：%s" % dr.note)
            lines.append("")
        lines.append(format_parsed(parsed))
        self.out_parsed.set("\n".join(lines))
        self.out_plain.set("文本预览：\n%s\n\n十六进制：\n%s" %
                           (plain.decode("utf-8", "replace"), hex_dump(plain)))
        self.out_cipher.set(hex_dump(dr.cipher) if dr and dr.cipher else "（明文，无密文）")
        raw_lines = []
        if dr and dr.b64:
            raw_lines += ["Base64：", dr.b64, ""]
        raw_lines += ["原始字节：", hex_dump(dr.cipher if dr and dr.cipher else plain)]
        self.out_raw.set("\n".join(raw_lines))

    def do_encrypt(self) -> None:
        text = _strip_comment_lines(self.input.get())
        if not text:
            messagebox.showwarning(APP_NAME, "请输入要加密的明文（协议帧文本）")
            return
        # 支持 "hex:..." 形式
        try:
            if text.lower().startswith("hex:"):
                plain = _parse_hex_payload(text[4:])
            else:
                plain = text.encode("utf-8")
            res = encrypt_frame(self.app.params, plain)
        except Exception as exc:
            messagebox.showerror(APP_NAME, "加密失败：\n%s" % exc)
            return
        self.out_parsed.set("加密完成\n\n%s\n\n密文长度：%d 字节\nBase64 长度：%d\n末尾分隔符：\\n (0x0A)" %
                            (res.info, len(res.cipher), len(res.b64)))
        self.out_plain.set(plain.decode("utf-8", "replace"))
        self.out_cipher.set(hex_dump(res.cipher) if res.cipher else "（未加密）")
        self.out_raw.set("发送内容（Base64 + 换行）：\n%s\n\n纯 Base64：\n%s" %
                         (res.data.decode("ascii", "replace"), res.b64))


# ---------------------------------------------------------------------------
# 参数页
# ---------------------------------------------------------------------------

class ParamsTab(ttk.Frame):
    def __init__(self, master, app: "App"):
        super().__init__(master, padding=12)
        self.app = app
        self._build()
        self.load_from_params(self.app.params)
        self.update_info()

    def _build(self) -> None:
        self.columnconfigure(0, weight=1)
        self.rowconfigure(1, weight=1)

        head = card(self, "与设备网页“加密配置”一一对应")
        head.grid(row=0, column=0, sticky="ew", pady=(0, 10))
        ttk.Label(head, style="Card.TLabel", text=(
            "设备端路径：设备网页 http://<设备IP>/ → 加密配置 → 保存。"
            "V3.61 起固件只支持 SM4，需要 LKT4305 芯片在线；"
            "工具里的 AES/RSA 仅用于解析 V3.60 及以前的旧抓包。")).pack(anchor="w")

        body = ttk.Panedwindow(self, orient=tk.HORIZONTAL)
        body.grid(row=1, column=0, sticky="nsew")

        form_card = card(body, "参数")
        form_card.columnconfigure(1, weight=1)
        body.add(form_card, weight=3)

        self.enable_var = tk.StringVar()
        self.alg_var = tk.StringVar()
        self.mode_var = tk.StringVar()
        self.key_var = tk.StringVar()
        self.iv_var = tk.StringVar()
        self.n_var = tk.StringVar()
        self.e_var = tk.StringVar()
        self.d_var = tk.StringVar()

        rows = [
            ("加密使能", self.enable_var, "combo", ["开启", "关闭"]),
            ("加密算法", self.alg_var, "combo", ["AES", "SM4", "RSA", "关闭"]),
            ("加密模式", self.mode_var, "combo", ["ECB", "CBC"]),
            ("SM4 密钥 (32 hex)", self.key_var, "entry", None),
            ("CBC 初始向量 IV (32 hex)", self.iv_var, "entry", None),
            ("RSA 模数 N (hex，旧版)", self.n_var, "entry", None),
            ("RSA 公钥指数 E (hex，旧版)", self.e_var, "entry", None),
            ("RSA 私钥 D (hex，旧版解析)", self.d_var, "entry", None),
        ]
        for i, (label, var, kind, values) in enumerate(rows):
            ttk.Label(form_card, text=label, style="Card.TLabel").grid(
                row=i, column=0, sticky="w", pady=4, padx=(0, 10))
            if kind == "combo":
                w = ttk.Combobox(form_card, textvariable=var, values=values, state="readonly", width=14)
            else:
                w = ttk.Entry(form_card, textvariable=var, font=FONT_MONO)
            w.grid(row=i, column=1, sticky="ew", pady=4)

        btns = ttk.Frame(form_card, style="Card.TFrame")
        btns.grid(row=len(rows), column=0, columnspan=2, sticky="ew", pady=(12, 0))
        ttk.Button(btns, text="应用参数", style="Accent.TButton",
                   command=self.apply).pack(side="left", padx=(0, 6))
        ttk.Button(btns, text="保存 JSON", command=self.save_json).pack(side="left", padx=(0, 6))
        ttk.Button(btns, text="加载 JSON", command=self.load_json).pack(side="left", padx=(0, 6))
        ttk.Button(btns, text="恢复默认", command=self.reset_default).pack(side="left")

        preset = ttk.Frame(form_card, style="Card.TFrame")
        preset.grid(row=len(rows) + 1, column=0, columnspan=2, sticky="ew", pady=(8, 0))
        ttk.Label(preset, text="快速预设：", style="Card.TLabel").pack(side="left")
        ttk.Button(preset, text="SM4-ECB", command=lambda: self.preset("sm4_ecb")).pack(side="left", padx=2)
        ttk.Button(preset, text="SM4-CBC", command=lambda: self.preset("sm4_cbc")).pack(side="left", padx=2)
        ttk.Button(preset, text="AES-ECB(旧)", command=lambda: self.preset("aes_ecb")).pack(side="left", padx=2)
        ttk.Button(preset, text="AES-CBC(旧)", command=lambda: self.preset("aes_cbc")).pack(side="left", padx=2)

        rsa = ttk.Frame(form_card, style="Card.TFrame")
        rsa.grid(row=len(rows) + 2, column=0, columnspan=2, sticky="ew", pady=(8, 0))
        ttk.Label(rsa, text="RSA（旧版解析）：", style="Card.TLabel").pack(side="left")
        self.rsa_bits_var = tk.StringVar(value="1024")
        ttk.Combobox(rsa, textvariable=self.rsa_bits_var, values=["512", "768", "1024"],
                     state="readonly", width=6).pack(side="left", padx=(0, 6))
        self.btn_gen = ttk.Button(rsa, text="生成密钥对", command=self.generate_rsa)
        self.btn_gen.pack(side="left", padx=(0, 6))
        ttk.Button(rsa, text="导入 PEM", command=self.import_pem).pack(side="left", padx=(0, 6))
        ttk.Button(rsa, text="导出私钥 PEM", command=self.export_private_pem).pack(side="left", padx=(0, 6))
        ttk.Button(rsa, text="导出公钥 PEM", command=self.export_public_pem).pack(side="left")

        info_card = card(body, "参数说明 / 派生信息")
        info_card.columnconfigure(0, weight=1)
        info_card.rowconfigure(0, weight=1)
        body.add(info_card, weight=2)
        self.info = TextBox(info_card, font=FONT_UI_SM, height=20)
        self.info.grid(row=0, column=0, sticky="nsew")
        self.status_label = ttk.Label(info_card, text="", style="Muted.TLabel")
        self.status_label.grid(row=1, column=0, sticky="w", pady=(8, 0))
        self._rsa_meta: Dict[str, Any] = {}

    # ---- 参数 <-> UI ----
    def load_from_params(self, p: CryptoParams) -> None:
        self.enable_var.set("开启" if p.enable else "关闭")
        self.alg_var.set("关闭" if p.alg == ALG_OFF else p.alg)
        self.mode_var.set(p.mode)
        self.key_var.set(p.key_hex)
        self.iv_var.set(p.iv_hex)
        self.n_var.set(p.rsa_n_hex)
        self.e_var.set(p.rsa_e_hex)
        self.d_var.set(p.rsa_d_hex)

    def _ui_to_params(self) -> CryptoParams:
        alg = self.alg_var.get().strip()
        if alg == "关闭":
            alg = ALG_OFF
        p = CryptoParams(
            enable=(self.enable_var.get() == "开启"),
            alg=alg,
            mode=self.mode_var.get().strip() or MODE_ECB,
            key_hex=re.sub(r"\s+", "", self.key_var.get()),
            iv_hex=re.sub(r"\s+", "", self.iv_var.get()),
            rsa_n_hex=re.sub(r"\s+", "", self.n_var.get()),
            rsa_e_hex=re.sub(r"\s+", "", self.e_var.get()),
            rsa_d_hex=re.sub(r"\s+", "", self.d_var.get()),
            auto=self.app.auto_decrypt_var.get(),
        )
        return p

    def apply(self, silent: bool = False) -> None:
        try:
            p = self._ui_to_params()
            errors = p.validate(for_decrypt=(p.alg == ALG_RSA and bool(p.rsa_d_hex)))
            if errors:
                messagebox.showerror(APP_NAME, "参数不合法：\n• " + "\n• ".join(errors))
                return
            if p.alg == ALG_RSA:
                k = (p.rsa_bits() + 7) // 8
                if k < 64 or k > 128:
                    messagebox.showerror(APP_NAME, "设备端 RSA 仅支持 512~1024 bit（64~128 字节模数）")
                    return
                if not p.rsa_d_hex:
                    if not messagebox.askyesno(APP_NAME, "只配置了公钥 N/E，工具可以加密但不能解密 RSA 数据。\n继续应用？"):
                        return
        except Exception as exc:
            messagebox.showerror(APP_NAME, "参数错误：\n%s" % exc)
            return

        self.app.params = p
        self.update_info()
        if not silent:
            self.status_label.configure(text="✔ 参数已应用 %s" % datetime.now().strftime("%H:%M:%S"))
        self.app.on_params_changed()

    def update_info(self) -> None:
        p = self._ui_to_params()
        lines = []
        lines.append("当前配置")
        lines.append("-" * 46)
        lines.append("使能：%s    算法：%s    模式：%s" % (
            "开启" if p.enable else "关闭", p.alg, p.mode if p.alg != ALG_RSA else "PKCS#1（忽略）"))
        if p.alg in (ALG_AES, ALG_SM4):
            try:
                key = p.key()
                lines.append("密钥：%d 字节  %s" % (len(key), bytes_to_hex(key, " ")))
            except CryptoError:
                lines.append("密钥：格式不正确（需要 32 个 hex 字符）")
            if p.mode == MODE_CBC:
                try:
                    iv = p.iv()
                    lines.append("IV  ：%d 字节  %s" % (len(iv), bytes_to_hex(iv, " ")))
                except CryptoError:
                    lines.append("IV  ：格式不正确（需要 32 个 hex 字符）")
            lines.append("")
            lines.append("算法细节")
            lines.append("-" * 46)
            lines.append("• %s-128，分组 16 字节，PKCS#7 填充（整块也补一整块 0x10）" % p.alg)
            lines.append("• 密文 -> 标准 Base64 -> 追加 '\\n'（0x0A）作为帧分隔")
            if p.alg == ALG_SM4:
                lines.append("• 设备端 SM4 由 LKT4305-GM 芯片完成；芯片离线时设备会丢帧")
        elif p.alg == ALG_RSA:
            lines.append("")
            lines.append("RSA 细节")
            lines.append("-" * 46)
            try:
                n = p.rsa_n()
                bits = n.bit_length()
                k = (bits + 7) // 8
                lines.append("模数 N：%d bit，k=%d 字节" % (bits, k))
                lines.append("单块明文上限：k-11 = %d 字节" % (k - 11))
                lines.append("每块密文：%d 字节；密文总长必须是 %d 的整数倍" % (k, k))
                lines.append("填充：PKCS#1 v1.5 type 2（00 02 PS 00 M）")
                lines.append("设备端只用 N/E 加密；平台侧解密需要 D 或私钥 PEM")
            except Exception:
                lines.append("N 格式不正确")
        else:
            lines.append("")
            lines.append("加密已关闭：设备按原样发送明文协议帧。")
        lines.append("")
        lines.append("设备端对应字段（网页“加密配置”）")
        lines.append("-" * 46)
        lines.append("加密使能  crypto_en     0=关闭 1=开启")
        lines.append("加密算法  crypto_alg    0=关闭 1=SM4（V3.61 起只有 SM4）")
        lines.append("加密模式  crypto_mode   0=ECB 1=CBC")
        lines.append("密钥/IV    crypto_key/crypto_iv   32 个 hex 字符")
        lines.append("RSA       V3.61 已删除；工具里的 N/E/D 仅用于解析旧抓包")
        self.info.set("\n".join(lines))

    # ---- 操作 ----
    def reset_default(self) -> None:
        p = default_params()
        p.enable = True
        self.load_from_params(p)
        self.apply()

    def preset(self, name: str) -> None:
        p = CryptoParams(enable=True, alg=ALG_AES, mode=MODE_ECB,
                         key_hex=DEFAULT_KEY_HEX, iv_hex=ZERO_IV_HEX)
        if name == "aes_cbc":
            p.mode = MODE_CBC
            p.iv_hex = "000102030405060708090a0b0c0d0e0f"
        elif name == "sm4_ecb":
            p.alg = ALG_SM4
            p.mode = MODE_ECB
            p.key_hex = DEFAULT_KEY_HEX
            p.iv_hex = ZERO_IV_HEX
        elif name == "sm4_cbc":
            p.alg = ALG_SM4
            p.mode = MODE_CBC
            p.key_hex = DEFAULT_KEY_HEX
            p.iv_hex = "000102030405060708090a0b0c0d0e0f"
        self.load_from_params(p)
        self.apply()

    def save_json(self) -> None:
        path = filedialog.asksaveasfilename(title="保存加密参数", defaultextension=".json",
                                            initialfile="crypto_params.json",
                                            filetypes=[("JSON", "*.json")])
        if not path:
            return
        try:
            Path(path).write_text(json.dumps(self._ui_to_params().to_dict(),
                                             ensure_ascii=False, indent=2), encoding="utf-8")
            self.status_label.configure(text="已保存：%s" % path)
        except OSError as exc:
            messagebox.showerror(APP_NAME, str(exc))

    def load_json(self) -> None:
        path = filedialog.askopenfilename(title="加载加密参数", filetypes=[("JSON", "*.json")])
        if not path:
            return
        try:
            data = json.loads(Path(path).read_text(encoding="utf-8"))
            self.load_from_params(CryptoParams.from_dict(data))
            self.apply()
            self.status_label.configure(text="已加载：%s" % path)
        except Exception as exc:
            messagebox.showerror(APP_NAME, "加载失败：%s" % exc)

    def generate_rsa(self) -> None:
        bits = int(self.rsa_bits_var.get())
        self.btn_gen.configure(state="disabled", text="生成中…")
        self.status_label.configure(text="正在生成 RSA-%d 密钥，请稍候…" % bits)

        def work():
            try:
                kp = generate_rsa_keypair(bits)
                self.app.events.put(("rsa_done", (kp, None)))
            except Exception as exc:
                self.app.events.put(("rsa_done", (None, str(exc))))

        threading.Thread(target=work, daemon=True).start()

    def on_rsa_done(self, payload) -> None:
        kp, err = payload
        self.btn_gen.configure(state="normal", text="生成密钥对")
        if err or not kp:
            self.status_label.configure(text="生成失败：%s" % err)
            messagebox.showerror(APP_NAME, "生成失败：%s" % err)
            return
        n, e, d, p, q = kp["n"], kp["e"], kp["d"], kp["p"], kp["q"]
        k = (n.bit_length() + 7) // 8
        self.n_var.set("%0*X" % (k * 2, n))
        self.e_var.set("%X" % e)
        self.d_var.set("%0*X" % (k * 2, d))
        self._rsa_meta = {"n": n, "e": e, "d": d, "p": p, "q": q, "bits": kp["bits"]}
        self.alg_var.set("RSA")
        self.enable_var.set("开启")
        self.status_label.configure(text="已生成 RSA-%d 密钥对，私钥已填入 D" % kp["bits"])
        self.apply()

    def import_pem(self) -> None:
        path = filedialog.askopenfilename(title="导入 RSA PEM",
                                          filetypes=[("PEM", "*.pem *.key *.txt"), ("全部", "*.*")])
        if not path:
            return
        try:
            info = parse_rsa_pem(Path(path).read_text(encoding="utf-8", errors="replace"))
            n, e = int(info["n"]), int(info["e"])
            k = (n.bit_length() + 7) // 8
            self.n_var.set("%0*X" % (k * 2, n))
            self.e_var.set("%X" % e)
            if info.get("d"):
                self.d_var.set("%0*X" % (k * 2, int(info["d"])))
                self._rsa_meta = {"n": n, "e": e, "d": int(info["d"]),
                                  "p": info.get("p"), "q": info.get("q")}
            self.alg_var.set("RSA")
            self.status_label.configure(text="已导入：%s" % Path(path).name)
            self.apply()
        except Exception as exc:
            messagebox.showerror(APP_NAME, "导入失败：%s" % exc)

    def export_private_pem(self) -> None:
        try:
            n = int(re.sub(r"\s+", "", self.n_var.get()), 16)
            e = int(re.sub(r"\s+", "", self.e_var.get()), 16)
            d = int(re.sub(r"\s+", "", self.d_var.get()), 16)
            meta = self._rsa_meta
            p = meta.get("p") or 0
            q = meta.get("q") or 0
            if not p or not q:
                p, q = _recover_primes(n, e, d)
            pem = rsa_private_key_pem(n, e, d, p, q)
        except Exception as exc:
            messagebox.showerror(APP_NAME, "无法导出私钥：\n%s\n\n请使用“生成密钥对”或导入完整 PEM。" % exc)
            return
        path = filedialog.asksaveasfilename(title="导出私钥", defaultextension=".pem",
                                            initialfile="device_private.pem",
                                            filetypes=[("PEM", "*.pem")])
        if path:
            Path(path).write_text(pem, encoding="ascii")
            self.status_label.configure(text="已导出私钥：%s" % path)

    def export_public_pem(self) -> None:
        try:
            n = int(re.sub(r"\s+", "", self.n_var.get()), 16)
            e = int(re.sub(r"\s+", "", self.e_var.get()), 16)
            pem = rsa_public_key_pem(n, e)
        except Exception as exc:
            messagebox.showerror(APP_NAME, "无法导出公钥：%s" % exc)
            return
        path = filedialog.asksaveasfilename(title="导出公钥", defaultextension=".pem",
                                            initialfile="device_public.pem",
                                            filetypes=[("PEM", "*.pem")])
        if path:
            Path(path).write_text(pem, encoding="ascii")
            self.status_label.configure(text="已导出公钥：%s" % path)


def _recover_primes(n: int, e: int, d: int) -> Tuple[int, int]:
    """由 (n,e,d) 恢复 p,q，用于把 N/E/D 导出成完整 PEM。"""
    k = d * e - 1
    if k <= 0 or k % 2:
        raise ValueError("e*d-1 不是正偶数")
    t = 0
    r = k
    while r % 2 == 0:
        t += 1
        r //= 2
    for g in range(2, 100):
        y = pow(g, r, n)
        if y in (1, n - 1):
            continue
        for _ in range(t):
            x = pow(y, 2, n)
            if x == 1:
                p = math.gcd(y - 1, n)
                if 1 < p < n:
                    return p, n // p
                break
            y = x
    raise ValueError("无法从 N/E/D 恢复素数，请导入完整私钥 PEM")


# ---------------------------------------------------------------------------
# 自检页
# ---------------------------------------------------------------------------

class SelfTestTab(ttk.Frame):
    def __init__(self, master, app: "App"):
        super().__init__(master, padding=12)
        self.app = app
        self._build()

    def _build(self) -> None:
        self.columnconfigure(0, weight=1)
        self.rowconfigure(1, weight=1)
        head = card(self, "算法自检（标准测试向量 + 协议回环）")
        head.grid(row=0, column=0, sticky="ew", pady=(0, 10))
        ttk.Label(head, style="Card.TLabel", text=(
            "用于确认工具自身的 AES/SM4/RSA/CRC8 实现正确，以及加密->Base64->解密->组包链路可回环。"
        )).pack(side="left")
        self.btn = ttk.Button(head, text="运行自检", style="Accent.TButton", command=self.run)
        self.btn.pack(side="right")

        card2 = card(self, "结果")
        card2.grid(row=1, column=0, sticky="nsew")
        card2.columnconfigure(0, weight=1)
        card2.rowconfigure(0, weight=1)
        cols = ("name", "expect", "actual", "result")
        self.tree = ttk.Treeview(card2, columns=cols, show="headings")
        self.tree.heading("name", text="测试项")
        self.tree.heading("expect", text="期望")
        self.tree.heading("actual", text="实际")
        self.tree.heading("result", text="结果")
        self.tree.column("name", width=230)
        self.tree.column("expect", width=330)
        self.tree.column("actual", width=330)
        self.tree.column("result", width=70, anchor="center")
        self.tree.tag_configure("pass", foreground=GREEN)
        self.tree.tag_configure("fail", foreground=RED)
        ys = ttk.Scrollbar(card2, orient="vertical", command=self.tree.yview)
        self.tree.configure(yscrollcommand=ys.set)
        self.tree.grid(row=0, column=0, sticky="nsew")
        ys.grid(row=0, column=1, sticky="ns")
        self.summary = ttk.Label(card2, text="点击“运行自检”开始", style="Card.TLabel")
        self.summary.grid(row=1, column=0, columnspan=2, sticky="w", pady=(8, 0))

    def run(self) -> None:
        self.btn.configure(state="disabled", text="运行中…")
        self.tree.delete(*self.tree.get_children())
        self.summary.configure(text="正在运行，RSA 密钥生成可能需要几秒…")

        def work():
            results = []
            try:
                for name, expect, actual, ok in selftest_vectors():
                    results.append((name, expect, actual, ok))
                ok, info = selftest_rsa(512)
                results.append(("RSA-512 生成 + PKCS#1 v1.5 回环", "通过", info, ok))
                # 协议回环
                try:
                    frame = build_binary_frame(1, 0xFF, b"\x01")
                    p = parse_frame(frame)
                    results.append(("二进制帧组包/解析/CRC", "心跳包 CRC 正确",
                                    "%s CRC=%s" % (p.summary, p.crc_ok), p.crc_ok is True))
                    ack = build_ack_frame(1, 0xE2, 0, 0, 0x01)
                    pa = parse_frame(ack, ack_hint=True)
                    results.append(("平台 ACK 帧头/解析", "F0F0 + ACK 成功",
                                    "%s %s" % (ack[:2].hex().upper(), pa.summary),
                                    ack[:2] == b"\xf0\xf0" and pa.crc_ok is True))
                except Exception as exc:
                    results.append(("二进制帧组包/解析/CRC", "通过", str(exc), False))
                # 加解密回环
                plain = "##0000QN=0;TID=000001;VER=11;DEVTYPE=0403;CP=&&&&&&&&22##".encode()
                for alg, mode in (("AES", "ECB"), ("AES", "CBC"), ("SM4", "ECB"), ("SM4", "CBC")):
                    try:
                        p = CryptoParams(enable=True, alg=alg, mode=mode,
                                         key_hex=DEFAULT_KEY_HEX,
                                         iv_hex="000102030405060708090a0b0c0d0e0f")
                        enc = encrypt_frame(p, plain)
                        dec = decrypt_frame(p, enc.data)
                        results.append(("%s-%s 加密->Base64->解密" % (alg, mode),
                                        "明文一致", "一致" if dec.plain == plain else "不一致",
                                        dec.plain == plain))
                    except Exception as exc:
                        results.append(("%s-%s 加密->Base64->解密" % (alg, mode), "通过", str(exc), False))
            except Exception as exc:
                results.append(("自检异常", "通过", str(exc), False))
            self.app.events.put(("selftest_done", results))

        threading.Thread(target=work, daemon=True).start()

    def show_results(self, results) -> None:
        self.btn.configure(state="normal", text="运行自检")
        passed = sum(1 for r in results if r[3])
        for name, expect, actual, ok in results:
            self.tree.insert("", "end", tags=("pass" if ok else "fail",),
                             values=(name, expect, actual, "PASS" if ok else "FAIL"))
        self.summary.configure(text="完成：%d/%d 通过%s" % (
            passed, len(results), "" if passed == len(results) else "  ← 有失败项，请检查"))


# ---------------------------------------------------------------------------
# 帮助页
# ---------------------------------------------------------------------------

class HelpTab(ttk.Frame):
    def __init__(self, master, app: "App"):
        super().__init__(master, padding=12)
        self.app = app
        self.columnconfigure(0, weight=1)
        self.rowconfigure(0, weight=1)
        self.text = TextBox(self, font=FONT_UI_SM, wrap="word")
        self.text.grid(row=0, column=0, sticky="nsew")
        self.text.set(HELP_TEXT)


HELP_TEXT = """【1. 设备端参数在哪里设置】
设备网页 http://<设备IP>/ → “加密配置” → 填写 → 保存。
V3.61 起固件只保留 SM4(LKT4305)：保存后立即生效（写入 littlefs 的 crypto_param，
SM4 密钥同时写入芯片），无需重启。恢复出厂设置会删除 crypto_param，恢复为“加密关闭”。

【2. 参数对照表（V3.61+）】
  加密使能  开启/关闭        必须“开启”，且算法为 SM4
  加密算法  关闭 / SM4       只有 0/1；旧 AES(2)/RSA(3) 升级后映射为 SM4
  加密模式  ECB / CBC        CBC 需要 32 hex 的 IV
  密钥      32 个 hex 字符   16 字节；不能带 0x/空格
  IV        32 个 hex 字符   CBC 用；建议固定且平台一致

【3. 推荐起步配置】
  SM4-ECB：密钥 31323334353637383930616263646566（即 ASCII "1234567890abcdef"）
          模式 ECB，IV 全 0，需 LKT4305 芯片在线
  SM4-CBC：同上，IV 例如 000102030405060708090a0b0c0d0e0f

【4. 加密帧格式（设备 -> 平台）】
  明文协议帧（ASCII ##...##、JSON、二进制 0F0F）
    -> SM4（PKCS#7 填充）
    -> 标准 Base64（带 = 填充）
    -> 追加一个 '\\n'（0x0A）作为帧分隔
  注意：加密作用于所有上行帧，包括心跳 0xFF 和 RS485 透传 0xA7。
  平台必须先解密，再按明文首字节判断是 ASCII、JSON 还是二进制。

【5. 下行（平台 -> 设备）】
  当前固件没有下行解密路径，平台下发命令必须使用明文 F0F0 二进制帧：
  F0 F0 | ver(11) | devtype(04 03) | id(3) | cmd | qn1(4) | qn2(4) | len | payload | crc8 | FF FF
  CRC8：poly=0x07，init=0，覆盖 ver..payload。
  设备 ACK 的 payload 为 1 字节错误码，0x01 表示成功（不是 0x00）。

【6. 常见问题】
  • 设备连不上平台：先启动本工具监听，确认设备网页“平台设置”的服务器1地址/端口指向本机。
  • 收到 Base64 但解密失败：模式/密钥/IV 不一致；勾选“自动识别算法”可辅助判断 ECB/CBC。
  • 填充无效：多半是 ECB/CBC 或密钥错。
  • SM4 丢帧：设备端加密芯片离线（网页显示“离线”），所有帧会被丢弃，不回退明文。
  • 设备反复重连：平台没有回 ACK；勾选“自动 ACK”（心跳 0xFF / 上报 0xE2 必须回）。
  • 只想看明文：设备网页把“加密使能”改为关闭，工具会按明文显示。

【7. 旧版兼容与安全提醒】
  • 工具里的 AES/RSA 仅用于解析 V3.60 及以前的旧抓包；新设备不需要。
  • CBC 无 MAC，存在密文篡改风险；生产可考虑 SM4-GCM/HMAC（需固件协议配合）。
  • 密钥目前明文存 littlefs；生产建议加密存储/OTP。
  • SM4 密钥写入依赖芯片在线；芯片离线时保存会跳过写密钥，网页仍显示 saved。
"""


# ---------------------------------------------------------------------------
# 主窗口
# ---------------------------------------------------------------------------

class App(tk.Tk):
    def __init__(self):
        super().__init__()
        self.title("%s v%s" % (APP_NAME, APP_VERSION))
        self.geometry("1360x840")
        self.minsize(1180, 720)
        self.configure(bg=BG)
        self._center_window()
        self._setup_style()

        self.cfg = load_config()
        self.records: List[FrameRecord] = []
        self.events: "queue.Queue" = queue.Queue()
        self.server: Optional[TcpServer] = None
        self.client: Optional[TcpClient] = None
        self.active_addr = None
        self.params = CryptoParams.from_dict(self.cfg.get("params", {})) if self.cfg.get("params") else CryptoParams(
            enable=True, alg=ALG_SM4, mode=MODE_ECB, key_hex=DEFAULT_KEY_HEX, iv_hex=ZERO_IV_HEX)
        # 保证工具默认参数可用
        if not self.params.key_hex:
            self.params.key_hex = DEFAULT_KEY_HEX

        self.auto_decrypt_var = tk.BooleanVar(value=bool(self.cfg.get("auto_decrypt", False)))
        self.auto_ack_var = tk.BooleanVar(value=bool(self.cfg.get("auto_ack", True)))

        self._build_header()
        self._build_statusbar()
        self._build_body()
        self.protocol("WM_DELETE_WINDOW", self.on_close)
        self.after(80, self._poll_events)
        self.after(200, self._refresh_local_ips)

    def _center_window(self) -> None:
        self.update_idletasks()
        sw, sh = self.winfo_screenwidth(), self.winfo_screenheight()
        w = min(1360, max(1100, sw - 40))
        h = min(840, max(680, sh - 90))
        x = max(0, (sw - w) // 2)
        y = max(0, (sh - h) // 2 - 20)
        self.geometry("%dx%d+%d+%d" % (w, h, x, y))

    def _setup_style(self) -> None:
        style = ttk.Style(self)
        try:
            style.theme_use("clam")
        except tk.TclError:
            pass
        style.configure(".", font=FONT_UI, background=BG, foreground=TEXT)
        style.configure("TFrame", background=BG)
        style.configure("Card.TFrame", background=CARD)
        style.configure("TLabel", background=BG, foreground=TEXT)
        style.configure("Card.TLabel", background=CARD, foreground=TEXT)
        style.configure("Muted.TLabel", background=CARD, foreground=MUTED)
        style.configure("TButton", padding=(11, 6), font=FONT_UI_SM)
        style.configure("Accent.TButton", background=ACCENT, foreground="#ffffff", borderwidth=0)
        style.map("Accent.TButton",
                  background=[("active", "#1a5fd0"), ("disabled", "#9dbcf0")],
                  foreground=[("disabled", "#eef4ff")])
        style.configure("Card.TLabelframe", background=CARD, bordercolor=BORDER,
                        relief="solid", borderwidth=1)
        style.configure("Card.TLabelframe.Label", background=CARD, foreground=ACCENT_DARK,
                        font=FONT_UI_BOLD)
        style.configure("TNotebook", background=BG, borderwidth=0)
        style.configure("TNotebook.Tab", padding=(18, 9), font=FONT_UI,
                        background="#dde5ee", foreground="#475569")
        style.map("TNotebook.Tab",
                  background=[("selected", CARD)],
                  foreground=[("selected", ACCENT_DARK)])
        style.configure("Treeview", background=CARD, fieldbackground=CARD,
                        rowheight=26, font=FONT_UI_SM, borderwidth=0)
        style.configure("Treeview.Heading", font=("Microsoft YaHei UI", 9, "bold"),
                        background="#e8eef6", foreground="#334155", relief="flat", padding=(6, 6))
        style.map("Treeview", background=[("selected", "#dbeafe")],
                  foreground=[("selected", "#0f172a")])
        style.configure("TCheckbutton", background=CARD, foreground=TEXT, font=FONT_UI_SM)
        style.configure("TEntry", fieldbackground="#ffffff", padding=4)
        style.configure("TCombobox", fieldbackground="#ffffff", padding=4)

    def _build_header(self) -> None:
        header = tk.Frame(self, bg=NAVY, height=78)
        header.pack(fill="x")
        header.pack_propagate(False)
        left = tk.Frame(header, bg=NAVY)
        left.pack(side="left", padx=20, pady=12)
        tk.Label(left, text=APP_NAME, bg=NAVY, fg="#ffffff", font=FONT_TITLE).pack(anchor="w")
        tk.Label(left, text="雅江升级 · 平台侧 SM4 解密 / 协议解析 / 通信测试（AES/RSA 仅旧数据兼容）",
                 bg=NAVY, fg="#9fb3c8", font=("Microsoft YaHei UI", 9)).pack(anchor="w", pady=(2, 0))

        right = tk.Frame(header, bg=NAVY)
        right.pack(side="right", padx=20)
        self.param_badge = tk.Label(right, text=self.params.summary(), bg="#12345c", fg="#dbeafe",
                                    font=("Microsoft YaHei UI", 9), padx=12, pady=5)
        self.param_badge.pack(side="right")

    def _build_body(self) -> None:
        self.notebook = ttk.Notebook(self)
        self.notebook.pack(fill="both", expand=True, padx=12, pady=(10, 6))
        self.comm_tab = CommTab(self.notebook, self)
        self.offline_tab = OfflineTab(self.notebook, self)
        self.params_tab = ParamsTab(self.notebook, self)
        self.selftest_tab = SelfTestTab(self.notebook, self)
        self.help_tab = HelpTab(self.notebook, self)
        self.notebook.add(self.comm_tab, text="通信测试")
        self.notebook.add(self.offline_tab, text="离线解析")
        self.notebook.add(self.params_tab, text="参数配置")
        self.notebook.add(self.selftest_tab, text="算法自检")
        self.notebook.add(self.help_tab, text="说明")

    def _build_statusbar(self) -> None:
        bar = tk.Frame(self, bg="#e3e9f1", height=28)
        bar.pack(fill="x", side="bottom")
        bar.pack_propagate(False)
        self.link_status = tk.Label(bar, text="未连接", bg="#e3e9f1", fg="#334155",
                                    font=("Microsoft YaHei UI", 9))
        self.link_status.pack(side="left", padx=12)
        self.count_status = tk.Label(bar, text="RX 0  TX 0  错误 0", bg="#e3e9f1", fg="#334155",
                                     font=("Microsoft YaHei UI", 9))
        self.count_status.pack(side="right", padx=12)
        tk.Label(bar, text="提示：设备是 TCP 客户端，本工具用“TCP 服务器”模式等待设备连入",
                 bg="#e3e9f1", fg="#64748b", font=("Microsoft YaHei UI", 9)).pack(side="left", padx=20)

    def _refresh_local_ips(self) -> None:
        try:
            self.comm_tab._update_local_ips()
        except Exception:
            pass

    def set_link_status(self, text: str) -> None:
        self.link_status.configure(text=text)

    def update_counts(self) -> None:
        rx = sum(1 for r in self.records if r.direction == "RX")
        tx = sum(1 for r in self.records if r.direction == "TX")
        err = sum(1 for r in self.records if r.error)
        self.count_status.configure(text="RX %d  TX %d  错误 %d" % (rx, tx, err))

    def on_params_changed(self) -> None:
        self.param_badge.configure(text=self.params.summary())
        self.offline_tab.refresh_param()
        self.save_cfg()

    def save_cfg(self) -> None:
        cfg = {
            "params": self.params.to_dict(),
            "auto_decrypt": bool(self.auto_decrypt_var.get()),
            "auto_ack": bool(self.auto_ack_var.get()),
            "mode": ("server" if self.comm_tab.mode_var.get().startswith("TCP 服务器") else "client")
            if hasattr(self, "comm_tab") else "server",
            "host": self.comm_tab.host_var.get() if hasattr(self, "comm_tab") else "0.0.0.0",
            "port": self.comm_tab.port_var.get() if hasattr(self, "comm_tab") else "6012",
            "dev_id": self.comm_tab.dev_id_var.get() if hasattr(self, "comm_tab") else "000001",
        }
        save_config(cfg)

    # ---- 收发 ----
    def _link_send(self, data: bytes, addr=None) -> bool:
        if self.server and self.server.running:
            target = addr or self.active_addr
            clients = self.server.client_list()
            if target not in clients:
                target = clients[-1] if clients else None
            if not target:
                return False
            return self.server.send(target, data)
        if self.client and self.client.running:
            return self.client.send(data)
        return False

    def send_bytes(self, data: bytes, addr=None, note: str = "") -> bool:
        ok = self._link_send(data, addr)
        if not ok:
            return False
        try:
            parsed = parse_frame(data, ack_hint=("ACK" in (note or "").upper()))
            summary = parsed.summary
            rec = FrameRecord(idx=len(self.records), ts=_now(), direction="TX",
                              kind=parsed.kind, summary="%s%s" % (note + " " if note else "", summary),
                              raw=data, plain=data, parsed=parsed,
                              addr=_fmt_addr(addr or self.active_addr),
                              addr_tuple=addr or self.active_addr)
        except Exception:
            rec = FrameRecord(idx=len(self.records), ts=_now(), direction="TX", kind="TX",
                              summary=note or "发送数据", raw=data, plain=data,
                              addr=_fmt_addr(addr or self.active_addr),
                              addr_tuple=addr or self.active_addr)
        self.comm_tab.add_record(rec)
        return True

    def send_ack(self, parsed: ParsedFrame, addr=None, manual: bool = False) -> bool:
        if parsed.cmd is None:
            return False
        dev_id = parsed.tid
        if dev_id is None:
            try:
                dev_id = _parse_int(self.comm_tab.dev_id_var.get(), 16, 1)
            except ValueError:
                dev_id = 1
        try:
            ack = build_ack_frame(dev_id, parsed.cmd, parsed.qn1, parsed.qn2, 0x01,
                                  parsed.ver if parsed.ver is not None else 0x11,
                                  parsed.devtype if parsed.devtype is not None else 0x0403)
        except Exception:
            return False
        return self.send_bytes(ack, addr=addr,
                               note="自动ACK" if not manual else "手动ACK")

    # ---- 事件 ----
    def _poll_events(self) -> None:
        try:
            while True:
                ev, payload = self.events.get_nowait()
                self._handle_event(ev, payload)
        except queue.Empty:
            pass
        try:
            self.after(80, self._poll_events)
        except tk.TclError:
            pass

    def _handle_event(self, ev: str, payload) -> None:
        try:
            if ev == "server_started":
                host, port = payload
                self.comm_tab.conn_state.configure(text="● 监听中", fg=GREEN)
                self.comm_tab.btn_start.configure(state="disabled")
                self.comm_tab.btn_stop.configure(state="normal")
                self.set_link_status("监听 %s:%s，等待设备连接" % (host, port))
            elif ev == "server_stopped":
                self.comm_tab.conn_state.configure(text="● 未启动", fg=MUTED)
                self.comm_tab.btn_start.configure(state="normal")
                self.comm_tab.btn_stop.configure(state="disabled")
                self.set_link_status("未连接")
            elif ev == "server_error":
                self.comm_tab.conn_state.configure(text="● 启动失败", fg=RED)
                self.comm_tab.btn_start.configure(state="normal")
                self.comm_tab.btn_stop.configure(state="disabled")
                self.set_link_status(str(payload))
                messagebox.showerror(APP_NAME, str(payload))
            elif ev == "client_connected":
                self.active_addr = payload
                self.comm_tab.conn_state.configure(text="● 设备已连接", fg=GREEN)
                self.comm_tab.btn_start.configure(state="disabled")
                self.comm_tab.btn_stop.configure(state="normal")
                self.set_link_status("设备已连接：%s" % _fmt_addr(payload))
                self._sys_record("设备连接：%s" % _fmt_addr(payload))
            elif ev == "client_disconnected":
                self._sys_record("设备断开：%s" % _fmt_addr(payload))
                if self.server and self.server.running:
                    self.comm_tab.conn_state.configure(text="● 监听中（无连接）", fg=AMBER)
                    self.set_link_status("监听中，等待设备连接")
                else:
                    self.comm_tab.conn_state.configure(text="● 未启动", fg=MUTED)
                    self.set_link_status("未连接")
                self.active_addr = None
            elif ev == "client_error":
                self._sys_record(str(payload))
                messagebox.showerror(APP_NAME, str(payload))
            elif ev == "frame":
                addr, raw = payload
                self.active_addr = addr
                self._process_rx(addr, raw)
            elif ev == "sent":
                pass
            elif ev == "selftest_done":
                self.selftest_tab.show_results(payload)
            elif ev == "rsa_done":
                self.params_tab.on_rsa_done(payload)
        except Exception:
            traceback.print_exc()

    def _sys_record(self, text: str) -> None:
        rec = FrameRecord(idx=len(self.records), ts=_now(), direction="SYS", kind="系统",
                          summary=text, raw=b"")
        self.comm_tab.add_record(rec)

    def _process_rx(self, addr, raw: bytes) -> None:
        ts = _now()
        plain = b""
        parsed = None
        dr = None
        err = ""
        note = ""
        try:
            is_b64 = bool(re.fullmatch(rb"[A-Za-z0-9+/=\s]+", raw.strip())) and \
                     not raw.strip().startswith((b"##", b"{", b"\x0f\x0f", b"\xf0\xf0"))
            if is_b64:
                dr = decrypt_frame(self.params, raw, auto=self.auto_decrypt_var.get())
                plain = dr.plain
                note = "解密 %s/%s%s" % (dr.alg, dr.mode,
                                         "" if dr.padding_ok is not False else "（填充异常）")
            else:
                plain = raw
                note = "明文（未加密）"
            parsed = parse_frame(plain)
            summary = parsed.summary
            if parsed.crc_ok is False:
                summary += "  [CRC错误]"
        except Exception as exc:
            err = str(exc)
            summary = "处理失败：%s" % err[:90]
            if dr is None:
                try:
                    parsed = parse_frame(raw)
                    plain = raw
                except Exception:
                    parsed = None

        rec = FrameRecord(idx=len(self.records), ts=ts, direction="RX",
                          kind=parsed.kind if parsed else "错误",
                          summary=summary, raw=raw, plain=plain, parsed=parsed,
                          decrypt=dr, error=err, addr=_fmt_addr(addr),
                          addr_tuple=addr, note=note)
        self.comm_tab.add_record(rec)

        # 首次收到帧时自动填入设备 ID，方便直接下发指令
        if parsed is not None and parsed.tid is not None:
            cur = self.comm_tab.dev_id_var.get().strip().upper()
            if cur in ("", "0", "000000", "000001"):
                self.comm_tab.dev_id_var.set("%06X" % parsed.tid)

        # 自动 ACK：心跳 0xFF、正常上报 0xE2
        if (parsed is not None and self.auto_ack_var.get() and
                parsed.cmd in (0xFF, 0xE2) and parsed.crc_ok is not False):
            self.send_ack(parsed, addr)

    def on_close(self) -> None:
        try:
            self.save_cfg()
        except Exception:
            pass
        try:
            if self.server:
                self.server.stop()
            if self.client:
                self.client.disconnect()
        except Exception:
            pass
        self.destroy()


# ---------------------------------------------------------------------------
# CLI
# ---------------------------------------------------------------------------

def _params_from_args(args) -> CryptoParams:
    p = CryptoParams(enable=True, alg=args.alg, mode=args.mode,
                     key_hex=args.key, iv_hex=args.iv,
                     rsa_n_hex=args.rsa_n, rsa_e_hex=args.rsa_e, rsa_d_hex=args.rsa_d,
                     auto=args.auto)
    if args.alg == "OFF":
        p.enable = False
    return p


def run_cli(args) -> int:
    p = _params_from_args(args)
    if args.selftest:
        for name, expect, actual, ok in selftest_vectors():
            print(("PASS" if ok else "FAIL"), name, "expect=", expect, "actual=", actual)
        ok, info = selftest_rsa(512)
        print(("PASS" if ok else "FAIL"), info)
        return 0 if ok else 1

    if args.parse is not None:
        if args.parse == "-":
            text = sys.stdin.read()
        elif Path(args.parse).exists():
            text = Path(args.parse).read_text(encoding="utf-8", errors="replace")
        else:
            text = args.parse
        text = _strip_comment_lines(text)
        if text.lower().startswith("hex:"):
            raw = bytes.fromhex(re.sub(r"\s+", "", text[4:]))
        elif re.fullmatch(r"[0-9A-Fa-f\s]+", text) and len(re.sub(r"\s+", "", text)) % 2 == 0:
            raw = bytes.fromhex(re.sub(r"\s+", "", text))
        else:
            raw = text.encode("utf-8")
        try:
            if raw.startswith((b"##", b"{", b"\x0f\x0f", b"\xf0\xf0")) and not args.force:
                dr = None
                plain = raw
            else:
                dr = decrypt_frame(p, raw, auto=args.auto, force=args.force)
                plain = dr.plain
        except Exception as exc:
            print("解密失败：%s" % exc)
            return 2
        if dr:
            print("解密：%s/%s padding=%s %s" % (dr.alg, dr.mode, dr.padding_ok, dr.note))
        print(format_parsed(parse_frame(plain)))
        print("\n明文 hex:\n%s" % hex_dump(plain))
        return 0

    if args.server:
        return _cli_server(args, p)

    print("请使用 --server / --parse / --selftest，或直接运行不带参数进入 GUI")
    return 0


def _cli_server(args, p: CryptoParams) -> int:
    events: "queue.Queue" = queue.Queue()
    srv = TcpServer(events)
    srv.start(args.bind, args.port)
    print("监听 %s:%d，参数：%s" % (args.bind, args.port, p.summary()))
    print("按 Ctrl+C 停止。")
    try:
        while True:
            try:
                ev, payload = events.get(timeout=0.5)
            except queue.Empty:
                continue
            if ev == "server_started":
                print("[系统] 已开始监听")
            elif ev == "server_error":
                print("[错误] %s" % payload)
                return 1
            elif ev == "client_connected":
                print("[系统] 设备连接：%s" % addr_text(payload))
            elif ev == "client_disconnected":
                print("[系统] 设备断开：%s" % addr_text(payload))
            elif ev == "frame":
                addr, raw = payload
                try:
                    dr = decrypt_frame(p, raw, auto=args.auto)
                    plain = dr.plain
                    parsed = parse_frame(plain)
                    print("\n[RX %s] %s" % (_now(), addr_text(addr)))
                    print("  Base64: %s" % raw.decode("ascii", "replace")[:160])
                    print("  解密: %s/%s padding=%s" % (dr.alg, dr.mode, dr.padding_ok))
                    print(format_parsed(parsed))
                    if args.ack and parsed.cmd in (0xFF, 0xE2) and parsed.crc_ok is not False:
                        ack = build_ack_frame(parsed.tid or 1, parsed.cmd, parsed.qn1, parsed.qn2,
                                              0x01, parsed.ver or 0x11, parsed.devtype or 0x0403)
                        srv.send(addr, ack)
                        print("  -> 自动 ACK (%d B)" % len(ack))
                except Exception as exc:
                    print("\n[RX %s] 处理失败：%s" % (_now(), exc))
                    print("  raw(hex): %s" % raw.hex(" ").upper()[:400])
    except KeyboardInterrupt:
        print("\n停止中…")
    finally:
        srv.stop()
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description="%s v%s" % (APP_NAME, APP_VERSION))
    parser.add_argument("--cli", action="store_true", help="强制命令行模式")
    parser.add_argument("--server", action="store_true", help="以 TCP 服务器（平台模拟）运行")
    parser.add_argument("--bind", default="0.0.0.0", help="监听地址，默认 0.0.0.0")
    parser.add_argument("--port", type=int, default=6012, help="监听端口，默认 6012")
    parser.add_argument("--parse", nargs="?", const="-", help="解析 Base64/Hex 文件或字符串，- 表示 stdin")
    parser.add_argument("--force", action="store_true", help="强制按密文解密（即使看起来像明文）")
    parser.add_argument("--selftest", action="store_true", help="运行算法自检")
    parser.add_argument("--alg", default="SM4", choices=["SM4", "AES", "RSA", "OFF"], help="算法（默认 SM4；AES/RSA 仅用于解析旧数据）")
    parser.add_argument("--mode", default="ECB", choices=["ECB", "CBC"], help="模式")
    parser.add_argument("--key", default=DEFAULT_KEY_HEX, help="密钥 hex（32 字符）")
    parser.add_argument("--iv", default=ZERO_IV_HEX, help="IV hex（32 字符）")
    parser.add_argument("--rsa-n", default="", help="RSA 模数 N (hex)")
    parser.add_argument("--rsa-e", default="", help="RSA 公钥指数 E (hex)")
    parser.add_argument("--rsa-d", default="", help="RSA 私钥指数 D (hex)")
    parser.add_argument("--auto", action="store_true", help="自动识别 AES/SM4 的 ECB/CBC")
    parser.add_argument("--ack", action="store_true", help="CLI 服务器自动 ACK 心跳/上报")
    args = parser.parse_args()

    if args.selftest or args.server or args.parse is not None or args.cli or not HAS_TK:
        try:
            sys.stdout.reconfigure(encoding="utf-8", errors="replace", line_buffering=True)
        except Exception:
            pass
        return run_cli(args)

    app = App()
    app.mainloop()
    return 0


if __name__ == "__main__":
    sys.exit(main())
