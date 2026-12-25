# -*- coding: utf-8 -*-
"""792x272 / 1bit 壁纸样张 v2：四行对比（鸿蒙黑 / 思源 0.50 / 思源 0.42 / 缝合像素）。
输出 /sdcard/wallpapers 可直接用的位深 1 灰度 PNG。"""
import io
import os

import freetype
import numpy as np
from PIL import Image, ImageDraw, ImageFont

LIB = os.path.expandvars(r"%USERPROFILE%\字体库")
HM = r"C:\Windows\Fonts\HarmonyOS_Sans_SC_Regular.ttf"
SH = os.path.expandvars(r"%LOCALAPPDATA%\Microsoft\Windows\Fonts\SourceHanSansCN-Regular.otf")
OUT = r"F:\esp32\typewriter-s3\tools\fonts_out\09.png"
W, H = 792, 272
SAMPLE = "灰烬王：亚瑟　第五幕　The Throne 68%　红衣白鹳"

img = Image.new("1", (W, H), 1)
d = ImageDraw.Draw(img)


def bdf_parse(path):
    lines = io.open(path, encoding="latin-1").read().split("\n")
    chars, i, n, cur = {}, 0, len(lines), None
    while i < n:
        L = lines[i].strip()
        if L.startswith("ENCODING "):
            cur = int(L.split()[1])
        elif L.startswith("BBX ") and cur is not None:
            w, h, xo, yo = [int(t) for t in L.split()[1:5]]
            j, rows = i + 2, []
            while j < n and not lines[j].strip().startswith("ENDCHAR"):
                if lines[j].strip():
                    rows.append(lines[j].strip())
                j += 1
            chars[cur] = (w, h, xo, yo, rows)
            cur, i = None, j
        i += 1
    return chars


FU = bdf_parse(os.path.join(LIB, "fusion12.bdf"))


def draw_vector(text, path, x, y, size=24, thresh=0.50):
    """y 是行顶；基线落在 y+20。"""
    face = freetype.Face(path)
    face.set_pixel_sizes(0, size)
    for ch in text:
        if ch == "　":
            x += size
            continue
        if ch == " ":
            x += size // 3
            continue
        face.load_char(ch, freetype.FT_LOAD_RENDER | freetype.FT_LOAD_TARGET_NORMAL)
        g = face.glyph
        bm = g.bitmap
        if bm.width and bm.rows:
            arr = np.array(bm.buffer, dtype=np.uint8).reshape(bm.rows, bm.pitch)[:, :bm.width]
            m = arr >= int(255 * thresh)
            ox, oy = x + g.bitmap_left, y + 20 - g.bitmap_top
            for r in range(bm.rows):
                for c in range(bm.width):
                    if m[r, c]:
                        xx, yy = ox + c, oy + r
                        if 0 <= xx < W and 0 <= yy < H:
                            img.putpixel((xx, yy), 0)
        x += g.advance.x >> 6


def draw_12x2(text, x, y, box=24):
    for chx in text:
        cp = ord(chx)
        if chx == "　":
            x += box
            continue
        if cp not in FU:
            x += box // 2
            continue
        w, h, xo, yo, rows = FU[cp]
        step = (w + 2) * 2
        cells = []
        for r, hr in enumerate(rows[:h]):
            vals = [int(hr[k:k + 2], 16) for k in range(0, len(hr) - 1, 2)]
            for c in range(min(w, len(vals) * 8)):
                if (vals[c // 8] >> (7 - c % 8)) & 1:
                    cells.append((r, c))
        W2, H2 = w * 2, h * 2
        ox = x + (box - W2) // 2
        oy = y + 20 + 2 - H2
        for r, c in cells:
            for dy in range(2):
                for dx in range(2):
                    xx, yy = ox + c * 2 + dx, oy + r * 2 + dy
                    if 0 <= xx < W and 0 <= yy < H:
                        img.putpixel((xx, yy), 0)
        x += step


def label(s, y, size=11):
    f = ImageFont.truetype(SH, size)
    m = f.getmask(s, mode="1")
    for r in range(m.size[1]):
        for c in range(m.size[0]):
            if m.getpixel((c, r)):
                img.putpixel((20 + c, y + r), 0)


draw_vector("24 号字 · 实机样张", SH, 20, 2, 17, 0.5)
d.line([(20, 26), (W - 20, 26)], fill=0)

y = 26
label("鸿蒙黑 Regular · 阈值 0.50", y)
draw_vector(SAMPLE, HM, 20, y + 13, 24, 0.50)
y += 62
label("思源黑 Regular · 阈值 0.50（就是你看的这版）", y)
draw_vector(SAMPLE, SH, 20, y + 13, 24, 0.50)
y += 62
label("思源黑 Regular · 阈值 0.42（笔画加重）", y)
draw_vector(SAMPLE, SH, 20, y + 13, 24, 0.42)
y += 62
label("缝合像素 12px ×2", y)
draw_12x2(SAMPLE, 20, y + 13, 24)

img.save(OUT)
b = open(OUT, "rb").read(33)
print("saved", OUT, os.path.getsize(OUT), "B  depth=%d ctype=%d %dx%d" % (
    b[24], b[25], int.from_bytes(b[16:20], "big"), int.from_bytes(b[20:24], "big")))