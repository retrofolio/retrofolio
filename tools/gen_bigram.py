# -*- coding: utf-8 -*-
"""
B4 bigram 模型：离线生成上下文搭配邻接表（固件 rodata）。

- 解析静态词库 words.h，抽词内相邻字对 (前字 A, 后字 B)；
- 权重由词 rank 派生（rank 小=常用，词内搭配权重高）；条件概率 P(B|A)；
- 每首字只保留 TOP_K 个后继；按概率分档：强 STRONG_P、弱 WEAK_P，其余不收录；
- 输出 main/bigram.h：首字 cp 升序邻接表 + 平行后继数组，查表二分首字、段内线性匹配。

数据源当前仅词内字对（弱 bigram）；跨词/词间搭配需真实语料，后续有语料再并入。

用法（沙箱 python 3.13）：
  python tools/gen_bigram.py            # dry-run 统计 + 抽样，不落盘
  python tools/gen_bigram.py --write     # 生成 main/bigram.h
"""
import re, os, sys, io, collections, argparse

sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding="utf-8")

ROOT = r"F:\esp32\typewriter-s3\main"
WORDS = os.path.join(ROOT, "words.h")
BIGRAM_H = os.path.join(ROOT, "bigram.h")

TOP_K     = 5      # 每首字保留后继数上限
STRONG_P  = 0.08   # >= 强搭配档
WEAK_P    = 0.03   # >= 弱搭配档，< 强档；低于此不收录

def block(src, name):
    m = re.search(name + r"\[[^\]]*\]\s*=\s*\{(.*?)\};", src, re.S)
    return m.group(1) if m else ""

def parse_words():
    src = open(WORDS, encoding="utf-8").read()
    cp = [int(x, 16) for x in re.findall(r"0x[0-9a-fA-F]+", block(src, "word_cp"))]
    recs = []
    for line in block(src, "word_rec").splitlines():
        nums = re.findall(r"\d+", line)
        if len(nums) == 4:
            recs.append(tuple(int(x) for x in nums))
    words = []
    for pyoff, cpoff, rank, ln in recs:
        seq = [cp[cpoff + k] for k in range(ln)]
        words.append((seq, rank))
    return words

def build():
    words = parse_words()
    pair = collections.Counter()   # (a,b) -> 权重和
    ca = collections.Counter()     # a -> 后继总权重
    chars = set()
    for seq, rank in words:
        w = 1.0 / (1.0 + rank / 1000.0)
        for i in range(len(seq) - 1):
            a, b = seq[i], seq[i + 1]
            pair[(a, b)] += w
            ca[a] += w
            chars.add(a); chars.add(b)

    by_a = collections.defaultdict(list)
    for (a, b), w in pair.items():
        by_a[a].append((b, w))

    heads = []   # (a, [(b, tier)])，tier 0=强 1=弱
    for a, lst in by_a.items():
        lst.sort(key=lambda x: -x[1])
        succ = []
        for b, w in lst[:TOP_K]:
            p = w / ca[a] if ca[a] else 0.0
            if p < WEAK_P: continue
            tier = 0 if p >= STRONG_P else 1
            succ.append((b, tier))
        if succ:
            heads.append((a, succ))
    heads.sort(key=lambda x: x[0])
    return words, pair, ca, chars, heads

