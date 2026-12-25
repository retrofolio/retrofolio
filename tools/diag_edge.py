# -*- coding: utf-8 -*-
"""抽落盘 bundle 里字母逐行墨点数，观察上下边缘粗细分布。"""
import os, struct

DIR = r"F:\esp32\typewriter-s3\tools\fonts_out"
CHARS = ["b", "d", "o", "a", "g", "p", "n", "x"]


def bpc(w): return (w + 7) // 8


def inspect(fn):
    b = open(os.path.join(DIR, fn), "rb").read()
    cjk_w, cjk_h, aw, ah = b[8], b[9], b[10], b[11]
    cjk_n, ascii_n = struct.unpack("<II", b[12:20])
    cjk_bpc, asc_bpc = bpc(cjk_w), bpc(aw)
    asc_off = 24 + cjk_n * 2 + cjk_n * cjk_h * cjk_bpc
    print(f"\n=== {fn}  ascii {aw}x{ah} ===")
    for ch in CHARS:
        idx = ord(ch) - 0x20
        off = asc_off + idx * ah * asc_bpc
        rows = []
        for r in range(ah):
            ink = 0
            for c in range(aw):
                byte = off + r * asc_bpc + c // 8
                bit = 7 - (c % 8)
                if b[byte] & (1 << bit):
                    ink += 1
            rows.append(ink)
        line = " ".join(f"{i:2d}:{v}" for i, v in enumerate(rows) if v)
        print(f"'{ch}': {line}")


for fn in ["f0p24.bin", "f3p24.bin"]:
    if os.path.exists(os.path.join(DIR, fn)):
        inspect(fn)
