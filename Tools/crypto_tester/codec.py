# -*- coding: utf-8 -*-
"""
codec.py —— 纯标准库实现的加密编解码器（AES-128 / SM4 / RSA / Base64 / CRC8）

本模块与设备端 `main/APP/Driver/src/crypto.c` 的参数和帧格式保持一致：
  * AES-128，ECB/CBC，PKCS#7 填充（整块也补一整块 0x10）
  * SM4，ECB/CBC，PKCS#7 填充（设备端 SM4 由 LKT4305-GM 芯片完成）
  * RSA PKCS#1 v1.5（type 2）分块加密，模数 512~1024 bit，每块明文 k-11 字节
  * 密文 -> 标准 Base64 -> 末尾追加一个 '\\n'（0x0A），即一帧一行

不依赖第三方库，便于在任意 Windows/Linux + Python 3.8+ 环境运行。
"""

from __future__ import annotations

import base64
import binascii
import math
import os
import re
import secrets
import struct
import time
from dataclasses import dataclass, field, asdict
from typing import Dict, List, Optional, Sequence, Tuple

# ---------------------------------------------------------------------------
# 常量
# ---------------------------------------------------------------------------

DEFAULT_KEY_HEX = "31323334353637383930616263646566"  # ASCII "1234567890abcdef"
ZERO_IV_HEX = "00" * 16
ALG_OFF, ALG_SM4, ALG_AES, ALG_RSA = "OFF", "SM4", "AES", "RSA"
MODE_ECB, MODE_CBC = "ECB", "CBC"
ALG_NAMES = {ALG_OFF: "关闭", ALG_SM4: "SM4", ALG_AES: "AES", ALG_RSA: "RSA"}


class CryptoError(Exception):
    """参数或数据不合法。"""


# ---------------------------------------------------------------------------
# CRC8：多项式 X^8+X^2+X^1+1 (0x07)，初值 0，不反转，异或输出 0
# 与 main/Middlewares/tool/src/crc.c 的 calc_crc8() 完全一致
# ---------------------------------------------------------------------------

def crc8(data: bytes) -> int:
    crc = 0
    for b in data:
        crc ^= b
        for _ in range(8):
            crc = ((crc << 1) ^ 0x07) & 0xFF if (crc & 0x80) else ((crc << 1) & 0xFF)
    return crc


# ---------------------------------------------------------------------------
# Base64
# ---------------------------------------------------------------------------

_B64_RE = re.compile(r"^[A-Za-z0-9+/]*={0,2}$")


def b64_encode(data: bytes) -> str:
    return base64.b64encode(data).decode("ascii")


def b64_decode(text: str) -> bytes:
    """宽松解码：忽略空白、自动补齐 '='；其它非法字符抛 CryptoError。"""
    s = re.sub(r"\s+", "", text or "")
    if not s:
        raise CryptoError("Base64 内容为空")
    if not _B64_RE.match(s):
        raise CryptoError("不是合法的 Base64 字符串")
    if len(s) % 4:
        s += "=" * (4 - len(s) % 4)
    try:
        return base64.b64decode(s, validate=True)
    except (binascii.Error, ValueError) as exc:
        raise CryptoError("Base64 解码失败: %s" % exc) from exc


# ---------------------------------------------------------------------------
# PKCS#7 填充
# ---------------------------------------------------------------------------

def pkcs7_pad(data: bytes, block_size: int = 16) -> bytes:
    n = block_size - (len(data) % block_size)
    return data + bytes([n]) * n


def pkcs7_unpad(data: bytes, block_size: int = 16) -> Tuple[bytes, bool]:
    """返回 (去填充后的数据, 填充是否合法)。非法时原样返回，便于排查。"""
    if not data or len(data) % block_size:
        return data, False
    n = data[-1]
    if n < 1 or n > block_size:
        return data, False
    if data[-n:] != bytes([n]) * n:
        return data, False
    return data[:-n], True


# ---------------------------------------------------------------------------
# AES-128
# ---------------------------------------------------------------------------

_AES_SBOX = bytes.fromhex(
    "637c777bf26b6fc53001672bfed7ab76"
    "ca82c97dfa5947f0add4a2af9ca472c0"
    "b7fd9326363ff7cc34a5e5f171d83115"
    "04c723c31896059a071280e2eb27b275"
    "09832c1a1b6e5aa0523bd6b329e32f84"
    "53d100ed20fcb15b6acbbe394a4c58cf"
    "d0efaafb434d338545f9027f503c9fa8"
    "51a3408f929d38f5bcb6da2110fff3d2"
    "cd0c13ec5f974417c4a77e3d645d1973"
    "60814fdc222a908846eeb814de5e0bdb"
    "e0323a0a4906245cc2d3ac629195e479"
    "e7c8376d8dd54ea96c56f4ea657aae08"
    "ba78252e1ca6b4c6e8dd741f4bbd8b8a"
    "703eb5664803f60e613557b986c11d9e"
    "e1f8981169d98e949b1e87e9ce5528df"
    "8ca1890dbfe6426841992d0fb054bb16"
)
_AES_INV_SBOX = bytes(256)
_inv = bytearray(256)
for _i, _v in enumerate(_AES_SBOX):
    _inv[_v] = _i
_AES_INV_SBOX = bytes(_inv)

_AES_RCON = (0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x1B, 0x36)


