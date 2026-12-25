# -*- coding: utf-8 -*-
"""列出补入的新词（rank > 20000）样例，判断 rime 权重排序方向是否正确。"""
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

rows = []
for line in block("word_rec").splitlines():
    nums = re.findall(r"\d+", line)
    if len(nums) != 4:
        continue
    pyoff, cpoff, rank, ln = (int(x) for x in nums)
    w = "".join(chr(cp[cpoff + k]) for k in range(ln))
    rows.append((rank, w, pool[pyoff:pyoff + 16].split("\x00")[0]))

rows.sort()
new = [r for r in rows if r[0] > 20000]
print("新补词数:", len(new), " rank 区间:", new[0][0], "-", new[-1][0])
print("\n最靠前的 25 个新词（应该都是常用口语词才说明权重方向对）:")
for r in new[:25]:
    print("  rank %-6d %s [%s]" % r)
print("\n最靠后的 10 个新词:")
for r in new[-10:]:
    print("  rank %-6d %s [%s]" % r)

d = {w for _, w, _ in rows}
for t in ["疙瘩", "念叨", "别扭", "唠叨", "馄饨", "夹克", "折腾", "磨蹭", "嘟囔", "合计",
          "凑合", "琢磨", "惦记", "忽悠", "膈应"]:
    print("  %-4s %s" % (t, "有" if t in d else "【缺】"))