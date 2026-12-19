# -*- coding: utf-8 -*-
"""
protocol.py —— 设备协议帧的组包与解析

覆盖固件中的三类上行内容（解密后）：
  1. ASCII 上报帧： "##" + 4 位长度 + "QN=...;TID=...;...;CP=&&...&&" + 2 位 CRC + "##"
  2. JSON 查询响应：{"code":0,"data":{"ver":"11","devtype":"0403","tid":"000001","cmd":"E1",...,"crc":"xx"}}
  3. 二进制帧：   0F 0F | ver | devtype(2) | id(3) | cmd | qn1(4) | qn2(4) | len | payload | crc8 | FF FF
     心跳 0xFF、RS485 透传 0xA7、设备 ACK 都属于这一类。

下行（平台 -> 设备）目前固件只接受明文二进制帧，由 build_binary_frame() 生成。
"""

from __future__ import annotations

import json
import re
import time
from dataclasses import dataclass, field
from typing import Any, Dict, List, Optional, Tuple

from codec import crc8

# ---------------------------------------------------------------------------
# 常量
# ---------------------------------------------------------------------------

HEAD_BIN = b"\x0f\x0f"
TAIL_BIN = b"\xff\xff"
HEAD_RECV = b"\xf0\xf0"       # 平台下行
VER_DEFAULT = 0x11
DEVTYPE_DEFAULT = 0x0403      # YX 市电升级 GD32

COMMAND_NAMES: Dict[int, str] = {
    0xF1: "配置服务器域名/端口",
    0xF2: "配置 PING 间隔",
    0xF3: "配置传输模式",
    0xF4: "配置本地网络",
    0xF5: "配置上报间隔",
    0xF6: "配置风扇参数",
    0xF7: "配置摄像机 IP",
    0xF8: "配置主机检测 IP",
    0xF9: "配置风扇湿度",
    0xFA: "配置加热参数",
    0xFB: "配置补光灯时间段",
    0xFC: "配置隧道参数",
    0xFD: "配置隧道通道",
    0xFE: "配置网络延时",
    0xFF: "心跳",
    0xBE: "配置 SNMP OID",
    0xBF: "配置网络传输设备电源",
    0xAC: "配置箱门时间段",
    0xAB: "配置设备重启时间",
    0xA9: "ONVIF 配置摄像机",
    0xA8: "配置设备 ID",
    0xA7: "RS485 透传",
    0xA6: "配置 RS485 数据格式",
    0xA5: "配置搜索方式",
    0xA4: "配置阈值",
    0xA3: "配置设备名称",
    0xA2: "配置摄像机用户名/密码",
    0xA1: "摄像机校时",
    0xE1: "查询配置",
    0xE2: "正常/立即上报",
    0xE3: "查询软件版本",
    0xE4: "查询摄像机 IP",
    0xE5: "查询摄像机信息",
    0xE6: "查询 LBS 信息",
    0xE7: "查询 SNMP 参数",
    0xE8: "查询 PING 信息",
    0xDD: "复位 4G 网络",
    0xDC: "复位以太网",
    0xDB: "重启摄像机",
    0xDA: "单路摄像机供电重启",
    0xD9: "电源重启",
    0xD1: "擦除指定参数",
    0xDE: "断电重启 4G 模组",
    0xC1: "风扇启停",
    0xC2: "补光灯启停",
    0xC3: "加热器启停",
    0xC4: "外设电源启停",
    0xC5: "电磁锁开锁",
    0xB3: "系统更新",
    0xB1: "配置当前时间",
    0xB2: "文件上传",
}

# 设备对平台 ACK 的错误码含义（com.h 通用错误码 + 成功 0x01）
ACK_ERROR_NAMES: Dict[int, str] = {
    0x01: "成功/确认",
    0x70: "设备编号错误",
    0x71: "校验错误",
    0x72: "数据头错误",
    0x73: "数据尾错误",
    0x74: "配置错误",
    0x77: "正在升级/上传",
}

# 上报字段的中文名（用于展示，仍保留原始键）
FIELD_NAMES: Dict[str, str] = {
    "QN": "请求标识", "TID": "设备 ID", "VER": "协议版本", "DEVTYPE": "设备类型",
    "CP": "指令参数", "DT": "系统时间", "CNS": "摄像机网络状态", "MN": "主网络状态",
    "V": "电压", "A": "电流", "APOWER": "总功率", "AKW": "总用电量",
    "H": "湿度", "T": "温度", "P": "箱体姿态", "DS": "箱门状态", "EL": "电磁锁状态",
    "RELAY": "继电器状态", "MIU": "漏电", "WATER": "水浸", "LAT": "纬度", "LNG": "经度",
    "DCV": "直流输入电压", "CHV": "支路电压", "CHA": "支路电流",
    "POWER": "支路功率", "ELEC": "支路电量", "ERROR": "错误码", "GPS": "定位",
}

