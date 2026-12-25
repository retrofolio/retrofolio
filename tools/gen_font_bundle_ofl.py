# -*- coding: utf-8 -*-
"""生成合规 SD 字库 bundle（24 档）：
  f0p24.bin  柳宋        ISAS  gb24st.bdf（GB2312 编码）      CC / ISAS 授权
  f3p24.bin  粗柳坊新24x  DWNfonts CLFN c24xcn.woff2→ttf      ISAS/CC-BY-SA
  f4p24.bin  缝合像素12x  TakWolf Fusion Pixel 12px 二倍       SIL OFL 1.1
缺字统一用思源黑体 Regular（SIL OFL 1.1）栅格化补位。
ASCII 三族统一用缝合像素 12px 二倍（12x24 等宽）。
"""
import io
import os
import re
import struct
import zlib

import freetype
import numpy as np
from PIL import Image, ImageFont

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
MAIN = os.path.join(ROOT, "main")
OUT = os.path.join(ROOT, "tools", "fonts_out")
SH = os.path.expandvars(r"%LOCALAPPDATA%\Microsoft\Windows\Fonts\SourceHanSansCN-Regular.otf")
CLFN = os.path.expandvars(r"%LOCALAPPDATA%\Temp\fonts_dl\CLFN24.ttf")
GB24 = os.path.expandvars(r"%LOCALAPPDATA%\Temp\fonts_dl\isas\font-isas-misc-1.0.3\gb24st.bdf")
FUSION = os.path.expandvars(r"%USERPROFILE%\字体库\fusion12.bdf")

SIZE, BASE, TH = 25, 21, 0.42
CJK_W = CJK_H = 24
ASC_W, ASC_H = 12, 24
ASCII_FIRST, ASCII_LAST = 0x20, 0x7E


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


