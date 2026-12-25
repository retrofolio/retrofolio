# -*- coding: utf-8 -*-
"""D428 下屏提示预览：用固件里真实的 cjk1616 点阵，按 oled_view.c 的口径
(ov_pitch: ASCII 8px / 其余 16px；render_breath_line 逐字居中) 还原 256x64 画面，
对比「← → 选　回车确定」与「按回车确认」的墨迹中心偏差。"""
import re, io, sys
from PIL import Image

sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding="utf-8")
HDR = r"F:\esp32\typewriter-s3\main\font_cjk16x16.h"
OUT = r"F:\esp32\typewriter-s3\tools\fonts_out\d428_hint_compare.png"

src = re.sub(r"//.*", "", open(HDR, encoding="utf-8").read())
cps = [int(x, 16) for x in re.findall(r"0x[0-9a-fA-F]+", re.search(r"cjk1616_cp\[[^\]]*\]\s*=\s*\{(.*?)\};", src, re.S).group(1))]
gl = re.search(r"cjk1616_glyph\[[^=]*\]\s*=\s*\{(.*)\n\};", src, re.S).group(1)
vals = [int(x, 16) for x in re.findall(r"0x[0-9a-fA-F]+", gl)]
assert len(vals) == len(cps) * 32, (len(vals), len(cps))
idx = {cp: i for i, cp in enumerate(cps)}


def cell(cp):
    """返回 16x16 布尔矩阵；字库没有该码位返回 None。"""
    i = idx.get(cp)
    if i is None:
        return None
    b = vals[i * 32:(i + 1) * 32]
    m = [[0] * 16 for _ in range(16)]
    for r in range(16):
        for c in range(16):
            byte = b[r * 2 + (0 if c < 8 else 1)]
            m[r][c] = (byte >> (7 - (c % 8))) & 1
    return m


def pitch(ch):
    return 8 if ord(ch) < 0x80 else 16


def layout(s):
    w = sum(pitch(c) for c in s)
    x0 = (256 - w) // 2
    if x0 < 2:
        x0 = 2
    return w, x0


def ink_span(s, x0):
    """按实际落墨字符统计墨迹范围。"""
    lo, hi, x = None, None, x0
    for ch in s:
        cp = ord(ch)
        m = cell(cp)
        if m and any(any(r) for r in m):
            cols = [c for c in range(16) for r in range(16) if m[r][c]]
            if cols:
                a, b = x + min(cols), x + max(cols) + 1
                lo = a if lo is None else min(lo, a)
                hi = b if hi is None else max(hi, b)
        x += pitch(ch)
    return lo, hi


def render(s):
    img = Image.new("L", (256, 64), 0)
    w, x0 = layout(s)
    y0 = (64 - 16) // 2
    x = x0
    for ch in s:
        m = cell(ord(ch))
        if m:
            for r in range(16):
                for c in range(16):
                    if m[r][c]:
                        img.putpixel((x + c, y0 + r), 255)
        x += pitch(ch)
    return img, w, x0


CASES = [("旧：← → 选　回车确定", "← → 选　回车确定"),
         ("新：按回车确认", "按回车确认")]

print("字库里 ←(U+2190):", "有" if cell(0x2190) else "缺",
      "  →(U+2192):", "有" if cell(0x2192) else "缺")
canvas = Image.new("L", (256, 64 * len(CASES) + 8 * (len(CASES) - 1)), 0)
for i, (label, s) in enumerate(CASES):
    img, w, x0 = render(s)
    lo, hi = ink_span(s, x0)
    center = (lo + hi) / 2
    print(f"{label}: 计算宽 {w}px 起绘 x={x0} 墨迹 {lo}..{hi} 墨迹中心 {center:.1f} （屏中心 128，偏差 {center - 128:+.1f}px）")
    canvas.paste(img, (0, i * 72))
canvas.save(OUT)
print("预览已存", OUT)