def _xtime(a: int) -> int:
    return ((a << 1) ^ 0x1B) & 0xFF if (a & 0x80) else ((a << 1) & 0xFF)


def _gmul(a: int, b: int) -> int:
    r = 0
    for _ in range(8):
        if b & 1:
            r ^= a
        a = _xtime(a)
        b >>= 1
    return r


def aes_expand_key(key: bytes) -> bytes:
    if len(key) != 16:
        raise CryptoError("AES 密钥必须为 16 字节（32 个 hex 字符）")
    w = [list(key[i:i + 4]) for i in range(0, 16, 4)]
    for i in range(4, 44):
        temp = list(w[i - 1])
        if i % 4 == 0:
            temp = temp[1:] + temp[:1]
            temp = [_AES_SBOX[x] for x in temp]
            temp[0] ^= _AES_RCON[i // 4 - 1]
        w.append([w[i - 4][j] ^ temp[j] for j in range(4)])
    return bytes(b for word in w for b in word)


def _shift_rows(s: Sequence[int]) -> List[int]:
    out = [0] * 16
    for c in range(4):
        for r in range(4):
            out[c * 4 + r] = s[((c + r) % 4) * 4 + r]
    return out


def _inv_shift_rows(s: Sequence[int]) -> List[int]:
    out = [0] * 16
    for c in range(4):
        for r in range(4):
            out[c * 4 + r] = s[((c - r) % 4) * 4 + r]
    return out


def _mix_columns(s: Sequence[int]) -> List[int]:
    out = [0] * 16
    for c in range(4):
        a0, a1, a2, a3 = s[c * 4:c * 4 + 4]
        out[c * 4 + 0] = _gmul(a0, 2) ^ _gmul(a1, 3) ^ a2 ^ a3
        out[c * 4 + 1] = a0 ^ _gmul(a1, 2) ^ _gmul(a2, 3) ^ a3
        out[c * 4 + 2] = a0 ^ a1 ^ _gmul(a2, 2) ^ _gmul(a3, 3)
        out[c * 4 + 3] = _gmul(a0, 3) ^ a1 ^ a2 ^ _gmul(a3, 2)
    return out


def _inv_mix_columns(s: Sequence[int]) -> List[int]:
    out = [0] * 16
    for c in range(4):
        a0, a1, a2, a3 = s[c * 4:c * 4 + 4]
        out[c * 4 + 0] = _gmul(a0, 14) ^ _gmul(a1, 11) ^ _gmul(a2, 13) ^ _gmul(a3, 9)
        out[c * 4 + 1] = _gmul(a0, 9) ^ _gmul(a1, 14) ^ _gmul(a2, 11) ^ _gmul(a3, 13)
        out[c * 4 + 2] = _gmul(a0, 13) ^ _gmul(a1, 9) ^ _gmul(a2, 14) ^ _gmul(a3, 11)
        out[c * 4 + 3] = _gmul(a0, 11) ^ _gmul(a1, 13) ^ _gmul(a2, 9) ^ _gmul(a3, 14)
    return out


def aes_encrypt_block(rk: bytes, block: bytes) -> bytes:
    s = [block[i] ^ rk[i] for i in range(16)]
    for r in range(1, 10):
        s = [_AES_SBOX[b] for b in s]
        s = _shift_rows(s)
        s = _mix_columns(s)
        for i in range(16):
            s[i] ^= rk[r * 16 + i]
    s = [_AES_SBOX[b] for b in s]
    s = _shift_rows(s)
    return bytes(s[i] ^ rk[160 + i] for i in range(16))


def aes_decrypt_block(rk: bytes, block: bytes) -> bytes:
    s = [block[i] ^ rk[160 + i] for i in range(16)]
    for r in range(9, 0, -1):
        s = _inv_shift_rows(s)
        s = [_AES_INV_SBOX[b] for b in s]
        for i in range(16):
            s[i] ^= rk[r * 16 + i]
        s = _inv_mix_columns(s)
    s = _inv_shift_rows(s)
    s = [_AES_INV_SBOX[b] for b in s]
    return bytes(s[i] ^ rk[i] for i in range(16))


def aes_encrypt(key: bytes, data: bytes, mode: str = MODE_ECB,
                iv: Optional[bytes] = None, pad: bool = True) -> bytes:
    rk = aes_expand_key(key)
    if pad:
        data = pkcs7_pad(data)
    elif len(data) % 16:
        raise CryptoError("AES 数据长度必须为 16 的倍数")
    if mode == MODE_CBC:
        if iv is None or len(iv) != 16:
            raise CryptoError("AES-CBC 需要 16 字节 IV")
        prev = iv
        out = bytearray()
        for i in range(0, len(data), 16):
            blk = bytes(a ^ b for a, b in zip(data[i:i + 16], prev))
            prev = aes_encrypt_block(rk, blk)
            out += prev
        return bytes(out)
    return b"".join(aes_encrypt_block(rk, data[i:i + 16]) for i in range(0, len(data), 16))


def aes_decrypt(key: bytes, data: bytes, mode: str = MODE_ECB,
                iv: Optional[bytes] = None) -> bytes:
    if len(data) % 16:
        raise CryptoError("AES 密文长度必须为 16 的倍数（请检查密钥/算法/Base64）")
    rk = aes_expand_key(key)
    if mode == MODE_CBC:
        if iv is None or len(iv) != 16:
            raise CryptoError("AES-CBC 需要 16 字节 IV")
        prev = iv
        out = bytearray()
        for i in range(0, len(data), 16):
            blk = data[i:i + 16]
            out += bytes(a ^ b for a, b in zip(aes_decrypt_block(rk, blk), prev))
            prev = blk
        return bytes(out)
    return b"".join(aes_decrypt_block(rk, data[i:i + 16]) for i in range(0, len(data), 16))


# ---------------------------------------------------------------------------
# SM4
# ---------------------------------------------------------------------------

_SM4_SBOX = bytes.fromhex(
    "d690e9fecce13db716b614c228fb2c05"
    "2b679a762abe04c3aa44132649860699"
    "9c4250f491ef987a33540b43edcfac62"
    "e4b31ca9c908e89580df94fa758f3fa6"
    "4707a7fcf37317ba83593c19e6854fa8"
    "686b81b27164da8bf8eb0f4b70569d35"
    "1e240e5e6358d1a225227c3b01217887"
    "d40046579fd327524c3602e7a0c4c89e"
    "eabf8ad240c738b5a3f7f2cef96115a1"
    "e0ae5da49b341a55ad933230f58cb1e3"
    "1df6e22e8266ca60c02923ab0d534e6f"
    "d5db3745defd8e2f03ff6a726d6c5b51"
    "8d1baf92bbddbc7f11d95c411f105ad8"
    "0ac13188a5cd7bbd2d74d012b8e5b4b0"
    "8969974a0c96777e65b9f109c56ec684"
    "18f07dec3adc4d2079ee5f3ed7cb3948"
)

_SM4_FK = (0xA3B1BAC6, 0x56AA3350, 0x677D9197, 0xB27022DC)
_SM4_CK = tuple(
    ((4 * i + 0) * 7 % 256) << 24 | ((4 * i + 1) * 7 % 256) << 16 |
    ((4 * i + 2) * 7 % 256) << 8 | ((4 * i + 3) * 7 % 256)
    for i in range(32)
)


def _rotl32(x: int, n: int) -> int:
    n &= 31
    return ((x << n) | (x >> (32 - n))) & 0xFFFFFFFF


def _sm4_tau(x: int) -> int:
    return (_SM4_SBOX[(x >> 24) & 0xFF] << 24 | _SM4_SBOX[(x >> 16) & 0xFF] << 16 |
            _SM4_SBOX[(x >> 8) & 0xFF] << 8 | _SM4_SBOX[x & 0xFF])


def _sm4_t(x: int) -> int:
    b = _sm4_tau(x)
    return b ^ _rotl32(b, 2) ^ _rotl32(b, 10) ^ _rotl32(b, 18) ^ _rotl32(b, 24)


def _sm4_t_prime(x: int) -> int:
    b = _sm4_tau(x)
    return b ^ _rotl32(b, 13) ^ _rotl32(b, 23)


def sm4_key_schedule(key: bytes) -> Tuple[int, ...]:
    if len(key) != 16:
        raise CryptoError("SM4 密钥必须为 16 字节（32 个 hex 字符）")
    mk = struct.unpack(">4I", key)
    k = [mk[i] ^ _SM4_FK[i] for i in range(4)]
    rk = []
    for i in range(32):
        v = k[i] ^ _sm4_t_prime(k[i + 1] ^ k[i + 2] ^ k[i + 3] ^ _SM4_CK[i])
        k.append(v)
        rk.append(v)
    return tuple(rk)


def sm4_crypt_block(rk: Sequence[int], block: bytes, decrypt: bool = False) -> bytes:
    if len(block) != 16:
        raise CryptoError("SM4 数据块必须为 16 字节")
    x = list(struct.unpack(">4I", block))
    keys = tuple(reversed(rk)) if decrypt else tuple(rk)
    for i in range(32):
        x.append(x[i] ^ _sm4_t(x[i + 1] ^ x[i + 2] ^ x[i + 3] ^ keys[i]))
    return struct.pack(">4I", x[35], x[34], x[33], x[32])


def sm4_encrypt(key: bytes, data: bytes, mode: str = MODE_ECB,
                iv: Optional[bytes] = None, pad: bool = True) -> bytes:
    rk = sm4_key_schedule(key)
    if pad:
        data = pkcs7_pad(data)
    elif len(data) % 16:
        raise CryptoError("SM4 数据长度必须为 16 的倍数")
    if mode == MODE_CBC:
        if iv is None or len(iv) != 16:
            raise CryptoError("SM4-CBC 需要 16 字节 IV")
        prev = iv
        out = bytearray()
        for i in range(0, len(data), 16):
            blk = bytes(a ^ b for a, b in zip(data[i:i + 16], prev))
            prev = sm4_crypt_block(rk, blk)
            out += prev
        return bytes(out)
    return b"".join(sm4_crypt_block(rk, data[i:i + 16]) for i in range(0, len(data), 16))


def sm4_decrypt(key: bytes, data: bytes, mode: str = MODE_ECB,
                iv: Optional[bytes] = None) -> bytes:
    if len(data) % 16:
        raise CryptoError("SM4 密文长度必须为 16 的倍数（请检查密钥/算法/Base64）")
    rk = sm4_key_schedule(key)
    if mode == MODE_CBC:
        if iv is None or len(iv) != 16:
            raise CryptoError("SM4-CBC 需要 16 字节 IV")
        prev = iv
        out = bytearray()
        for i in range(0, len(data), 16):
            blk = data[i:i + 16]
            out += bytes(a ^ b for a, b in zip(sm4_crypt_block(rk, blk, True), prev))
            prev = blk
        return bytes(out)
    return b"".join(sm4_crypt_block(rk, data[i:i + 16], True) for i in range(0, len(data), 16))


# ---------------------------------------------------------------------------
# RSA：PKCS#1 v1.5 (type 2) + 最小 DER/PEM 支持
# ---------------------------------------------------------------------------

def _i2b(n: int, length: int) -> bytes:
    return n.to_bytes(length, "big")


def rsa_public_encrypt(n: int, e: int, message: bytes) -> bytes:
    """单块 PKCS#1 v1.5 加密，返回 k 字节密文。"""
    k = (n.bit_length() + 7) // 8
    if k < 11:
        raise CryptoError("RSA 模数太小")
    if len(message) > k - 11:
        raise CryptoError("RSA 单块明文最多 %d 字节" % (k - 11))
    ps_len = k - len(message) - 3
    ps = bytearray()
    while len(ps) < ps_len:
        b = secrets.token_bytes(ps_len - len(ps))
        ps += bytes(x for x in b if x != 0)
    em = b"\x00\x02" + bytes(ps[:ps_len]) + b"\x00" + message
    c = pow(int.from_bytes(em, "big"), e, n)
    return _i2b(c, k)


def rsa_public_encrypt_chunks(n: int, e: int, data: bytes) -> bytes:
    k = (n.bit_length() + 7) // 8
    chunk = k - 11
    return b"".join(rsa_public_encrypt(n, e, data[i:i + chunk])
                    for i in range(0, len(data), chunk))


def rsa_private_decrypt_chunks(n: int, d: int, ciphertext: bytes) -> bytes:
    k = (n.bit_length() + 7) // 8
    if not ciphertext or len(ciphertext) % k:
        raise CryptoError("RSA 密文长度必须是模数字节数 %d 的整数倍" % k)
    out = bytearray()
    for i in range(0, len(ciphertext), k):
        c = int.from_bytes(ciphertext[i:i + k], "big")
        if c >= n:
            raise CryptoError("RSA 密文块大于模数 N")
        em = _i2b(pow(c, d, n), k)
        if len(em) != k or em[0] != 0 or em[1] != 2:
            raise CryptoError("RSA 填充错误：不是 PKCS#1 v1.5 type 2")
        sep = em.find(b"\x00", 2)
        if sep < 10:  # 0x00 0x02 + 至少 8 字节 PS
            raise CryptoError("RSA 填充错误：PS 长度不足 8 字节")
        out += em[sep + 1:]
    return bytes(out)


def rsa_private_decrypt_raw(n: int, d: int, ciphertext: bytes) -> bytes:
    """不做填充检查的原始 RSA 解密，调试用。"""
    k = (n.bit_length() + 7) // 8
    if not ciphertext or len(ciphertext) % k:
        raise CryptoError("RSA 密文长度必须是 %d 的整数倍" % k)
    return b"".join(_i2b(pow(int.from_bytes(ciphertext[i:i + k], "big"), d, n), k)
                    for i in range(0, len(ciphertext), k))


# ---- DER / PEM ----

def _der_len(n: int) -> bytes:
    if n < 0x80:
        return bytes([n])
    b = n.to_bytes((n.bit_length() + 7) // 8, "big")
    return bytes([0x80 | len(b)]) + b


def _der_tlv(tag: int, value: bytes) -> bytes:
    return bytes([tag]) + _der_len(len(value)) + value


def _der_int(i: int) -> bytes:
    if i == 0:
        return b"\x02\x01\x00"
    b = i.to_bytes((i.bit_length() + 7) // 8, "big")
    if b[0] & 0x80:
        b = b"\x00" + b
    return _der_tlv(0x02, b)


def _der_read(data: bytes, pos: int = 0) -> Tuple[int, bytes, int]:
    if pos + 2 > len(data):
        raise CryptoError("DER 数据截断")
    tag = data[pos]
    pos += 1
    length = data[pos]
    pos += 1
    if length & 0x80:
        nb = length & 0x7F
        if nb == 0 or pos + nb > len(data):
            raise CryptoError("DER 长度非法")
        length = int.from_bytes(data[pos:pos + nb], "big")
        pos += nb
    if pos + length > len(data):
        raise CryptoError("DER 内容截断")
    return tag, data[pos:pos + length], pos + length


def _der_parse_ints(seq: bytes) -> List[Tuple[int, bytes]]:
    out = []
    pos = 0
    while pos < len(seq):
        tag, val, pos = _der_read(seq, pos)
        out.append((tag, val))
    return out


def _pem_body(text: str) -> Tuple[str, bytes]:
    m = re.search(r"-----BEGIN ([A-Z0-9 ]+)-----(.*?)-----END \1-----", text, re.S)
    if not m:
        raise CryptoError("不是有效的 PEM 文件")
    label = m.group(1).strip()
    try:
        der = base64.b64decode(re.sub(r"\s+", "", m.group(2)), validate=True)
    except Exception as exc:
        raise CryptoError("PEM Base64 解码失败") from exc
    return label, der


def parse_rsa_pem(text: str) -> Dict[str, object]:
    """解析 PEM，返回 {n,e,d,p,q,kind}；支持 PKCS#1/PKCS#8/SPKI。"""
    label, der = _pem_body(text)
    tag, body, _ = _der_read(der, 0)
    if tag != 0x30:
        raise CryptoError("PEM 顶层不是 SEQUENCE")

    def parse_pkcs1(seq_body: bytes) -> Dict[str, object]:
        ints = _der_parse_ints(seq_body)
        vals = [int.from_bytes(v, "big") for t, v in ints if t == 0x02]
        if len(vals) >= 9:
            _, n, e, d, p, q, dp, dq, qi = vals[:9]
            return {"n": n, "e": e, "d": d, "p": p, "q": q, "kind": "private"}
        if len(vals) >= 2:
            n, e = vals[0], vals[1]
            return {"n": n, "e": e, "kind": "public"}
        raise CryptoError("RSA 序列字段不足")

    if label in ("RSA PRIVATE KEY",):
        res = parse_pkcs1(body)
        return res
    if label in ("PRIVATE KEY",):
        items = _der_parse_ints(body)
        # version, AlgorithmIdentifier, OCTET STRING
        for t, v in items:
            if t == 0x04:
                t2, body2, _ = _der_read(v, 0)
                if t2 != 0x30:
                    raise CryptoError("PKCS#8 内部不是 RSA 私钥")
                return parse_pkcs1(body2)
        raise CryptoError("PKCS#8 未找到 OCTET STRING")
    if label in ("RSA PUBLIC KEY",):
        return parse_pkcs1(body)
    if label in ("PUBLIC KEY",):
        items = _der_parse_ints(body)
        for t, v in items:
            if t == 0x03:  # BIT STRING
                if not v or v[0] != 0:
                    raise CryptoError("SPKI BIT STRING 非法")
                t2, body2, _ = _der_read(v[1:], 0)
                if t2 != 0x30:
                    raise CryptoError("SPKI 内部不是 RSA 公钥")
                return parse_pkcs1(body2)
        raise CryptoError("SPKI 未找到 BIT STRING")
    raise CryptoError("不支持的 PEM 类型: %s" % label)


def rsa_private_key_pem(n: int, e: int, d: int, p: int, q: int) -> str:
    dp = d % (p - 1)
    dq = d % (q - 1)
    qi = pow(q, -1, p)
    body = b"".join(_der_int(x) for x in (0, n, e, d, p, q, dp, dq, qi))
    der = _der_tlv(0x30, body)
    b64 = base64.b64encode(der).decode("ascii")
    lines = [b64[i:i + 64] for i in range(0, len(b64), 64)]
    return ("-----BEGIN RSA PRIVATE KEY-----\n" + "\n".join(lines) +
            "\n-----END RSA PRIVATE KEY-----\n")


def rsa_public_key_pem(n: int, e: int) -> str:
    der = _der_tlv(0x30, _der_int(n) + _der_int(e))
    b64 = base64.b64encode(der).decode("ascii")
    lines = [b64[i:i + 64] for i in range(0, len(b64), 64)]
    return ("-----BEGIN RSA PUBLIC KEY-----\n" + "\n".join(lines) +
            "\n-----END RSA PUBLIC KEY-----\n")


# ---- 密钥生成 ----

_SMALL_PRIMES = [2, 3, 5, 7, 11, 13, 17, 19, 23, 29, 31, 37, 41, 43, 47,
                 53, 59, 61, 67, 71, 73, 79, 83, 89, 97, 101, 103, 107,
                 109, 113, 127, 131, 137, 139, 149, 151, 157, 163, 167, 173]


def is_probable_prime(n: int, rounds: int = 32) -> bool:
    if n < 2:
        return False
    for p in _SMALL_PRIMES:
        if n % p == 0:
            return n == p
    d = n - 1
    s = 0
    while d % 2 == 0:
        s += 1
        d //= 2
    for _ in range(rounds):
        a = secrets.randbelow(n - 3) + 2
        x = pow(a, d, n)
        if x in (1, n - 1):
            continue
        for _ in range(s - 1):
            x = pow(x, 2, n)
            if x == n - 1:
                break
        else:
            return False
    return True


def generate_prime(bits: int) -> int:
    while True:
        candidate = secrets.randbits(bits)
        candidate |= (1 << (bits - 1)) | (1 << (bits - 2)) | 1
        if is_probable_prime(candidate):
            return candidate


def generate_rsa_keypair(bits: int = 1024, e: int = 65537) -> Dict[str, int]:
    if bits not in (512, 768, 1024, 2048):
        raise CryptoError("密钥位数建议 512/768/1024/2048")
    while True:
        p = generate_prime(bits // 2)
        q = generate_prime(bits // 2)
        if p == q:
            continue
        n = p * q
        if n.bit_length() != bits:
            continue
        phi = (p - 1) * (q - 1)
        if math.gcd(e, phi) != 1:
            continue
        d = pow(e, -1, phi)
        return {"n": n, "e": e, "d": d, "p": p, "q": q, "bits": bits}


# ---------------------------------------------------------------------------
# 参数模型
# ---------------------------------------------------------------------------

def _clean_hex(s: str) -> str:
    return re.sub(r"[\s:,_-]+", "", (s or "").strip()).lower()


def hex_to_bytes(s: str, length: Optional[int] = None) -> bytes:
    s = _clean_hex(s)
    if s.startswith("0x"):
        s = s[2:]
    if len(s) % 2:
        raise CryptoError("十六进制字符个数必须为偶数")
    try:
        data = bytes.fromhex(s)
    except ValueError as exc:
        raise CryptoError("包含非十六进制字符") from exc
    if length is not None and len(data) != length:
        raise CryptoError("需要 %d 字节（%d 个 hex 字符），实际 %d 字节" %
                          (length, length * 2, len(data)))
    return data


def bytes_to_hex(data: bytes, sep: str = "") -> str:
    return sep.join("%02X" % b for b in data)


@dataclass
class CryptoParams:
    """与设备端 crypto_param_t 对应的参数集合。"""

    enable: bool = True
    alg: str = ALG_SM4
    mode: str = MODE_ECB
    key_hex: str = DEFAULT_KEY_HEX
    iv_hex: str = ZERO_IV_HEX
    rsa_n_hex: str = ""
    rsa_e_hex: str = ""
    rsa_d_hex: str = ""
    auto: bool = False

    # ---- 派生 ----
    def key(self) -> bytes:
        return hex_to_bytes(self.key_hex, 16)

    def iv(self) -> bytes:
        return hex_to_bytes(self.iv_hex, 16)

    def rsa_n(self) -> int:
        return int(_clean_hex(self.rsa_n_hex), 16)

    def rsa_e(self) -> int:
        return int(_clean_hex(self.rsa_e_hex), 16)

    def rsa_d(self) -> Optional[int]:
        s = _clean_hex(self.rsa_d_hex)
        return int(s, 16) if s else None

    def rsa_bits(self) -> int:
        n = self.rsa_n()
        return n.bit_length()

    def summary(self) -> str:
        if not self.enable or self.alg == ALG_OFF:
            return "加密：关闭（明文发送）"
        if self.alg == ALG_RSA:
            try:
                bits = self.rsa_bits()
            except Exception:
                bits = 0
            return "加密：RSA-%s / PKCS#1 v1.5" % (bits or "?")
        return "加密：%s-128 / %s" % (self.alg, self.mode)

    # ---- 校验 ----
    def validate(self, for_decrypt: bool = False) -> List[str]:
        errors: List[str] = []
        if not self.enable or self.alg == ALG_OFF:
            return errors
        if self.alg in (ALG_AES, ALG_SM4):
            try:
                hex_to_bytes(self.key_hex, 16)
            except CryptoError as exc:
                errors.append("密钥：%s" % exc)
            if self.mode == MODE_CBC:
                try:
                    hex_to_bytes(self.iv_hex, 16)
                except CryptoError as exc:
                    errors.append("IV：%s" % exc)
        elif self.alg == ALG_RSA:
            n_hex = _clean_hex(self.rsa_n_hex)
            e_hex = _clean_hex(self.rsa_e_hex)
            if not n_hex:
                errors.append("RSA：缺少模数 N")
            elif len(n_hex) % 2 or not re.fullmatch(r"[0-9a-f]+", n_hex):
                errors.append("RSA：N 必须是十六进制串")
            elif not (128 <= len(n_hex) <= 256):
                errors.append("RSA：N 需为 128~256 个 hex 字符（512~1024 bit）")
            if not e_hex:
                errors.append("RSA：缺少公钥指数 E")
            elif len(e_hex) > 32 or not re.fullmatch(r"[0-9a-f]+", e_hex):
                errors.append("RSA：E 需为 1~32 个 hex 字符")
            d_hex = _clean_hex(self.rsa_d_hex)
            if for_decrypt:
                if d_hex:
                    if len(d_hex) % 2 or not re.fullmatch(r"[0-9a-f]+", d_hex):
                        errors.append("RSA：D 必须是十六进制串")
                elif not getattr(self, "_pem_loaded", False):
                    errors.append("RSA 解密：需要私钥 D（hex 或导入 PEM）")
        else:
            errors.append("未知算法: %s" % self.alg)
        return errors

    # ---- 序列化 ----
    def to_dict(self) -> Dict[str, object]:
        return asdict(self)

    @classmethod
    def from_dict(cls, d: Dict[str, object]) -> "CryptoParams":
        p = cls()
        for k, v in (d or {}).items():
            if hasattr(p, k):
                setattr(p, k, v)
        return p

    def copy(self) -> "CryptoParams":
        return CryptoParams(**self.to_dict())


# 设备端默认值（AES-ECB，默认密钥，默认关闭）
def default_params() -> CryptoParams:
    return CryptoParams(enable=False, alg=ALG_SM4, mode=MODE_ECB,
                        key_hex=DEFAULT_KEY_HEX, iv_hex=ZERO_IV_HEX)


# ---------------------------------------------------------------------------
# 加解密结果
# ---------------------------------------------------------------------------

@dataclass
class EncryptResult:
    data: bytes          # 最终发送内容：Base64 + '\n'（未使能时等于明文）
    cipher: bytes        # 二进制密文
    b64: str
    alg: str
    mode: str
    info: str = ""


@dataclass
class DecryptResult:
    plain: bytes
    cipher: bytes
    alg: str
    mode: str
    padding_ok: Optional[bool] = None
    b64: str = ""
    note: str = ""

    @property
    def plain_text(self) -> str:
        return self.plain.decode("utf-8", "replace")


# ---------------------------------------------------------------------------
# 高层封装：与 crypto_wrap_frame() 对齐
# ---------------------------------------------------------------------------

def _looks_like_plain_frame(data: bytes) -> bool:
    return (data.startswith(b"##") or data.startswith(b"{") or
            data.startswith(b"\x0f\x0f") or data.startswith(b"\xf0\xf0"))


def encrypt_frame(params: CryptoParams, plaintext: bytes) -> EncryptResult:
    """按设备端规则加密：加密 -> Base64 -> '\\n'。未使能时原样返回。"""
    if not params.enable or params.alg == ALG_OFF:
        return EncryptResult(data=plaintext, cipher=b"", b64="", alg=ALG_OFF,
                             mode=params.mode, info="加密关闭，明文发送")

    errors = params.validate()
    if errors:
        raise CryptoError("；".join(errors))

    if params.alg == ALG_AES:
        cipher = aes_encrypt(params.key(), plaintext, params.mode,
                             params.iv() if params.mode == MODE_CBC else None)
        info = "AES-128-%s + PKCS#7，明文 %d B -> 密文 %d B" % (
            params.mode, len(plaintext), len(cipher))
    elif params.alg == ALG_SM4:
        cipher = sm4_encrypt(params.key(), plaintext, params.mode,
                             params.iv() if params.mode == MODE_CBC else None)
        info = "SM4-%s + PKCS#7，明文 %d B -> 密文 %d B" % (
            params.mode, len(plaintext), len(cipher))
    elif params.alg == ALG_RSA:
        cipher = rsa_public_encrypt_chunks(params.rsa_n(), params.rsa_e(), plaintext)
        info = "RSA-%d PKCS#1 v1.5，明文 %d B -> 密文 %d B（%d 块）" % (
            params.rsa_bits(), len(plaintext), len(cipher), len(cipher) // ((params.rsa_bits() + 7) // 8))
    else:
        raise CryptoError("未知算法: %s" % params.alg)

    b64 = b64_encode(cipher)
    return EncryptResult(data=(b64 + "\n").encode("ascii"), cipher=cipher, b64=b64,
                         alg=params.alg, mode=params.mode, info=info)


def _decrypt_one(cipher: bytes, alg: str, mode: str,
                 params: CryptoParams) -> DecryptResult:
    if alg == ALG_AES:
        raw = aes_decrypt(params.key(), cipher, mode,
                          params.iv() if mode == MODE_CBC else None)
        plain, ok = pkcs7_unpad(raw)
        return DecryptResult(plain=plain, cipher=cipher, alg=alg, mode=mode,
                             padding_ok=ok,
                             note="" if ok else "PKCS#7 填充无效（密钥/模式可能不匹配）")
    if alg == ALG_SM4:
        raw = sm4_decrypt(params.key(), cipher, mode,
                          params.iv() if mode == MODE_CBC else None)
        plain, ok = pkcs7_unpad(raw)
        return DecryptResult(plain=plain, cipher=cipher, alg=alg, mode=mode,
                             padding_ok=ok,
                             note="" if ok else "PKCS#7 填充无效（密钥/模式可能不匹配）")
    if alg == ALG_RSA:
        d = params.rsa_d()
        if d is None:
            raise CryptoError("RSA 解密需要私钥 D（hex 或导入 PEM）")
        plain = rsa_private_decrypt_chunks(params.rsa_n(), d, cipher)
        return DecryptResult(plain=plain, cipher=cipher, alg=alg, mode="PKCS1",
                             padding_ok=True)
    raise CryptoError("未知算法: %s" % alg)


def _score_plain(p: bytes, padding_ok: bool) -> int:
    score = 0
    if p.startswith((b"##", b"{", b"\x0f\x0f", b"\xf0\xf0")):
        score += 100
    if any(k in p for k in (b"TID=", b"QN=", b"\"tid\"", b"\"cmd\"", b"CP=&&")):
        score += 60
    try:
        p.decode("utf-8")
        score += 15
    except UnicodeDecodeError:
        score -= 30
    printable = sum(1 for b in p if b in (9, 10, 13) or 32 <= b < 127)
    score += int(20 * printable / max(1, len(p)))
    if padding_ok:
        score += 15
    else:
        score -= 40
    if len(p) < 4:
        score -= 10
    return score


def decrypt_frame(params: CryptoParams, raw: bytes,
                  auto: Optional[bool] = None,
                  force: bool = False) -> DecryptResult:
    """
    解析一段上行内容：可以是带 '\\n' 的 Base64 密文、纯 Base64、或明文帧。
    auto=True 时在 AES/SM4 的 ECB/CBC 中自动尝试并选取得分最高者；RSA 仅在配置私钥时尝试。
    """
    data = raw.strip(b"\r\n\t ")
    if not data:
        raise CryptoError("内容为空")

    # 已经是明文帧（设备未使能加密，或用户粘贴的是明文）
    if not force and _looks_like_plain_frame(data):
        return DecryptResult(plain=data, cipher=b"", alg="PLAIN", mode="",
                             padding_ok=None, note="未加密的明文帧")

    try:
        cipher = b64_decode(data.decode("ascii", "strict"))
    except (UnicodeDecodeError, CryptoError) as exc:
        if force:
            raise CryptoError("Base64 解码失败: %s" % exc) from exc
        return DecryptResult(plain=data, cipher=b"", alg="PLAIN", mode="",
                             padding_ok=None, note="不是 Base64，按明文处理")

    auto = params.auto if auto is None else auto

    if not auto:
        alg = params.alg if params.alg != ALG_OFF else ALG_AES
        mode = params.mode if params.mode != MODE_CBC or alg != ALG_RSA else "PKCS1"
        res = _decrypt_one(cipher, alg, mode, params)
        res.b64 = b64_encode(cipher)
        return res

    candidates: List[DecryptResult] = []
    errors: List[str] = []
    if params.enable and params.alg not in (ALG_OFF, ALG_RSA):
        try:
            candidates.append(_decrypt_one(cipher, params.alg, params.mode, params))
        except CryptoError as exc:
            errors.append(str(exc))
    for alg in (ALG_AES, ALG_SM4):
        for mode in (MODE_ECB, MODE_CBC):
            if candidates and candidates[0].alg == alg and candidates[0].mode == mode:
                continue
            try:
                candidates.append(_decrypt_one(cipher, alg, mode, params))
            except CryptoError as exc:
                errors.append("%s-%s: %s" % (alg, mode, exc))
    if params.rsa_d():
        try:
            candidates.append(_decrypt_one(cipher, ALG_RSA, "PKCS1", params))
        except CryptoError as exc:
            errors.append("RSA: %s" % exc)

    if not candidates:
        raise CryptoError("自动解密失败：\n" + "\n".join(errors[-6:]))

    for c in candidates:
        c.b64 = b64_encode(cipher)
    candidates.sort(key=lambda c: _score_plain(c.plain, bool(c.padding_ok)), reverse=True)
    best = candidates[0]
    if _score_plain(best.plain, bool(best.padding_ok)) < 40 and not force:
        best.note = (best.note + "；" if best.note else "") + "可信度低，请核对参数"
    return best


# ---------------------------------------------------------------------------
# 自检向量
# ---------------------------------------------------------------------------

def selftest_vectors() -> List[Tuple[str, str, str, bool]]:
    """返回 (名称, 期望, 实际, 是否通过) 列表。"""
    out: List[Tuple[str, str, str, bool]] = []

    def add(name: str, expect: str, actual: str) -> None:
        out.append((name, expect, actual, expect.lower() == actual.lower()))

    # CRC8
    add("CRC8('&&') 测试向量", "22", "%02x" % crc8(b"&&"))

    # Base64
    add("Base64('1234567890abcdef')", "MTIzNDU2Nzg5MGFiY2RlZg==",
        b64_encode(b"1234567890abcdef"))

    # AES-128 FIPS-197
    key = bytes(range(16))
    pt = bytes.fromhex("00112233445566778899aabbccddeeff")
    ct = bytes.fromhex("69c4e0d86a7b0430d8cdb78070b4c55a")
    add("AES-128 FIPS-197 加密", ct.hex(), aes_encrypt_block(aes_expand_key(key), pt).hex())
    add("AES-128 FIPS-197 解密", pt.hex(),
        aes_decrypt_block(aes_expand_key(key), ct).hex())

    # AES-128-CBC NIST SP800-38A
    key = bytes.fromhex("2b7e151628aed2a6abf7158809cf4f3c")
    iv = bytes.fromhex("000102030405060708090a0b0c0d0e0f")
    pt = bytes.fromhex("6bc1bee22e409f96e93d7e117393172a"
                       "ae2d8a571e03ac9c9eb76fac45af8e51")
    expect = "7649abac8119b246cee98e9b12e9197d5086cb9b507219ee95db113a917678b2"
    add("AES-128-CBC NIST", expect, aes_encrypt(key, pt, MODE_CBC, iv, pad=False).hex())

    # SM4 GB/T 32907-2016
    key = bytes.fromhex("0123456789abcdeffedcba9876543210")
    pt = key
    expect = "681edf34d206965e86b3e94f536e4246"
    add("SM4 GB/T 32907 加密", expect,
        sm4_crypt_block(sm4_key_schedule(key), pt).hex())
    add("SM4 GB/T 32907 解密", pt.hex(),
        sm4_crypt_block(sm4_key_schedule(key), bytes.fromhex(expect), True).hex())

    # PKCS#7
    padded = pkcs7_pad(b"abc", 16)
    unpadded, ok = pkcs7_unpad(padded, 16)
    add("PKCS#7 补/去填充", "ok", "ok" if (ok and unpadded == b"abc" and len(padded) == 16) else "fail")

    return out


def selftest_rsa(bits: int = 512) -> Tuple[bool, str]:
    t0 = time.time()
    kp = generate_rsa_keypair(bits)
    msg = b"Hello RSA PKCS#1 v1.5 - " + bytes(range(64))
    ct = rsa_public_encrypt_chunks(kp["n"], kp["e"], msg)
    pt = rsa_private_decrypt_chunks(kp["n"], kp["d"], ct)
    ok = pt == msg
    return ok, "RSA-%d 生成/加解密 %s，用时 %.2fs，密文 %d B" % (
        bits, "通过" if ok else "失败", time.time() - t0, len(ct))


if __name__ == "__main__":
    for name, exp, act, ok in selftest_vectors():
        print(("PASS" if ok else "FAIL"), name, "expect=", exp, "actual=", act)
    print(selftest_rsa())
