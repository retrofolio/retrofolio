# -*- coding: utf-8 -*-
"""验收 Gemini 的 12 字试点：与固件内置思源字形逐像素对照 + 笔画宽度统计。"""
import io, os, re, glob
from PIL import Image

MAIN = r"F:\esp32\typewriter-s3\main"
PILOT = r"F:\墨水屏项目\pilot12"
OUT = r"F:\esp32\typewriter-s3\tools\fonts_out"
CHARS = "设置字体号连接输入屏幕退"
S = 8  # 放大倍数


def builtin_glyphs():
    raw = io.open(os.path.join(MAIN, "font_cjk16x24.h"), encoding="utf-8", errors="ignore").read()
    cps = [int(x, 16) for x in re.findall(
        r"0x([0-9A-Fa-f]{4,5})",
        re.search(r"cjk16_cp\[[^\]]*\]\s*=\s*\{(.*?)\};", raw, re.S).group(1))]
    blob = bytes(int(x, 16) for x in re.findall(
        r"0x([0-9A-Fa-f]{2})",
        re.search(r"cjk16_glyph\[[^\]]*\](?:\[[^\]]*\])?\s*=\s*\{(.*?)\};", raw, re.S).group(1)))
    table = {}
    for i, cp in enumerate(cps):
        seg = blob[i * 72:(i + 1) * 72]
        table[cp] = [seg[r * 3:(r + 1) * 3] for r in range(24)]
    return table


def row_bits(rows3):
    """3 字节/行 -> 24 位列表，bit7 为左。"""
    out = []
    for r in rows3:
        v = (r[0] << 16) | (r[1] << 8) | r[2]
        out.append([(v >> (23 - x)) & 1 for x in range(24)])
    return out


def load_pilot(ch):
    p = os.path.join(PILOT, ch + ".png")
    if not os.path.exists(p):
        return None
    im = Image.open(p).convert("1")
    g = im.convert("L")
    return [[1 if g.getpixel((x, y)) < 128 else 0 for x in range(24)] for y in range(24)]


def runs(bits, axis):
    """统计横/竖连续黑段长度。axis='h' 逐行，'v' 逐列。"""
    hist = {}
    n = len(bits)
    for i in range(n):
        line = bits[i] if axis == "h" else [bits[j][i] for j in range(n)]
        run = 0
        for v in line + [0]:
            if v:
                run += 1
            elif run:
                hist[run] = hist.get(run, 0) + 1
                run = 0
    return hist


def main():
    tb = builtin_glyphs()
    rows_img = []
    report = []
    for ch in CHARS:
        g = load_pilot(ch)
        if g is None:
            report.append((ch, "缺 PNG", 0, 0))
            continue
        ref = row_bits(tb[ord(ch)])
        diff = sum(1 for y in range(24) for x in range(24) if g[y][x] != ref[y][x])
        hh = runs(g, "h")
        vh = runs(g, "v")
        iso = sum(1 for y in range(24) for x in range(24)
                  if g[y][x] and sum(g[y+dy][x+dx]
                                     for dy in (-1, 0, 1) for dx in (-1, 0, 1)
                                     if 0 <= y+dy < 24 and 0 <= x+dx < 24) == 1)
        report.append((ch, diff, hh, vh, iso))
        rows_img.append((ch, g, ref))

    # 对照图：每行 = 字 | Gemini | 思源0.42
    pad, cell = 6, 24 * S
    W = pad + cell * 3 + pad * 4
    H = pad + len(rows_img) * (cell + pad)
    canvas = Image.new("L", (W, H), 128)
    for i, (ch, g, ref) in enumerate(rows_img):
        y0 = pad + i * (cell + pad)
        for k, mat in enumerate([g, ref]):
            x0 = pad * 2 + cell + k * (cell + pad)
            im = Image.new("L", (24, 24), 255)
            for y in range(24):
                for x in range(24):
                    if mat[y][x]:
                        im.putpixel((x, y), 0)
            canvas.paste(im.resize((cell, cell), Image.NEAREST), (x0, y0))
    canvas.save(os.path.join(OUT, "pilot12_vs_siyuan.png"))

    print("%-4s %-6s %s" % ("字", "差异", "横段长分布 / 竖段长分布"))
    for r in report:
        if r[1] == "缺 PNG":
            print("%-4s %s" % (r[0], r[1]))
            continue
        ch, diff, hh, vh, iso = r
        print("%-4s %3d   H%s  V%s  孤立像素=%d" % (ch, diff, dict(sorted(hh.items())), dict(sorted(vh.items())), iso))


main()