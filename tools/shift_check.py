import random, sys

SCR_W, SCR_H = 792, 272
rb = (SCR_W + 7) // 8  # 99

def ref_shift(row, dx):
    # row: bytes, MSB-first, bit=1 白
    out = bytearray(rb)
    for x in range(SCR_W):
        sx = x - dx
        if 0 <= sx < SCR_W:
            if (row[sx >> 3] >> (7 - (sx & 7))) & 1:
                out[x >> 3] |= (0x80 >> (x & 7))
        else:
            out[x >> 3] |= (0x80 >> (x & 7))   # 越界补白
    return out

def impl_shift(row, dx, fill=0xFF):
    # 严格复刻 C 语义：k = dx/8 向零截断，sh = dx%8 同号
    k = int(dx / 8)
    sh = dx - 8 * k
    if sh < 0:
        sh += 8
        k -= 1
    tmp = bytearray(rb)
    for i in range(rb):
        a = i - k
        b = a - 1
        cur = row[a] if 0 <= a < rb else fill
        prev = row[b] if 0 <= b < rb else fill
        tmp[i] = ((cur >> sh) | ((prev << (8 - sh)) if sh else 0)) & 0xFF
    return tmp

random.seed(7)
bad = 0
for dx in range(-16, 17):
    for _ in range(120):
        row = bytes(random.getrandbits(8) for _ in range(rb))
        if impl_shift(row, dx) != ref_shift(row, dx):
            bad += 1
            print("MISMATCH dx=%d" % dx)
            break
print("cases=%d mismatches=%d" % (33 * 120, bad))

# 也验一下"补 0"的老行为差异有多大：dx=-3 时白色行应全白
row = b"\xff" * rb
print("dx=-3 all-white -> out is all-white:", impl_shift(row, -3) == b"\xff" * rb)
print("dx=-3 fill=0 -> black cols:", impl_shift(row, -3, fill=0x00) != b"\xff" * rb)