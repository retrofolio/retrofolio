# -*- coding: utf-8 -*-
import re, os, sys, io
sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding="utf-8")

ROOT = r"F:\esp32\typewriter-s3\main"

def block(src, name):
    m = re.search(name + r"\[[^\]]*\]\s*=\s*\{(.*?)\};", src, re.S)
    return m.group(1) if m else ""

def parse(path):
    src = open(path, encoding="utf-8").read()
    cp = [int(x, 16) for x in re.findall(r"0x[0-9a-fA-F]+", block(src, "word_cp"))]
    chars = []
    for m in re.finditer(r"'(.)'|0x00", block(src, "word_py")):
        chars.append(m.group(1) if m.group(1) is not None else "\x00")
    py = "".join(chars)
    recs = []
    for line in block(src, "word_rec").splitlines():
        nums = re.findall(r"\d+", line)
        if len(nums) == 4:
            recs.append(tuple(int(x) for x in nums))
    out = {}
    for pyoff, cpoff, rank, ln in recs:
        w = "".join(chr(cp[cpoff + k]) for k in range(ln))
        p = py[pyoff:pyoff + 16].split("\x00")[0]
        out[w] = p
    return out

old = parse(os.path.join(ROOT, "words.h.bak9784"))
new = parse(os.path.join(ROOT, "words.h"))
added = [(w, new[w]) for w in new if w not in old]
removed = [w for w in old if w not in new]
print(f"old={len(old)} new={len(new)} added={len(added)} removed={len(removed)}")
# 拼音长度/非字母检查
bad = [(w, p) for w, p in added if not re.fullmatch(r"[a-z]+", p)]
print("bad py:", bad[:20])
# 按字数分组打印新增词
from collections import defaultdict
g = defaultdict(list)
for w, p in added:
    g[len(w)].append((w, p))
for ln in sorted(g):
    print(f"\n=== {ln}字 新增 {len(g[ln])} ===")
    for w, p in sorted(g[ln]):
        print(f"  {w} {p}")
if removed:
    print("\nremoved:", removed)
