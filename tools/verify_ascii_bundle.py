# -*- coding: utf-8 -*-
"""反解生成的 bundle，抽 ASCII 字母墨点行区间，核对固定基线是否落盘正确。"""
import os, struct, sys

DIR = r"F:\esp32\typewriter-s3\tools\fonts_out"
CHARS = ["b", "d", "h", "n", "o", "g", "p", "y", "a", "e", "x", "q"]


def bpc(w): return (w + 7) // 8


def inspect(path):
    b = open(path, "rb").read()
    magic = b[:4]
    if magic != b"FNTF":
        print(os.path.basename(path), "magic 不符", magic); return
    cjk_w, cjk_h, aw, ah = b[8], b[9], b[10], b[11]
    cjk_n, ascii_n = struct.unpack("<II", b[12:20])
    cjk_bpc, asc_bpc = bpc(cjk_w), bpc(aw)
    asc_off = 24 + cjk_n * 2 + cjk_n * cjk_h * cjk_bpc
    print(f"\n{os.path.basename(path)}  ascii {aw}x{ah} bpc={asc_bpc} n={ascii_n}")
    print(f"{'ch':>3} {'rows':>10}")
    for ch in CHARS:
        idx = ord(ch) - 0x20
        off = asc_off + idx * ah * asc_bpc
        rows = []
        for r in range(ah):
            ink = False
            for c in range(aw):
                byte = off + r * asc_bpc + c // 8
                bit = 7 - (c % 8)
                if b[byte] & (1 << bit):
                    ink = True
            if ink: rows.append(r)
        lo, hi = (min(rows), max(rows)) if rows else (-1, -1)
        print(f"{ch:>3} {str(lo)+'..'+str(hi):>10}")


for fn in ["f0p24.bin", "f2p24.bin", "f3p24.bin"]:
    p = os.path.join(DIR, fn)
    if os.path.exists(p): inspect(p)