# 常用下行指令模板：cmd -> (说明, 载荷生成函数/字节, 是否危险)
def _payload_e8(dev_id: int) -> bytes:
    return bytes([192, 168, 1, 1])


COMMAND_TEMPLATES: Dict[int, Tuple[str, bytes, bool]] = {
    0xE1: ("查询配置", b"\x00", False),
    0xE2: ("立即上报", b"\x00", False),
    0xE3: ("查询软件版本", b"\x00", False),
    0xE4: ("查询摄像机 IP", b"\x00", False),
    0xE7: ("查询 SNMP（类型 0）", b"\x00", False),
    0xE8: ("查询 PING（目标 192.168.1.1）", _payload_e8(0), False),
    0xF5: ("设置上报间隔 60s", b"\x00\x00\x3c", False),
    0xC5: ("电磁锁开锁", b"\x01", False),
    0xB1: ("校时（当前 Unix 时间）", b"", False),
    0xA8: ("设置设备 ID", b"", True),
    0xD9: ("电源重启", b"\x01", True),
    0xDC: ("复位以太网", b"\x01", True),
    0xDD: ("复位 4G 网络", b"\x01", True),
}


# ---------------------------------------------------------------------------
# 组包
# ---------------------------------------------------------------------------

def build_binary_frame(dev_id: int, cmd: int, payload: bytes = b"",
                       ver: int = VER_DEFAULT, devtype: int = DEVTYPE_DEFAULT,
                       qn1: int = 0, qn2: int = 0, head: bytes = HEAD_BIN) -> bytes:
    """
    生成二进制帧（含 CRC8 与 FF FF）。

    head 默认 0F 0F，用于“设备上行”（心跳/RS485/设备 ACK、造测试数据）；
    平台下行必须用 F0 F0，请用 build_platform_frame()。
    """
    if head not in (HEAD_BIN, HEAD_RECV):
        raise ValueError("帧头必须是 0F0F（上行）或 F0F0（下行）")
    if not (0 <= dev_id <= 0xFFFFFF):
        raise ValueError("设备 ID 必须在 0x000000~0xFFFFFF")
    if not (0 <= cmd <= 0xFF):
        raise ValueError("命令字必须在 0x00~0xFF")
    if len(payload) > 0xFF:
        raise ValueError("载荷长度不能超过 255 字节")

    body = bytearray()
    body.append(ver & 0xFF)
    body += devtype.to_bytes(2, "big")
    body += dev_id.to_bytes(3, "big")
    body.append(cmd & 0xFF)
    body += (qn1 & 0xFFFFFFFF).to_bytes(4, "big")
    body += (qn2 & 0xFFFFFFFF).to_bytes(4, "big")
    body.append(len(payload))
    body += payload
    return head + bytes(body) + bytes([crc8(bytes(body))]) + TAIL_BIN


def build_platform_frame(dev_id: int, cmd: int, payload: bytes = b"",
                         ver: int = VER_DEFAULT, devtype: int = DEVTYPE_DEFAULT,
                         qn1: int = 0, qn2: int = 0) -> bytes:
    """平台 -> 设备下行帧（F0 F0 帧头）。"""
    return build_binary_frame(dev_id, cmd, payload, ver, devtype, qn1, qn2, HEAD_RECV)


def build_ack_frame(dev_id: int, cmd: int, qn1: int = 0, qn2: int = 0,
                    error: int = 0x01, ver: int = VER_DEFAULT,
                    devtype: int = DEVTYPE_DEFAULT) -> bytes:
    """
    平台对设备数据帧的 ACK（F0 F0 帧头）。注意：固件把 0x01 当作“成功”，
    不是 0x00。
    """
    return build_platform_frame(dev_id, cmd, bytes([error]), ver, devtype, qn1, qn2)


# ---------------------------------------------------------------------------
# 解析
# ---------------------------------------------------------------------------

