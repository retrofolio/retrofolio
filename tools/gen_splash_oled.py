# -*- coding: utf-8 -*-
"""
下屏 OLED 开机 logo 点阵生成器（#297 重做）。

思路：DatCub 复古圆体（与主屏/屏保同源）整词渲染 → 裁墨框 → 等比缩到目标字高 →
二值化(阈值128) → 打包成整词位图头文件。固件按 1:1 点对点画到 256x64 居中，
不再用 6x7 低分辨率聚合网格（旧版笔画糊、认不出）。

- 输入：tools/fonts/DatCub-Regular.ttf
- 输出：main/font_splash_oled.h
- 位排布：整词位图，每行 RB=ceil(W/8) 字节 MSB（bit7=左），位=1 为墨块。

用法：
  python tools/gen_splash_oled.py            # dry-run 预览 ASCII 位图 + 尺寸
  python tools/gen_splash_oled.py --write    # 写头文件
  改字高：改下面 TARGET_H（24 / 28 / 32）。
"""
import os, io, sys, argparse
from PIL import Image, ImageFont, ImageDraw

sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding="utf-8")
ROOT = os.path.dirname(os.path.abspath(__file__))
MAIN = os.path.join(ROOT, "..", "main")
TTF  = os.path.join(ROOT, "fonts", "DatCub-Regular.ttf")
OUT  = os.path.join(MAIN, "font_splash_oled.h")

WORD       = "retrofolio"
TARGET_H   = 24      # 目标字高（像素）：24 秀气 / 28 适中 / 32 饱满
RENDER_PT  = 48      # 离线渲染字号（高于目标高再缩，避免小字糊）
MAX_W      = 248     # 整词宽度上限（屏 256，两侧留边）
THRESH     = 128

def ink_bbox(img):
    px = img.load(); w, h = img.size
    xs = [x for y in range(h) for x in range(w) if px[x, y] < THRESH]
    ys = [y for y in range(h) for x in range(w) if px[x, y] < THRESH]
    if not xs: return None
    return min(xs), min(ys), max(xs) + 1, max(ys) + 1

def render_word():
    # 画布必须足够宽：整词从左上内边距起绘，右/下都留足余量，避免尾部字母被边界裁切。
    pad = RENDER_PT
    img = Image.new('L', (RENDER_PT * 12, RENDER_PT * 6), 255)
    font = ImageFont.truetype(TTF, RENDER_PT)
    ImageDraw.Draw(img).text((pad, pad), WORD, font=font, fill=0)
    b = ink_bbox(img)
    crop = img.crop(b)
    w, h = crop.size
    scale = TARGET_H / h
    w, h = max(1, round(w * scale)), TARGET_H
    if w > MAX_W:                      # 宽度约束：超出再等比缩
        s2 = MAX_W / w
        w, h = MAX_W, max(1, round(h * s2))
    crop = crop.resize((w, h), Image.NEAREST)
    # 二值化
    bw = Image.new('L', (w, h), 255)
    bp = bw.load(); cp = crop.load()
    for y in range(h):
        for x in range(w):
            bp[x, y] = 0 if cp[x, y] < THRESH else 255
    return bw

def pack(bw):
    w, h = bw.size
    rb = (w + 7) // 8
    px = bw.load()
    rows = []
    for r in range(h):
        line = [0] * rb
        for c in range(w):
            if px[c, r] < THRESH:
                line[c // 8] |= 1 << (7 - (c % 8))
        rows += line
    return w, h, rb, bytes(rows)

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--write", action="store_true")
    args = ap.parse_args()

    bw = render_word()
    W, H, RB, data = pack(bw)

    # dry-run ASCII 预览
    px = bw.load()
    for r in range(H):
        print("".join("#" if px[c, r] < THRESH else "." for c in range(W)))
    print(f"\n整词位图 {W}x{H}，行字节 {RB}，字模体积 {len(data)} 字节 ≈ {len(data)/1024:.1f} KB")

    if not args.write:
        print("dry-run，未写盘。加 --write 生成头文件。")
        return

    L = []
    L.append("#pragma once")
    L.append("#include <stdint.h>")
    L.append("")
    L.append(f"/* 下屏 OLED 开机 logo 整词位图（#297 重做）：DatCub 圆体二值化，词 \"{WORD}\"。")
    L.append(f"   位图 {W}x{H}，每行 {RB} 字节 MSB（bit7=左），位=1 为墨块；固件 1:1 点对点居中绘制。 */")
    L.append(f"#define SP_IMG_W  {W}")
    L.append(f"#define SP_IMG_H  {H}")
    L.append(f"#define SP_IMG_ROW_BYTES {RB}")
    L.append("")
    L.append("static const uint8_t sp_oled_img[SP_IMG_H][SP_IMG_ROW_BYTES] = {")
    for r in range(H):
        row = data[r * RB:(r + 1) * RB]
        L.append("    { " + ", ".join("0x%02X" % b for b in row) + " },")
    L.append("};")
    L.append("")
    io.open(OUT, "w", encoding="utf-8", newline="\n").write("\n".join(L))
    print(f"已写回 {OUT}")

if __name__ == "__main__":
    main()
