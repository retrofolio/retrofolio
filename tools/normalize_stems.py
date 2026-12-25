# -*- coding: utf-8 -*-
"""D481：24px 字库「竖笔归一」——把与 2px 竖笔混排的 3px 竖笔收成 2px。

口径（同一个字内）：
  1. 3px 竖笔段：连续 >=8 行满足「c/c+1/c+2 三列实心、左右各空一列」，穿横笔的交叉行
     天然不满足，所以只在"孤立段"上删列，交叉行一个比特都不动；
  2. 该字还必须至少有一条 >=6 行的 2px 竖笔 —— 说明这个字的笔画口径就是 2px；
  3. 删哪一列：整段统一，优先删右缘；若上下相邻行只靠右缘咬住就改删左缘；
  4. 每字改完做 4 邻接连通性校验，墨点连通块变多（断笔）就整字回滚。

  python tools/normalize_stems.py            # 干跑：统计 + 预览图
  python tools/normalize_stems.py --write     # 写回 main/font_cjk16x24.h
"""
import re, sys, io, argparse
from collections import deque
from PIL import Image

sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding="utf-8")
HDR = r"F:\esp32\typewriter-s3\main\font_cjk16x24.h"
PREV = r"F:\esp32\typewriter-s3\tools\fonts_out\stem_normalize_contact.png"
W = H = 24

ap = argparse.ArgumentParser()
ap.add_argument("--write", action="store_true")
ap.add_argument("--minrun", type=int, default=4)
args = ap.parse_args()
MINRUN = args.minrun

txt = open(HDR, encoding="utf-8").read()

def block(name):
    return re.search(r'static const [^\s]+ ' + name + r'\[[^=]*=\s*\{(.*?)\};', txt, re.S).group(1)

cps = [int(t, 0) for t in re.findall(r'0x[0-9A-Fa-f]+|\d+', block("cjk16_cp"))]
ranks = [int(t) for t in re.findall(r'\d+', block("cjk16_rank"))]
gb = [int(t, 0) for t in re.findall(r'0x[0-9A-Fa-f]+|\d+', block("cjk16_glyph"))]
N = len(cps)

def rows_of(i):
    b = gb[i * 72:(i + 1) * 72]
    out = []
    for r in range(H):
        v = 0
        for k in range(3):
            byte = b[r * 3 + k]
            for j in range(8):
                if byte & (0x80 >> j):
                    v |= 1 << (k * 8 + j)
        out.append(v)
    return out

def to_bytes(rows):
    out = []
    for r in range(H):
        for k in range(3):
            byte = 0
            for j in range(8):
                if rows[r] >> (k * 8 + j) & 1:
                    byte |= 0x80 >> j
            out.append(byte)
    return out

def cols_of(rows):
    cols = [0] * W
    for r in range(H):
        v = rows[r]
        for c in range(W):
            if v >> c & 1:
                cols[c] |= 1 << r
    return cols

def runs(mask, minlen):
    out = []
    r = 0
    while r < H:
        if mask >> r & 1:
            s = r
            while r < H and mask >> r & 1:
                r += 1
            if r - s >= minlen:
                out.append((s, r - 1))
        else:
            r += 1
    return out

def stems3(cols):
    out = []
    for c in range(1, W - 3):
        m = cols[c] & cols[c + 1] & cols[c + 2] & ~cols[c - 1] & ~cols[c + 3]
        for (s, e) in runs(m, MINRUN):
            out.append((c, s, e))
    return out

def stems2(cols):
    out = []
    for c in range(1, W - 2):
        m = cols[c] & cols[c + 1] & ~cols[c - 1] & ~cols[c + 2]
        for (s, e) in runs(m, 6):
            out.append((c, s, e))
    return out

def ncomp(rows):
    grid = [[(rows[r] >> c) & 1 for c in range(W)] for r in range(H)]
    seen = [[0] * W for _ in range(H)]
    n = 0
    for r in range(H):
        for c in range(W):
            if grid[r][c] and not seen[r][c]:
                n += 1
                q = deque([(r, c)])
                seen[r][c] = 1
                while q:
                    y, x = q.popleft()
                    for dy, dx in ((1, 0), (-1, 0), (0, 1), (0, -1)):
                        ny, nx = y + dy, x + dx
                        if 0 <= ny < H and 0 <= nx < W and grid[ny][nx] and not seen[ny][nx]:
                            seen[ny][nx] = 1
                            q.append((ny, nx))
    return n

