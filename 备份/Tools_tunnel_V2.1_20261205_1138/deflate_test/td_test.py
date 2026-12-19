#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
tun_deflate.c 的主机侧验证（不烧板、不依赖 Keil）：把固件里的压缩器编译成 PC 程序，
喂各种数据，逐帧用 Python zlib 解压，要求解出来的字节与输入完全一致。

验证内容：
  · 6 类数据(随机/类脚本文本/长重复/跨窗口远距离重复/高位字节为主/工程里的真实文件) × 15 种分块方式；
  · "逐帧"校验：每一帧必须恰好解出自己的那一段(固件每帧带同步刷空块，服务器才能按帧校验长度)；
  · 小输入、空输入；adler32 与 zlib 对比；40 组模糊测试(随机长度/字母表/起始偏移)。

用法(在任意目录执行都行；需要一个 C 编译器：zig / cl / clang / gcc 任一)：
  1) 编译(以 zig 为例；WS = 工程根目录 General_Version。两个 -I 都要有：tun_deflate.c 里是按
     Keil 工程的包含路径写的 "./Task/inc/tun_deflate.h")：
       zig cc -O2 -I "<WS>\\main\\APP" -I "<WS>\\main\\APP\\Task\\inc" test_td.c "<WS>\\main\\APP\\Task\\src\\tun_deflate.c" -o test_td.exe
  2) 运行：
       python td_test.py test_td.exe            完整(约 70 万字节/类)
       python td_test.py test_td.exe long       300 万字节多轮回绕(约 100 次 32KB 窗口)
       python td_test.py test_td.exe quick      快速
  工程根目录默认取本文件的上三级目录，也可用环境变量 YJ_WS 指定。
  2026-12-05 用 zig 0.14.1 对 main 的 tun_deflate.c(V1.0) 完整 + long 两种模式全部通过：
  类脚本文本压到 26%，工程源码类内容 3%~11%，随机数据膨胀 5.7%(固件对这种流会自动改回原样发送)。
  以后只要改了 tun_deflate.c/.h 就要重跑；改 cam_tunnel.c 的压缩接入逻辑则跑上一级目录的 selftest_e2e.py。

【修改记录】
    版本号   日期          作者     说明
    V1.0    2026-12-05   zb/zh    新增: 固件 V3.82 压缩算法的主机回归测试(2026-12-04 开发时用的临时脚本整理归档)
