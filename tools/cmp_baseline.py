# -*- coding: utf-8 -*-
"""对比现有内置点阵（方正像素24）与思源渲染的位置/字面，确定基线偏移与缩放。"""
import re
import os
import numpy as np
import freetype

HDR = r"F:\esp32\typewriter-s3\main\font_cjk16x24.h"
RAW = open(HDR, encoding="utf-8", errors="ignore").read()

m = re.search(r"cjk16_cp\[[^\]]*\]\s*=\s*\{(.*?)\};", RAW, re.S)
cps = [int(x, 16) for x in re.findall(r"0x([0-9A-Fa-f]{4,5})", m.group(1))]
g = re.search(r"cjk16_glyph\[[^\]]*\]\[72\]\s*=\s*\{(.*)\};", RAW, re.S).group(1)
vals = [int(x, 16) for x in re.findall(r"0x([0-9A-Fa-f]{2})", g)]
print("cps", len(cps), "bytes", len(vals), "expected", len(cps) * 72)
GL = np.array(vals, np.uint8).reshape(len(cps), 24, 3)


def bits_to_img(b):
    out = np.zeros((24, 24), bool)
    for r in range(24):
        for c in range(24):
            if b[r, c // 8] & (0x80 >> (c % 8)):
                out[r, c] = True
    return out


def show(mat, tag):
    print(tag)
    for r in range(24):
        print("   " + "".join("#" if mat[r, c] else "." for c in range(24)))


SH = os.path.expandvars(r"%LOCALAPPDATA%\Microsoft\Windows\Fonts\SourceHanSansCN-Regular.otf")


def sh_img(ch, size=24, th=0.42, base=22):
    face = freetype.Face(SH)
    face.set_pixel_sizes(0, size)
    face.load_char(ch, freetype.FT_LOAD_RENDER | freetype.FT_LOAD_TARGET_NORMAL)
    gl = face.glyph
    bm = gl.bitmap
    arr = np.array(bm.buffer, np.uint8).reshape(bm.rows, bm.pitch)[:, :bm.width]
    m = arr >= int(255 * th)
    out = np.zeros((24, 24), bool)
    oy = base - gl.bitmap_top
    ox = gl.bitmap_left
    for r in range(bm.rows):
        for c in range(bm.width):
            if m[r, c]:
                y, x = oy + r, ox + c
                if 0 <= y < 24 and 0 <= x < 24:
                    out[y, x] = True
    return out


for ch in "王永灰":
    cp = ord(ch)
    if cp in cps:
        i = cps.index(cp)
        show(bits_to_img(GL[i]), "=== 现行内置 %s (U+%04X) ===" % (ch, cp))
    show(sh_img(ch), "=== 思源 0.42 %s ===" % ch)