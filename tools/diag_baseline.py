# -*- coding: utf-8 -*-
"""对比 bundle 现状（独立 bbox 裁剪+垂直居中）与固定基线方案在 24 档 ASCII 上的纵向对齐。
输出每个字母墨点行区间(0..23)；现状下不同字母基线参差，固定基线法普通字母底行应对齐。
"""
from PIL import Image, ImageFont, ImageDraw

FONT = r"F:\esp32\typewriter-s3\tools\fonts\fzx_pixel24.ttf"
BOX_W, BOX_H = 12, 24
CHARS = ["b", "d", "h", "n", "o", "g", "p", "y", "a", "e", "x", "q"]


def rows_of(img, w, h):
    px = img.load()
    ir = [r for r in range(h) if any(px[c, r] < 128 for c in range(w))]
    return (min(ir), max(ir)) if ir else (-1, -1)


# 现状：大画布 -> 独立 bbox 裁剪 -> 等比缩入 -> 垂直居中（复刻 gen_font_bundle.render_one）
def cur(path, ch):
    font = ImageFont.truetype(path, BOX_H)
    S = BOX_H + 10
    img = Image.new("L", (S, S), 255)
    ImageDraw.Draw(img).text((5, 4), ch, font=font, fill=0)
    px = img.load()
    rows = [r for r in range(S) for c in range(S) if px[c, r] < 128]
    cols = [c for c in range(S) for r in range(S) if px[c, r] < 128]
    if not rows:
        return None
    crop = img.crop((min(cols), min(rows), max(cols) + 1, max(rows) + 1))
    w, h = crop.size
    if w > BOX_W or h > BOX_H:
        sc = min(BOX_W / w, BOX_H / h)
        crop = crop.resize((max(1, round(w * sc)), max(1, round(h * sc))), Image.LANCZOS)
        w, h = crop.size
    canvas = Image.new("L", (BOX_W, BOX_H), 255)
    canvas.paste(crop, ((BOX_W - w) // 2, (BOX_H - h) // 2))
    return rows_of(canvas, BOX_W, BOX_H)


# 拟改：整行 line_h 为垂直基准，水平按单字 bbox 裁剪，垂直不做单字居中（保基线一致）
def fixed(path, ch):
    font = ImageFont.truetype(path, BOX_H)
    ascent, descent = font.getmetrics()
    line_h = ascent + descent
    pad = 3
    S = line_h + 2 * pad
    img = Image.new("L", (S, S), 255)
    ImageDraw.Draw(img).text((pad, pad), ch, font=font, fill=0)
    px = img.load()
    cols = [c for c in range(S) for r in range(S) if px[c, r] < 128]
    rows = [r for r in range(S) for c in range(S) if px[c, r] < 128]
    if not cols:
        return None
    c0, c1 = min(cols), max(cols)
    crop = img.crop((c0, pad, c1 + 1, pad + line_h))
    w, h = crop.size
    # 整行等比映射到 BOX_H；水平方向若超宽再缩
    sc = min(1.0, BOX_W / w) if w > BOX_W else 1.0
    if sc < 1.0:
        crop = crop.resize((max(1, round(w * sc)), BOX_H), Image.LANCZOS)
    else:
        crop = crop.resize((max(1, w), BOX_H), Image.LANCZOS)
    w, h = crop.size
    canvas = Image.new("L", (BOX_W, BOX_H), 255)
    canvas.paste(crop, ((BOX_W - w) // 2, 0))
    return rows_of(canvas, BOX_W, BOX_H)


print(f"{'ch':>3} | {'现状 bbox居中':>16} | {'固定基线':>16}")
for ch in CHARS:
    a = cur(FONT, ch)
    b = fixed(FONT, ch)
    sa = f"{a[0]:2d}..{a[1]:2d}" if a else "  -  "
    sb = f"{b[0]:2d}..{b[1]:2d}" if b else "  -  "
    print(f"{ch:>3} | {sa:>16} | {sb:>16}")
