# -*- coding: utf-8 -*-
"""第三轮：逐字择优（阈值 + 亚像素垂直偏移），看能不能真正把每字内的笔画宽度收敛。
输出：基线 vs 择优的逐字一致性均值，以及择优后的样句图。"""
import numpy as np
import os
import freetype
from collections import Counter
from PIL import Image

REG = os.path.expandvars(r"%LOCALAPPDATA%\Microsoft\Windows\Fonts\SourceHanSansCN-Regular.otf")
MED = os.path.expandvars(r"%LOCALAPPDATA%\Microsoft\Windows\Fonts\SourceHanSansCN-Medium.otf")

txt = open(r"F:\esp32\typewriter-s3\main\ink_data.h", encoding="utf-8", errors="ignore").read()
seen, chars = set(), []
for ch in txt:
    if "\u4e00" <= ch <= "\u9fff" and ch not in seen:
        seen.add(ch)
        chars.append(ch)
CHARS = chars[:240]


class R:
    def __init__(self, path, size=24):
        self.face = freetype.Face(path)
        self.face.set_pixel_sizes(0, size)

    def gray(self, ch, dx=0.0, dy=0.0):
        if dx or dy:
            m = freetype.Matrix(int(1 << 16), 0, 0, int(1 << 16))
            self.face.set_transform(m, freetype.Vector(int(round(dx * 64)), int(round(dy * 64))))
        else:
            self.face.set_transform(freetype.Matrix(int(1<<16),0,0,int(1<<16)), freetype.Vector(0,0))
        self.face.load_char(ch, freetype.FT_LOAD_RENDER | freetype.FT_LOAD_TARGET_NORMAL)
        g = self.face.glyph
        bm = g.bitmap
        if bm.width == 0 or bm.rows == 0:
            return np.zeros((24, 24), np.float32)
        arr = np.array(bm.buffer, dtype=np.uint8).reshape(bm.rows, bm.pitch)[:, :bm.width]
        arr = arr.astype(np.float32) / 255.0
        out = np.zeros((24, 24), np.float32)
        oy, ox = 22 - g.bitmap_top, g.bitmap_left
        h, w = arr.shape
        ys, ye = max(0, -oy), min(h, 24 - oy)
        xs, xe = max(0, -ox), min(w, 24 - ox)
        if ye > ys and xe > xs:
            out[oy + ys:oy + ye, ox + xs:ox + xe] = arr[ys:ye, xs:xe]
        return out


def score(mat):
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
    def st(cnt):
        n = sum(cnt.values()) or 1
        if not cnt:
            return 0.0, 0
        mode, mc = cnt.most_common(1)[0]
        thin = cnt.get(1, 0) / n
        return mc / n - thin * 0.8, mode
    sh, _ = st(hc)
    sv, _ = st(vc)
    return (sh + sv) / 2, int(mat.sum())


THRS = (0.42, 0.46, 0.50)
DYS = (0.0, -0.25, -0.5, 0.25)


def best_version(renderer, ch):
    base_ink = None
    cands = []
    for dy in DYS:
        g = renderer.gray(ch, 0.0, dy)
        for th in THRS:
            m = g >= th
            s, ink = score(m)
            cands.append((s, ink, th, dy, m))
    ink_ref = 0.46 * 0 + np.percentile([c[1] for c in cands], 50)
    ok = [c for c in cands if ink_ref * 0.88 <= c[1] <= ink_ref * 1.14]
    pick = max(ok or cands, key=lambda c: c[0])
    return pick


def run(path, name):
    r = R(path)
    base, opt = [], []
    for ch in CHARS:
        g = r.gray(ch, 0.0, 0.0)
        b = g >= 0.46
        base.append(score(b)[0])
        opt.append(best_version(r, ch)[0])
    print("%-8s 固定阈值一致性 %.3f → 逐字择优 %.3f  (提升 %+.3f)" % (
        name, np.mean(base), np.mean(opt), np.mean(opt) - np.mean(base)))
    return r


run(REG, "Regular")
run(MED, "Medium")