# -*- coding: utf-8 -*-
"""
OLED 专用 16x16 字模生成器（#140）。

- 中文 cp 清单 / 顺序沿用 main/font_cjk16x24.h（已升序），只换点阵。
- 首选 FZXS16（方正像素16）16px 直出 16x16；缺字（生僻字）回退雅黑 16px，
  32 画布 bbox 裁剪 -> 缩到 <=16 -> 贴 16x16 居中。
- ASCII 0x20..0x7E：FZXS16 渲 8x16。
- 打包：中文每行 2 字节 MSB（byte0=列0..7, byte1=列8..15），每字 32B；
  ASCII 每行 1 字节，每字 16B。

用法（系统 py3.13 + PIL）：
  python tools/gen_font16.py            # dry-run 统计，不写盘
  python tools/gen_font16.py --write    # 写回 main/font_cjk16x16.h / font_ascii16.h
"""
import re, os, io, sys, argparse
from PIL import Image, ImageFont, ImageDraw

sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding="utf-8")
ROOT = os.path.dirname(os.path.abspath(__file__))
MAIN = os.path.join(ROOT, "..", "main")
CJK24 = os.path.join(MAIN, "font_cjk16x24.h")
CJK16 = os.path.join(MAIN, "font_cjk16x16.h")
ASC16 = os.path.join(MAIN, "font_ascii16.h")
FZX16 = os.path.join(ROOT, "fzx_pixel16.ttf")
MSYH  = r"C:\Windows\Fonts\msyh.ttc"

DES = 16

def block(src, name):
    m = re.search(name + r"(?:\[[^\]]*\])+\s*=\s*\{(.*?)\};", src, re.S)
    return m.group(1) if m else ""

def parse_cps():
    src = open(CJK24, encoding="utf-8").read()
    src = re.sub(r"//.*", "", src)
    return [int(x, 16) for x in re.findall(r"0x[0-9a-fA-F]+", block(src, "cjk16_cp"))]

def pack16(canvas):
    """16x16 灰度图 -> 32 字节 MSB 点阵；返回 (bytes, 墨点数)。"""
    px = canvas.load()
    out, ink = [], 0
    for r in range(DES):
        b0 = b1 = 0
        for c in range(DES):
            if px[c, r] < 128:
                ink += 1
                if c < 8: b0 |= 1 << (7 - c)
                else:     b1 |= 1 << (7 - (c - 8))
        out += [b0, b1]
    return out, ink

def render_fzx16(font, ch):
    img = Image.new('L', (DES, DES), 255)
    ImageDraw.Draw(img).text((0, 0), ch, font=font, fill=0)
    px = img.load()
    if not any(px[x, y] < 128 for y in range(DES) for x in range(DES)):
        return None
    return pack16(img)

