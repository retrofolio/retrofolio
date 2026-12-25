# -*- coding: utf-8 -*-
"""按固件 dict_sd.c validate 同样算法复算 bundle 段偏移，定位越界点。"""
import struct, sys, os

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
P = os.path.join(ROOT, "tools", "dict_out", "dict.bin")
data = open(P, "rb").read()
HEADER_LEN = 24
REC_LEN = 9

magic, version, flags, cn_n, en_n, resv, crc = struct.unpack("<4sHHIII I".replace(" ", ""), data[:HEADER_LEN])
print("size=%d magic=%s version=%d cn=%d en=%d" % (len(data), magic, version, cn_n, en_n))

rec = HEADER_LEN
cp_total = 0
recs = []
for i in range(cn_n):
    py_off, cp_off, rank, ln = struct.unpack_from("<IHHB", data, rec + i * REC_LEN)
    cp_total += ln
    recs.append((py_off, cp_off, rank, ln))

cp_off_sec = HEADER_LEN + cn_n * REC_LEN
py_off = cp_off_sec + cp_total * 2
print("cp_total=%d  cp_off_sec=%d  py_off=%d" % (cp_total, cp_off_sec, py_off))

# 遍历 py 段，找第一个没有 NUL 结尾 / 越过边界的串
py = data[py_off:]
py_total = 0
bad = None
for i in range(cn_n):
    end = py.find(b"\x00", py_total)
    if end < 0:
        bad = (i, py_total, "no NUL")
        break
    s = py[py_total:end]
    if len(s) != recs[i][0] and i < 3:
        print("  rec[%d] py_off=%d 实际串长=%d (%r)" % (i, recs[i][0], len(s), s))
    py_total = end + 1

en_off = py_off + py_total
tier_off = len(data) - en_n
print("py_total=%d  en_off=%d  tier_off=%d  file_end=%d" % (py_total, en_off, tier_off, len(data)))
if bad:
    print("BAD py:", bad)

# cp 段边界检查：cp_total*2 字节是否落在 py_off 前
print("cp segment end = %d, py_off=%d, ok=%s" % (cp_off_sec + cp_total * 2, py_off, cp_off_sec + cp_total * 2 == py_off))
# en 段边界
en_total = tier_off - en_off
print("en segment bytes=%d (NUL-terminated strings), tier bytes=%d" % (en_total, len(data) - tier_off))
# 抽查 en 串 NUL 结尾
en = data[en_off:tier_off]
ecnt = 0
pos = 0
while pos < len(en):
    e = en.find(b"\x00", pos)
    if e < 0:
        print("BAD en: no NUL at", pos)
        break
    ecnt += 1
    pos = e + 1
print("en strings parsed=%d (expect %d)" % (ecnt, en_n))
