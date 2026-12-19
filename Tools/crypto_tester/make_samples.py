# -*- coding: utf-8 -*-
"""生成示例报文与示例参数（开发/演示用）。"""
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import codec
from codec import (CryptoParams, DEFAULT_KEY_HEX, ZERO_IV_HEX, crc8,
                   encrypt_frame, generate_rsa_keypair)
from protocol import build_binary_frame

OUT = Path(__file__).resolve().parent / "samples"
OUT.mkdir(exist_ok=True)

REPORT = (
    "QN=0;TID=000001;VER=11;DEVTYPE=0403;CP=&&"
    "DT=2026-12-03 17:00:00;CNS=1,1,1,1,1,1;MN=1,1;"
    "V=220.10;A=1.25;APOWER=275.13;AKW=12.34;"
    "H=45.60;T=26.30;P=0;DS=2;EL=0;&&"
)
_crc_start = REPORT.find("&&")
REPORT_CRC = crc8(REPORT[_crc_start:].encode("ascii"))
REPORT_FRAME = ("##%04d" % len(REPORT)) + REPORT + ("%02x##" % REPORT_CRC)
HEARTBEAT = build_binary_frame(0x000001, 0xFF, b"\x01")

VER, DEVTYPE, TID, CMD = "11", "0403", "000001", "E3"
CRC_INPUT = ("%02x%04x%06X%s" % (int(VER, 16), int(DEVTYPE, 16), int(TID, 16), CMD)).encode()
JSON_E3 = json.dumps({
    "code": 0,
    "data": {
        "ver": VER,
        "devtype": DEVTYPE,
        "qn": "0",
        "tid": TID,
        "cmd": CMD,
        "mod": "FN-ENS-DZ",
        "sysver": "1.0.0.20261118",
        "tsn": "FN202612030001",
        "crc": "%x" % crc8(CRC_INPUT),
    }
}, ensure_ascii=False, separators=(",", ":")).encode()


def write(name, header, payload):
    text = "# " + "\n# ".join(header) + "\n" + (payload.decode("ascii") if isinstance(payload, bytes) else payload) + "\n"
    (OUT / name).write_text(text, encoding="utf-8")
    print("write", name, len(payload))


def params_json(name, p: CryptoParams):
    (OUT / name).write_text(json.dumps(p.to_dict(), ensure_ascii=False, indent=2), encoding="utf-8")
    print("write", name)


aes_ecb = CryptoParams(enable=True, alg="AES", mode="ECB",
                       key_hex=DEFAULT_KEY_HEX, iv_hex=ZERO_IV_HEX)
aes_cbc = CryptoParams(enable=True, alg="AES", mode="CBC",
                       key_hex=DEFAULT_KEY_HEX,
                       iv_hex="000102030405060708090a0b0c0d0e0f")
sm4_ecb = CryptoParams(enable=True, alg="SM4", mode="ECB",
                       key_hex=DEFAULT_KEY_HEX, iv_hex=ZERO_IV_HEX)

write("01_plain_report.txt", [
    "示例：未加密的普通上报明文帧（设备“加密使能”关闭时抓包）",
    "格式：## + 4位长度 + 字段 + && + CRC + ##",
], REPORT_FRAME.encode("ascii"))

write("02_aes_ecb_report.txt", [
    "示例：AES-128-ECB 加密的普通上报（Base64 + 换行）",
    "参数：算法 AES / 模式 ECB / 密钥 31323334353637383930616263646566",
    "对应参数文件：sample_params_aes_ecb.json；也可在“参数配置”点“AES-ECB”预设",
], encrypt_frame(aes_ecb, REPORT_FRAME.encode("ascii")).b64.encode())

write("03_aes_cbc_report.txt", [
    "示例：AES-128-CBC 加密的普通上报",
    "参数：算法 AES / 模式 CBC / 密钥 31323334353637383930616263646566",
    "IV = 000102030405060708090a0b0c0d0e0f",
], encrypt_frame(aes_cbc, REPORT_FRAME.encode("ascii")).b64.encode())

write("04_sm4_ecb_report.txt", [
    "示例：SM4-ECB 加密的普通上报（与设备端 LKT4305 芯片结果一致）",
    "参数：算法 SM4 / 模式 ECB / 密钥 31323334353637383930616263646566",
], encrypt_frame(sm4_ecb, REPORT_FRAME.encode("ascii")).b64.encode())

write("05_heartbeat_aes_ecb.txt", [
    "示例：AES-128-ECB 加密的心跳二进制帧（cmd=0xFF）",
    "解密后为 0F0F 11 0403 000001 FF 00000000 00000000 01 01 B2 FFFF",
], encrypt_frame(aes_ecb, HEARTBEAT).b64.encode())

write("06_json_e3_aes_ecb.txt", [
    "示例：AES-128-ECB 加密的 JSON 查询版本响应（cmd=E3）",
    "解密后为 JSON 文本，crc 字段按固件规则计算",
], encrypt_frame(aes_ecb, JSON_E3).b64.encode())

# RSA 1024 示例
kp = generate_rsa_keypair(1024)
rsa_p = CryptoParams(enable=True, alg="RSA", mode="ECB",
                     rsa_n_hex="%X" % kp["n"], rsa_e_hex="%X" % kp["e"],
                     rsa_d_hex="%X" % kp["d"])
write("07_rsa1024_report.txt", [
    "示例：RSA-1024 PKCS#1 v1.5 加密的普通上报（按 k-11=117 字节分块）",
    "参数文件：sample_params_rsa1024.json（含 N/E/D，工具用它解密）",
    "设备端只填 N/E；D 只留在平台侧",
], encrypt_frame(rsa_p, REPORT_FRAME.encode("ascii")).b64.encode())

params_json("sample_params_aes_ecb.json", aes_ecb)
params_json("sample_params_aes_cbc.json", aes_cbc)
params_json("sample_params_sm4_ecb.json", sm4_ecb)
params_json("sample_params_rsa1024.json", rsa_p)

# 供 README 引用的 RSA 公钥参数（不含私钥）
(OUT / "rsa1024_device_public.txt").write_text(
    "N=%s\nE=%s\n" % (rsa_p.rsa_n_hex, rsa_p.rsa_e_hex), encoding="ascii")
print("done")
