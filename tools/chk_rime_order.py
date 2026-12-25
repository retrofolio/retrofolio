# -*- coding: utf-8 -*-
"""定案 rime 第三列（weight）的方向：小=常用还是大=常用，以及目标词在排序里的位置。"""
import io
import os
import sys

sys.path.insert(0, r"F:\esp32\typewriter-s3\tools")

import gen_words_jp as G

try:
    sys.stdout.reconfigure(encoding="utf-8")
except Exception:
    pass

allowed_cp, valid_py, cp_rank, cp_py = G.parse_font()
base = G.parse_word_header(G.WORDS_BASE if os.path.exists(G.WORDS_BASE) else G.WORDS_FULL, True)
have = {w for w, _, _ in base}
cands, skip = G.load_rime(valid_py, allowed_cp, cp_rank, have, 7811)
print("候选:", len(cands), "丢弃:", dict(skip))

wts = sorted(c[4] for c in cands)
print("weight 分位: min=%d p10=%d p25=%d p50=%d p75=%d p90=%d max=%d" % (
    wts[0], wts[len(wts) // 10], wts[len(wts) // 4], wts[len(wts) // 2],
    wts[len(wts) * 3 // 4], wts[len(wts) * 9 // 10], wts[-1]))

asc = sorted(cands, key=lambda x: (x[4], x[0]))
desc = sorted(cands, key=lambda x: (-x[4], x[0]))
pos_asc = {c[0]: i for i, c in enumerate(asc)}
pos_desc = {c[0]: i for i, c in enumerate(desc)}

print("\n升序（weight 小在前）前 15:", " ".join(c[0] for c in asc[:15]))
print("升序第 30000 条附近:", " ".join(c[0] for c in asc[29990:30010]))
print("\n降序（weight 大在前）前 15:", " ".join(c[0] for c in desc[:15]))
print("降序第 30000 条附近:", " ".join(c[0] for c in desc[29990:30010]))

print("\n目标词的 weight 与位置：")
for t in ["疙瘩", "磨蹭", "念叨", "唠叨", "馄饨", "惦记", "嘟囔", "膈应", "别扭",
          "折腾", "忽悠", "琢磨", "里巷之谈", "唐僧"]:
    w = next((c[4] for c in cands if c[0] == t), None)
    if w is None:
        print("  %-5s 不在候选集（可能已在基底或范围外）" % t)
        continue
    print("  %-5s weight=%-7d 升序第 %-6d 降序第 %-6d" % (t, w, pos_asc[t], pos_desc[t]))