"""
import os
import random
import shutil
import subprocess
import sys
import tempfile
import time
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
WS = os.environ.get("YJ_WS") or os.path.abspath(os.path.join(HERE, "..", "..", ".."))
TMP = None                                   # _in.bin/_out.bin 放临时目录, 用完即删


def corpus_random(n, rng):
    return bytes(rng.getrandbits(8) for _ in range(n))


def corpus_text(n, rng):
    words = ["function", "return", "var ", "this.", "prototype", "getElementById", "addEventListener",
             "setTimeout", "console.log", "{", "}", "(", ")", ";", ",", "===", "null", "undefined",
             "摄像机", "隧道", "压缩", "中文", "0x%02x" % 127, "length", "push", "slice", "https://",
             "camera", "device", "stream", "video", "width:100%;height:auto;", "<div class=\"", "</div>"]
    out = bytearray()
    while len(out) < n:
        out += rng.choice(words).encode("utf-8")
        if rng.random() < 0.15:
            out += b"\n" * rng.randint(1, 3)
        else:
            out += b" "
    return bytes(out[:n])


def corpus_runs(n, rng):
    out = bytearray()
    while len(out) < n:
        k = rng.choice([1, 2, 3, 4, 5, 257, 258, 259, 300, 600, 5000])
        b = rng.getrandbits(8)
        if rng.random() < 0.3:
            pat = bytes(rng.getrandbits(8) for _ in range(rng.choice([1, 2, 3, 4, 7, 258, 1000])))
            out += pat * max(1, k // max(1, len(pat)))
        else:
            out += bytes([b]) * k
    return bytes(out[:n])


def corpus_far(n, rng):
    """每隔一段就在各种距离上重复一次, 跨越很多次 32KB 窗口回绕"""
    out = bytearray(rng.getrandbits(8) for _ in range(40000))
    while len(out) < n:
        d = rng.choice([1, 2, 3, 4, 255, 256, 257, 1000, 4095, 4096, 4097, 8191, 8192, 16383, 16384,
                        24576, 24577, 24578, 32766, 32767, 32768, 32769, 40000, 65535, 65536, 65537])
        if d > len(out):
            d = len(out)
        ln = rng.choice([3, 4, 5, 10, 50, 100, 258])
        src = len(out) - d
        for i in range(ln):
            out.append(out[src + i] if src + i < len(out) else rng.getrandbits(8))
        out += bytes(rng.getrandbits(8) for _ in range(rng.randint(0, 300)))
    return bytes(out[:n])


def corpus_hi(n, rng):
    return bytes(144 + rng.getrandbits(3) % 112 for _ in range(n))


def corpus_real(n, rng):
    """工程里的真实文件拼起来(文本/脚本/C 源码), 最接近摄像机页面的脚本内容"""
    parts = []
    for rel in [r"main\compile_commands.json", r"main\Doc\02.修改记录.txt", r"Tools\tunnel\tunnel_server.py",
                r"Tools\tunnel\camera_proxy_gui.py", r"main\APP\Task\src\cam_tunnel.c",
                r"main\APP\Task\src\app.c", r"main\APP\User\src\com.c",
                r"main\Middlewares\lwip\web\fsdata.c"]:
        p = os.path.join(WS, rel)
        try:
            with open(p, "rb") as f:
                parts.append(f.read())
        except OSError:
            pass
    data = b"".join(parts)
    while len(data) < n:
        data += data
    return data[:n]


def run(exe, data, chunk, skip, loops=1):
    inp = os.path.join(TMP, "_in.bin")
    outp = os.path.join(TMP, "_out.bin")
    with open(inp, "wb") as f:
        f.write(data)
    t0 = time.time()
    r = subprocess.run([exe, inp, outp, str(chunk), str(skip), str(loops)], capture_output=True, text=True)
    dt = time.time() - t0
    if r.returncode != 0:
        raise SystemExit("FAIL rc=%d %s %s" % (r.returncode, r.stdout, r.stderr))
    with open(outp, "rb") as f:
        comp = f.read()
    with open(outp + ".txt") as f:
        frames = [tuple(int(x) for x in line.split()) for line in f if line.strip()]
    return comp, frames, r.stdout.strip(), dt


def verify(name, exe, data, chunk, skip):
    comp, frames, stat, _ = run(exe, data, chunk, skip)
    data = data[skip:]            # 驱动程序从第 skip 个字节开始压缩
    # 1) 整条流解出来必须与输入完全一致
    d = zlib.decompressobj(-15)
    plain = d.decompress(comp)
    plain += d.flush()
    if plain != data:
        bad = next((i for i in range(min(len(plain), len(data))) if plain[i] != data[i]), -1) \
            if len(plain) == len(data) else -1
        raise SystemExit("FAIL %s chunk=%d skip=%d len %d vs %d firstdiff=%d"
                         % (name, chunk, skip, len(plain), len(data), bad))
    # 2) 逐帧: 每一帧必须恰好解出自己的那几个字节(同步刷空块的语义)
    d2 = zlib.decompressobj(-15)
    pos = 0
    off = 0
    for raw_n, comp_n in frames:
        piece = d2.decompress(comp[off:off + comp_n])
        if len(piece) != raw_n or piece != data[pos:pos + raw_n]:
            raise SystemExit("FAIL per-frame %s chunk=%d skip=%d at off=%d got %d want %d"
                             % (name, chunk, skip, pos, len(piece), raw_n))
        off += comp_n
        pos += raw_n
    if off != len(comp):
        raise SystemExit("FAIL trailing bytes %s" % name)
    return len(comp) / max(1, len(data)), stat


def main():
    global TMP
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    exe = sys.argv[1]
    mode = sys.argv[2] if len(sys.argv) > 2 else ""
    TMP = tempfile.mkdtemp(prefix="td_test_")
    try:
        rng = random.Random(20261204)
        n = 300000 if mode == "quick" else (3000000 if mode == "long" else 700000)
        corpora = [("random", corpus_random(n, rng)), ("text", corpus_text(n, rng)),
                   ("runs", corpus_runs(n, rng)), ("far", corpus_far(n, rng)),
                   ("hi", corpus_hi(n, rng)), ("real", corpus_real(n, rng))]
        modes = [(2048, 0), (2048, 32700), (1, 0), (2, 5), (3, 7), (7, 100), (64, 32767), (100, 12345),
                 (513, 1), (1000, 250), (1500, 65535), (2047, 17), (0, 0), (0, 999), (0, 40000)]
        if mode == "long":
            modes = [(2048, 0), (2048, 40000), (0, 0), (0, 12345), (0, 70000), (7, 0), (513, 65000)]
        worst = 1.0
        for name, data in corpora:
            for chunk, skip in modes:
                ratio, stat = verify(name, exe, data, chunk, skip)
                worst = max(worst, ratio)
            ratio, stat = verify(name, exe, data, 2048, 0)
            print("ok  %-6s 2048 字节分块压缩比=%.3f  %s" % (name, ratio, stat), flush=True)
        for k in [1, 2, 3, 4, 10, 2048]:                 # 小输入
            verify("tiny%d" % k, exe, b"abcabcabcxyz" * 300, k, 0)
        verify("empty", exe, b"", 2048, 0)               # 空输入
        # adler32 与 zlib 对比
        blob = corpora[0][1][:500000]
        inp = os.path.join(TMP, "_in.bin")
        with open(inp, "wb") as f:
            f.write(blob)
        r = subprocess.run([exe, inp, os.path.join(TMP, "_out.bin"), "2048", "0", "1"],
                           capture_output=True, text=True)
        reported = int(r.stdout.split("adler=")[1].split()[0], 16)
        if reported != zlib.adler32(blob) & 0xFFFFFFFF:
            raise SystemExit("FAIL adler32 %08x vs %08x" % (reported, zlib.adler32(blob) & 0xFFFFFFFF))
        for seed in range(40):                           # 模糊测试
            r2 = random.Random(seed)
            size = r2.randint(1, 400000)
            alpha = r2.choice([256, 256, 2, 4, 16, 3])
            blob = bytes(r2.randrange(alpha) for _ in range(size))
            verify("fuzz%d(alpha%d)" % (seed, alpha), exe, blob, 0, r2.randint(0, 100))
        print("ALL OK, worst expansion ratio = %.4f (%d 类数据 x %d 种分块 + 小输入/空输入 + adler32 + 40 组模糊)"
              % (worst, len(corpora), len(modes)))
        return 0
    finally:
        shutil.rmtree(TMP, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
