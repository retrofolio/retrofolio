# -*- coding: utf-8 -*-
"""笔画宽度归一化 v2：Medium 先削 3px→2px，再补 1px→2px；出 4x 放大对比。"""
import numpy as np
import os
import freetype
from collections import Counter
from PIL import Image, ImageDraw, ImageFont

SH_R = os.path.expandvars(r"%LOCALAPPDATA%\Microsoft\Windows\Fonts\SourceHanSansCN-Regular.otf")
SH_M = os.path.expandvars(r"%LOCALAPPDATA%\Microsoft\Windows\Fonts\SourceHanSansCN-Medium.otf")
FZX = os.path.expandvars(r"%LOCALAPPDATA%\Microsoft\Windows\Fonts\方正像素24.TTF")
LABEL_FONT = SH_R


def gray24(path, ch):
    face = freetype.Face(path)
    face.set_pixel_sizes(0, 24)
    face.load_char(ch, freetype.FT_LOAD_RENDER | freetype.FT_LOAD_TARGET_NORMAL)
    g = face.glyph
    bm = g.bitmap
    out = np.zeros((24, 24), np.float32)
    if bm.width == 0 or bm.rows == 0:
        return out
    arr = np.array(bm.buffer, dtype=np.uint8).reshape(bm.rows, bm.pitch)[:, :bm.width].astype(np.float32) / 255.0
    oy, ox = 22 - g.bitmap_top, g.bitmap_left
    h, w = arr.shape
    ys, ye = max(0, -oy), min(h, 24 - oy)
    xs, xe = max(0, -ox), min(w, 24 - ox)
    if ye > ys and xe > xs:
        out[oy + ys:oy + ye, ox + xs:ox + xe] = arr[ys:ye, xs:xe]
    return out


def segs(bits, axis):
    """返回所有连续段坐标。axis=0: 逐行(横段) axis=1: 逐列(竖段)"""
    res = []
    n = bits.shape[0] if axis == 0 else bits.shape[1]
    for i in range(n):
        line = bits[i] if axis == 0 else bits[:, i]
        j = 0
        L = len(line)
        while j < L:
            if not line[j]:
                j += 1
                continue
            j0 = j
            while j < L and line[j]:
                j += 1
            res.append((i, j0, j))
    return res


def thickness(bits, seg, axis, side):
    """测量某段在垂直方向的厚度（side=+1 向下/右, -1 向上/左）"""
    i, a, b = seg
    t = 1
    while True:
        k = i + side * t
        if axis == 0:
            if not (0 <= k < bits.shape[0]):
                break
            row = bits[k, a:b]
        else:
            if not (0 <= k < bits.shape[1]):
                break
            row = bits[a:b, k]
        if row.mean() < 0.6:
            break
        t += 1
    return t


def normalize(gray, thresh=0.46):
    bits = gray >= thresh
    out = bits.copy()
    H, W = out.shape
    # 两遍：先削 3px 以上的边缘（削灰度更弱的一侧），再补 1px
    for _ in range(2):
        for axis in (0, 1):
            for seg in segs(out, axis):
                i, a, b = seg
                L = b - a
                if L < 4:
                    continue
                tpos = thickness(out, seg, axis, +1)
                tneg = thickness(out, seg, axis, -1)
                total = tpos + tneg - 1
                if total == 1:
                    # 补：往灰度更亮的一侧补
                    if axis == 0:
                        gu = gray[i - 1, a:b].mean() if i > 0 else 0
                        gd = gray[i + 1, a:b].mean() if i + 1 < H else 0
                        k = i - 1 if gu >= gd else i + 1
                        if 0 <= k < H:
                            for x in range(a, b):
                                if 0 <= k - 1 and k - 1 != i and out[k - 1 if k > i else k + 1, x]:
                                    continue
                                out[k, x] = True
                    else:
                        gl = gray[a:b, i - 1].mean() if i > 0 else 0
                        gr = gray[a:b, i + 1].mean() if i + 1 < W else 0
                        k = i - 1 if gl >= gr else i + 1
                        if 0 <= k < W:
                            for y in range(a, b):
                                if 0 <= k - 1 and out[y, k - 1 if k > i else k + 1]:
                                    continue
                                out[y, k] = True
                elif total >= 3:
                    # 削：去掉灰度最弱的那一层
                    cand = []
                    for side in (+1, -1):
                        k = i + side * (thickness(out, seg, axis, side) - 1)
                        if axis == 0:
                            if 0 <= k < H:
                                cand.append((gray[k, a:b].mean(), k, axis))
                        else:
                            if 0 <= k < W:
                                cand.append((gray[a:b, k].mean(), k, axis))
                    if cand:
                        cand.sort()
                        _, k, ax = cand[0]
                        if ax == 0:
                            out[k, a:b] = False
                        else:
                            out[a:b, k] = False
    return out


