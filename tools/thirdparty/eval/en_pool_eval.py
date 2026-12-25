# -*- coding: utf-8 -*-
"""评估直接用 wordfreq 高频词池补英文 SD 层的规模与体积（只读）。"""
import os, sys, re
sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))))
import gen_en_words as gw

wb = gw.load_en_wb()
print("wb 总词数:", len(wb))

CB_MAX = 520
RE = gw.EN_THIRD_RE
BAD = gw.BAD_STRIP

def base_ok(w):
    if not (3 <= len(w) <= 12):
        return False
    if not RE.match(w):
        return False
    if gw._junk(w):
        return False
    if w in BAD:
        return False
    return True

# 口径 A：现行规则（派生名词也当变形剔除）
# 口径 B：只剔屈折，保留派生名词（-tion/-ment/-ity/-ness/-ance 等）
INFL = ("edly", "ing", "ed", "es", "er", "est", "ly", "s")

def infl_stem(w):
    for suf in INFL:
        if w.endswith(suf) and len(w) - len(suf) >= 3:
            return w[: -len(suf)]
    return w

pool_a, pool_b = {}, {}
for w, cb in wb.items():
    if cb > CB_MAX:
        continue
    if not base_ok(w):
        continue
    if gw._stem(w) == w:      # A：现行，派生+屈折都剔
        pool_a[w] = cb
    if infl_stem(w) == w:      # B：仅剔屈折，保留派生名词
        pool_b[w] = cb

def est(pool):
    n = len(pool)
    str_bytes = sum(len(w) + 1 for w in pool)
    tier_bytes = n
    return n, str_bytes + tier_bytes

for name, pool in (("A 现行(剔派生)", pool_a), ("B 保留派生名词", pool_b)):
    n, vol = est(pool)
    avg = vol / n if n else 0
    print(f"\n[{name}] 合规词根 {n} 个；bundle 英文段 ≈ {vol/1024:.1f} KB（均 {avg:.1f} B/词）")

# B 口径下关键书面词是否在池
check = ["efficiency", "quality", "technology", "capacity", "ability", "activity",
         "security", "opportunity", "university", "society", "economy", "policy",
         "strategy", "reality", "identity", "action", "development", "management",
         "information", "education", "environment", "experience", "difference"]
print("\n关键书面词在 B 池:", {w: (w in pool_b) for w in check})

# C 口径：不做后缀剥离，只做基础合规过滤
pool_c = {}
for w, cb in wb.items():
    if cb > CB_MAX:
        continue
    if base_ok(w):
        pool_c[w] = cb
n, vol = est(pool_c)
print(f"\n[C 不剔后缀] 合规词 {n} 个；bundle 英文段 ≈ {vol/1024:.1f} KB（均 {vol/n:.1f} B/词）")
check2 = ["worker","teacher","player","writer","reader","manager","speaker","runner",
          "dancer","singer","driver","farmer","order","number","computer","summer",
          "winter","water","paper","member","matter","letter","mother","father",
          "brother","another","however","other","after","never","better","power",
          "later","together","remember","rather","whether","father","center","answer"]
print("C 池关键 -er 名词/功能词:", {w: (w in pool_c) for w in check2})
ordered_c = sorted(pool_c.items(), key=lambda kv: kv[1])
print("\nC 池 head 40:", [w for w, _ in ordered_c[:40]])
print("C 池 tail 30:", [w for w, _ in ordered_c[-30:]])

# 疑似专名/人名残留：常见后缀 -on/-en/-er 人名，或全表尾部抽样
import collections
sus = [w for w, _ in ordered_c[-400:]]
print("\nC 池最末 400 词里疑似专名/缩写抽样:", sus[:60])
