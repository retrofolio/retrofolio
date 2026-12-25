# -*- coding: utf-8 -*-
"""
OLED 专用 16x16 字模生成器（合规版，D398）。

替换原 gen_font16.py（方正像素16 + 微软雅黑，均为商用侵权源）。
新源：
  - 中文：GNU Unifont 16.0.04 BDF（GPLv2 + font embedding exception，显式允许嵌入设备）
  - 缺字兜底：思源黑体 Regular（OFL 1.1）16px 栅格化
  - ASCII：Unifont 8x16 半角字形

打包格式与原脚本完全一致：
  中文每行 2 字节 MSB（byte0=列0..7, byte1=列8..15），每字 32B；
  ASCII 每行 1 字节，每字 16B。

用法：
  python tools/gen_font16_unifont.py            # dry-run 统计
  python tools/gen_font16_unifont.py --write    # 写回 main/font_cjk16x16.h / font_ascii16.h
"""
import re, os, io, sys, gzip, argparse, shutil, time
from PIL import Image, ImageFont, ImageDraw

sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding="utf-8")
ROOT = os.path.dirname(os.path.abspath(__file__))
MAIN = os.path.join(ROOT, "..", "main")
CJK24 = os.path.join(MAIN, "font_cjk16x24.h")
CJK16 = os.path.join(MAIN, "font_cjk16x16.h")
ASC16 = os.path.join(MAIN, "font_ascii16.h")
UNIFONT = os.path.expandvars(r"%LOCALAPPDATA%\Temp\fonts_dl2\unifont.bdf.gz")
SIYUAN = os.path.expandvars(r"%LOCALAPPDATA%\Microsoft\Windows\Fonts\SourceHanSansCN-Regular.otf")

DES = 16


def block(src, name):
    m = re.search(name + r"(?:\[[^\]]*\])+\s*=\s*\{(.*?)\};", src, re.S)
    return m.group(1) if m else ""


def parse_cps():
    src = open(CJK24, encoding="utf-8").read()
    src = re.sub(r"//.*", "", src)
    return [int(x, 16) for x in re.findall(r"0x[0-9a-fA-F]+", block(src, "cjk16_cp"))]


def load_unifont():
    """线性解析 BDF（正则回溯会爆），返回 {cp: (w, h, bits)}。"""
    raw = gzip.open(UNIFONT, "rb").read().decode("latin-1")
    lines = raw.split("\n")
    glyphs = {}
    cp = None; w = h = 0; inb = False; buf = []
    for ln in lines:
        s = ln.strip()
        if s.startswith("STARTCHAR"):
            cp = None; w = h = 0; inb = False; buf = []
        elif s.startswith("ENCODING"):
            if not inb:
                cp = int(s.split()[1])
        elif s.startswith("BBX"):
            p = s.split()
            w, h = int(p[1]), int(p[2])
        elif s.startswith("BITMAP"):
            inb = True; buf = []
        elif s.startswith("ENDCHAR"):
            if cp is not None and buf:
                glyphs[cp] = (w, h, buf)
            inb = False
        elif inb:
            buf.append(s)
    return glyphs


