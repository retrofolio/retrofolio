# -*- coding: utf-8 -*-
"""按固件 render.c 的规则在 PC 上合成中英混排行，用于像素级核对对齐。
参数与 main/render.c 保持一致：pitch_cjk 28 / pitch_ascii 14 / ASCII_DY -2 /
ascii_dy_for('-')=-9、括号 0 / ascii_dx_for('[({')=+7。
用法：python tools/preview_mix.py
"""
import re, io, os
from PIL import Image, ImageDraw

ROOT = os.path.dirname(os.path.abspath(__file__))
MAIN = os.path.join(ROOT, "..", "main")

def load_cjk():
    s = io.open(os.path.join(MAIN, "font_cjk16x24.h"), encoding="utf-8", errors="replace").read()
    cps = [int(v, 0) for v in re.search(r"cjk16_cp\[[^\]]*\]\s*=\s*\{(.*?)\}", s, re.S).group(1).replace("\n", " ").split(",") if v.strip()]
    body = re.search(r"cjk16_glyph\[[^\]]*\]\[72\]\s*=\s*\{(.*?)\n\};", s, re.S).group(1)
    rows = re.findall(r"\{([^{}]*)\}", body)
    glyphs = []
    for r in rows:
        glyphs.append([int(v, 16) for v in re.findall(r"0x[0-9a-fA-F]+", r)])
    assert len(cps) == len(glyphs), (len(cps), len(glyphs))
    return dict(zip(cps, glyphs))

def load_ascii():
    s = io.open(os.path.join(MAIN, "font14x24.h"), encoding="utf-8", errors="replace").read()
    body = re.search(r"font14x24\[95\]\[48\]\s*=\s*\{(.*?)\n\};", s, re.S).group(1)
    return [([int(v, 16) for v in re.findall(r"0x[0-9a-fA-F]+", ln)]) for ln in body.strip().split("\n")]

CJK = load_cjk()
ASC = load_ascii()

def ascii_dy(cp):
    ch = chr(cp)
    if ch == "-":
        return -7
    if ch in "[](){}|/\\":
        return 2
    return 0

def ascii_dx(cp):
    return 7 if chr(cp) in "[({" else 0

def width_of(cp):
    return 12 if 0x20 <= cp <= 0x7E else 24

def blit(img, g, x, y, w, nb):
    px = img.load()
    for r in range(24):
        for c in range(w):
            byte = g[r * nb + c // 8]
            if (byte >> (7 - (c % 8))) & 1:
                xx, yy = x + c, y + r
                if 0 <= xx < img.width and 0 <= yy < img.height:
                    px[xx, yy] = 0

def draw_line(img, text, x0, y0, highlight=False):
    x = x0
    for ch in text:
        cp = ord(ch)
        if 0x20 <= cp <= 0x7E:
            g = ASC[cp - 0x20]
            blit(img, g, x + ascii_dx(cp), y0 + ascii_dy(cp), 12, 2)
            x += 14
        elif cp in CJK:
            blit(img, CJK[cp], x, y0, 24, 3)
            x += 28
        else:
            x += 28
    return x

lines = [
    "play PYG play",
    "AaBb 0123 PYG",
    "12-20 19:05 88%",
    "[写作] 更新19:05",
    "abcdefghijklm",
    "nopqrstuvwxyz",
    "ABCDEFGHIJKLM",
    "NOPQRSTUVWXYZ",
]
W, H = 792, 24 * len(lines) + 8 * (len(lines) - 1) + 16
img = Image.new("L", (W, H), 255)
y = 8
for t in lines:
    draw_line(img, t, 12, y)
    y += 32

# 基线参考线（汉字底 22 -> y+22；字母基线 -> y+21+(-2)=y+19）
out = img.resize((img.width * 2, img.height * 2), Image.NEAREST)
p = os.path.join(ROOT, "fonts_out", "d404_mix.png")
out.save(p)

# 4x 局部：前两行 + 括号行
crop = img.crop((0, 0, 320, H)).resize((320 * 4, H * 4), Image.NEAREST)
crop.save(os.path.join(ROOT, "fonts_out", "d404_mix_zoom.png"))
print(p, out.size)