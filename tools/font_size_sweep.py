# -*- coding: utf-8 -*-
"""最后一测：改变字号（22-28px）看笔画一致性是否有甜点。"""
import numpy as np
import os
import freetype
from collections import Counter

SH = os.path.expandvars(r"%LOCALAPPDATA%\Microsoft\Windows\Fonts\SourceHanSansCN-Regular.otf")
txt = open(r"F:\esp32\typewriter-s3\main\ink_data.h", encoding="utf-8", errors="ignore").read()
seen, chars = set(), []
for ch in txt:
    if "\u4e00" <= ch <= "\u9fff" and ch not in seen:
        seen.add(ch)
        chars.append(ch)
CHARS = chars[:240]


def one(size, th):
    face = freetype.Face(SH)
    face.set_pixel_sizes(0, size)
    hc, vc, ink = Counter(), Counter(), 0
    for ch in CHARS:
        face.load_char(ch, freetype.FT_LOAD_RENDER | freetype.FT_LOAD_TARGET_NORMAL)
        g = face.glyph
        bm = g.bitmap
        if bm.width == 0:
            continue
        arr = np.array(bm.buffer, dtype=np.uint8).reshape(bm.rows, bm.pitch)[:, :bm.width]
        m = arr >= int(255 * th)
        ink += int(m.sum())
        for row in m:
            c = 0
            for p in row:
                if p: c += 1
                elif c: hc[c] += 1; c = 0
            if c: hc[c] += 1
        for col in m.T:
            c = 0
            for p in col:
                if p: c += 1
                elif c: vc[c] += 1; c = 0
            if c: vc[c] += 1
    def s(cnt):
        n = sum(cnt.values()) or 1
        mode, mc = cnt.most_common(1)[0]
        return mode, mc / n, cnt.get(1, 0) / n, sum(c for k, c in cnt.items() if k >= 3) / n
    h, v = s(hc), s(vc)
    return h, v, ink / len(CHARS)


print("size  thr  横[主/一致 细% 粗%]  竖[主/一致 细% 粗%]  墨/字")
for size in (22, 23, 24, 25, 26, 27):
    for th in (0.42, 0.46, 0.50):
        h, v, ink = one(size, th)
        print("%-5d %-5.2f %d/%.2f %.0f%% %.0f%%      %d/%.2f %.0f%% %.0f%%      %.0f" % (
            size, th, h[0], h[1], h[2] * 100, h[3] * 100,
            v[0], v[1], v[2] * 100, v[3] * 100, ink))