# -*- coding: utf-8 -*-
"""临时：按 v2 bundle 布局解析 dict.bin，查看某个拼音前缀下的词条。"""
import struct, sys

p = sys.argv[1] if len(sys.argv) > 1 else r"F:\esp32\typewriter-s3\tools\dict_out\dict.bin"
pre = sys.argv[2] if len(sys.argv) > 2 else "niha"
b = open(p, "rb").read()
ver = struct.unpack_from("<H", b, 4)[0]
cn, en, jp, hlen, crc = struct.unpack_from("<IIIII", b, 8)
print("size", len(b), "ver", ver, "cn", cn, "en", en, "jp", jp, "hlen", hlen)
REC = 9
rec = hlen
cp_off = rec + cn * REC
cp_total = sum(b[rec + i * REC + 8] for i in range(cn))
py_base = cp_off + cp_total * 2
print("cp_total", cp_total, "py_base", py_base)


def py_of(i):
    pyo = struct.unpack_from("<I", b, rec + i * REC)[0]
    e = b.find(b"\x00", py_base + pyo)
    return b[py_base + pyo:e].decode("utf-8", "replace")


hits = []
for i in range(cn):
    py = py_of(i)
    if py.startswith(pre):
        cpo, rank, ln = struct.unpack_from("<HHB", b, rec + i * REC + 4)
        cps = [struct.unpack_from("<H", b, cp_off + (cpo + k) * 2)[0] for k in range(ln)]
        hits.append((i, py, "".join(chr(c) for c in cps), rank))
print("hits", len(hits))
for h in hits[:20]:
    print(h)
print("sample py 0/5000/16999:", py_of(0), py_of(min(5000, cn - 1)), py_of(cn - 1))