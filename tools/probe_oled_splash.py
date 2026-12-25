# -*- coding: utf-8 -*-
"""探查 DatCub 字体在不同渲染字号下，retrofolio 各字母墨框宽/高与整词排版总宽。
仅 dry-run，不改头文件。"""
import os, io, sys
from PIL import Image, ImageFont, ImageDraw

sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding="utf-8")
ROOT = os.path.dirname(os.path.abspath(__file__))
FONT = os.path.join(ROOT, "fonts", "DatCub-Regular.ttf")
CHARS = "retrofolio"

def ink_bbox(img):
    px = img.load(); w, h = img.size
    xs = [x for y in range(h) for x in range(w) if px[x, y] < 128]
    ys = [y for y in range(h) for x in range(w) if px[x, y] < 128]
    if not xs: return None
    return min(xs), min(ys), max(xs)+1, max(ys)+1

def measure(size, gap):
    font = ImageFont.truetype(FONT, size)
    big = size + 20
    widths = {}
    hmax = 0
    for ch in dict.fromkeys(CHARS):
        img = Image.new('L', (big*2, big*2), 255)
        ImageDraw.Draw(img).text((big//2, big//2), ch, font=font, fill=0)
        b = ink_bbox(img)
        w = b[2]-b[0]; h = b[3]-b[1]
        widths[ch] = (w, h)
        hmax = max(hmax, h)
    total = sum(widths[c][0] + gap for c in CHARS) - gap
    return widths, hmax, total

for size in (24, 26, 28, 30, 32, 34, 36):
    for gap in (2, 3, 4):
        widths, hmax, total = measure(size, gap)
        mark = " <==" if total <= 244 and hmax <= 34 else ""
        print(f"size={size:2d} gap={gap} hmax={hmax:2d} total={total:3d}"
              f"  per={ {k:v[0] for k,v in widths.items()} }{mark}")
