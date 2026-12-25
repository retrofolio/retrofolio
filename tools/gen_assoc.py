# -*- coding: utf-8 -*-
"""
B6 二元联想原型（沙箱 PC，固件运行期不依赖）。

字级联想：上文末字 A -> 高频后继字 B。复用静态词库词内字对统计
（与 gen_bigram 同源），每首字后继按条件概率降序取 top-K，作为零输入联想候选。

词级联想（上文词 -> 后继词）需跨词共现语料，当前词库只有词内搭配，本轮不做。

用法（沙箱 python 3.13）：
  python tools/gen_assoc.py            # dry-run 规模统计 + 抽样
"""
import re, os, sys, io, collections

sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding="utf-8")
ROOT = r"F:\esp32\typewriter-s3\main"
WORDS = os.path.join(ROOT, "words.h")
TOP_K = 8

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
    out = []
    for _, cpoff, rank, ln in recs:
        out.append(([cp[cpoff + k] for k in range(ln)], rank))
    return out

def main():
    words = parse_words()
    pair = collections.Counter()
    ca = collections.Counter()
    for seq, rank in words:
        w = 1.0 / (1.0 + rank / 1000.0)
        for i in range(len(seq) - 1):
            a, b = seq[i], seq[i + 1]
            pair[(a, b)] += w
            ca[a] += w

    by_a = collections.defaultdict(list)
    for (a, b), w in pair.items():
        by_a[a].append((b, w / ca[a]))

    assoc = {}
    for a, lst in by_a.items():
        lst.sort(key=lambda x: -x[1])
        assoc[a] = lst[:TOP_K]

    print(f"static words: {len(words)}；有后继的首字: {len(assoc)}；字对: {len(pair)}")
    vals = sorted(len(v) for v in assoc.values())
    print(f"后继/首字: min={vals[0]} median={vals[len(vals)//2]} max={vals[-1]}")

    # 抽样常用上文，看 top 后继搭配
    samples = "我你是不国生好上人大小来去说看想会能有天年时".replace("", "")
    print("\n=== 字级联想抽样（上文 -> top 后继，括号内概率） ===")
    for ch in samples:
        a = ord(ch)
        if a not in assoc:
            print(f"  {ch}: (无后继)")
            continue
        tops = " ".join(f"{chr(b)}({p:.2f})" for b, p in assoc[a])
        print(f"  {ch}: {tops}")

if __name__ == "__main__":
    main()
