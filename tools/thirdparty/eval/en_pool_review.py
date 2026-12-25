# -*- coding: utf-8 -*-
"""#325c 英文扩源池复核：复用 gen_en_words 规则，导出净增候选清单并自查残留。
只读，不写词表。规则改动后重跑本脚本核对干净度与规模。"""
import os, re, sys

TOOLS = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, TOOLS)
import gen_en_words as gw

wb = gw.load_en_wb()
pool = gw.load_wb_pool(wb, 520)
for w, cb in gw.load_thirdparty_en(
        os.path.join(TOOLS, "thirdparty", "parsed", "en_rimeice.txt"), wb, 520).items():
    pool.setdefault(w, cb)

# 现有 full 基准词（existing），净增 = 池 - 现有。
FULL = os.path.join(TOOLS, "..", "backup", "dual", "headers-full", "en_words.h.full")
src = open(os.path.abspath(FULL), encoding="utf-8").read()
exist = set(re.findall(r'"([^"]*)"',
             re.search(r'en_words\[[^\]]*\]\s*=\s*\{(.*?)\};', src, re.S).group(1)))
new = sorted(set(pool) - exist, key=lambda w: (pool[w], w))

vol = sum(len(w) + 1 for w in new) + len(new)
print(f"pool={len(pool)} existing={len(exist)} new={len(new)} 英文段≈{vol/1024:.1f} KB")

# 关键书面词命中
keys = ["efficiency", "quality", "technology", "capacity", "ability", "activity",
        "security", "opportunity", "university", "society", "economy", "policy",
        "strategy", "reality", "identity", "action", "development", "management",
        "information", "education", "environment", "experience", "difference",
        "international", "administration", "responsibility", "communication",
        "transportation"]
miss = [k for k in keys if k not in pool]
print("关键书面词缺失:", miss if miss else "无，全部命中")

# 粗口子串 / 整词黑名单残留（应为空）
bad_hit = [w for w in new if any(b in w for b in gw.BAD_SUBSTR)
           or w in gw.BAD_STRIP or w in gw.BAD_NAME]
print("黑名单残留:", bad_hit if bad_hit else "无")

# 短缩写嫌疑：≤4 字母且元音 ≤1（混有常用中性词，人工抽样）
abbr = [w for w in new if len(w) <= 4 and len(set(w) & set("aeiou")) <= 1]
print(f"\n短缩写嫌疑 {len(abbr)}: {sorted(abbr)[:120]}")

# 地名后缀样本
place = [w for w in new if w.endswith(
    ("land", "ton", "ham", "shire", "ford", "burg", "ville", "chester", "mouth",
     "dale", "wich", "borough", "field", "port"))]
print(f"\n地名后缀候选 {len(place)}: {sorted(place)[:80]}")

# 导出净增清单
out = os.path.join(os.path.dirname(os.path.abspath(__file__)), "en_pool_candidates.txt")
with open(out, "w", encoding="utf-8") as f:
    f.write("\n".join(f"{w}\t{pool[w]}" for w in new))
print(f"\n清单已写: {out}")
