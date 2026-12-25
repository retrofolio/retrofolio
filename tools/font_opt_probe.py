# -*- coding: utf-8 -*-
"""诊断思源黑体 24px 转 1bit 时笔画粗细不均的成因，并搜索最优渲染参数。
指标：横/竖笔画游程长度的一致性（众数占比）、1px 细笔占比、断笔率。"""
import re
import os
import sys
from collections import Counter

import numpy as np
import freetype

FONTS = {
    "Reg": os.path.expandvars(r"%LOCALAPPDATA%\Microsoft\Windows\Fonts\SourceHanSansCN-Regular.otf"),
    "Med": os.path.expandvars(r"%LOCALAPPDATA%\Microsoft\Windows\Fonts\SourceHanSansCN-Medium.otf"),
    "Light": os.path.expandvars(r"%LOCALAPPDATA%\Microsoft\Windows\Fonts\SourceHanSansCN-Light.otf"),
}

# 从游戏正文里取真实用到的字
txt = open(r"F:\esp32\typewriter-s3\main\ink_data.h", encoding="utf-8", errors="ignore").read()
seen, chars = set(), []
for ch in txt:
    if "\u4e00" <= ch <= "\u9fff" and ch not in seen:
        seen.add(ch)
        chars.append(ch)
CHARS = chars[:240]
print("samples:", len(CHARS))


def render(path, size, ch, target, thresh=None):
    """返回 24x24 bool 位图。target='mono' 时直接用 MONO 1bit，否则灰度+阈值。"""
    face = freetype.Face(path)
    face.set_pixel_sizes(0, size)
    if target == "mono":
        flags = freetype.FT_LOAD_TARGET_MONO | freetype.FT_LOAD_RENDER
    elif target == "light":
        flags = freetype.FT_LOAD_TARGET_LIGHT | freetype.FT_LOAD_RENDER
    elif target == "nohint":
        flags = freetype.FT_LOAD_NO_HINTING | freetype.FT_LOAD_RENDER
    else:
        flags = freetype.FT_LOAD_TARGET_NORMAL | freetype.FT_LOAD_RENDER
    face.load_char(ch, flags)
    g = face.glyph
    bm = g.bitmap
    w, h = bm.width, bm.rows
    left, top = g.bitmap_left, g.bitmap_top
    if w == 0 or h == 0:
        return np.zeros((24, 24), bool)
    if target == "mono":
        raw = np.array(bm.buffer, dtype=np.uint8).reshape(h, bm.pitch)
        bits = np.unpackbits(raw, axis=1)[:, :w].astype(bool)
    else:
        gray = np.array(bm.buffer, dtype=np.uint8).reshape(h, bm.pitch)[:, :w]
        bits = gray >= int(255 * thresh)
    out = np.zeros((24, 24), bool)
    ox, oy = left, 24 - 2 - top          # 基线落在 y=22
    for r in range(h):
        yy = oy + r
        if 0 <= yy < 24:
            xs, xe = max(0, -ox), min(w, 24 - ox)
            if xe > xs:
                out[yy, ox + xs:ox + xe] = bits[r, xs:xe]
    return out


def runs(mat):
    hc, vc = Counter(), Counter()
    for row in mat:
        c = 0
        for p in row:
            if p:
                c += 1
            elif c:
                hc[c] += 1
                c = 0
        if c:
            hc[c] += 1
    for col in mat.T:
        c = 0
        for p in col:
            if p:
                c += 1
            elif c:
                vc[c] += 1
                c = 0
        if c:
            vc[c] += 1
    return hc, vc


def evaluate(path, size, target, thresh=None):
    hsum, vsum, ink = Counter(), Counter(), 0
    for ch in CHARS:
        m = render(path, size, ch, target, thresh)
        h, v = runs(m)
        hsum += h
        vsum += v
        ink += int(m.sum())
    res = {}
    for name, cnt in (("H", hsum), ("V", vsum)):
        n = sum(cnt.values()) or 1
        mode, mc = cnt.most_common(1)[0]
        res[name + "_mode"] = mode
        res[name + "_uni"] = mc / n
        res[name + "_thin"] = cnt.get(1, 0) / n
        res[name + "_fat"] = sum(c for k, c in cnt.items() if k >= 3) / n
    res["ink"] = ink / len(CHARS)
    return res


CASES = []
for fname in ("Reg", "Med", "Light"):
    for size in (24,):
        for target, th in (("mono", None), ("light", 0.5), ("normal", 0.5),
                           ("normal", 0.4), ("normal", 0.6), ("nohint", 0.5)):
            CASES.append((fname, size, target, th))

print("%-6s %-3s %-7s %-6s | %s" % ("font", "px", "target", "thr",
      "竖笔宽/一致 细% 粗% | 横笔宽/一致 细% 粗% | 墨量"))
best = []
for fname, size, target, th in CASES:
    r = evaluate(FONTS[fname], size, target, th)
    line = "%-6s %-3d %-7s %-6s | %d/%.2f %.0f%% %.0f%% | %d/%.2f %.0f%% %.0f%% | %.0f" % (
        fname, size, target, th if th else "-",
        r["H_mode"], r["H_uni"], r["H_thin"] * 100, r["H_fat"] * 100,
        r["V_mode"], r["V_uni"], r["V_thin"] * 100, r["V_fat"] * 100, r["ink"])
    print(line)
    score = (r["H_uni"] + r["V_uni"]) / 2 - (r["H_thin"] + r["V_thin"]) * 0.5
    best.append((score, fname, target, th, r))

print("\n== 排序（越高越均匀） ==")
for score, fname, target, th, r in sorted(best, key=lambda x: -x[0])[:6]:
    print("  %.3f  %s %s thr=%s  (墨量 %.0f)" % (score, fname, target, th, r["ink"]))