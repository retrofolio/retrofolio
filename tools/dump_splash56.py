# -*- coding: utf-8 -*-
"""dump font_splash.h 的 56px 模为 ASCII，核对原貌字形。"""
import os, re, io, sys
sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding="utf-8")
ROOT = os.path.dirname(os.path.abspath(__file__))
HEADER = os.path.join(ROOT, "..", "main", "font_splash.h")
UNIQ = "retofli"
CELL_H, CELL_W, RB = 56, 41, 6

text = io.open(HEADER, encoding="utf-8").read()
m = re.search(r"splash_glyph\[SPLASH_COUNT\].*?\{(.*?)\};", text, re.S)
data = bytes(int(x, 16) for x in re.findall(r"0x([0-9A-Fa-f]{2})", m.group(1)))
glyphs = [data[i*CELL_H*RB:(i+1)*CELL_H*RB] for i in range(len(UNIQ))]

for ch, g in zip(UNIQ, glyphs):
    print(f"===== '{ch}' {CELL_W}x{CELL_H} =====")
    for r in range(CELL_H):
        line = ""
        for c in range(CELL_W):
            b = g[r*RB + c//8]
            line += "#" if (b & (1 << (7 - c % 8))) else "."
        if "#" in line:
            print(line.rstrip("."))
