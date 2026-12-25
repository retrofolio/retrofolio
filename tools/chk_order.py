# -*- coding: utf-8 -*-
"""临时：检查 dict.bin 的 CN 记录是否按拼音串升序（二分查找的前提）。"""
import struct, sys

p = sys.argv[1] if len(sys.argv) > 1 else r"F:\esp32\typewriter-s3\tools\dict_out\dict.bin"
b = open(p, "rb").read()
ver = struct.unpack_from("<H", b, 4)[0]
cn, en, jp, hlen, crc = struct.unpack_from("<IIIII", b, 8)
REC = 9
rec = hlen
cp_off = rec + cn * REC
cp_total = sum(b[rec + i * REC + 8] for i in range(cn))
py_base = cp_off + cp_total * 2


def py_of(i):
    pyo = struct.unpack_from("<I", b, rec + i * REC)[0]
    e = b.find(b"\x00", py_base + pyo)
    return b[py_base + pyo:e].decode("utf-8", "replace")


print("cn", cn, "cp_total", cp_total, "py_base", py_base)
print("py 0,1,2:", py_of(0), py_of(1), py_of(2))
print("rec4662 py =", py_of(4662))
prev = None
bad = 0
first_bad = None
for i in range(cn):
    s = py_of(i)
    if prev is not None and s < prev:
        bad += 1
        if first_bad is None:
            first_bad = (i, prev, s)
    prev = s
print("descending breaks", bad, "first", first_bad)