def render_msyh16(font, ch):
    S = 32
    img = Image.new('L', (S, S), 255)
    ImageDraw.Draw(img).text((4, 4), ch, font=font, fill=0)
    px = img.load()
    rows = [r for r in range(S) for c in range(S) if px[c, r] < 128]
    cols = [c for r in range(S) for c in range(S) if px[c, r] < 128]
    if not rows: return None
    crop = img.crop((min(cols), min(rows), max(cols)+1, max(rows)+1))
    w, h = crop.size
    scale = min(DES/w, DES/h)
    crop = crop.resize((max(1, round(w*scale)), max(1, round(h*scale))))
    w, h = crop.size
    canvas = Image.new('L', (DES, DES), 255)
    canvas.paste(crop, ((DES-w)//2, (DES-h)//2))
    return pack16(canvas)

def render_ascii(font, ch):
    """8x16，每行 1 字节；返回 (16 字节, 墨点数)。"""
    img = Image.new('L', (8, DES), 255)
    ImageDraw.Draw(img).text((0, 0), ch, font=font, fill=0)
    px = img.load()
    out, ink = [], 0
    for r in range(DES):
        b = 0
        for c in range(8):
            if px[c, r] < 128:
                ink += 1
                b |= 1 << (7 - c)
        out.append(b)
    return out, ink

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--write", action="store_true")
    args = ap.parse_args()

    cps = parse_cps()
    fzx = ImageFont.truetype(FZX16, DES)
    msyh = ImageFont.truetype(MSYH, DES)

    rec = []   # (cp, glyph32, src)
    n_fzx = n_msyh = n_empty = 0
    for cp in cps:
        ch = chr(cp)
        g = render_fzx16(fzx, ch)
        src = "fzx"
        if g is None:
            g = render_msyh16(msyh, ch)
            src = "msyh"
        if g is None:
            n_empty += 1
            continue
        if src == "fzx": n_fzx += 1
        else: n_msyh += 1
        rec.append((cp, g[0], src))

    print(f"中文 {len(rec)} 字：FZX16 直出 {n_fzx}，雅黑兜底 {n_msyh}，空 mask {n_empty}")
    print(f"中文 glyph 体积 {len(rec)*32} 字节 ≈ {len(rec)*32/1024:.1f} KB")

    # ASCII
    asc = []
    a_empty = []
    for code in range(0x20, 0x7F):
        g, ink = render_ascii(fzx, chr(code))
        if ink == 0 and code != 0x20: a_empty.append(chr(code))
        asc.append(g)
    print(f"ASCII {len(asc)} 字；空墨点 {''.join(a_empty) or '无'}；体积 {len(asc)*16} 字节")

    if not args.write:
        print("dry-run，未写盘。加 --write 生成头文件。")
        return

    def hx2(x): return "0x%02X" % x

    # 中文头文件
    L = []
    L.append("#pragma once")
    L.append("#include <stdint.h>")
    L.append("")
    L.append(f"/* OLED 专用中文 {DES}x{DES} 点阵，共 {len(rec)} 字，cp 顺序与 font_cjk16x24.h 对齐（升序）。")
    L.append(f"   每字 {DES} 行；每行 2 字节：byte0=列0..7, byte1=列8..15(bit7=左)。位=1 为墨点(黑)。")
    L.append("   首选 FZXS16 直出，生僻字雅黑兜底。仅供 OLED 副屏使用，墨水屏正文仍用 24 字库。 */")
    L.append(f"#define CJK1616_W {DES}")
    L.append(f"#define CJK1616_H {DES}")
    L.append(f"#define CJK1616_COUNT {len(rec)}")
    L.append("")
    L.append("static const uint16_t cjk1616_cp[CJK1616_COUNT] = {")
    for i in range(0, len(rec), 12):
        L.append("    " + ", ".join("0x%04X" % r[0] for r in rec[i:i+12]) + ",")
    L.append("};"); L.append("")
    L.append("static const uint8_t cjk1616_glyph[CJK1616_COUNT][32] = {")
    for cp, g, src in rec:
        L.append("    { " + ", ".join(hx2(b) for b in g) + " }, // U+%04X '%s' %s" % (cp, chr(cp), src))
    L.append("};"); L.append("")
    io.open(CJK16, "w", encoding="utf-8", newline="\n").write("\n".join(L))
    print(f"已写回 {CJK16}")

    # ASCII 头文件
    A = []
    A.append("#pragma once")
    A.append("#include <stdint.h>")
    A.append("")
    A.append("/* OLED 专用 ASCII 8x16 点阵，索引 0 对应 0x20(空格)，共 95 个可打印字符。")
    A.append("   每字符 16 行；每行 1 字节：列0..7(bit7=左)。位=1 为墨点(黑)。 */")
    A.append("#define ASC16_W 8")
    A.append("#define ASC16_H 16")
    A.append("#define ASC16_FIRST 0x20")
    A.append("#define ASC16_LAST  0x7E")
    A.append("")
    A.append("static const uint8_t ascii16_glyph[95][16] = {")
    for i, g in enumerate(asc):
        A.append("    { " + ", ".join(hx2(b) for b in g) + " }, // 0x%02X '%s'" % (0x20+i, chr(0x20+i)))
    A.append("};"); A.append("")
    io.open(ASC16, "w", encoding="utf-8", newline="\n").write("\n".join(A))
    print(f"已写回 {ASC16}")

if __name__ == "__main__":
    main()
