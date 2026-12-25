# -*- coding: utf-8 -*-
"""第二轮：测超采样下采样、亚像素偏移、以及粗细归一化后处理，看能不能把 1/2/3px 混杂压下去。"""
import numpy as np
import os
import freetype
from collections import Counter

FONTS = {
    "Reg": os.path.expandvars(r"%LOCALAPPDATA%\Microsoft\Windows\Fonts\SourceHanSansCN-Regular.otf"),
    "Med": os.path.expandvars(r"%LOCALAPPDATA%\Microsoft\Windows\Fonts\SourceHanSansCN-Medium.otf"),
}
txt = open(r"F:\esp32\typewriter-s3\main\ink_data.h", encoding="utf-8", errors="ignore").read()
seen, chars = set(), []
for ch in txt:
    if "\u4e00" <= ch <= "\u9fff" and ch not in seen:
        seen.add(ch)
        chars.append(ch)
CHARS = chars[:240]

BASE_Y = 22   # 基线落在第 22 行


def gray(path, size, ch, dx=0.0, dy=0.0):
    face = freetype.Face(path)
    face.set_pixel_sizes(0, size)
    if dx or dy:
        m = freetype.Matrix(int(1 << 16), 0, 0, int(1 << 16))
        d = freetype.Vector(int(dx * 64), int(dy * 64))
        face.set_transform(m, d)
    face.load_char(ch, freetype.FT_LOAD_RENDER | freetype.FT_LOAD_TARGET_NORMAL)
    g = face.glyph
    bm = g.bitmap
    w, h = bm.width, bm.rows
    if w == 0 or h == 0:
        return np.zeros((24, 24))
    arr = np.array(bm.buffer, dtype=np.uint8).reshape(h, bm.pitch)[:, :w].astype(np.float32) / 255.0
    return arr, g.bitmap_left, g.bitmap_top


def place(arr, left, top, cap=24):
    out = np.zeros((cap, cap), np.float32)
    h, w = arr.shape
    oy = cap - 2 - top
    ox = left
    ys, ye = max(0, -oy), min(h, cap - oy)
    xs, xe = max(0, -ox), min(w, cap - ox)
    if ye > ys and xe > xs:
        out[oy + ys:oy + ye, ox + xs:ox + xe] = arr[ys:ye, xs:xe]
    return out


def ss(arr, k, thresh):
    """k 倍超采样矩阵下采样到 24x24 再阈值。"""
    a = arr.reshape(24 * k, 24 * k) if arr.shape == (24 * k, 24 * k) else None
    if a is None:
        return None
    a = a.reshape(24, k, 24, k).mean(axis=(1, 3))
    return a >= thresh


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


def thicken_thin(mat, hor_th=2, ver_th=2):
    """把 1px 厚、但长度>=3 的水平/垂直笔画补到 2px（向下/向右补，避让已有黑）。"""
    out = mat.copy()
    H, W = out.shape
    # 横笔画：某行的一段连续黑，若上一行同段与下一行同段都空，则算 1px 横笔
    for y in range(H):
        x = 0
        while x < W:
            if out[y, x]:
                x0 = x
                while x < W and out[y, x]:
                    x += 1
                x1 = x
                if x1 - x0 >= 3:
                    up = out[y - 1, x0:x1].any() if y > 0 else False
                    dn = out[y + 1, x0:x1].any() if y + 1 < H else False
                    if not up and not dn and dn is False:
                        pass
                if x1 - x0 >= 3 and not (y > 0 and out[y - 1, x0:x1].any()) and not (y + 1 < H and out[y + 1, x0:x1].any()):
                    yy = y + 1 if y + 1 < H else y - 1
                    if 0 <= yy < H:
                        out[yy, x0:x1] = True
            else:
                x += 1
    return out


def evaluate(name, fn):
    hs, vs, ink = Counter(), Counter(), 0
    for ch in CHARS:
        m = fn(ch)
        if m is None:
            continue
        h, v = runs(m)
        hs += h
        vs += v
        ink += int(m.sum())
    out = []
    for cnt in (hs, vs):
        n = sum(cnt.values()) or 1
        mode, mc = cnt.most_common(1)[0]
        out += [mode, mc / n, cnt.get(1, 0) / n, sum(c for k, c in cnt.items() if k >= 3) / n]
    print("%-26s | 竖 %d/%.2f 细%.0f%% 粗%.0f%% | 横 %d/%.2f 细%.0f%% 粗%.0f%% | 墨 %.0f" % (
        name, out[0], out[1], out[2] * 100, out[3] * 100,
        out[4], out[5], out[6] * 100, out[7] * 100, ink / len(CHARS)))


def mk_gray(font, thresh, size=24, dx=0.0, dy=0.0):
    def f(ch):
        a, l, t = gray(FONTS[font], size, ch, dx, dy)
        g = place(a, l, t)
        return g >= thresh
    return f


def mk_ss(font, k, thresh, dx=0.0, dy=0.0):
    def f(ch):
        a, l, t = gray(FONTS[font], 24 * k, ch, dx * k, dy * k)
        g = place(a, l, t, 24 * k)
        g = g.reshape(24, k, 24, k).mean(axis=(1, 3))
        return g >= thresh
    return f


evaluate("Reg 24 gray .50", mk_gray("Reg", 0.50))
evaluate("Reg 24 gray .45", mk_gray("Reg", 0.45))
evaluate("Reg 24 gray .45 dy-.5", mk_gray("Reg", 0.45, dy=-0.5))
evaluate("Reg 24 gray .45 dx-.5", mk_gray("Reg", 0.45, dx=-0.5))
evaluate("Reg 2xSS .45", mk_ss("Reg", 2, 0.45))
evaluate("Reg 2xSS .50", mk_ss("Reg", 2, 0.50))
evaluate("Reg 3xSS .45", mk_ss("Reg", 3, 0.45))
evaluate("Reg 3xSS .50", mk_ss("Reg", 3, 0.50))
evaluate("Reg 4xSS .45", mk_ss("Reg", 4, 0.45))
evaluate("Med 24 gray .55", mk_gray("Med", 0.55))
evaluate("Med 2xSS .50", mk_ss("Med", 2, 0.50))
evaluate("Med 3xSS .50", mk_ss("Med", 3, 0.50))