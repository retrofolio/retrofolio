"""D226 圆角框断口对照：左=旧（每行只落一个弧点），右=新（每行补横线到上一行弧点）。
   直接复刻 render.c draw_round_frame() 的两版算法，放大 6 倍看四角。"""
from PIL import Image, ImageDraw
import os
import math

R = 10
W, H = 120, 74

def draw_old(img, ox, oy, x0, y0, x1, y1, r):
    d = ImageDraw.Draw(img)
    for x in range(x0 + r, x1 - r + 1):
        d.point((ox + x, oy + y0)); d.point((ox + x, oy + y1))
    for y in range(y0 + r, y1 - r + 1):
        d.point((ox + x0, oy + y)); d.point((ox + x1, oy + y))
    for dy in range(r):
        t = r - dy
        h = r * r - t * t
        dx = int(math.sqrt(h if h > 0 else 0) + 0.5)
        dx = max(0, min(r, dx))
        xl, xr = x0 + r - dx, x1 - r + dx
        for xx in (xl, xr):
            d.point((ox + xx, oy + y0 + dy)); d.point((ox + xx, oy + y1 - dy))

def draw_new(img, ox, oy, x0, y0, x1, y1, r):
    d = ImageDraw.Draw(img)
    for x in range(x0 + r, x1 - r + 1):
        d.point((ox + x, oy + y0)); d.point((ox + x, oy + y1))
    for y in range(y0 + r, y1 - r + 1):
        d.point((ox + x0, oy + y)); d.point((ox + x1, oy + y))
    pl, pr = x0 + r, x1 - r
    for dy in range(r):
        t = r - dy
        h = r * r - t * t
        dx = int(math.sqrt(h if h > 0 else 0) + 0.5)
        dx = max(0, min(r, dx))
        xl, xr = x0 + r - dx, x1 - r + dx
        for a, b in ((xl, pl), (xr, pr)):
            lo, hi = min(a, b), max(a, b)
            for x in range(lo, hi + 1):
                d.point((ox + x, oy + y0 + dy)); d.point((ox + x, oy + y1 - dy))
        pl, pr = xl, xr

S = 6
sheet = Image.new("L", (W * 2 * S + 30, H * S + 20), 255)
a = Image.new("L", (W, H), 255); draw_old(a, 0, 0, 6, 6, W - 7, H - 7, R)
b = Image.new("L", (W, H), 255); draw_new(b, 0, 0, 6, 6, W - 7, H - 7, R)
sheet.paste(a.resize((W * S, H * S), Image.NEAREST), (0, 20))
sheet.paste(b.resize((W * S, H * S), Image.NEAREST), (W * S + 30, 20))
dr = ImageDraw.Draw(sheet)
dr.text((6, 4), "BEFORE (single dot per row)", fill=0)
dr.text((W * S + 36, 4), "AFTER (row filled to prev arc)", fill=0)
out = os.path.expandvars(r"%LOCALAPPDATA%\Temp\round_corner_226.png")
sheet.save(out)
print(out, sheet.size)