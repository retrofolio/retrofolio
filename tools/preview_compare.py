# -*- coding: utf-8 -*-
"""在 256x64 画布上对比不同网格聚合的 retrofolio logo，纯 PC 预览，不烧录。
读 main/font_splash.h 56px 定稿模，按 cols x rows 网格聚成方块，整数倍 K 点对点放大。
输出单方案 PNG + 一张并排总览到 assets/boot_anim/preview_compare/。
"""
import os, re, io, sys
from PIL import Image, ImageDraw

sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding="utf-8")
ROOT = os.path.dirname(os.path.abspath(__file__))
MAIN = os.path.join(ROOT, "..", "main")
HEADER = os.path.join(MAIN, "font_splash.h")
OUTDIR = os.path.join(ROOT, "..", "assets", "boot_anim", "preview_compare")
os.makedirs(OUTDIR, exist_ok=True)

WORD = "retrofolio"
UNIQ = "retofli"
SCR_W, SCR_H = 256, 64
CELL_H, CELL_W, RB = 56, 41, 6

text = io.open(HEADER, encoding="utf-8").read()
m = re.search(r"splash_glyph\[SPLASH_COUNT\].*?\{(.*?)\};", text, re.S)
data = bytes(int(x, 16) for x in re.findall(r"0x([0-9A-Fa-f]{2})", m.group(1)))
glyphs = [data[i*CELL_H*RB:(i+1)*CELL_H*RB] for i in range(len(UNIQ))]

def ink(g, r, c):
    return bool(g[r*RB + c//8] & (1 << (7 - c % 8)))

def aggregate(g, cols, rows, thresh):
    cw, ch = CELL_W/cols, CELL_H/rows
    grid = []
    for ry in range(rows):
        row = []
        for cx in range(cols):
            xA, xB = int(cx*cw), int((cx+1)*cw)
            yA, yB = int(ry*ch), int((ry+1)*ch)
            hit = tot = 0
            for r in range(yA, yB):
                for c in range(xA, xB):
                    tot += 1
                    if ink(g, r, c): hit += 1
            row.append(bool(tot and hit/tot >= thresh))
        grid.append(row)
    return grid

# 方案：名称, cols, rows, gap_cols, thresh, K
SCHEMES = [
    ("B_4x5_K5", 4, 5, 1, 0.18, 5),
    ("C_5x6_K4", 5, 6, 1, 0.20, 4),
    ("D_6x7_K3", 6, 7, 1, 0.16, 3),
    ("E_5x5_K5", 5, 5, 1, 0.20, 5),
]

def render(cols, rows, gap, thresh, K):
    grids = {ch: aggregate(glyphs[UNIQ.index(ch)], cols, rows, thresh) for ch in UNIQ}
    adv = cols + gap
    total = (len(WORD)-1)*adv + cols
    pw, ph = total*K, rows*K
    if pw > SCR_W or ph > SCR_H:
        return None, pw, ph
    x0 = (SCR_W - pw)//2
    y0 = (SCR_H - ph)//2
    img = Image.new("L", (SCR_W, SCR_H), 255)
    d = ImageDraw.Draw(img)
    x = x0
    for ch in WORD:
        g = grids[ch]
        for ry in range(rows):
            for cx in range(cols):
                if g[ry][cx]:
                    d.rectangle([x+cx*K, y0+ry*K, x+cx*K+K-1, y0+ry*K+K-1], fill=0)
        x += adv*K
    return img, pw, ph

tiles = []
for name, cols, rows, gap, thresh, K in SCHEMES:
    img, pw, ph = render(cols, rows, gap, thresh, K)
    if img is None:
        print(f"{name}: 超宽 pw={pw} ph={ph}，跳过")
        continue
    big = img.resize((SCR_W*2, SCR_H*2), Image.NEAREST)
    big.save(os.path.join(OUTDIR, name + ".png"))
    tiles.append((name, big, pw, ph))
    print(f"{name}: 网格 {cols}x{rows} K={K} 词宽={pw} 字高={ph} -> {name}.png")

# 并排总览：每张一行，2x 尺寸
if tiles:
    tw, th = tiles[0][1].size
    sheet = Image.new("L", (tw, th*len(tiles) + 20*len(tiles)), 255)
    sy = 0
    for name, big, pw, ph in tiles:
        sheet.paste(big, (0, sy))
        sy += th + 20
    sheet.save(os.path.join(OUTDIR, "_overview.png"))
    print("总览 -> _overview.png", sheet.size)
