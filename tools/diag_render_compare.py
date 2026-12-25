# -*- coding: utf-8 -*-
"""对比 ASCII 三种纵向排布方案在 24 框内的效果，输出逐行墨点 + 对比 PNG。
A 现状：整行 line_h 压到 box_h（纵向 LANCZOS 压缩）
B 基线对齐：墨迹垂直裁剪去行距空白，按基线贴入，纵向不缩放
C 原生贴顶：box_h 画布原生渲染，不裁不缩，descent 溢出裁掉
"""
from PIL import Image, ImageFont, ImageDraw
import os

FONTS = {
    "fzx":  r"F:\esp32\typewriter-s3\tools\fonts\fzx_pixel24.ttf",
    "song": r"C:\Windows\Fonts\STZHONGS.TTF",
}
BOX_W, BOX_H = 12, 24
CHARS = ["b", "d", "o", "a", "g", "p", "n", "x"]


def rows_of(img):
    w, h = img.size
    px = img.load()
    return [sum(1 for c in range(w) if px[c, r] < 128) for r in range(h)]


def scheme_A(path, ch):
    font = ImageFont.truetype(path, BOX_H)
    a, d = font.getmetrics(); line_h = a + d
    pad = 3; S = line_h + 2 * pad
    img = Image.new("L", (S, S), 255)
    ImageDraw.Draw(img).text((pad, pad), ch, font=font, fill=0)
    px = img.load()
    cols = [c for c in range(S) for r in range(S) if px[c, r] < 128]
    rows = [r for r in range(S) for c in range(S) if px[c, r] < 128]
    c0, c1 = min(cols), max(cols)
    crop = img.crop((c0, pad, c1 + 1, pad + line_h))
    w, h = crop.size
    if w > BOX_W:
        sc = BOX_W / w; crop = crop.resize((BOX_W, max(1, round(h * sc))), Image.LANCZOS); w, h = crop.size
    if h != BOX_H:
        crop = crop.resize((max(1, w), BOX_H), Image.LANCZOS)
    cv = Image.new("L", (BOX_W, BOX_H), 255)
    cv.paste(crop, ((BOX_W - crop.size[0]) // 2, 0))
    return cv


def scheme_B(path, ch):
    font = ImageFont.truetype(path, BOX_H)
    ascent, descent = font.getmetrics()
    pad = 4; S = BOX_H + 2 * pad
    img = Image.new("L", (S, S), 255)
    ImageDraw.Draw(img).text((pad, pad), ch, font=font, fill=0)
    px = img.load()
    cols = [c for c in range(S) for r in range(S) if px[c, r] < 128]
    rows = [r for r in range(S) for c in range(S) if px[c, r] < 128]
    if not cols: return Image.new("L", (BOX_W, BOX_H), 255)
    c0, c1, r0, r1 = min(cols), max(cols), min(rows), max(rows)
    crop = img.crop((c0, r0, c1 + 1, r1 + 1))
    w, h = crop.size
    base_src = pad + ascent - r0
    base_dst = BOX_H - 3
    y = base_dst - base_src
    if h > BOX_H:
        sc = BOX_H / h; crop = crop.resize((max(1, round(w * sc)), BOX_H), Image.LANCZOS); y = 0
    cv = Image.new("L", (BOX_W, BOX_H), 255)
    cv.paste(crop, ((BOX_W - crop.size[0]) // 2, y))
    return cv


def scheme_C(path, ch):
    font = ImageFont.truetype(path, BOX_H)
    img = Image.new("L", (BOX_W, BOX_H), 255)
    ImageDraw.Draw(img).text((0, -1), ch, font=font, fill=0)
    return img


SCHEMES = [("A压缩(现状)", scheme_A), ("B基线不压", scheme_B), ("C贴顶不裁", scheme_C)]

for fname, path in FONTS.items():
    if not os.path.exists(path): continue
    print(f"\n########## {fname} ##########")
    for lab, fn in SCHEMES:
        print(f"-- {lab} --")
        for ch in CHARS:
            rows = rows_of(fn(path, ch))
            ink = [(i, v) for i, v in enumerate(rows) if v]
            print(f"  '{ch}': " + " ".join(f"{i}:{v}" for i, v in ink))

# 拼对比 PNG
SC = 6
block_w = 110 + len(CHARS) * (BOX_W * SC + 6)
block_h = len(SCHEMES) * (BOX_H * SC + 10) + 10
canvas = Image.new("L", (block_w * len(FONTS) + 20, block_h), 255)
dr = ImageDraw.Draw(canvas)
for bi, (fname, path) in enumerate(FONTS.items()):
    if not os.path.exists(path): continue
    ox = bi * (block_w + 20)
    dr.text((ox + 6, 2), fname, fill=0)
    for ri, (lab, fn) in enumerate(SCHEMES):
        y0 = 10 + ri * (BOX_H * SC + 10)
        dr.text((ox + 2, y0 + BOX_H * SC // 2), lab, fill=0)
        for ci, ch in enumerate(CHARS):
            seg = fn(path, ch)
            x0 = ox + 110 + ci * (BOX_W * SC + 6)
            for r in range(BOX_H):
                for c in range(BOX_W):
                    if seg.load()[c, r] < 128:
                        for dy in range(SC):
                            for dx in range(SC):
                                canvas.putpixel((x0 + c * SC + dx, y0 + r * SC + dy), 0)
out = r"F:\esp32\typewriter-s3\tools\diag_compare.png"
canvas.save(out)
print("\nsaved", out)
