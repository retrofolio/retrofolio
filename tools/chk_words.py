# -*- coding: utf-8 -*-
"""查看全量词表里有哪些词、缺哪些词（D589 词库扩容前摸底）。"""
import io
import re
import sys

sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding="utf-8")

PATH = r"F:\esp32\typewriter-s3\backup\dual\headers-full\words.h.full"
src = open(PATH, encoding="utf-8").read()


def block(name):
    m = re.search(name + r"\[[^\]]*\]\s*=\s*\{(.*?)\};", src, re.S)
    return m.group(1) if m else ""


cp = [int(x, 16) for x in re.findall(r"0x[0-9a-fA-F]+", block("word_cp"))]
pool = "".join(m.group(1) if m.group(1) is not None else "\x00"
               for m in re.finditer(r"'(.)'|0x00", block("word_py")))

words = []
for line in block("word_rec").splitlines():
    nums = re.findall(r"\d+", line)
    if len(nums) != 4:
        continue
    pyoff, cpoff, rank, ln = (int(x) for x in nums)
    w = "".join(chr(cp[cpoff + k]) for k in range(ln))
    p = pool[pyoff:pyoff + 16].split("\x00")[0]
    words.append((w, p, rank))

print("全量词条数:", len(words))
d = {w: (p, r) for w, p, r in words}
probe = ["疙瘩", "今天", "你好", "很好", "谢谢你", "今天天气", "想去", "北京",
         "怎么办", "不好意思", "什么", "这个", "知道", "其实", "而已", "折腾",
         "念叨", "别扭", "唠叨", "馄饨", "玻璃", "夹克"]
for t in probe:
    hit = d.get(t)
    print("  %-6s %s" % (t, hit if hit else "【缺】"))