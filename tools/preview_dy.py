# -*- coding: utf-8 -*-
"""三档 ASCII_DY 对比出图：让用户在基线派/中线派之间一次选定。
每档竖排三行样本，三档横向并排，顶部用同一套字模标注档位。
用法：python tools/preview_dy.py
"""
import re, io, os
from PIL import Image

ROOT = os.path.dirname(os.path.abspath(__file__))
MAIN = os.path.join(ROOT, "..", "main")
OUT = os.path.join(ROOT, "fonts_out")

def load_cjk():
    s = io.open(os.path.join(MAIN, "font_cjk16x24.h"), encoding="utf-8", errors="replace").read()
    cps = [int(v, 0) for v in re.search(r"cjk16_cp\[[^\]]*\]\s*=\s*\{(.*?)\}", s, re.S).group(1).replace("\n", " ").split(",") if v.strip()]
    body = re.search(r"cjk16_glyph\[[^\]]*\]\[72\]\s*=\s*\{(.*?)\n\};", s, re.S).group(1)
    rows = re.findall(r"\{([^{}]*)\}", body)
    return dict(zip(cps, [[int(v, 16) for v in re.findall(r"0x[0-9a-fA-F]+", r)] for r in rows]))

def load_ascii():
    s = io.open(os.path.join(MAIN, "font14x24.h"), encoding="utf-8", errors="replace").read()
    body = re.search(r"font14x24\[95\]\[48\]\s*=\s*\{(.*?)\n\};", s, re.S).group(1)
    return [[int(v, 16) for v in re.findall(r"0x[0-9a-fA-F]+", ln)] for ln in body.strip().split("\n")]

CJK, ASC = load_cjk(), load_ascii()

def dy_for(cp, base):
    ch = chr(cp)
    if ch == "-":
        return base - 10
    if ch in "[](){}|/\\":
        return base - 3
    return base

def blit(img, g, x, y, w, nb):
    px = img.load()
    for r in range(24):
        for c in range(w):
            if (g[r * nb + c // 8] >> (7 - (c % 8))) & 1:
                xx, yy = x + c, y + r
                if 0 <= xx < img.width and 0 <= yy < img.height:
                    px[xx, yy] = 0

def line(img, text, x0, y0, base):
    x = x0
    for ch in text:
        cp = ord(ch)
        if 0x20 <= cp <= 0x7E:
            blit(img, ASC[cp - 0x20], x + (7 if ch in "[({" else 0), y0 + dy_for(cp, base), 12, 2)
            x += 14
        elif cp in CJK:
            blit(img, CJK[cp], x, y0, 24, 3)
            x += 28
        else:
            x += 28
    return x

TEXTS = ["play PYG", "19:05 88%", "[写作]12-20", "abcdefghij"]
BASES = [(3, "Dy+3 基线齐"), (1, "Dy+1 折中"), (-2, "Dy-2 中线齐")]

CW, ROWH, PAD = 400, 30, 6
H = 30 + ROWH * len(TEXTS) + PAD
img = Image.new("L", (CW * 3, H), 255)
for i, (base, label) in enumerate(BASES):
    ox = i * CW
    line(img, str(base + 10) + " " + label, ox + 8, 2, 0)
    for j, t in enumerate(TEXTS):
        line(img, t, ox + 8, 30 + j * ROWH, base)
    if i:
        for y in range(H):
            img.putpixel((ox, y), 160)
            img.putpixel((ox - 1, y), 235)

img.resize((img.width * 2, img.height * 2), Image.NEAREST).save(os.path.join(OUT, "d404_dy_3way.png"))
print("ok", img.size)