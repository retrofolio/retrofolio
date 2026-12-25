# -*- coding: utf-8 -*-
"""D429 预览：OLED 右上角电池（oled_game.c draw_battery）修复前后对比。
按源码逐像素复刻 12x9 框 + 内区填充 + 7x9 闪电，放大 12 倍。"""
import io, sys
from PIL import Image

sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding="utf-8")
OUT = r"F:\esp32\typewriter-s3\tools\fonts_out\d429_bat_compare.png"

BOLT = [0x1E, 0x0E, 0x1F, 0x07, 0x0E, 0x1C, 0x18, 0x10, 0x00]
BOLT_W = 7
SOC = 30


def draw(with_bolt):
    W, H = 12, 9            # 电池框
    px = [[0] * W for _ in range(H)]

    def fill(x0, y0, x1, y1):
        for y in range(max(0, y0), min(H, y1 + 1)):
            for x in range(max(0, x0), min(W, x1 + 1)):
                px[y][x] = 1

    # 外框（x1=W-1, y1=H-1）
    fill(0, 0, W - 1, 0)
    fill(0, H - 1, W - 1, H - 1)
    fill(0, 0, 0, H - 1)
    fill(W - 1, 0, W - 1, H - 1)
    # 内部电量格：inner_w = 10
    inner_w = W - 2
    fill_w = inner_w * SOC // 100
    if fill_w > 0:
        fill(1, 1, fill_w, H - 2)
    # 充电闪电：x = 0 + (12-7)//2 = 2，y 从 0 起 9 行
    if with_bolt:
        bx, by = (W - BOLT_W) // 2, 0
        for r, b in enumerate(BOLT):
            for c in range(BOLT_W):
                if b & (0x80 >> c):
                    y, x = by + r, bx + c
                    if 0 <= y < H and 0 <= x < W:
                        px[y][x] = 1
    return px


S = 12
M = 6
GAP = 10
imgs = []
for wb in (True, False):
    px = draw(wb)
    im = Image.new("L", (12 * S + M * 2, 9 * S + M * 2), 40)
    for y in range(9):
        for x in range(12):
            v = 255 if px[y][x] else 0
            for dy in range(S):
                for dx in range(S):
                    im.putpixel((M + x * S + dx, M + y * S + dy), v)
    imgs.append(im)

W = imgs[0].width
canvas = Image.new("L", (W, imgs[0].height * 2 + GAP), 90)
canvas.paste(imgs[0], (0, 0))
canvas.paste(imgs[1], (0, imgs[0].height + GAP))
canvas.save(OUT)
print("上=修复前(充电闪电叠进框内)  下=修复后(只有电量格)")
print("放大", S, "倍；soc =", SOC)
print("预览已存", OUT)