def normalize(i):
    rows = rows_of(i)
    cols = cols_of(rows)
    if not stems2(cols):
        return None                     # 没有 2px 参照，口径不明，不碰

    # 候选列：只要有一段 >=MINRUN 行的"孤立 3px"就算这条竖笔是 3px 的。
    # 收细时把同一列上所有孤立行一起收 —— 否则被横笔打断的短段会留 1px 凸起。
    cand = []
    for c in range(1, W - 3):
        m = cols[c] & cols[c + 1] & cols[c + 2] & ~cols[c - 1] & ~cols[c + 3]
        if runs(m, MINRUN):
            cand.append((c, m))
    if not cand:
        return None

    base = ncomp(rows)
    work = rows[:]
    touched = []

    def bit(mask, r):
        return 0 <= r < H and bool(mask >> r & 1)

    for (c, m) in cand:
        rs = [r for r in range(H) if m >> r & 1]
        s, e = rs[0], rs[-1]

        def bite(keep_a, keep_b):
            up = (s == 0) or bit(cols[keep_a] | cols[keep_b] | cols[c], s - 1)
            dn = (e == H - 1) or bit(cols[keep_a] | cols[keep_b] | cols[c], e + 1)
            return up and dn

        # 衔接的横笔正好收在竖笔外缘（c+2 实、c+3 空）→ 这是"框的右边"，
        # 删内侧列 c 才能让外缘继续和横笔齐平；否则（横笔更宽，如 丁）删外缘。
        flush = any(bit(cols[c + 2], r) and not bit(cols[c + 3] if c + 3 < W else 0, r)
                    for r in (s - 1, e + 1))
        if flush and bite(c + 1, c + 2):
            del_col = c
        elif bite(c, c + 1):
            del_col = c + 2
        elif bite(c + 1, c + 2):
            del_col = c
        else:
            continue
        for r in rs:
            work[r] &= ~(1 << del_col)
        touched.append((c, s, e, del_col))

    if not touched:
        return None
    if ncomp(work) > base:
        return None                     # 断笔，回滚
    return rows, work, touched

res = []
for i in range(N):
    r = normalize(i)
    if r:
        res.append((i, cps[i], ranks[i] if i < len(ranks) else 9999, r))

print("原字库 %d 字，可归一 %d 字" % (N, len(res)), flush=True)
from collections import Counter
print("每字收细竖笔数:", dict(Counter(len(r[3][2]) for r in res)), flush=True)
res.sort(key=lambda x: x[2])
print("字表（按词频）:", "".join(chr(c) for _, c, _, _ in res), flush=True)

if res:
    CELL, Z, GAP, PAD = 24, 6, 4, 10
    per_row = 5
    rows_n = (len(res) + per_row - 1) // per_row
    cw = CELL * Z * 2 + GAP
    img = Image.new("L", (per_row * (cw + PAD), rows_n * (CELL * Z + PAD)), 0)

    def to_img(rows):
        im = Image.new("L", (CELL, CELL), 0)
        p = im.load()
        for r in range(H):
            for c in range(W):
                if rows[r] >> c & 1:
                    p[c, r] = 255
        return im.resize((CELL * Z, CELL * Z), Image.NEAREST)

    for k, (i, cp, rk, (r0, r1, ch)) in enumerate(res):
        x = (k % per_row) * (cw + PAD)
        y = (k // per_row) * (CELL * Z + PAD)
        img.paste(to_img(r0), (x, y))
        img.paste(to_img(r1), (x + CELL * Z + GAP, y))
    img.save(PREV)
    print("预览:", PREV, flush=True)

if args.write:
    lines = txt.split("\n")
    gi = next(i for i, l in enumerate(lines) if "cjk16_glyph[CJK16_COUNT][72]" in l)
    first = gi + 1
    for i, cp, rk, (r0, r1, ch) in res:
        vals = to_bytes(r1)
        lines[first + i] = "    { " + ", ".join("0x%02X" % v for v in vals) + " },"
    open(HDR, "w", encoding="utf-8", newline="\n").write("\n".join(lines))
    print("已写回", HDR, flush=True)
else:
    print("干跑：未写文件（加 --write 才落盘）", flush=True)