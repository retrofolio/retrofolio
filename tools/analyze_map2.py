# -*- coding: utf-8 -*-
"""抓 map 中所有带地址+大小+obj 的段行，按大小排序，定位真实大 rodata/text。"""
import re, io, sys, os
sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding="utf-8")
MP = r"F:\esp32\typewriter-s3\build\typewriter-s3.map"

# 段名(可选) 地址 大小 obj
seg_re = re.compile(r"^\s*(\.\S+)?\s+0x[0-9a-f]+\s+0x([0-9a-f]+)\s+(\S+\.obj|\S+\.o|\S+\.S\.obj)\s*$")
rows = []
cur_sect = ""
for ln in open(MP, encoding="utf-8", errors="replace"):
    s = ln.rstrip()
    m = seg_re.match(s)
    if m:
        sect, size, obj = m.group(1) or cur_sect, int(m.group(2), 16), os.path.basename(m.group(3))
        if sect and not sect.startswith(".debug"):
            rows.append((size, sect, obj))
    elif s.strip().startswith("."):
        cur_sect = s.strip().split()[0]

rows.sort(reverse=True)
print("=== Top 35 真实段（进镜像，按大小）===")
for size, sect, obj in rows[:35]:
    print(f"{size:9d}  {sect:24s} {obj}")

# 按 obj 汇总 rodata
from collections import defaultdict
rod = defaultdict(int)
for size, sect, obj in rows:
    if "rodata" in sect:
        rod[obj] += size
print("\n=== rodata 按 obj Top 15 ===")
for obj, v in sorted(rod.items(), key=lambda kv: -kv[1])[:15]:
    print(f"{v:9d}  {obj}")
