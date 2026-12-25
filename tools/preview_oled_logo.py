# -*- coding: utf-8 -*-
"""按固件同款 6×7 网格模 + K=3 在 256×64 画布上模拟下屏 logo，导出预览 PNG。
自包含解析 main/font_splash.h，不依赖生成脚本的 stdout 钩子。"""
import os, re, io, sys
from PIL import Image, ImageDraw

ROOT = os.path.dirname(os.path.abspath(__file__))
MAIN = os.path.join(ROOT, "..", "main")
HEADER = os.path.join(MAIN, "font_splash.h")
OUT = os.path.join(ROOT, "..", "assets", "boot_anim", "logo_oled_preview.png")

WORD = "retrofolio"
UNIQ = "retofli"
COLS, ROWS, THRESH, GAP_COLS = 6, 7, 0.16, 1
K = 3
W, H = 256, 64
CELL_H, CELL_W, ROW_BYTES = 56, 41, 6

text = io.open(HEADER, encoding="utf-8").read()
m = re.search(r"splash_glyph\[SPLASH_COUNT\].*?\{(.*?)\};", text, re.S)
data = bytes(int(x, 16) for x in re.findall(r"0x([0-9A-Fa-f]{2})", m.group(1)))
glyphs = [data[i*CELL_H*ROW_BYTES:(i+1)*CELL_H*ROW_BYTES] for i in range(len(UNIQ))]

def ink(g, r, c):
    return bool(g[r*ROW_BYTES + c//8] & (1 << (7 - c % 8)))

def aggregate(g):
    cw, ch = CELL_W/COLS, CELL_H/ROWS
    grid = []
    for ry in range(ROWS):
        row = []
        for cx in range(COLS):
            xA, xB = int(cx*cw), int((cx+1)*cw)
            yA, yB = int(ry*ch), int((ry+1)*ch)
            hit = tot = 0
            for r in range(yA, yB):
                for c in range(xA, xB):
                    tot += 1
                    if ink(g, r, c): hit += 1
            row.append(bool(tot and hit/tot >= THRESH))
        grid.append(row)
    return grid

grids = {ch: aggregate(glyphs[UNIQ.index(ch)]) for ch in UNIQ}
adv = COLS + GAP_COLS
total = (len(WORD)-1)*adv + COLS
x0 = (W - total*K)//2
y0 = (H - ROWS*K)//2

img = Image.new("L", (W, H), 255)
d = ImageDraw.Draw(img)
x = x0
for ch in WORD:
    g = grids[ch]
    for ry in range(ROWS):
        for cx in range(COLS):
            if g[ry][cx]:
                d.rectangle([x+cx*K, y0+ry*K, x+cx*K+K-1, y0+ry*K+K-1], fill=0)
    x += adv*K

img.resize((W*2, H*2), Image.NEAREST).save(OUT)
print("预览 ->", os.path.relpath(OUT, ROOT), f"词宽={total*K}px 字高={ROWS*K}px 起点=({x0},{y0})")