def render_fzx(ch):
    f = ImageFont.truetype(FZX, 24)
    m = f.getmask(ch, mode="1")
    out = np.zeros((24, 24), bool)
    w, h = m.size
    for r in range(h):
        for c in range(w):
            if m.getpixel((c, r)) and r < 24 and c < 24:
                out[r, c] = True
    return out


CHARS = "灰烬王亚瑟第五幕红衣白鹳帝国之影"
variants = []
for ch in CHARS:
    gR = gray24(SH_R, ch)
    gM = gray24(SH_M, ch)
    variants.append((
        gR >= 0.46,
        normalize(gR, 0.46),
        gM >= 0.46,
        normalize(gM, 0.42),
        render_fzx(ch),
    ))

labels = ["思源 Regular 24px 原样", "+ 笔画归一", "思源 Medium 24px 原样", "+ 笔画归一", "现行 方正像素24"]
SCALE = 4
CELL = 25
W = 300 + CELL * SCALE * len(CHARS) + 20
rowh = CELL * SCALE + 14
img = Image.new("1", (W, rowh * len(labels) + 12), 1)
d = ImageDraw.Draw(img)
lf = ImageFont.truetype(LABEL_FONT, 13)
for i, lab in enumerate(labels):
    y0 = 8 + i * rowh
    m = lf.getmask(lab, mode="1")
    for r in range(m.size[1]):
        for c in range(m.size[0]):
            if m.getpixel((c, r)):
                img.putpixel((8 + c, y0 + r), 0)
    x = 250
    for v in variants:
        mat = v[i]
        for r in range(24):
            for c in range(24):
                if mat[r, c]:
                    d.rectangle([x + c * SCALE, y0 + r * SCALE,
                                 x + c * SCALE + SCALE - 1, y0 + r * SCALE + SCALE - 1], fill=0)
        x += CELL * SCALE

img.save(os.path.expandvars(r"%LOCALAPPDATA%\Temp\glyph_fix2.png"))
print("saved", img.size)


def stat(idx):
    hc, vc = Counter(), Counter()
    for v in variants:
        m = v[idx]
        for row in m:
            c = 0
            for p in row:
                if p: c += 1
                elif c: hc[c] += 1; c = 0
            if c: hc[c] += 1
        for col in m.T:
            c = 0
            for p in col:
                if p: c += 1
                elif c: vc[c] += 1; c = 0
            if c: vc[c] += 1
    def s(cnt):
        n = sum(cnt.values()) or 1
        mode, mc = cnt.most_common(1)[0]
        return "主%d/%.2f 细%.0f%% 粗%.0f%%" % (mode, mc / n, cnt.get(1, 0) / n * 100,
                                              sum(c for k, c in cnt.items() if k >= 3) / n * 100)
    return s(hc), s(vc)


for i, lab in enumerate(labels):
    a, b = stat(i)
    print("%-24s 横[%s] 竖[%s]" % (lab, a, b))