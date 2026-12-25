#!/usr/bin/env python3
"""44x44 游戏手柄图标（2px 线框）+ 4x 放大 PNG 预览。"""
import zlib, struct
import os

W = H = 44

def clamp(v, a, b):
    return a if v < a else (b if v > b else v)

def in_rrect(x, y, x0, y0, x1, y1, r):
    if x < x0 or x > x1 or y < y0 or y > y1:
        return False
    cx = clamp(x, x0 + r, x1 - r)
    cy = clamp(y, y0 + r, y1 - r)
    dx, dy = x - cx, y - cy
    return dx * dx + dy * dy <= r * r

BX0, BY0, BX1, BY1, R = 3.5, 7.5, 40.5, 37.5, 9.0
NX0, NY0, NX1, NY1, NR = 13.5, 30.0, 30.5, 70.0, 5.0

def inside(x, y):
    if not in_rrect(x, y, BX0, BY0, BX1, BY1, R):
        return False
    if in_rrect(x, y, NX0, NY0, NX1, NY1, NR):
        return False
    return True

mask = [[1 if inside(x, y) else 0 for x in range(W)] for y in range(H)]

def erode(m):
    out = [[0] * W for _ in range(H)]
    for y in range(H):
        for x in range(W):
            if not m[y][x]:
                continue
            ok = True
            for dy in (-1, 0, 1):
                for dx in (-1, 0, 1):
                    yy, xx = y + dy, x + dx
                    if yy < 0 or xx < 0 or yy >= H or xx >= W or not m[yy][xx]:
                        ok = False
                        break
                if not ok:
                    break
            if ok:
                out[y][x] = 1
    return out

e1 = erode(mask)
e2 = erode(e1)
img = [[1 if (mask[y][x] and not e2[y][x]) else 0 for x in range(W)] for y in range(H)]

cx, cy = 14, 19
for i in range(-5, 6):
    for t in (0, 1):
        img[cy + i][cx + t] = 1
        img[cy + t][cx + i] = 1

def dot(px, py):
    for y in range(py - 2, py + 3):
        for x in range(px - 2, px + 3):
            if (x - px) ** 2 + (y - py) ** 2 <= 2.3:
                img[y][x] = 1

dot(31, 16)
dot(26, 22)

# 4x 放大 PNG（黑墨背景白）
S = 4
PW, PH = W * S, H * S
raw = bytearray()
for y in range(PH):
    raw.append(0)
    for x in range(PW):
        raw.append(0 if img[y // S][x // S] else 255)

def chunk(t, d):
    return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)

png = b"\x89PNG\r\n\x1a\n"
png += chunk(b"IHDR", struct.pack(">IIBBBBB", PW, PH, 8, 0, 0, 0, 0))
png += chunk(b"IDAT", zlib.compress(bytes(raw), 9))
png += chunk(b"IEND", b"")
open(os.path.expandvars(r"%LOCALAPPDATA%\Temp\pad_preview.png"), "wb").write(png)

rows = []
for y in range(H):
    bs = []
    for b in range(6):
        v = 0
        for i in range(8):
            idx = b * 8 + i
            if idx < W and img[y][idx]:
                v |= 1 << (7 - i)
        bs.append(v)
    rows.append("    " + ", ".join("0x%02x" % v for v in bs) + ",")
txt = "static const uint8_t app_icon_game[HOME_ICON_H * 6] = {\n" + "\n".join(rows) + "\n};\n"
open(os.path.expandvars(r"%LOCALAPPDATA%\Temp\game_icon4.txt"), "w", encoding="utf-8", newline="\n").write(txt)
print("ok", PW, PH)