@dataclass
class ParsedFrame:
    kind: str                       # ascii / json / binary / text
    title: str
    summary: str
    fields: List[Tuple[str, str]] = field(default_factory=list)
    raw: bytes = b""
    text: str = ""
    cmd: Optional[int] = None
    tid: Optional[int] = None
    ver: Optional[int] = None
    devtype: Optional[int] = None
    qn1: int = 0
    qn2: int = 0
    crc_ok: Optional[bool] = None
    crc_text: str = ""
    warnings: List[str] = field(default_factory=list)
    info: Dict[str, Any] = field(default_factory=dict)

    def field(self, key: str, default: str = "") -> str:
        for k, v in self.fields:
            if k == key:
                return v
        return default


def _safe_text(data: bytes) -> str:
    try:
        return data.decode("utf-8")
    except UnicodeDecodeError:
        try:
            return data.decode("gbk")
        except UnicodeDecodeError:
            return data.decode("latin-1")


def _qns_from_text(qn: str) -> Tuple[int, int]:
    qn = (qn or "").strip()
    if not qn or qn == "0":
        return 0, 0
    if qn.isdigit() and len(qn) > 9:
        return int(qn[:-9] or "0"), int(qn[-9:])
    try:
        return int(qn) & 0xFFFFFFFF, 0
    except ValueError:
        return 0, 0


def parse_binary_frame(data: bytes, ack_hint: bool = False) -> ParsedFrame:
    if len(data) < 21 or data[:2] not in (HEAD_BIN, HEAD_RECV):
        raise ValueError("不是 0F0F / F0F0 二进制帧")
    if not data.endswith(TAIL_BIN):
        raise ValueError("二进制帧尾不是 FF FF（可能被截断）")
    head = data[:2]

    ver = data[2]
    devtype = int.from_bytes(data[3:5], "big")
    dev_id = int.from_bytes(data[5:8], "big")
    cmd = data[8]
    qn1 = int.from_bytes(data[9:13], "big")
    qn2 = int.from_bytes(data[13:17], "big")
    size = data[17]
    total = 18 + size + 3
    if len(data) < total:
        raise ValueError("二进制帧长度不足：声明 %d，实际 %d" % (total, len(data)))
    extra = len(data) - total
    payload = data[18:18 + size]
    crc_recv = data[18 + size]
    crc_calc = crc8(data[2:18 + size])

    name = COMMAND_NAMES.get(cmd, "未知命令")
    warnings: List[str] = []
    if extra:
        warnings.append("帧尾之后还有 %d 字节多余数据" % extra)
    if crc_recv != crc_calc:
        warnings.append("CRC 错误：收到 0x%02X，计算 0x%02X" % (crc_recv, crc_calc))

    fields: List[Tuple[str, str]] = [
        ("帧类型", "二进制 %s" % ("F0F0（平台下行）" if head == HEAD_RECV else "0F0F（设备上行）")),
        ("协议版本", "0x%02X" % ver),
        ("设备类型", "0x%04X" % devtype),
        ("设备 ID", "0x%06X (%d)" % (dev_id, dev_id)),
        ("命令", "0x%02X %s" % (cmd, name)),
        ("QN1", "0x%08X" % qn1),
        ("QN2", "0x%08X" % qn2),
        ("数据长度", str(size)),
    ]

    if cmd == 0xFF:
        summary = "心跳包"
        if payload == b"\x01":
            fields.append(("心跳内容", "0x01（正常）"))
        else:
            fields.append(("心跳内容", payload.hex(" ").upper() or "(空)"))
    elif cmd == 0xA7:
        summary = "RS485 透传数据 %d 字节" % size
        fields.append(("RS485 数据", payload.hex(" ").upper()))
        text = payload.decode("utf-8", "replace")
        if text.isprintable():
            fields.append(("RS485 ASCII", text))
    elif ((head == HEAD_BIN and size == 1 and cmd not in (0xFF, 0xA7)) or
          (head == HEAD_RECV and ack_hint and size == 1)):
        err = payload[0]
        direction = "平台 ACK" if head == HEAD_RECV else "设备 ACK"
        summary = "%s（cmd=0x%02X，%s）" % (
            direction, cmd, ACK_ERROR_NAMES.get(err, "错误码 0x%02X" % err))
        fields.append(("ACK 结果", "0x%02X %s" % (err, ACK_ERROR_NAMES.get(err, "未知"))))
    else:
        prefix = "平台下发" if head == HEAD_RECV else ""
        summary = "%s%s，载荷 %d 字节" % (prefix, name, size)
        fields.append(("载荷(hex)", payload.hex(" ").upper() or "(空)"))
        txt = payload.decode("utf-8", "replace")
        if txt and all(32 <= ord(ch) < 127 or ch in "\r\n\t" for ch in txt):
            fields.append(("载荷(ASCII)", txt))

    fields.append(("CRC8", "0x%02X %s" % (crc_recv, "正确" if crc_recv == crc_calc else "错误")))
    fields.append(("帧尾", "FF FF"))

    return ParsedFrame(kind="binary", title="二进制帧", summary=summary,
                       fields=fields, raw=data, cmd=cmd, tid=dev_id, ver=ver,
                       devtype=devtype, qn1=qn1, qn2=qn2,
                       crc_ok=(crc_recv == crc_calc), crc_text="0x%02X" % crc_recv,
                       warnings=warnings,
                       info={"payload": payload, "size": size, "head": head.hex()})