def bdf_matrix(rec):
    w, h, xo, yo, rows = rec
    m = np.zeros((h, w), bool)
    for r, hr in enumerate(rows[:h]):
        vals = [int(hr[k:k + 2], 16) for k in range(0, len(hr) - 1, 2)]
        for c in range(min(w, len(vals) * 8)):
            if (vals[c // 8] >> (7 - c % 8)) & 1:
                m[r, c] = True
    return m


def gb_to_uni(v):
    hi, lo = (v >> 8) & 0xFF, v & 0xFF
    if hi < 0x21 or lo < 0x21:
        return None
    try:
        return ord(bytes([hi | 0x80, lo | 0x80]).decode("gb2312"))
    except Exception:
        return None


def load_liu():
    """gb24st：GB2312 区位码 → Unicode。"""
    d = {}
    for v, rec in parse_bdf(GB24).items():
        u = gb_to_uni(v)
        if u is not None:
            d[u] = rec
    return d


def load_fusion():
    d = parse_bdf(FUSION)
    return d


def render_sh(face, cp):
    out = np.zeros((CJK_H, CJK_W), bool)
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
    oy, ox = BASE - g.bitmap_top, g.bitmap_left
    for r in range(bm.rows):
        for c in range(bm.width):
            if mk[r, c]:
                y, x = oy + r, ox + c
                if 0 <= y < CJK_H and 0 <= x < CJK_W:
                    out[y, x] = True
    return out


def render_ttf_ch(font, ch):
    out = np.zeros((CJK_H, CJK_W), bool)
    m = font.getmask(ch, mode="1")
    w, h = m.size
    oy = CJK_H - 2 - h          # 基线落在 y=22
    ox = (CJK_W - w) // 2 if w < CJK_W else 0
    for r in range(min(h, CJK_H)):
        for c in range(min(w, CJK_W)):
            if m.getpixel((c, r)):
                y, x = oy + r, ox + c
                if 0 <= y < CJK_H and 0 <= x < CJK_W:
                    out[y, x] = True
    return out


def fusion_2x(rec, cell_w, cell_h):
    out = np.zeros((cell_h, cell_w), bool)
    if rec is None:
        return out
    w, h, xo, yo, rows = rec
    m = bdf_matrix(rec)
    H2, W2 = h * 2, w * 2
    oy = cell_h - (-yo) * 2 - H2 if False else cell_h - 2 - H2
    ox = (cell_w - W2) // 2 if W2 <= cell_w else 0
    for r in range(h):
        for c in range(w):
            if not m[r, c]:
                continue
            for dy in range(2):
                for dx in range(2):
                    y, x = oy + r * 2 + dy, ox + c * 2 + dx
                    if 0 <= y < cell_h and 0 <= x < cell_w:
                        out[y, x] = True
    return out


def pack(mat, w, h):
    bpc = (w + 7) // 8
    b = bytearray()
    for r in range(h):
        for k in range(bpc):
            v = 0
            for bit in range(8):
                c = k * 8 + bit
                if c < w and mat[r, c]:
                    v |= 0x80 >> bit
            b.append(v)
    return bytes(b)


def build(cps, cjk_src, ascii_mat, family, path):
    body = bytearray()
    for cp in cps:
        m = cjk_src(cp)
        body += pack(m, CJK_W, CJK_H)
    for i in range(ASCII_LAST - ASCII_FIRST + 1):
        body += pack(ascii_mat(chr(ASCII_FIRST + i)), ASC_W, ASC_H)
    cps_b = b"".join(struct.pack("<H", c) for c in cps)
    blob = cps_b + bytes(body)
    hdr = b"FNTF" + struct.pack("<HBBBBBBII", 1, family, 24, CJK_W, CJK_H, ASC_W, ASC_H,
                                len(cps), ASCII_LAST - ASCII_FIRST + 1) + struct.pack("<I", zlib.crc32(blob) & 0xFFFFFFFF)
    open(path, "wb").write(hdr + blob)
    print("%s  %d B  cjk=%d" % (os.path.basename(path), os.path.getsize(path), len(cps)))


def main():
    raw = io.open(os.path.join(MAIN, "font_cjk16x24.h"), encoding="utf-8", errors="ignore").read()
    cps = [int(x, 16) for x in re.findall(r"0x([0-9A-Fa-f]{4,5})",
           re.search(r"cjk16_cp\[[^\]]*\]\s*=\s*\{(.*?)\};", raw, re.S).group(1))]
    print("码位", len(cps))

    face = freetype.Face(SH)
    face.set_pixel_sizes(0, SIZE)
    fus = load_fusion()
    liu = load_liu()
    print("柳宋覆盖", sum(1 for c in cps if c in liu))
    clfn_font = ImageFont.truetype(CLFN, 24)
    clfn_cmap = set(ImageFont.truetype(CLFN, 24).getmask("王").size and [1]) or {1}
    from fontTools.ttLib import TTFont
    clfn_set = set(TTFont(CLFN).getBestCmap().keys())
    print("粗柳坊新覆盖", sum(1 for c in cps if c in clfn_set))

    def ascii_fn(ch):
        cp = ord(ch)
        return fusion_2x(fus.get(cp), ASC_W, ASC_H)

    def src_liu(cp):
        if cp in liu:
            return bdf_matrix(liu[cp])[:CJK_H, :CJK_W]
        return render_sh(face, cp)

    def src_clfn(cp):
        if cp in clfn_set:
            return render_ttf_ch(clfn_font, chr(cp))
        return render_sh(face, cp)

    def src_fus(cp):
        rec = fus.get(cp)
        if rec is not None:
            return fusion_2x(rec, CJK_W, CJK_H)
        return render_sh(face, cp)

    os.makedirs(OUT, exist_ok=True)
    build(cps, src_liu, ascii_fn, 5, os.path.join(OUT, "f5p24.bin"))
    build(cps, src_clfn, ascii_fn, 3, os.path.join(OUT, "f3p24.bin"))
    build(cps, src_fus, ascii_fn, 4, os.path.join(OUT, "f4p24.bin"))


if __name__ == "__main__":
    main()