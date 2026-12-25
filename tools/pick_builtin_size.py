# -*- coding: utf-8 -*-
"""选内置字库的渲染尺寸：在 24 格内，哪个 size/baseline 最接近现行字面（1..22）且不裁切。"""
import re
import os
import numpy as np
import freetype

SH = os.path.expandvars(r"%LOCALAPPDATA%\Microsoft\Windows\Fonts\SourceHanSansCN-Regular.otf")
HDR = r"F:\esp32\typewriter-s3\main\font_cjk16x24.h"
RAW = open(HDR, encoding="utf-8", errors="ignore").read()
m = re.search(r"cjk16_cp\[[^\]]*\]\s*=\s*\{(.*?)\};", RAW, re.S)
cps = [int(x, 16) for x in re.findall(r"0x([0-9A-Fa-f]{4,5})", m.group(1))]
gpart = re.search(r"cjk16_glyph\[[^\]]*\]\[72\]\s*=\s*\{(.*)\};", RAW, re.S).group(1)
vals = [int(x, 16) for x in re.findall(r"0x([0-9A-Fa-f]{2})", gpart)]
GL = np.array(vals, np.uint8).reshape(len(cps), 24, 3)

def img_cur(i):
    out = np.zeros((24, 24), bool)
    b = GL[i]
    for r in range(24):
        for c in range(24):
            if b[r, c // 8] & (0x80 >> (c % 8)):
                out[r, c] = True
    return out

def bbox(mat):
    ys, xs = np.where(mat)
    if len(ys) == 0:
        return None
    return ys.min(), ys.max(), xs.min(), xs.max()

# 现行字库的整体字面统计
bb = [bbox(img_cur(i)) for i in range(len(cps))]
bb = [b for b in bb if b]
print("现行内置 bbox: top %.1f bottom %.1f left %.1f right %.1f" % tuple(
    np.mean([b[k] for b in bb]) for k in range(4)))
print("           触上边比例 %.1f%% 触下边 %.1f%% 触左 %.1f%% 触右 %.1f%%" % tuple(
    np.mean([1.0 if b[k] == v else 0.0 for b in bb]) * 100
    for k, v in ((0, 0), (1, 23), (2, 0), (3, 23))))

SUB = [c for c in cps if 0x4E00 <= c <= 0x9FFF][:300]


def probe(size, base, th=0.42):
    face = freetype.Face(SH)
    face.set_pixel_sizes(0, size)
    tops, bots, lefts, rights, clip = [], [], [], [], 0
    for cp in SUB:
        face.load_char(chr(cp), freetype.FT_LOAD_RENDER | freetype.FT_LOAD_TARGET_NORMAL)
        gl = face.glyph
        bm = gl.bitmap
        arr = np.array(bm.buffer, np.uint8).reshape(bm.rows, bm.pitch)[:, :bm.width]
        mk = arr >= int(255 * th)
        ys, xs = np.where(mk)
        if len(ys) == 0:
            continue
        t = base - gl.bitmap_top + ys.min()
        b2 = base - gl.bitmap_top + ys.max()
        l = gl.bitmap_left + xs.min()
        r = gl.bitmap_left + xs.max()
        if t < 0 or b2 > 23 or l < 0 or r > 23:
            clip += 1
        tops.append(max(0, t)); bots.append(min(23, b2))
        lefts.append(max(0, l)); rights.append(min(23, r))
    print("size=%d base=%d -> top %.1f bottom %.1f left %.1f right %.1f  溢出字 %.1f%%" % (
        size, base, np.mean(tops), np.mean(bots), np.mean(lefts), np.mean(rights),
        clip / len(SUB) * 100))


for size, base in ((24, 20), (24, 21), (25, 21), (25, 22), (26, 22), (26, 23)):
    probe(size, base)