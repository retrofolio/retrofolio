# -*- coding: utf-8 -*-
"""校验 RFD1 词库：按二分查词并打印字段，统计 body 长度分布。"""
import struct
import sys


class D:
    def __init__(self, path, nfields=4):
        self.f = open(path, "rb")
        self.nf = nfields
        head = self.f.read(32)
        assert head[:4] == b"RFD1", "magic 不对"
        _v, self.count, krec, self.key_off, self.data_off = struct.unpack("<5I", head[4:24])
        self.krec = krec or 24

    def find(self, q):
        lo, hi = 0, self.count - 1
        qb = q.encode()
        while lo <= hi:
            mid = (lo + hi) // 2
            self.f.seek(self.key_off + mid * self.krec)
            key = self.f.read(20).split(b"\x00")[0]
            if key < qb:
                lo = mid + 1
            elif key > qb:
                hi = mid - 1
            else:
                return self._at(mid)
        return None

    def _at(self, i, nfields=4):
        self.f.seek(self.key_off + i * self.krec)
        rec = self.f.read(self.krec)
        off = struct.unpack("<I", rec[20:24])[0]
        self.f.seek(off)
        fields = []
        for _ in range(nfields):
            buf = bytearray()
            while True:
                ch = self.f.read(1)
                if not ch or ch == b"\x00":
                    break
                buf += ch
            fields.append(bytes(buf).decode("utf-8", "replace"))
        return fields


def stat(path, n=20000):
    d = D(path)
    tot = 0
    step = max(1, d.count // n)
    k = 0
    for i in range(0, d.count, step):
        e = d._at(i)
        if e:
            tot += len(e[2].encode("utf-8"))
            k += 1
    print("%s  count=%d  平均 body %.0f 字节" % (path, d.count, tot / max(k, 1)))


if __name__ == "__main__":
    nf = 4
    args = sys.argv[1:]
    if args and args[0] == "--cn":
        nf, args = 3, args[1:]
    if len(args) > 1:
        d = D(args[0], nf)
        for q in args[1:]:
            e = d.find(q)
            print("=== %s ===" % q)
            if not e:
                print("  (无)")
                continue
            for i, part in enumerate(e):
                print("  [%d] %s" % (i, part.replace("\n", "\n      ")))
    else:
        d = D(args[0], nf)
        print("%s  count=%d" % (args[0], d.count))