# -*- coding: utf-8 -*-
"""重建内置字库（去方正/雅黑侵权源）：
  font_cjk16x24.h  24x24 中文 ← 思源黑体 Regular，size25 / base21 / 阈值0.42
  font14x24.h      12x24 ASCII ← 缝合像素 12px 二倍放大
只替换字形数组，码位表/拼音表/字频表原样保留。
"""
import io
import os
import re

import freetype
import numpy as np

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
MAIN = os.path.join(ROOT, "main")
SH = os.path.expandvars(r"%LOCALAPPDATA%\Microsoft\Windows\Fonts\SourceHanSansCN-Regular.otf")
FUSION = os.path.expandvars(r"%USERPROFILE%\字体库\fusion12.bdf")
BAK = os.path.join(ROOT, "backup", "font-src-before-ofl")

SIZE, BASE, TH = 25, 21, 0.42


def render_cjk(face, cp):
    """返回 24x24 bool。"""
    out = np.zeros((24, 24), bool)
    try:
        face.load_char(chr(cp), freetype.FT_LOAD_RENDER | freetype.FT_LOAD_TARGET_NORMAL)
    except Exception:
        return out
    g = face.glyph
    bm = g.bitmap
    if not bm.width or not bm.rows:
        return out
    arr = np.array(bm.buffer, np.uint8).reshape(bm.rows, bm.pitch)[:, :bm.width]
    mk = arr >= int(255 * TH)
    oy = BASE - g.bitmap_top
    ox = g.bitmap_left
    for r in range(bm.rows):
        for c in range(bm.width):
            if mk[r, c]:
                y, x = oy + r, ox + c
                if 0 <= y < 24 and 0 <= x < 24:
                    out[y, x] = True
    return out


def cjk_bytes(mat):
    b = bytearray()
    for r in range(24):
        for k in range(3):
            v = 0
            for bit in range(8):
                c = k * 8 + bit
                if c < 24 and mat[r, c]:
                    v |= 0x80 >> bit
            b.append(v)
    return b


def parse_bdf(path):
    lines = io.open(path, encoding="latin-1").read().split("\n")
    chars, i, n, cur = {}, 0, len(lines), None
    while i < n:
        L = lines[i].strip()
        if L.startswith("ENCODING "):
            cur = int(L.split()[1])
        elif L.startswith("BBX ") and cur is not None:
            w, h, xo, yo = [int(t) for t in L.split()[1:5]]
            j, rows = i + 2, []
            while j < n and not lines[j].strip().startswith("ENDCHAR"):
                if lines[j].strip():
                    rows.append(lines[j].strip())
                j += 1
            chars[cur] = (w, h, xo, yo, rows)
            cur, i = None, j
        i += 1
    return chars


FU = parse_bdf(FUSION)


def fusion_ascii(ch, cell_w=12, cell_h=24):
    """12px 点阵 2 倍放大到 12x24。"""
    out = np.zeros((cell_h, cell_w), bool)
    cp = ord(ch)
    if cp not in FU:
        return out
    w, h, xo, yo, rows = FU[cp]
    for r, hr in enumerate(rows[:h]):
        vals = [int(hr[k:k + 2], 16) for k in range(0, len(hr) - 1, 2)]
        for c in range(min(w, len(vals) * 8)):
            if (vals[c // 8] >> (7 - c % 8)) & 1:
                for dy in range(2):
                    for dx in range(2):
                        y, x = r * 2 + dy + (24 - h * 2), c * 2 + dx
                        if 0 <= y < cell_h and 0 <= x < cell_w:
                            out[y, x] = True
    return out


def main():
    os.makedirs(BAK, exist_ok=True)
    hdr = os.path.join(MAIN, "font_cjk16x24.h")
    asc = os.path.join(MAIN, "font14x24.h")

    raw = open(hdr, encoding="utf-8", errors="ignore").read()
    m = re.search(r"cjk16_cp\[[^\]]*\]\s*=\s*\{(.*?)\};", raw, re.S)
    cps = [int(x, 16) for x in re.findall(r"0x([0-9A-Fa-f]{4,5})", m.group(1))]
    print("码位", len(cps))

    # 备份原文件
    for p in (hdr, asc):
        dst = os.path.join(BAK, os.path.basename(p))
        if not os.path.exists(dst):
            open(dst, "wb").write(open(p, "rb").read())
            print("备份 ->", dst)

    face = freetype.Face(SH)
    face.set_pixel_sizes(0, SIZE)

    body = []
    miss = 0
    for idx, cp in enumerate(cps):
        mat = render_cjk(face, cp)
        if not mat.any():
            miss += 1
        body.append(cjk_bytes(mat))
        if idx % 1000 == 0:
            print("  ", idx, end="\r")
    print("\n渲染完成，空白字", miss)

    # 拼新 header：保留到 cjk16_glyph 前的全部内容
    head_end = raw.index("static const uint8_t cjk16_glyph")
    head = raw[:head_end]
    head = head.replace(
        "/* 中文 24x24 点阵，共 7811 字（旧 6763 沿用 FZXS24 旧模 + 新增 1048 雅黑），按 Unicode 码位升序。",
        "/* 中文 24x24 点阵，共 7811 字，思源黑体 Source Han Sans Regular（SIL OFL 1.1）栅格化，按 Unicode 码位升序。")
    out = [head]
    out.append("static const uint8_t cjk16_glyph[CJK16_COUNT][72] = {\n")
    for b in body:
        out.append("    { " + ", ".join("0x%02X" % v for v in b) + " },\n")
    out.append("};\n")
    open(hdr, "w", encoding="utf-8", newline="\n").write("".join(out))
    print("写入", hdr, os.path.getsize(hdr), "B")

    # ASCII
    araw = open(asc, encoding="utf-8", errors="ignore").read()
    aend = araw.index("static const uint8_t")
    ahead = araw[:aend].replace("12x24 ASCII 点阵（方正像素24）",
                                "12x24 ASCII 点阵（缝合像素 Fusion Pixel 12px 二倍放大，SIL OFL 1.1）")
    lines = [ahead, "static const uint8_t font14x24[95][48] = {\n"]
    for i in range(95):
        ch = chr(0x20 + i)
        mat = fusion_ascii(ch)
        b = []
        for r in range(24):
            v0 = 0
            for bit in range(8):
                if mat[r, bit]:
                    v0 |= 0x80 >> bit
            v1 = 0
            for bit in range(4):
                if mat[r, 8 + bit]:
                    v1 |= 0x80 >> bit
            b += [v0, v1]
        lines.append("    { " + ", ".join("0x%02X" % v for v in b) + " },\n")
    lines.append("};\n")
    open(asc, "w", encoding="utf-8", newline="\n").write("".join(lines))
    print("写入", asc, os.path.getsize(asc), "B")


if __name__ == "__main__":
    main()