def unifont_cell(glyphs, cp, center_half=True):
    """Unifont 字形 -> 16x16 布尔矩阵。"""
    g = glyphs.get(cp)
    if not g:
        return None
    w, h, bits = g
    if not bits or not bits[0]:
        return None
    nbytes = (w + 7) // 8
    rows = []
    for ln in bits:
        v = int(ln, 16) if ln else 0
        row = [(v >> (nbytes * 8 - 1 - c)) & 1 for c in range(w)]
        rows.append(row)
    canvas = [[0] * DES for _ in range(DES)]
    # 水平：16 宽满格；8 宽半角居中
    xoff = 0 if w >= DES else ((DES - w) // 2 if center_half else 0)
    yoff = 0 if h >= DES else (DES - h) // 2
    for r, row in enumerate(rows):
        if r + yoff >= DES:
            break
        for c, v in enumerate(row):
            if v and xoff + c < DES:
                canvas[r + yoff][xoff + c] = 1
    return canvas


def siyuan16(ch):
    """思源 Regular 16px 栅格化兜底（bbox 裁剪后贴回 16x16 居中）。"""
    f = ImageFont.truetype(SIYUAN, 16)
    S = 32
    img = Image.new("L", (S, S), 255)
    ImageDraw.Draw(img).text((4, 2), ch, font=f, fill=0)
    px = img.load()
    pts = [(c, r) for r in range(S) for c in range(S) if px[c, r] < 128]
    if not pts:
        return None
    cs = [p[0] for p in pts]; rs = [p[1] for p in pts]
    x0, x1, y0, y1 = min(cs), max(cs) + 1, min(rs), max(rs) + 1
    w, h = x1 - x0, y1 - y0
    canvas = [[0] * DES for _ in range(DES)]
    ox = max(0, (DES - w) // 2)
    oy = max(0, (DES - h) // 2)
    for r in range(min(h, DES)):
        for c in range(min(w, DES)):
            if px[x0 + c, y0 + r] < 128:
                canvas[oy + r][ox + c] = 1
    return canvas


def pack16(canvas):
    out, ink = [], 0
    for r in range(DES):
        b0 = b1 = 0
        for c in range(DES):
            if canvas[r][c]:
                ink += 1
                if c < 8:
                    b0 |= 1 << (7 - c)
                else:
                    b1 |= 1 << (7 - (c - 8))
        out += [b0, b1]
    return out, ink


def pack_ascii8(canvas, w=8):
    out, ink = [], 0
    for r in range(DES):
        b = 0
        for c in range(min(w, 8)):
            if canvas[r][c]:
                ink += 1
                b |= 1 << (7 - c)
        out.append(b)
    return out, ink


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--write", action="store_true")
    args = ap.parse_args()

    cps = parse_cps()
    glyphs = load_unifont()
    print(f"Unifont 字形 {len(glyphs)} 个；内置 cp {len(cps)} 个")

    rec, miss = [], []
    for cp in cps:
        cell = unifont_cell(glyphs, cp)
        src = "unifont"
        if cell is None or not any(any(r) for r in cell):
            cell = siyuan16(chr(cp))
            src = "siyuan"
            if cell is None:
                miss.append(cp); src = "blank"
        g, ink = pack16(cell)
        rec.append((cp, g, src))

    from collections import Counter
    c = Counter(r[2] for r in rec)
    print(f"来源统计 {dict(c)}；完全空白 {len(miss)} 字 {''.join(chr(x) for x in miss[:20])}")

    asc = []
    for code in range(0x20, 0x7F):
        if code == 0x20:
            asc.append([0] * 16); continue
        cell = unifont_cell(glyphs, code, center_half=False)
        g, _ = pack_ascii8(cell) if cell else ([0] * 16, 0)
        asc.append(g)
    print(f"ASCII {len(asc)} 字")

    if not args.write:
        print("dry-run，未写盘。")
        return

    bak = os.path.join(ROOT, "..", "backup", "font16-before-ofl")
    os.makedirs(bak, exist_ok=True)
    for p in (CJK16, ASC16):
        dst = os.path.join(bak, os.path.basename(p))
        if not os.path.exists(dst):
            shutil.copy2(p, dst)
    print(f"已备份到 {bak}")

    def hx2(x): return "0x%02X" % x

    L = ["#pragma once", "#include <stdint.h>", ""]
    L.append(f"/* OLED 专用中文 {DES}x{DES} 点阵，共 {len(rec)} 字，cp 顺序与 font_cjk16x24.h 对齐（升序）。")
    L.append(f"   每字 {DES} 行；每行 2 字节：byte0=列0..7, byte1=列8..15(bit7=左)。位=1 为墨点(黑)。")
    L.append("   字形源：GNU Unifont 16px（GPLv2+font embedding exception），缺字用思源黑体 Regular（OFL）兜底。")
    L.append("   仅供 OLED 副屏使用，墨水屏正文仍用 24 字库。 */")
    L.append(f"#define CJK1616_W {DES}")
    L.append(f"#define CJK1616_H {DES}")
    L.append(f"#define CJK1616_COUNT {len(rec)}")
    L.append("")
    L.append("static const uint16_t cjk1616_cp[CJK1616_COUNT] = {")
    for i in range(0, len(rec), 12):
        L.append("    " + ", ".join("0x%04X" % r[0] for r in rec[i:i + 12]) + ",")
    L.append("};")
    L.append("")
    L.append("static const uint8_t cjk1616_glyph[CJK1616_COUNT][32] = {")
    for cp, g, src in rec:
        L.append("    { " + ", ".join(hx2(b) for b in g) + " }, // U+%04X '%s' %s" % (cp, chr(cp), src))
    L.append("};")
    L.append("")
    io.open(CJK16, "w", encoding="utf-8", newline="\n").write("\n".join(L))
    print(f"已写回 {CJK16}")

    A = ["#pragma once", "#include <stdint.h>", ""]
    A.append("/* OLED 专用 ASCII 8x16 点阵，索引 0 对应 0x20(空格)，共 95 个可打印字符。")
    A.append("   每字符 16 行；每行 1 字节：列0..7(bit7=左)。位=1 为墨点(黑)。")
    A.append("   字形源：GNU Unifont 8x16 半角字形（GPLv2+font embedding exception）。 */")
    A.append("#define ASC16_W 8")
    A.append("#define ASC16_H 16")
    A.append("#define ASC16_FIRST 0x20")
    A.append("#define ASC16_LAST  0x7E")
    A.append("")
    A.append("static const uint8_t ascii16_glyph[95][16] = {")
    for i, g in enumerate(asc):
        A.append("    { " + ", ".join(hx2(b) for b in g) + " }, // 0x%02X '%s'" % (0x20 + i, chr(0x20 + i)))
    A.append("};")
    A.append("")
    io.open(ASC16, "w", encoding="utf-8", newline="\n").write("\n".join(A))
    print(f"已写回 {ASC16}")


if __name__ == "__main__":
    main()