def write_header(heads):
    head_n = len(heads)
    succ_cp, succ_tier, offs = [], [], []
    pos = 0
    for a, succ in heads:
        offs.append(pos)
        for b, tier in succ:
            succ_cp.append(b); succ_tier.append(tier)
        pos += len(succ)
    succ_n = len(succ_cp)

    L = []
    L.append("#pragma once")
    L.append("#include <stdint.h>")
    L.append("")
    L.append(f"/* bigram 上下文搭配邻接表，{head_n} 首字 / {succ_n} 后继对，由 tools/gen_bigram.py 生成。")
    L.append("   首字 bigram_head_cp 升序；bigram_head_off[i] 为该首字后继在 succ 数组起始下标。")
    L.append("   后继 tier：0=强搭配(P>=%.2f)，1=弱搭配(P>=%.2f)；查表无命中返回 2(无搭配)。 */" % (STRONG_P, WEAK_P))
    L.append(f"#define BIGRAM_HEAD_N {head_n}")
    L.append(f"#define BIGRAM_SUCC_N {succ_n}")
    L.append("")
    L.append("static const uint16_t bigram_head_cp[BIGRAM_HEAD_N] = {")
    for i in range(0, head_n, 12):
        L.append("    " + ", ".join("0x%04X" % a for a, _ in heads[i:i+12]) + ",")
    L.append("};"); L.append("")
    L.append("static const uint16_t bigram_head_off[BIGRAM_HEAD_N] = {")
    for i in range(0, head_n, 16):
        L.append("    " + ", ".join(str(offs[i+j]) for j in range(min(16, head_n-i))) + ",")
    L.append("};"); L.append("")
    L.append("static const uint16_t bigram_succ_cp[BIGRAM_SUCC_N] = {")
    for i in range(0, succ_n, 12):
        L.append("    " + ", ".join("0x%04X" % b for b in succ_cp[i:i+12]) + ",")
    L.append("};"); L.append("")
    L.append("static const uint8_t bigram_succ_tier[BIGRAM_SUCC_N] = {")
    for i in range(0, succ_n, 16):
        L.append("    " + ", ".join(str(t) for t in succ_tier[i:i+16]) + ",")
    L.append("};"); L.append("")
    L.append("""/* 查 prev->cur 搭配档：0 强 / 1 弱 / 2 无。首字二分，段内线性（段长 <= TOP_K）。 */
static inline int bigram_tier(uint16_t prev, uint16_t cur)
{
    int lo = 0, hi = BIGRAM_HEAD_N;
    while (lo < hi) {
        int m = (lo + hi) >> 1;
        if (bigram_head_cp[m] < prev) lo = m + 1; else hi = m;
    }
    if (lo >= BIGRAM_HEAD_N || bigram_head_cp[lo] != prev) return 2;
    int end = (lo + 1 < BIGRAM_HEAD_N) ? bigram_head_off[lo + 1] : BIGRAM_SUCC_N;
    for (int i = bigram_head_off[lo]; i < end; i++) {
        if (bigram_succ_cp[i] == cur) return bigram_succ_tier[i];
    }
    return 2;
}""")
    L.append("")
    io.open(BIGRAM_H, "w", encoding="utf-8", newline="\n").write("\n".join(L))
    print(f"已写回 {BIGRAM_H}：{head_n} 首字，{succ_n} 后继对，后继表 {succ_n*3}B + 头表 {head_n*4}B")

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--write", action="store_true")
    args = ap.parse_args()

    words, pair, ca, chars, heads = build()
    print(f"static words: {len(words)}")
    print(f"chars involved: {len(chars)}")
    print(f"distinct pairs: {len(pair)}")
    succ_total = sum(len(s) for _, s in heads)
    print(f"收录首字 {len(heads)}，后继对 {succ_total}（top-{TOP_K}/首字，弱档以下丢弃）")

    vals = sorted(len(s) for _, s in heads)
    def pct(q): return vals[int(len(vals) * q)]
    print(f"successors/head: min={vals[0]} median={pct(0.5)} p90={pct(0.9)} max={vals[-1]}")

    # 条件概率（重排模拟用）
    def prob(a, b):
        return pair.get((a, b), 0.0) / ca[a] if ca[a] else 0.0

    def show_scene(prev, cands):
        before = sorted(cands, key=lambda x: x[1])
        def new_key(c):
            p = prob(ord(prev), ord(c[0]))
            tier = 0 if p >= STRONG_P else (1 if p >= WEAK_P else 2)
            return (tier, c[1])
        after = sorted(cands, key=new_key)
        print(f"\n上文 '{prev}'")
        print(f"  原序(rank):  " + " ".join(c[0] for c in before))
        print(f"  bigram 后:   " + " ".join(c[0] for c in after))

    scenes = [
        ("国", [("家", 300), ("民", 120), ("际", 500), ("内", 200), ("人", 80), ("外", 260), ("务", 150)]),
        ("生", [("产", 210), ("活", 180), ("物", 400), ("命", 240), ("长", 90), ("日", 130)]),
        ("好", [("像", 320), ("处", 280), ("吃", 160), ("生", 100), ("意", 350), ("人", 80)]),
        ("上", [("海", 200), ("去", 120), ("述", 430), ("面", 190), ("来", 90), ("升", 380)]),
    ]
    print("\n=== 重排模拟 ===")
    for prev, cands in scenes:
        show_scene(prev, cands)

    if args.write:
        write_header(heads)
    else:
        print("\ndry-run，未写盘。加 --write 生成 bigram.h。")

if __name__ == "__main__":
    main()
