# -*- coding: utf-8 -*-
import os, re, struct
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FULL = os.path.join(ROOT, "backup", "dual", "headers-full")
WORDS = os.path.join(FULL, "words.h.full")

src = open(WORDS, encoding="utf-8").read()

def block(src, name):
    m = re.search(name + r"\[[^\]]*\]\s*=\s*\{(.*?)\};", src, re.S)
    return m.group(1) if m else ""

cp = [int(x, 16) for x in re.findall(r"0x[0-9a-fA-F]+", block(src, "word_cp"))]
print("cp total parsed:", len(cp))

py_raw = block(src, "word_py")
py_chars = []
for m in re.finditer(r"'([^'])'|0x00", py_raw):
    if m.group(1) is not None:
        py_chars.append(m.group(1))
    else:
        py_chars.append("\x00")
py = "".join(py_chars)
print("py raw chars:", len(py))

recs = []
for m in re.finditer(r"\{\s*(\d+),\s*(\d+),\s*(\d+),\s*(\d+)\s*\}", block(src, "word_rec")):
    py_off, cp_off, rank, ln = map(int, m.groups())
    end = py.find("\x00", py_off)
    pys = py[py_off:end] if end > 0 else py[py_off:]
    cps = cp[cp_off:cp_off + ln]
    recs.append({"py": pys, "cp": cps, "rank": rank, "len": ln})

print("recs:", len(recs))
for r in recs[:5]:
    print("  rank=%d len=%d cplen=%d py=%r cps=%r" % (r["rank"], r["len"], len(r["cp"]), r["py"], [hex(c) for c in r["cp"]]))

# 按 rank 拆（与 gen 一致），扩容层按 py 重排
cn_sorted = sorted(recs, key=lambda w: w["rank"])
cn_ext = cn_sorted[3000:]
cn_ext.sort(key=lambda w: w["py"])
print("cn_ext:", len(cn_ext))
cp_off = py_off = 0
for w in cn_ext[:5]:
    b = struct.pack("<IHHB", py_off, cp_off, w["rank"], w["len"])
    print("  pack py_off=%d cp_off=%d rank=%d len=%d bytes=%s py=%r" % (py_off, cp_off, w["rank"], w["len"], b.hex(), w["py"]))
    cp_off += len(w["cp"])
    py_off += len(w["py"]) + 1
