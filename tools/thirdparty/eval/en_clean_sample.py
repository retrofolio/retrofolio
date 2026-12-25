# -*- coding: utf-8 -*-
"""#325b 英文第三方清洗抽样：导出按 cB 排序的候选头部/尾部，人工核对干净度。
只读，不写词表。复用 gen_en_words 的规则与词频加载。"""
import os, sys

TOOLS = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, TOOLS)
import gen_en_words as gw

wb = gw.load_en_wb()
tp = gw.load_thirdparty_en(
    os.path.join(TOOLS, "thirdparty", "parsed", "en_rimeice.txt"), wb, 520)
ordered = sorted(tp.items(), key=lambda kv: kv[1])
print(f"clean candidates={len(ordered)}")
print("\n== head 60 (cB 最常用) ==")
print(", ".join(w for w, _ in ordered[:60]))
print("\n== tail 30 (cB 边界 520) ==")
print(", ".join(w for w, _ in ordered[-30:]))

# 残留模式自查：含连字符、长度异常、疑似屈折漏网
import re
hyph = [w for w, _ in ordered if "-" in w]
print(f"\n含连字符 {len(hyph)}: {hyph[:20]}")
sus = [w for w, _ in ordered if gw._stem(w) != w]
print(f"疑似变形漏网 {len(sus)}: {sus[:20]}")

# 入选前 tp-max=750 落盘清单，供人工复核脏词/专名/敏感残留。
ADDED = [w for w, _ in ordered[:750]]
out_txt = os.path.join(os.path.dirname(os.path.abspath(__file__)), "en_tp_added.txt")
with open(out_txt, "w", encoding="utf-8") as f:
    f.write("\n".join(ADDED) + "\n")
print(f"\n入选 {len(ADDED)} 词清单已导出: {out_txt}")

# 硬伤词表自查（不雅/冒犯/敏感常见词根，命中即人工复核）。
BAD = {"fuck", "shit", "cunt", "bitch", "ass", "bastard", "nigger", "nigga",
       "rape", "rapist", "slut", "whore", "porn", "nazi", "hitler", "killing",
       "murder", "suicide", "bomb", "drug", "heroin", "cocaine", "weapon",
       "gun", "knife", "torture", "abortion", "divorce"}
hits = [w for w in ADDED if w in BAD]
print(f"硬伤候选命中 {len(hits)}: {hits}")
