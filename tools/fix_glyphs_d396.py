# -*- coding: utf-8 -*-
"""D396 字形微调：出（中间竖 3px→2px）、置（底横 1px→2px）。只改字模，不动表结构。"""
import io, re, shutil, os

P = r"F:\esp32\typewriter-s3\main\font_cjk16x24.h"
BK = r"F:\esp32\typewriter-s3\backup\font-src-d395"
os.makedirs(BK, exist_ok=True)
if not os.path.exists(os.path.join(BK, "font_cjk16x24.h")):
    shutil.copy2(P, os.path.join(BK, "font_cjk16x24.h"))

txt = io.open(P, encoding="utf-8").read()

m_cp = re.search(r"cjk16_cp\[[^\]]*\]\s*=\s*\{(.*?)\};", txt, re.S)
cps = [int(x, 16) for x in re.findall(r"0x([0-9A-Fa-f]{4,5})", m_cp.group(1))]

# 定位 glyph 数组体，按 72 字节块切分
gs = re.search(r"(cjk16_glyph\[[^\]]*\](?:\[[^\]]*\])?\s*=\s*\{)(.*?)(\n\};)", txt, re.S)
body = gs.group(2)
blocks = list(re.finditer(r"\{\s*(0x[0-9A-Fa-f]{2}(?:\s*,\s*0x[0-9A-Fa-f]{2}){71})\s*\}", body))
assert len(blocks) == len(cps), (len(blocks), len(cps))
print("字形块 %d 个" % len(blocks))

idx = {cp: i for i, cp in enumerate(cps)}


def get_bits(i):
    vals = [int(x, 16) for x in re.findall(r"0x([0-9A-Fa-f]{2})", blocks[i].group(1))]
    assert len(vals) == 72
    return [[(1 if (vals[y * 3 + (x // 8)] >> (7 - x % 8)) & 1 else 0) for x in range(24)] for y in range(24)]


def set_bits(i, bits):
    vals = []
    for y in range(24):
        for k in range(3):
            v = 0
            for b in range(8):
                x = k * 8 + b
                if bits[y][x]:
                    v |= 0x80 >> b
            vals.append(v)
    return vals


def dump(bits):
    for y in range(24):
        print("%2d " % y + "".join("#" if bits[y][x] else "." for x in range(24)))


# ── 出：删掉 x=13 那一列（y=0..21），中间竖 3px → 2px（x=11,12）──
i = idx[ord("出")]
b = get_bits(i)
n = 0
for y in range(0, 22):
    if b[y][13]:
        b[y][13] = 0
        n += 1
# 横画所在行要补回，否则横会被切断
for y in (9, 10, 20, 21):
    b[y][13] = 1
print("出：清除 %d 像素" % n)
dump(b)

# ── 置：底横补成 2px（y=20 铺满 x=1..23）──
j = idx[ord("置")]
c = get_bits(j)
n2 = 0
for x in range(1, 24):
    if not c[20][x]:
        c[20][x] = 1
        n2 += 1
print("置：底横补 %d 像素" % n2)
dump(c)

# 回写
def fmt(vals, indent):
    return "{" + ", ".join("0x%02X" % v for v in vals) + "}"


new_body = body
for blk, vals in ((blocks[i], set_bits(i, b)), (blocks[j], set_bits(j, c))):
    old = blk.group(0)
    leading = old[:old.index("{")]
    txt_vals = fmt(vals, leading)
    new_body = new_body.replace(old, txt_vals, 1)

txt = txt.replace(gs.group(2), new_body, 1)
io.open(P, "w", encoding="utf-8", newline="\n").write(txt)
print("已写回", P, os.path.getsize(P), "B")