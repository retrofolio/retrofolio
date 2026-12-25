# -*- coding: utf-8 -*-
"""zpix.bdf -> FNTF 24 档 bundle（族 0），2x 最近邻放大，不重采样。"""
import io, re, os, struct, zlib

BDF = os.path.expandvars(r"%USERPROFILE%\字体库\zpix.bdf")
MAIN = r"F:\esp32\typewriter-s3\main"
OUT  = r"F:\esp32\typewriter-s3\tools\fonts_out\f0p24_zpix.bin"

lines = io.open(BDF, encoding="latin-1").read().split("\n")
chars = {}
i = 0; n = len(lines); cur = None
while i < n:
    L = lines[i].strip()
    if L.startswith("ENCODING "):
        cur = int(L.split()[1])
    elif L.startswith("BBX ") and cur is not None:
        w, h, xo, yo = [int(t) for t in L.split()[1:5]]
        j = i + 2
        rows = []
        while j < n and not lines[j].strip().startswith("ENDCHAR"):
            if lines[j].strip(): rows.append(lines[j].strip())
            j += 1
        chars[cur] = (w, h, xo, yo, rows)
        cur = None
        i = j
    i += 1

def bits(cp):
    """返回 w x h 布尔矩阵（bit=墨）。"""
    w, h, xo, yo, rows = chars[cp]
    m = [[False]*w for _ in range(h)]
    for r, hr in enumerate(rows[:h]):
        vals = [int(hr[k:k+2], 16) for k in range(0, len(hr)-1, 2)]
        for c in range(min(w, len(vals)*8)):
            if (vals[c//8] >> (7 - c % 8)) & 1:
                m[r][c] = True
    return w, h, m

def put(canvas, cw, ch, cp, scale=2):
    w, h, xo, yo, _ = chars[cp]
    if w <= 0 or h <= 0:
        return False
    bw, bh, m = bits(cp)
    W2, H2 = bw*scale, bh*scale
    if H2 > ch:
        return False
    x = (cw - W2)//2
    y = ch - 2 - H2          # 底对齐留 2px
    if y < 0:
        y = 0
    for r in range(bh):
        for c in range(bw):
            if not m[r][c]:
                continue
            for dy in range(scale):
                for dx in range(scale):
                    yy, xx = y + r*scale + dy, x + c*scale + dx
                    if 0 <= yy < ch and 0 <= xx < cw:
                        canvas[yy][xx] = True
    return True

def put_ascii(canvas, cw, ch, cp, scale=2, base=21):
    w, h, xo, yo, _ = chars[cp]
    if w <= 0 or h <= 0:
        return False
    bw, bh, m = bits(cp)
    W2, H2 = bw*scale, bh*scale
    x = (cw - W2)//2
    y = base + yo*scale - H2 + 1
    for r in range(bh):
        for c in range(bw):
            if not m[r][c]:
                continue
            for dy in range(scale):
                for dx in range(scale):
                    yy, xx = y + r*scale + dy, x + c*scale + dx
                    if 0 <= yy < ch and 0 <= xx < cw:
                        canvas[yy][xx] = True
    return True

def pack(canvas, cw, ch):
    bpc = (cw + 7)//8
    out = bytearray()
    for r in range(ch):
        row = [0]*bpc
        for c in range(cw):
            if canvas[r][c]:
                row[c//8] |= 1 << (7 - c % 8)
        out += bytes(row)
    return bytes(out)

src = io.open(os.path.join(MAIN, "font_cjk16x24.h"), encoding="utf-8").read()
m = re.search(r"cjk16_cp\[CJK16_COUNT\]\s*=\s*\{(.*?)\};", src, re.S)
cps = [int(x, 16) for x in re.findall(r"0x[0-9a-fA-F]+", m.group(1))]

CW = CH = 24
AW, AH = 12, 24
entries = []
miss = []
for cp in cps:
    if cp not in chars:
        miss.append(cp); continue
    cv = [[False]*CW for _ in range(CH)]
    if put(cv, CW, CH, cp):
        entries.append((cp, pack(cv, CW, CH)))
    else:
        miss.append(cp)

aglyphs = []
for cp in range(0x20, 0x7F):
    cv = [[False]*AW for _ in range(AH)]
    if cp in chars:
        put_ascii(cv, AW, AH, cp)
    aglyphs.append(pack(cv, AW, AH))

body = bytearray()
for cp, _ in entries:
    body += struct.pack("<H", cp)
for _, g in entries:
    body += g
for g in aglyphs:
    body += g
crc = zlib.crc32(bytes(body)) & 0xFFFFFFFF
head = struct.pack("<4sHBBBBBBII", b"FNTF", 1, 0, 24, CW, CH, AW, AH, len(entries), len(aglyphs))
head += struct.pack("<I", crc)
io.open(OUT, "wb").write(head + bytes(body))
print("cjk %d/%d miss %d  ascii %d  %.1f KB" % (len(entries), len(cps), len(miss), len(aglyphs), (len(head)+len(body))/1024))
print("miss:", [hex(c) for c in miss])
