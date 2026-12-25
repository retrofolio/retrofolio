# -*- coding: utf-8 -*-
"""离线核对 OLED ASCII 8x16 字模基线：打印每个字母墨点所在行号区间与位图。"""
from PIL import Image, ImageFont, ImageDraw

FONT = r"F:\esp32\typewriter-s3\tools\fonts\fzx_pixel16.ttf"
font = ImageFont.truetype(FONT, 16)

def render(ch):
    img = Image.new('L', (8, 16), 255)
    ImageDraw.Draw(img).text((0, 0), ch, font=font, fill=0)
    px = img.load()
    rows = []
    for r in range(16):
        b = 0
        for c in range(8):
            if px[c, r] < 128:
                b |= 1 << (7 - c)
        rows.append(b)
    ink_rows = [r for r in range(16) if rows[r]]
    return rows, ink_rows

for ch in ["b", "d", "h", "n", "o", "g", "p", "y", "a", "e", "x"]:
    rows, ir = render(ch)
    lo, hi = (min(ir), max(ir)) if ir else (-1, -1)
    print(f"'{ch}' rows {lo:2d}..{hi:2d}  " + " ".join(f"{r:02X}" for r in rows))
