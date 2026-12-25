# -*- coding: utf-8 -*-
"""PC 端字体候选对比预览：按板上 24 档口径（CJK 24x24 / ASCII 12x24）二值化渲染，
输出一张白底黑字对比 PNG，供挑选 4 组可用字体。

用法（系统 py3.13 + PIL）:
  python tools/preview_fonts.py
输出: tools/fonts_preview.png
"""
import os
import io
from PIL import Image, ImageDraw, ImageFont

sys_stdout = io.TextIOWrapper(__import__("sys").stdout.buffer, encoding="utf-8")

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, "tools", "fonts_preview.png")

# 显示标签（英文/拼音，避免标签缺字） -> 字体文件
CANDIDATES = [
    ("SimHei Hei",        r"C:\Windows\Fonts\simhei.ttf"),
    ("YaHei Bold",        r"C:\Windows\Fonts\msyhbd.ttc"),
    ("DengXian Bold",     r"C:\Windows\Fonts\Dengb.ttf"),
    ("HarmonyOS Bold",    r"C:\Windows\Fonts\HarmonyOS_Sans_SC_Bold.ttf"),
    ("ST ZhongSong",      r"C:\Windows\Fonts\STZHONGS.TTF"),
    ("KaiTi",             r"C:\Windows\Fonts\simkai.ttf"),
    ("ST KaiTi",          r"C:\Windows\Fonts\STKAITI.TTF"),
    ("FangSong",          r"C:\Windows\Fonts\simfang.ttf"),
    ("YouYuan",           r"C:\Windows\Fonts\SIMYOU.TTF"),
    ("HuPo",              r"C:\Windows\Fonts\STHUPO.TTF"),
    ("XinWei",            r"C:\Windows\Fonts\STXINWEI.TTF"),
    ("FZ CuHeiSong",      r"C:\Windows\Fonts\方正粗黑宋简体.ttf"),
    ("FZ SongTi",         r"C:\Windows\Fonts\FZSTK.TTF"),
    ("Noto Serif (ref)",  r"C:\Windows\Fonts\NotoSerifSC-VF.ttf"),
    ("Noto Sans (ref)",    r"C:\Windows\Fonts\NotoSansSC-VF.ttf"),
]

CJK_SAMPLE = "永字山中天地人和"
ASCII_SAMPLE = "Ag 0123"
CJK_BOX = 24
ASCII_W, ASCII_H = 12, 24
PITCH_CJK, PITCH_ASCII = 28, 14

LABEL_W = 180
ROW_H = 34
PAD = 10


def render_mask(path, ch, box_w, box_h):
    """大画布渲染 -> 二值化 -> bbox 裁剪 -> 等比缩入框内（与 gen_font_bundle 同口径）。"""
    try:
        font = ImageFont.truetype(path, box_h)
    except Exception:
        return None
    S = box_h + 10
    img = Image.new("L", (S, S), 255)
    d = ImageDraw.Draw(img)
    d.text((5, 4), ch, font=font, fill=0)
    px = img.load()
    rows = [r for r in range(S) for c in range(S) if px[c, r] < 128]
    if not rows:
        return None
    cols = [c for c in range(S) for r in range(S) if px[c, r] < 128]
    crop = img.crop((min(cols), min(rows), max(cols) + 1, max(rows) + 1))
    w, h = crop.size
    if w > box_w or h > box_h:
        sc = min(box_w / w, box_h / h)
        crop = crop.resize((max(1, round(w * sc)), max(1, round(h * sc))), Image.LANCZOS)
        w, h = crop.size
    canvas = Image.new("L", (box_w, box_h), 255)
    canvas.paste(crop, ((box_w - w) // 2, (box_h - h) // 2))
    return canvas.load()


def draw_glyph(draw, mask, x, y, w, h):
    for gy in range(h):
        for gx in range(w):
            if mask[gx, gy] < 128:
                draw.point((x + gx, y + gy), fill=0)


def main():
    rows = len(CANDIDATES)
    W = 768
    H = ROW_H * rows + PAD * 2
    img = Image.new("L", (W, H), 255)
    d = ImageDraw.Draw(img)
    try:
        label_font = ImageFont.truetype(r"C:\Windows\Fonts\arial.ttf", 13)
    except Exception:
        label_font = ImageFont.load_default()

    for r, (label, path) in enumerate(CANDIDATES):
        y0 = PAD + r * ROW_H
        d.text((PAD, y0 + 5), label, font=label_font, fill=0)
        if not os.path.exists(path):
            d.text((LABEL_W, y0 + 5), "(missing)", font=label_font, fill=128)
            continue

        x = LABEL_W
        # 中文样例
        for ch in CJK_SAMPLE:
            mask = render_mask(path, ch, CJK_BOX, CJK_BOX)
            if mask:
                draw_glyph(d, mask, x, y0 + (ROW_H - CJK_BOX) // 2, CJK_BOX, CJK_BOX)
            x += PITCH_CJK
        # 英文 + 数字样例
        for ch in ASCII_SAMPLE:
            mask = render_mask(path, ch, ASCII_W, ASCII_H)
            if mask:
                draw_glyph(d, mask, x, y0 + (ROW_H - ASCII_H) // 2, ASCII_W, ASCII_H)
            x += PITCH_ASCII

    img.save(OUT)
    print("saved:", OUT)


if __name__ == "__main__":
    main()
