"""D227 下屏箭头对照：上=旧（W15/H11/2px + 3x3 尖端补块，方块不居中），下=新（W12/H9，方块居中，无补块）。
   只复刻轮廓，用于判断"尖儿凸出"和大小。"""
from PIL import Image, ImageDraw
import os

def line_thick(d, x0, y0, x1, y1, t, centered):
    dx, dy = abs(x1 - x0), abs(y1 - y0)
    sx = 1 if x0 < x1 else -1
    sy = 1 if y0 < y1 else -1
    err = dx - dy
    o = t // 2 if centered else 0
    for _ in range(256):
        d.rectangle([x0 - o, y0 - o, x0 - o + t - 1, y0 - o + t - 1], fill=0)
        if x0 == x1 and y0 == y1:
            break
        e2 = err * 2
        if e2 > -dy:
            err -= dy; x0 += sx
        if e2 < dx:
            err += dx; y0 += sy

def arrow(d, cx, cy, right, W, H, T, cap, centered):
    tip = cx + W if right else cx - W
    tail = cx - W if right else cx + W
    hx = tip - H if right else tip + H
    line_thick(d, tip, cy, tail, cy, T, centered)
    line_thick(d, tip, cy, hx, cy - H, T, centered)
    line_thick(d, tip, cy, hx, cy + H, T, centered)
    if cap:
        d.rectangle([tip - 1, cy - 1, tip + 1, cy + 1], fill=0)

S = 6
W0, H0 = 256, 64
img = Image.new("L", (W0, H0 * 2), 255)
d = ImageDraw.Draw(img)
arrow(d, 70, 32, False, 15, 11, 2, True, False)
arrow(d, W0 - 70, 32, True, 15, 11, 2, True, False)
arrow(d, 70, 32 + 64, False, 12, 9, 2, False, True)
arrow(d, W0 - 70, 32 + 64, True, 12, 9, 2, False, True)
d.text((4, 2), "BEFORE W15 H11 + 3x3 cap", fill=0)
d.text((4, 66), "AFTER  W12 H9 centered", fill=0)
out = os.path.expandvars(r"%LOCALAPPDATA%\Temp\tarot_arrow_227.png")
img.resize((W0 * S, H0 * 2 * S), Image.NEAREST).save(out)
print(out)