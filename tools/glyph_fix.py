# -*- coding: utf-8 -*-
"""第四轮：1bit 域的笔画归一化——把孤立的 1px 横笔补成 2px，生成对比图。
对照：原始思源 24px / 修正后 / 现行方正像素24。"""
import numpy as np
import os
import freetype
from PIL import Image, ImageDraw, ImageFont

SH = os.path.expandvars(r"%LOCALAPPDATA%\Microsoft\Windows\Fonts\SourceHanSansCN-Regular.otf")
FZX = os.path.expandvars(r"%LOCALAPPDATA%\Microsoft\Windows\Fonts\方正像素24.TTF")
FZ_TTF = os.path.expandvars(r"%LOCALAPPDATA%\Microsoft\Windows\Fonts\方正像素24.TTF")


def gray24(path, ch, th=0.46):
    face = freetype.Face(path)
    face.set_pixel_sizes(0, 24)
    face.load_char(ch, freetype.FT_LOAD_RENDER | freetype.FT_LOAD_TARGET_NORMAL)
    g = face.glyph
    bm = g.bitmap
    out = np.zeros((24, 24), np.float32)
    if bm.width == 0 or bm.rows == 0:
        return out
    arr = np.array(bm.buffer, dtype=np.uint8).reshape(bm.rows, bm.pitch)[:, :bm.width].astype(np.float32) / 255.0
    oy, ox = 22 - g.bitmap_top, g.bitmap_left
    h, w = arr.shape
    ys, ye = max(0, -oy), min(h, 24 - oy)
    xs, xe = max(0, -ox), min(w, 24 - ox)
    if ye > ys and xe > xs:
        out[oy + ys:oy + ye, ox + xs:ox + xe] = arr[ys:ye, xs:xe]
    return out


def fix_h(bits, gray):
    """孤立 1px 横笔 → 2px。只在不会造成 3px 厚时补。"""
    out = bits.copy()
    H, W = bits.shape
    for y in range(1, H - 1):
        x = 0
        while x < W:
            if not out[y, x]:
                x += 1
                continue
            x0 = x
            while x < W and out[y, x]:
                x += 1
            x1 = x
            L = x1 - x0
            if L < 4:
                continue
            up = out[y - 1, x0:x1].sum()
            dn = out[y + 1, x0:x1].sum()
            if up <= L * 0.3 and dn <= L * 0.3:
                gu = gray[y - 1, x0:x1].mean()
                gd = gray[y + 1, x0:x1].mean()
                yy = y - 1 if gu >= gd else y + 1
                if not (0 <= yy < H):
                    continue
                for xx in range(x0, x1):
                    if yy == y - 1 and y - 2 >= 0 and out[y - 2, xx]:
                        continue
                    if yy == y + 1 and y + 2 < H and out[y + 2, xx]:
                        continue
                    out[yy, xx] = True
    return out


def fix_v(bits, gray):
    """孤立 1px 竖笔 → 2px。"""
    out = bits.copy()
    H, W = bits.shape
    for x in range(1, W - 1):
        y = 0
        while y < H:
            if not out[y, x]:
                y += 1
                continue
            y0 = y
            while y < H and out[y, x]:
                y += 1
            y1 = y
            L = y1 - y0
            if L < 4:
                continue
            lf = out[y0:y1, x - 1].sum()
            rt = out[y0:y1, x + 1].sum()
            if lf <= L * 0.3 and rt <= L * 0.3:
                gl = gray[y0:y1, x - 1].mean()
                gr = gray[y0:y1, x + 1].mean()
                xx = x - 1 if gl >= gr else x + 1
                if not (0 <= xx < W):
                    continue
                for yy in range(y0, y1):
                    if xx == x - 1 and x - 2 >= 0 and out[yy, x - 2]:
                        continue
                    if xx == x + 1 and x + 2 < W and out[yy, x + 2]:
                        continue
                    out[yy, xx] = True
    return out


def render_fzx(ch):
    try:
        f = ImageFont.truetype(FZX, 24)
    except Exception:
        f = ImageFont.truetype(FZ_TTF, 24)
    m = f.getmask(ch, mode="1")
    out = np.zeros((24, 24), bool)
    w, h = m.size
    for r in range(h):
        for c in range(w):
            if m.getpixel((c, r)) and r < 24 and c < 24:
                out[r, c] = True
    return out


SAMPLE = "灰烬王：亚瑟　第五幕　红衣白鹳"

rows = []
for ch in SAMPLE:
    if ch in "　：":
        rows.append(("blank", ch))
        continue
    g = gray24(SH, ch)
    b = g >= 0.46
    fx = fix_h(b, g)
    fx = fix_v(fx, g)
    rows.append(((b, fx, render_fzx(ch)), ch))

# 拼图：三行，每行一整句
SCALE = 3
CELL = 26
W = CELL * SCALE * (len(SAMPLE) + 4)
img = Image.new("1", (W, 3 * (CELL * SCALE + 10) + 20), 1)
d = ImageDraw.Draw(img)
labels = ["原始 24px", "笔画归一后", "现行方正像素24"]
for i, label in enumerate(labels):
    y0 = 10 + i * (CELL * SCALE + 10)
    d.text((4, y0 - 4), label, fill=0)
    x = 150
    for item in rows:
        if item[0] == "blank":
            x += CELL * SCALE
            continue
        mats, ch = item
        m = mats[i]
        for r in range(24):
            for c in range(24):
                if m[r, c]:
                    d.rectangle([x + c * SCALE, y0 + r * SCALE,
                                 x + c * SCALE + SCALE - 1, y0 + r * SCALE + SCALE - 1], fill=0)
        x += CELL * SCALE

img.save(os.path.expandvars(r"%LOCALAPPDATA%\Temp\glyph_fix.png"))
print("saved", img.size)

# 统计改善
from collections import Counter
def stat(fn):
    hc, vc = Counter(), Counter()
    for item in rows:
        if item[0] == "blank":
            continue
        m = fn(item)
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
        return mode, mc / n, cnt.get(1, 0) / n
    return s(hc), s(vc)

print("原始   ", stat(lambda it: it[0][0]), stat(lambda it: it[0][0]))
print("归一后 ", stat(lambda it: it[0][1]), stat(lambda it: it[0][1]))
print("方正24 ", stat(lambda it: it[0][2]), stat(lambda it: it[0][2]))