# -*- coding: utf-8 -*-
"""预览三个新 SD 字库 bundle 的实际字形。"""
import os
import struct

import numpy as np
from PIL import Image, ImageDraw, ImageFont

OUT = r"F:\esp32\typewriter-s3\tools\fonts_out"
SAMPLE = "灰烬王：亚瑟　第五幕　The Throne 68%　红衣白鹳"


def load(path):
    d = open(path, "rb").read()
    magic, ver, fam, px, cw, ch, aw, ah, cn, an, crc = struct.unpack("<4sHBBBBBBIII", d[:24])
    body = d[24:]
    cps = list(struct.unpack("<%dH" % cn, body[:cn * 2]))
    off = cn * 2
    bpc = (cw + 7) // 8
    gsize = ch * bpc
    cjk = {}
    for i, cp in enumerate(cps):
        cjk[cp] = body[off + i * gsize: off + (i + 1) * gsize]
    off += cn * gsize
    abpc = (aw + 7) // 8
    asz = ah * abpc
    asc = {}
    for i in range(an):
        asc[0x20 + i] = body[off + i * asz: off + (i + 1) * asz]
    return dict(cw=cw, ch=ch, aw=aw, ah=ah, cjk=cjk, asc=asc)


def mat(g, w, h):
    bpc = (w + 7) // 8
    m = np.zeros((h, w), bool)
    for r in range(h):
        for c in range(w):
            if g[r * bpc + c // 8] & (0x80 >> (c % 8)):
                m[r, c] = True
    return m


files = [("柳宋 24", "f0p24.bin"), ("粗柳坊新 24x", "f3p24.bin"), ("缝合像素 12×2", "f4p24.bin")]
W, H = 792, 60 * len(files) + 20
img = Image.new("1", (W, H), 1)
d = ImageDraw.Draw(img)
lf = ImageFont.truetype(os.path.expandvars(r"%LOCALAPPDATA%\Microsoft\Windows\Fonts\SourceHanSansCN-Regular.otf"), 12)

for row, (name, fn) in enumerate(files):
    f = load(os.path.join(OUT, fn))
    y0 = 10 + row * 60
    m = lf.getmask(name, mode="1")
    for r in range(m.size[1]):
        for c in range(m.size[0]):
            if m.getpixel((c, r)):
                img.putpixel((4 + c, y0 + r), 0)
    x = 110
    for chx in SAMPLE:
        cp = ord(chx)
        if chx == "　":
            x += 24
            continue
        if cp < 0x80:
            g = f["asc"].get(cp)
            if g is None:
                x += 6
                continue
            mm = mat(g, f["aw"], f["ah"])
            for r in range(f["ah"]):
                for c in range(f["aw"]):
                    if mm[r, c]:
                        img.putpixel((x + c, y0 + 6 + r), 0)
            x += 12
        else:
            g = f["cjk"].get(cp)
            if g is None:
                x += 24
                continue
            mm = mat(g, f["cw"], f["ch"])
            for r in range(f["ch"]):
                for c in range(f["cw"]):
                    if mm[r, c]:
                        img.putpixel((x + c, y0 + 6 + r), 0)
            x += 24

img = img.resize((W * 2, H * 2), Image.NEAREST)
img.save(os.path.expandvars(r"%LOCALAPPDATA%\Temp\ofl_bundles.png"))
print("saved", img.size)