def parse_ascii_frame(data: bytes) -> ParsedFrame:
    text = data.decode("ascii", "replace").strip("\x00\r\n ")
    m = re.match(r"^##(\d{4})(.*)##$", text, re.S)
    if not m:
        raise ValueError("不是 ##....## ASCII 上报帧")
    length_field = int(m.group(1))
    rest = m.group(2)
    idx = rest.rfind("&&")
    if idx < 0:
        raise ValueError("ASCII 帧缺少 && 分隔符")
    fields_text = rest[:idx]
    crc_hex = rest[idx + 2:idx + 4]
    tail_extra = rest[idx + 4:]
    warnings: List[str] = []

    try:
        crc_recv = int(crc_hex, 16)
    except ValueError:
        crc_recv = -1
        warnings.append("CRC 字段不是十六进制：%r" % crc_hex)
    if tail_extra:
        warnings.append("CRC 之后还有多余字符：%r" % tail_extra)

    expected_len = len(fields_text) + 2
    if length_field != expected_len:
        warnings.append("长度字段=%d，按内容计算应为 %d" % (length_field, expected_len))

    # 固件 com_report_normally_function() 用 strstr(data, "&&") 找到的是
    # CP=&& 里的第一个 "&&"，因此 CRC 覆盖“从 && 开始的整个 CP 数据段，
    # 一直到帧尾的 &&”（不含后面的 CRC 和 ##）。
    crc_start = text.find("&&", 6)
    crc_input = text[crc_start:len(text) - 4] if crc_start >= 0 else "&&"
    crc_calc = crc8(crc_input.encode("ascii", "replace"))
    crc_ok = (crc_recv == crc_calc)
    if not crc_ok:
        warnings.append("CRC 不匹配：收到 0x%02X，计算 0x%02X（覆盖 CP 数据段 %d 字节）" %
                        (crc_recv, crc_calc, len(crc_input)))

    # 固件把 "CP=&&DT=..." 中的 "&&" 当作“指令参数段起始”标记，
    # 它不是分隔符；这里拆开，便于把 CP 之后的字段逐项展示。
    if "&&" in fields_text:
        left, right = fields_text.split("&&", 1)
        fields_text = left + ";" + right

    fields: List[Tuple[str, str]] = []
    raw_fields: Dict[str, str] = {}
    for part in fields_text.split(";"):
        if not part:
            continue
        if "=" in part:
            k, v = part.split("=", 1)
        else:
            k, v = part, ""
        k = k.strip()
        raw_fields[k] = v
        label = FIELD_NAMES.get(k)
        name = "%s (%s)" % (k, label) if label else k
        if k == "CP":
            fields.append((name, "&&（数据段起始）" if v == "" else v))
        else:
            fields.append((name, v))

    # 头部字段
    head: List[Tuple[str, str]] = [
        ("帧类型", "ASCII 上报 ##...##"),
        ("长度字段", str(length_field)),
    ]
    tid = None
    ver = None
    devtype = None
    try:
        if "TID" in raw_fields:
            tid = int(raw_fields["TID"], 16)
    except ValueError:
        pass
    try:
        if "VER" in raw_fields:
            ver = int(raw_fields["VER"], 16)
    except ValueError:
        pass
    try:
        if "DEVTYPE" in raw_fields:
            devtype = int(raw_fields["DEVTYPE"], 16)
    except ValueError:
        pass

    head.append(("CRC8", "0x%02X %s" % (crc_recv, "正确" if crc_ok else "错误")))
    head.append(("CRC 说明", "覆盖 CP=&& 起的 %d 字节数据段" % len(crc_input)))

    qn1, qn2 = _qns_from_text(raw_fields.get("QN", ""))
    cmd = 0xE2  # 普通上报/立即上报
    summary = "设备数据上报"
    if "DT" not in raw_fields and "CP" not in raw_fields:
        summary = "ASCII 数据帧"
    if tid is not None:
        summary += " TID=0x%06X" % tid
    if ver is not None:
        summary += " VER=0x%02X" % ver
    if devtype is not None:
        summary += " DEVTYPE=0x%04X" % devtype

    return ParsedFrame(kind="ascii", title="ASCII 上报帧", summary=summary,
                       fields=head + fields, raw=data, text=text, cmd=cmd,
                       tid=tid, ver=ver, devtype=devtype, qn1=qn1, qn2=qn2,
                       crc_ok=crc_ok, crc_text="0x%02X" % crc_recv,
                       warnings=warnings, info={"raw_fields": raw_fields})


