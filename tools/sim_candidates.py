# -*- coding: utf-8 -*-
"""离线复刻 ime_refresh 的收集+排序（假设无本地学习/无上文/无 recent/weak），
用于判断常用两字词是召回丢失、被词组上限截断，还是混排后被单字压到后面。"""
import os, re, io, sys
sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding="utf-8")

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
MAIN = os.path.join(ROOT, "main")
DUMP = os.path.join(ROOT, "tools", "dict_dump")

def nums(block):
    return [int(x, 16) if x.lower().startswith("0x") else int(x) for x in re.findall(r"0x[0-9a-fA-F]+|\d+", block)]

def block(src, name):
    m = re.search(name + r"\[[^\]]*\]\s*=\s*\{(.*?)\};", src, re.S)
    return m.group(1) if m else ""

hdr = open(os.path.join(MAIN, "font_cjk16x24.h"), encoding="utf-8").read()
py = re.findall(r'"([^"]*)"', block(hdr, "cjk16_py"))
cp = nums(block(hdr, "cjk16_cp"))
pyid = nums(block(hdr, "cjk16_pyid"))
rank = nums(block(hdr, "cjk16_rank"))
print("音节 %d 字 %d pyid %d rank %d" % (len(py), len(cp), len(pyid), len(rank)))

def load_words(path):
    rows = []
    for line in open(path, encoding="utf-8"):
        line = line.rstrip("\n")
        if not line or line.startswith("#"): continue
        w, p, r = line.split("\t")
        rows.append((w, p, int(r)))
    return rows

board = load_words(os.path.join(DUMP, "board_cn.txt"))
sd = load_words(os.path.join(DUMP, "sd_cn.txt"))

def is_han(c): return 0x4E00 <= c <= 0x9FFF

def homophones(pid):
    out = []
    for i, c in enumerate(cp):
        if is_han(c) and pyid[i] == pid:
            out.append((chr(c), rank[i]))
    out.sort(key=lambda x: x[1])
    return out[:32]

def collect_words(query, src):
    exact, pre = [], []
    for w, p, r in src:
        if p == query: exact.append((w, p, r))
        elif p.startswith(query): pre.append((w, p, r))
    exact.sort(key=lambda x: x[2]); pre.sort(key=lambda x: x[2])
    return exact + pre

def sim(query):
    syl = set(py)
    pid = py.index(query) if query in syl else -1
    chars = []
    if pid >= 0:
        chars = [("字", c, "", r) for c, r in homophones(pid)]
    words = []
    wcnt = 0
    for src in (board, sd):
        for w, p, r in collect_words(query, src):
            if wcnt >= 16: break
            words.append(("词", w, p, r)); wcnt += 1
    # 兜底单字：整串非完整音节，切首音节
    if pid < 0:
        L = 0
        for l in range(2, min(7, len(query)) + 1):
            if query[:l] in syl: L = l
        if L == 0 and query[:1] in ("a", "e", "o", "n"): L = 1
        if L > 0:
            sp = query[:L]
            if sp in syl:
                chars += [("字", c, "", r) for c, r in homophones(py.index(sp))]
    # 排序：hcnt/recent/bg/weak 全同 → 整词优先于单字；词内/字内各按 rank 升序（稳定）
    allc = words + chars
    allc.sort(key=lambda x: (0 if x[0] == "词" else 1, x[3]))
    return allc

for q, target in [("shiyan", "实验"), ("ceshi", "测试"), ("kaixin", "开心"),
                  ("gaoxing", "高兴"), ("kuaile", "快乐")]:
    res = sim(q)
    pos = next((i for i, t in enumerate(res) if t[1] == target), -1)
    print("\n=== query=%s 目标=%s 总候选=%d 目标位次=%d（0基）" % (q, target, len(res), pos))
    for i, (k, w, p, r) in enumerate(res[:16]):
        mark = " <<<" if w == target else ""
        print("  %2d [%s] %-6s py=%-10s rank=%d%s" % (i, k, w, p, r, mark))
