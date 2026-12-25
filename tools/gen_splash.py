# -*- coding: utf-8 -*-
"""
待机屏保大字点阵生成器（#271）。

- 字体：Futura Bk BT Book（Windows 本地），小写复古几何体，o 正圆。
- 仅生成屏保文案 "retrofolio" 用到的去重字母：r e t o f l i。
- 72px 渲染 → 墨点裁剪 → 二值化(阈值128) → 固定格高 56、最大宽 41，MSB 每行打包。
- 输出 main/font_splash.h；--write 写盘，否则 dry-run 打印 ASCII 点阵预览。

用法：
  python tools/gen_splash.py          # dry-run 预览
  python tools/gen_splash.py --write  # 写头文件
"""
import os, io, sys, argparse
from PIL import Image, ImageFont, ImageDraw

sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding="utf-8")
ROOT = os.path.dirname(os.path.abspath(__file__))
MAIN = os.path.join(ROOT, "..", "main")
OUT  = os.path.join(MAIN, "font_splash.h")
FONT = os.path.join(ROOT, "fonts", "DatCub-Regular.ttf")

SIZE   = 72          # 渲染字号
CELL_H = 56          # 固定格高（像素）
CELL_W = 41          # 单字最大墨宽（像素）
GAP    = 12          # 相邻字墨框之间的固定留白（像素）；步进 = 墨宽 + GAP，避免字母粘连
GLYPH_SCALE = 1.0    # 字模整体缩放（相对 72px 渲染稿）；像素字体优先整数倍，避免非整数拉伸
CHARS  = "retrofolio"
UNIQ   = "".join(dict.fromkeys(CHARS))   # r e t o f l i

def ink_bbox(img):
    px = img.load(); w, h = img.size
    xs = [x for y in range(h) for x in range(w) if px[x, y] < 128]
    ys = [y for y in range(h) for x in range(w) if px[x, y] < 128]
    if not xs: return None
    return min(xs), min(ys), max(xs)+1, max(ys)+1

def render_glyph(font, ch):
    """返回 (ink_w, adv, bytes[CELL_H * row_bytes])；墨框左对齐、格内垂直居中。"""
    big = SIZE + 20
    img = Image.new('L', (big*2, big*2), 255)
    ImageDraw.Draw(img).text((big//2, big//2), ch, font=font, fill=0)
    b = ink_bbox(img)
    crop = img.crop(b)
    w, h = crop.size
    # 缩放到格高内（等比，不超 CELL_W），再乘整体字号系数
    scale = min(CELL_H / h, CELL_W / w, 1.0) * GLYPH_SCALE
    crop = crop.resize((max(1, round(w*scale)), max(1, round(h*scale))))
    w, h = crop.size
    adv = w + GAP   # 步进 = 墨宽 + 固定字间距；墨框左对齐，不再用字体设计宽度
    canvas = Image.new('L', (CELL_W, CELL_H), 255)
    canvas.paste(crop, (0, (CELL_H - h) // 2))   # 格内垂直居中（像素字体各字母等高）
    px = canvas.load()
    row_bytes = (CELL_W + 7) // 8
    rows = []
    for r in range(CELL_H):
        line = [0]*row_bytes
        for c in range(CELL_W):
            if px[c, r] < 128:
                line[c//8] |= 1 << (7 - (c % 8))
        rows += line
    return w, int(round(adv)), bytes(rows)

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--write", action="store_true")
    args = ap.parse_args()

    font = ImageFont.truetype(FONT, SIZE)
    glyphs = []
    for ch in UNIQ:
        w, adv, g = render_glyph(font, ch)
        glyphs.append((ch, w, adv, g))

    # dry-run ASCII 预览
    for ch, w, adv, g in glyphs:
        row_bytes = (CELL_W + 7)//8
        print(f"--- '{ch}' ink_w={w} adv={adv} ---")
        for r in range(CELL_H):
            line = ""
            for c in range(CELL_W):
                b = g[r*row_bytes + c//8]
                line += "#" if (b & (1 << (7 - c%8))) else "."
            print(line)

    total = len(glyphs) * CELL_H * ((CELL_W+7)//8)
    print(f"\n去重字母 {len(glyphs)}：{UNIQ}；格 {CELL_W}x{CELL_H}；字模体积 {total} 字节 ≈ {total/1024:.1f} KB")

    if not args.write:
        print("dry-run，未写盘。加 --write 生成头文件。")
        return

    row_bytes = (CELL_W + 7)//8
    L = []
    L.append("#pragma once")
    L.append("#include <stdint.h>")
    L.append("")
    L.append(f"/* 待机屏保大字点阵（#271）：Futura Bk BT Book 72px 二值化，仅含 \"{CHARS}\" 去重字母。")
    L.append(f"   格 {CELL_W}x{CELL_H}，每行 {row_bytes} 字节 MSB（bit7=左），位=1 为墨点(黑)；墨宽见 splash_w。")
    L.append("   顺序：" + " ".join(f"'{c}'" for c in UNIQ) + "。 */")
    L.append(f"#define SPLASH_H {CELL_H}")
    L.append(f"#define SPLASH_W_MAX {CELL_W}")
    L.append(f"#define SPLASH_ROW_BYTES {row_bytes}")
    L.append(f"#define SPLASH_COUNT {len(glyphs)}")
    L.append("")
    L.append("/* 字母 -> 字模下标；-1=未收录。 */")
    L.append("static const int8_t splash_map[128] = {")
    m = []
    for code in range(128):
        ch = chr(code)
        m.append(str(UNIQ.index(ch)) if ch in UNIQ else "-1")
    for i in range(0, 128, 16):
        L.append("    " + ", ".join(m[i:i+16]) + ",")
    L.append("};")
    L.append("")
    L.append("static const uint8_t splash_w[SPLASH_COUNT] = { " +
             ", ".join(str(w) for _, w, _, _ in glyphs) + " };")
    L.append("/* 排版步进宽（advance，像素）：相邻字起点按此推进，墨宽仅用于裁剪。 */")
    L.append("static const uint8_t splash_adv[SPLASH_COUNT] = { " +
             ", ".join(str(a) for _, _, a, _ in glyphs) + " };")
    L.append("")
    L.append(f"static const uint8_t splash_glyph[SPLASH_COUNT][SPLASH_H * SPLASH_ROW_BYTES] = {{")
    for ch, w, adv, g in glyphs:
        L.append("    { " + ", ".join("0x%02X" % b for b in g) + f" }}, // '{ch}' w={w} adv={adv}")
    L.append("};")
    L.append("")
    io.open(OUT, "w", encoding="utf-8", newline="\n").write("\n".join(L))
    print(f"已写回 {OUT}")

if __name__ == "__main__":
    main()