def _json_crc_expected(data_obj: Dict[str, Any]) -> Optional[int]:
    try:
        ver = int(str(data_obj.get("ver", "")), 16)
        devtype = int(str(data_obj.get("devtype", "")), 16)
        tid = int(str(data_obj.get("tid", "")), 16)
        cmd = str(data_obj.get("cmd", "")).strip()
        if not cmd:
            return None
        return crc8(("%02x%04x%06X%s" % (ver, devtype, tid, cmd)).encode("ascii"))
    except (ValueError, TypeError):
        return None


def parse_json_frame(data: bytes) -> ParsedFrame:
    text = _safe_text(data).strip("\x00\r\n ")
    obj = json.loads(text)
    if not isinstance(obj, dict):
        raise ValueError("JSON 顶层不是对象")
    data_obj = obj.get("data") if isinstance(obj.get("data"), dict) else obj
    fields: List[Tuple[str, str]] = [("帧类型", "JSON 查询响应")]
    cmd: Optional[int] = None
    tid: Optional[int] = None
    ver: Optional[int] = None
    devtype: Optional[int] = None
    warnings: List[str] = []
    for k, v in data_obj.items():
        label = FIELD_NAMES.get(k.upper())
        name = "%s (%s)" % (k, label) if label else k
        if isinstance(v, (dict, list)):
            fields.append((name, json.dumps(v, ensure_ascii=False)))
        else:
            fields.append((name, "" if v is None else str(v)))
    try:
        if data_obj.get("ver") is not None:
            ver = int(str(data_obj["ver"]), 16)
        if data_obj.get("devtype") is not None:
            devtype = int(str(data_obj["devtype"]), 16)
        if data_obj.get("tid") is not None:
            tid = int(str(data_obj["tid"]), 16)
        if data_obj.get("cmd") is not None:
            cmd = int(str(data_obj["cmd"]), 16)
    except (ValueError, TypeError):
        warnings.append("版本/设备类型/TID/命令字段不是十六进制")

    crc_ok: Optional[bool] = None
    crc_text = str(data_obj.get("crc", ""))
    expect = _json_crc_expected(data_obj)
    if expect is not None and crc_text:
        try:
            crc_ok = int(crc_text, 16) == expect
        except ValueError:
            crc_ok = False
        if not crc_ok:
            warnings.append("crc 字段不匹配：收到 %s，计算 0x%02X" % (crc_text, expect))

    name = COMMAND_NAMES.get(cmd, "未知命令") if cmd is not None else "查询响应"
    summary = "%s" % name
    if tid is not None:
        summary += " TID=0x%06X" % tid
    if cmd is not None:
        summary += " cmd=0x%02X" % cmd

    return ParsedFrame(kind="json", title="JSON 查询响应", summary=summary,
                       fields=fields, raw=data, text=json.dumps(obj, ensure_ascii=False, indent=2),
                       cmd=cmd, tid=tid, ver=ver, devtype=devtype,
                       crc_ok=crc_ok, crc_text=crc_text, warnings=warnings,
                       info={"object": obj})


