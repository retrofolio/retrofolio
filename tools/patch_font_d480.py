# -*- coding: utf-8 -*-
"""D480：把「打」「订」里“丁”的竖笔从 3px 收成 2px。

背景：24px 点阵里 丁 单独渲染是 2px 竖（cols 12-13），但并进 打 / 订 后被栅格
成 3px（cols 17-19），和同字里 扌 / 讠 的 2px 竖并排看着粗细不匀。这里只动这两个
字形的第 4..20 行、清掉最右一列（col 19），竖笔变 17-18，仍与顶横（10..23）和
底部弯钩（13..18）连通。

只改 main/font_cjk16x24.h 里对应那两行，格式与原文完全一致（一行一个字模）。
"""
import re, sys, io

sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding="utf-8")
HDR = r"F:\esp32\typewriter-s3\main\font_cjk16x24.h"
TARGETS = {0x6253: (19, 4, 20),   # 打：清 col19，rows 4..20
           0x8BA2: (19, 4, 20)}   # 订：同形

txt = open(HDR, encoding="utf-8").read()

def block(name):
    m = re.search(r'static const [^\s]+ ' + name + r'\[[^=]*=\s*\{(.*?)\};', txt, re.S)
    return m

cps = [int(t, 0) for t in re.findall(r'0x[0-9A-Fa-f]+|\d+', block("cjk16_cp").group(1))]
lines = txt.split("\n")
gi = next(i for i, l in enumerate(lines) if "cjk16_glyph[CJK16_COUNT][72]" in l)
first = gi + 1   # 每个字形一行

for cp, (col, r0, r1) in TARGETS.items():
    idx = cps.index(cp)
    ln = lines[first + idx]
    vals = [int(v, 16) for v in re.findall(r'0x([0-9A-Fa-f]{2})', ln)]
    assert len(vals) == 72, (cp, len(vals))
    for r in range(r0, r1 + 1):
        vals[r * 3 + col // 8] &= ~(0x80 >> (col % 8)) & 0xFF
    new = "    { " + ", ".join("0x%02X" % v for v in vals) + " },"
    lines[first + idx] = new
    print("patched U+%04X %s idx=%d" % (cp, chr(cp), idx))

open(HDR, "w", encoding="utf-8", newline="\n").write("\n".join(lines))
print("written", HDR)