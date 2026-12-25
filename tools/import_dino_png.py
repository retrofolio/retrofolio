#!/usr/bin/env python3
"""把用户在「恐龙素材包」里手调过的 25x26 PNG 导回 main/dino_sprites.h。

素材包里的 12_dino_{idle,walk_a,walk_b}_25x26.png 是 8bit 灰度图
（黑=点亮），x10 放大版与之像素级一致，这里只读 1:1 那份。

用法: python tools/import_dino_png.py [素材目录]
"""
import os
import struct
import sys
import zlib

DEFAULT_DIR = r"F:/墨水屏项目/恐龙素材包"
W, H = 25, 26
BPR = 4
TH = 128
TARGET = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "main", "dino_sprites.h")
NAMES = [("DINO_IDLE", "dino_idle_data", "12_dino_idle_25x26.png"),
         ("DINO_WALK_A", "dino_walk_a_data", "12_dino_walk_a_25x26.png"),
         ("DINO_WALK_B", "dino_walk_b_data", "12_dino_walk_b_25x26.png")]


def read_gray(path):
    data = open(path, "rb").read()
    pos, idat = 8, b""
    w = h = bd = ct = None
    while pos < len(data):
        ln = struct.unpack(">I", data[pos:pos + 4])[0]
        typ = data[pos + 4:pos + 8]
        body = data[pos + 8:pos + 8 + ln]
        pos += 12 + ln
        if typ == b"IHDR":
            w, h, bd, ct = struct.unpack(">IIBB", body[:10])
        elif typ == b"IDAT":
            idat += body
        elif typ == b"IEND":
            break
    if bd != 8 or ct not in (0, 2, 4, 6):
        raise ValueError("%s: 需要 8bit 灰度/RGB/RGBA，实际 bd=%s ct=%s" % (path, bd, ct))
    nch = {0: 1, 2: 3, 4: 2, 6: 4}[ct]
    raw = zlib.decompress(idat)
    bpr = w * nch
    prev = bytearray(bpr)
    p = 0
    out = []
    for y in range(h):
        f = raw[p]; p += 1
        line = bytearray(raw[p:p + bpr]); p += bpr
        if f == 1:
            for i in range(nch, bpr):
                line[i] = (line[i] + line[i - nch]) & 255
        elif f == 2:
            for i in range(bpr):
                line[i] = (line[i] + prev[i]) & 255
        elif f == 3:
            for i in range(bpr):
                a = line[i - nch] if i >= nch else 0
                line[i] = (line[i] + ((a + prev[i]) >> 1)) & 255
        elif f == 4:
            for i in range(bpr):
                a = line[i - nch] if i >= nch else 0
                b = prev[i]
                c = prev[i - nch] if i >= nch else 0
                pp = a + b - c
                pa, pb, pc = abs(pp - a), abs(pp - b), abs(pp - c)
                pr = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
                line[i] = (line[i] + pr) & 255
        prev = line
        row = []
        for x in range(w):
            i = x * nch
            if nch == 1:
                row.append(line[i])
            elif nch == 2:
                v, a = line[i], line[i + 1]
                row.append((v * a + 255 * (255 - a)) // 255)
            else:
                row.append((299 * line[i] + 587 * line[i + 1] + 114 * line[i + 2]) // 1000)
        out.append(row)
    return w, h, out


def to_bits(path):
    w, h, g = read_gray(path)
    if (w, h) != (W, H):
        raise ValueError("%s: 期望 %dx%d，实际 %dx%d" % (path, W, H, w, h))
    bits = bytearray(BPR * H)
    for y in range(H):
        for x in range(W):
            if g[y][x] < TH:
                bits[y * BPR + (x >> 3)] |= 0x80 >> (x & 7)
    return bits


def emit(arr, bits):
    out = ["static const uint8_t %s[26][4] = {" % arr]
    for y in range(H):
        out.append("    { " + ", ".join("0x%02x" % bits[y * BPR + i] for i in range(BPR)) + " },")
    out.append("};")
    return "\n".join(out)


def main():
    d = sys.argv[1] if len(sys.argv) > 1 else DEFAULT_DIR
    parts = ["""#pragma once
#include <stdint.h>

/* OLED 漫步恐龙点阵。位=1 为点亮像素；每行 ceil(w/8) 字节，bit7=最左。
   dino_idle 站立/空中复用；dino_walk_a/b 两腿交替迈步帧。
   本文件由 tools/import_dino_png.py 从「F:\\墨水屏项目\\恐龙素材包」里
   手调过的 12_dino_*_25x26.png 生成，改图比改这里方便。 */
"""]
    for key, arr, fn in NAMES:
        bits = to_bits(os.path.join(d, fn))
        dark = sum(bin(b).count("1") for b in bits)
        print("%-16s <- %-28s 黑点 %d (%.1f%%)" % (arr, fn, dark, 100.0 * dark / (W * H)))
        parts.append("#define %s_W %d" % (key, W))
        parts.append("#define %s_H %d" % (key, H))
        parts.append(emit(arr, bits) + "\n")
    parts.append("""typedef struct { uint8_t w, h; const uint8_t *rows; } dino_sprite_t;

static const dino_sprite_t DINO_IDLE = {DINO_IDLE_W, DINO_IDLE_H, dino_idle_data[0]};
static const dino_sprite_t DINO_WALK_A = {DINO_WALK_A_W, DINO_WALK_A_H, dino_walk_a_data[0]};
static const dino_sprite_t DINO_WALK_B = {DINO_WALK_B_W, DINO_WALK_B_H, dino_walk_b_data[0]};
""")
    open(TARGET, "w", encoding="utf-8", newline="\n").write("\n".join(parts))
    print("已写", os.path.abspath(TARGET))


if __name__ == "__main__":
    main()