def parse_frame(data: bytes, ack_hint: bool = False) -> ParsedFrame:
    """自动判断 ASCII / JSON / 二进制 / 文本；ack_hint 用于平台 ACK 的显示。"""
    if not data:
        raise ValueError("空帧")
    if data[:2] in (HEAD_BIN, HEAD_RECV):
        return parse_binary_frame(data, ack_hint=ack_hint)
    if data.startswith(b"##"):
        return parse_ascii_frame(data)
    if data.lstrip().startswith(b"{"):
        return parse_json_frame(data)
    text = _safe_text(data).strip("\x00\r\n ")
    return ParsedFrame(kind="text", title="文本/未知帧", summary="未识别的数据（%d 字节）" % len(data),
                       fields=[("内容", text[:2000])], raw=data, text=text,
                       warnings=["不是已知的协议帧格式"])


# ---------------------------------------------------------------------------
# 格式化输出
# ---------------------------------------------------------------------------

def hex_dump(data: bytes, width: int = 16) -> str:
    lines = []
    for offset in range(0, len(data), width):
        chunk = data[offset:offset + width]
        hex_part = " ".join("%02X" % b for b in chunk)
        hex_part = hex_part.ljust(width * 3 - 1)
        ascii_part = "".join(chr(b) if 32 <= b < 127 else "." for b in chunk)
        lines.append("%08X  %s  |%s|" % (offset, hex_part, ascii_part))
    return "\n".join(lines)


def format_parsed(p: ParsedFrame) -> str:
    lines = []
    lines.append("【%s】%s" % (p.title, p.summary))
    lines.append("=" * 78)
    for k, v in p.fields:
        lines.append("  %-26s : %s" % (k, v))
    if p.warnings:
        lines.append("-" * 78)
        for w in p.warnings:
            lines.append("  ⚠ %s" % w)
    lines.append("=" * 78)
    lines.append("原始长度: %d 字节" % len(p.raw))
    return "\n".join(lines)


def parse_hint(p: ParsedFrame) -> str:
    if p.crc_ok is False:
        return "CRC 校验失败，检查是否完整收到一帧/参数是否匹配"
    if p.kind == "text":
        return "未识别帧格式，请确认解密参数是否正确"
    return ""


# ---------------------------------------------------------------------------
# 帧切分：兼容“加密后按 \\n 分帧”和“未加密的 0F0F / ## / JSON 流”
# ---------------------------------------------------------------------------

class FrameSplitter:
    def __init__(self) -> None:
        self.buf = bytearray()

    def reset(self) -> None:
        self.buf.clear()

    def feed(self, data: bytes) -> List[bytes]:
        self.buf += data
        out: List[bytes] = []
        while self.buf:
            # 1) 换行分帧（加密后的 Base64 帧）
            nl = self.buf.find(b"\n")
            if nl >= 0:
                line = bytes(self.buf[:nl]).strip(b"\r ")
                del self.buf[:nl + 1]
                if line:
                    out.append(line)
                continue

            # 2) 二进制 0F0F 帧
            if self.buf.startswith(HEAD_BIN):
                if len(self.buf) < 18:
                    break
                size = self.buf[17]
                total = 18 + size + 3
                if len(self.buf) < total:
                    break
                out.append(bytes(self.buf[:total]))
                del self.buf[:total]
                continue

            # 3) F0F0 下行帧（回环/调试时可能收到）
            if self.buf.startswith(HEAD_RECV):
                if len(self.buf) < 18:
                    break
                size = self.buf[17]
                total = 18 + size + 3
                if len(self.buf) < total:
                    break
                out.append(bytes(self.buf[:total]))
                del self.buf[:total]
                continue

            # 4) ASCII ##....##
            if self.buf.startswith(b"##"):
                end = self.buf.find(b"##", 6)
                if end < 0:
                    break
                out.append(bytes(self.buf[:end + 2]))
                del self.buf[:end + 2]
                continue

            # 5) 未加密 JSON：按大括号配对
            if self.buf.lstrip().startswith(b"{"):
                start = len(self.buf) - len(self.buf.lstrip())
                depth = 0
                in_str = False
                esc = False
                end = -1
                for i in range(start, len(self.buf)):
                    ch = self.buf[i]
                    if in_str:
                        if esc:
                            esc = False
                        elif ch == 0x5C:
                            esc = True
                        elif ch == 0x22:
                            in_str = False
                    else:
                        if ch == 0x22:
                            in_str = True
                        elif ch == 0x7B:
                            depth += 1
                        elif ch == 0x7D:
                            depth -= 1
                            if depth == 0:
                                end = i + 1
                                break
                if end < 0:
                    break
                out.append(bytes(self.buf[start:end]))
                del self.buf[:end]
                continue

            # 6) 其它：丢弃 1 字节继续找帧头
            del self.buf[0]
        return out
