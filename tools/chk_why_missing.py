# -*- coding: utf-8 -*-
"""查 rime 源里某些词为什么没进词库（D589 扩词后仍有缺词）。"""
import io
import os
import re
import sys

sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding="utf-8")

ROOT = r"F:\esp32\typewriter-s3"
FONT = os.path.join(ROOT, "main", "font_cjk16x24.h")
RIME = os.path.join(ROOT, "tools", "thirdparty", "parsed", "zh_rimeice.txt")


def block(src, name):
    m = re.search(name + r"\[[^\]]*\]\s*=\s*\{(.*?)\};", src, re.S)
    return m.group(1) if m else ""


src = open(FONT, encoding="utf-8").read()
cp = [int(x, 16) for x in re.findall(r"0x[0-9a-fA-F]+", block(src, "cjk16_cp"))]
rank = [int(x) for x in re.findall(r"\d+", block(src, "cjk16_rank"))]
cp_rank = {c: rank[i] for i, c in enumerate(cp)}

print("字库字数:", len(cp))
for ch in "磨蹭嘟囔惦记膈应疙瘩":
    print("  %s rank=%s" % (ch, cp_rank.get(ord(ch), "【字库无】")))

# rime 解析源里查词
want = {"磨蹭", "嘟囔", "惦记", "膈应", "疙瘩", "嘟囔着"}
hit = {}
line_no = 0
for line in open(RIME, encoding="utf-8"):
    line_no += 1
    parts = line.rstrip("\n").split("\t")
    if len(parts) < 2:
        continue
    w = parts[0]
    if w in want:
        hit.setdefault(w, []).append((line_no, parts[:4]))
print("\nrime 源命中:")
for w in want:
    print("  %-4s %s" % (w, hit.get(w, "【源里没有】")))