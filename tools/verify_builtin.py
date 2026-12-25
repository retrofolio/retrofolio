# -*- coding: utf-8 -*-
"""抽查新生成的内置字模。"""
import re
import numpy as np

MAIN = r"F:\esp32\typewriter-s3\main"
raw = open(MAIN + r"\font_cjk16x24.h", encoding="utf-8", errors="ignore").read()
m = re.search(r"cjk16_cp\[[^\]]*\]\s*=\s*\{(.*?)\};", raw, re.S)
cps = [int(x, 16) for x in re.findall(r"0x([0-9A-Fa-f]{4,5})", m.group(1))]
g = re.search(r"cjk16_glyph\[[^\]]*\]\[72\]\s*=\s*\{(.*)\};", raw, re.S).group(1)
vals = [int(x, 16) for x in re.findall(r"0x([0-9A-Fa-f]{2})", g)]
GL = np.array(vals, np.uint8).reshape(len(cps), 24, 3)

def show_cjk(ch):
    cp = ord(ch)
    if cp not in cps:
        print("no", ch, hex(cp)); return
    b = GL[cps.index(cp)]
    print("=== %s ===" % ch)
    for r in range(24):
        print("   " + "".join("#" if b[r, c // 8] & (0x80 >> (c % 8)) else "." for c in range(24)))

for ch in "王座灰":
    show_cjk(ch)

araw = open(MAIN + r"\font14x24.h", encoding="utf-8", errors="ignore").read()
av = re.search(r"font14x24\[95\]\[48\]\s*=\s*\{(.*)\};", araw, re.S).group(1)
avals = [int(x, 16) for x in re.findall(r"0x([0-9A-Fa-f]{2})", av)]
A = np.array(avals, np.uint8).reshape(95, 24, 2)
for ch in "Ag8":
    i = ord(ch) - 0x20
    print("=== ASCII %s ===" % ch)
    for r in range(24):
        print("   " + "".join("#" if A[i, r, c // 8] & (0x80 >> (c % 8)) else "." for c in range(12)))