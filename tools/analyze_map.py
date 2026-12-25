# -*- coding: utf-8 -*-
"""解析链接 map：按符号/目标文件统计 Flash rodata+text、IRAM、DRAM 占用，找大头。"""
import re, io, sys, os
sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding="utf-8")

MAP = r"F:\esp32\typewriter-s3\build\typewriter-s3.map"

# 形如： .rodata.font_cjk16x24 0x3c... 0x3214 main/.../render.c.obj
line_re = re.compile(
    r"^\s*(\.\S+)\s+0x[0-9a-f]+\s+0x([0-9a-f]+)\s+(.+)$")
# 符号名紧跟在段下一行（ESP map 常把符号名列在段行下方）
cur_sym = None
sym_re = re.compile(r"^\s+(\S+)$")

rows = []
with open(MAP, encoding="utf-8", errors="replace") as f:
    prev = ""
    for ln in f:
        m = line_re.match(ln)
        if m:
            sect, size, obj = m.group(1), int(m.group(2), 16), m.group(3).strip()
            rows.append((sect, size, obj, prev.strip()))
        else:
            sm = sym_re.match(ln)
            if sm and not ln.strip().startswith("0x"):
                prev = sm.group(1)

def bucket(sect):
    if sect.startswith(".debug"): return "debug"
    if "iram" in sect: return "IRAM"
    if sect.startswith(".flash.rodata") or sect.startswith(".rodata"): return "rodata"
    if sect.startswith(".flash.text") or sect.startswith(".text"): return "FlashText"
    if sect.startswith(".bss"): return "bss"
    if sect.startswith(".data"): return "data"
    return "other"

from collections import defaultdict
by_obj = defaultdict(lambda: defaultdict(int))
by_sym = []
for sect, size, obj, sym in rows:
    o = os.path.basename(obj) if obj else "?"
    by_obj[o][bucket(sect)] += size
    by_sym.append((size, bucket(sect), sect, sym, o))

print("=== 按目标文件 Top 25（进镜像段，剔除 debug）===")
order = sorted(by_obj.items(),
               key=lambda kv: -sum(v for k, v in kv[1].items() if k != "debug"))
for o, b in order[:25]:
    tot = sum(v for k, v in b.items() if k != "debug")
    print(f"{tot:9d}  rod={b['rodata']:8d} ftext={b['FlashText']:8d} iram={b['IRAM']:7d} bss={b['bss']:7d} data={b['data']:6d}  {o}")

print("\n=== 单符号 Top 30（进镜像段）===")
live = [r for r in by_sym if r[1] not in ("debug", "other")]
live.sort(reverse=True)
for size, b, sect, sym, o in live[:30]:
    print(f"{size:9d}  {b:10s} {sym[:46]:46s} {o}")
