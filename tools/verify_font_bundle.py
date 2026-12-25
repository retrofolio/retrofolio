# -*- coding: utf-8 -*-
"""读回校验字库 bundle：对齐板上 font_provider.c validate 口径。"""
import os, struct, zlib, sys, io, glob

sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding="utf-8")
OUTDIR = os.path.join(os.path.dirname(os.path.abspath(__file__)), "fonts_out")

def bpc(w): return (w + 7) // 8

def verify(path):
    b = io.open(path, "rb").read()
    if b[:4] != b"FNTF": return "magic 错误"
    version, = struct.unpack_from("<H", b, 4)
    family, px = b[6], b[7]
    cjk_w, cjk_h, aw, ah = b[8], b[9], b[10], b[11]
    cjk_n, ascii_n = struct.unpack_from("<II", b, 12)
    crc_stored, = struct.unpack_from("<I", b, 20)
    body = b[24:]
    crc_calc = zlib.crc32(body) & 0xFFFFFFFF
    if crc_calc != crc_stored: return f"CRC 不符 {crc_calc:#010x} != {crc_stored:#010x}"

    cjk_cp_off = 24
    cjk_g_off = cjk_cp_off + cjk_n * 2
    ascii_g_off = cjk_g_off + cjk_n * cjk_h * bpc(cjk_w)
    total = ascii_g_off + ascii_n * ah * bpc(aw)
    if total != len(b): return f"段长度不符 total={total} len={len(b)}"

    cps = struct.unpack_from(f"<{cjk_n}H", b, cjk_cp_off)
    if list(cps) != sorted(cps): return "cp 未升序"

    # 抽查“中”(0x4E2D) 非全空；找不到则跳过
    if 0x4E2D in cps:
        i = cps.index(0x4E2D)
        g = b[cjk_g_off + i*cjk_h*bpc(cjk_w): cjk_g_off + (i+1)*cjk_h*bpc(cjk_w)]
        if not any(g): return "抽查“中”全空"

    return f"OK fam{family} px{px} cjk={cjk_n} ascii={ascii_n} {len(b)}B"

def main():
    files = sorted(glob.glob(os.path.join(OUTDIR, "f*p*.bin")))
    bad = 0
    for f in files:
        r = verify(f)
        print(f"{os.path.basename(f):18} {r}")
        if not r.startswith("OK"): bad += 1
    print(f"\n{len(files)} 个 bundle，失败 {bad}。")
    sys.exit(1 if bad else 0)

if __name__ == "__main__":
    main()
