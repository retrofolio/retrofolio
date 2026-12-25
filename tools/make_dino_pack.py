#!/usr/bin/env python3
"""导出恐龙素材包：官方 sprite 原图 + 裁好的三帧 + 25x26 点阵图 + 点阵头文件。

输出到 F:/墨水屏项目/恐龙素材包/，方便用图形工具手调像素后再交回替换。
"""
import os
import re
import shutil
import struct
import zlib

RAW = os.path.join(os.environ.get("TEMP", "."), "sprite2x.raw")
TMP = os.environ.get("TEMP", ".")
OUT = r"F:/墨水屏项目/恐龙素材包"
SRC_W, SRC_H = 2446, 194
FRAME_X, FRAME_Y, FRAME_W, FRAME_H = 1680, 2, 88, 94
FRAME_IDX = [0, 2, 3]
FRAME_NAME = ["01_idle", "02_run1", "03_run3"]
PROJ = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
HDR = os.path.join(PROJ, "main", "dino_sprites.h")


def png_write(path, w, h, bits, scale=1, invert=False):
    """bits: 每行 [0/1] 列表，1=黑。"""
    pw, ph = w * scale, h * scale
    rows = []
    for y in range(h):
        row = bytearray([255]) 
        line = bytearray(b"\x00")
        for x in range(w):
            v = 0 if bits[y][x] else 255
            if invert:
                v = 255 - v
            line += bytes([v]) * scale
        for _ in range(scale):
            rows.append(bytes(line))
    raw = b"".join(rows)

    def chunk(t, d):
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)

    png = b"\x89PNG\r\n\x1a\n"
    png += chunk(b"IHDR", struct.pack(">IIBBBBB", pw, ph, 8, 0, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(raw, 9))
    png += chunk(b"IEND", b"")
    open(path, "wb").write(png)


def raw_frame(k):
    d = open(RAW, "rb").read()
    x0 = FRAME_X + FRAME_IDX[k] * FRAME_W
    grid = []
    for y in range(FRAME_H):
        row = []
        base = (FRAME_Y + y) * SRC_W * 4
        for x in range(FRAME_W):
            row.append(1 if d[base + (x0 + x) * 4 + 3] > 128 else 0)
        grid.append(row)
    return grid


def crop_tight(grid, min_dark=3):
    ys = [y for y in range(len(grid)) if sum(grid[y]) >= min_dark]
    xs = [x for x in range(len(grid[0])) if sum(grid[y][x] for y in range(len(grid))) >= min_dark]
    return grid[min(ys):max(ys) + 1], min(xs), max(xs)


def parse_header(path):
    src = open(path, encoding="utf-8").read()
    out = {}
    for name in ("dino_idle_data", "dino_walk_a_data", "dino_walk_b_data"):
        m = re.search(r"static const uint8_t " + name + r"\[26\]\[4\] = \{(.*?)\n\};", src, re.S)
        rows = [bytes(int(v, 16) for v in re.findall(r"0x([0-9a-fA-F]{2})", line))
                for line in m.group(1).strip().splitlines() if "0x" in line]
        out[name] = [[(rows[y][x >> 3] >> (7 - (x & 7))) & 1 for x in range(25)] for y in range(26)]
    return out


def main():
    os.makedirs(OUT, exist_ok=True)
    # 官方原图
    for src, dst in [("200-offline-sprite.png", "00_官方sprite_2x_原图.png"),
                     ("100-offline-sprite.png", "00_官方sprite_1x_原图.png")]:
        p = os.path.join(TMP, src)
        if os.path.exists(p):
            shutil.copy(p, os.path.join(OUT, dst))

    # 88x94 原生三帧 + 4 倍放大
    for k in range(3):
        g = raw_frame(k)
        png_write(os.path.join(OUT, "10_%s_88x94.png" % FRAME_NAME[k]), FRAME_W, FRAME_H, g)
        png_write(os.path.join(OUT, "11_%s_88x94_x4.png" % FRAME_NAME[k]), FRAME_W, FRAME_H, g, scale=4)

    # 25x26 点阵（当前固件在用的手绘版）
    cur = parse_header(HDR)
    for key, arr in (("12_dino_idle_25x26.png", "dino_idle_data"),
                     ("12_dino_walk_a_25x26.png", "dino_walk_a_data"),
                     ("12_dino_walk_b_25x26.png", "dino_walk_b_data")):
        png_write(os.path.join(OUT, key), 25, 26, cur[arr])
        png_write(os.path.join(OUT, key.replace(".png", "_x10.png")), 25, 26, cur[arr], scale=10)

    # 头文件备份
    shutil.copy(HDR, os.path.join(OUT, "20_dino_sprites_当前手绘版.h"))
    old = os.path.join(TMP, "dino_sprites_old.h")
    if os.path.exists(old):
        shutil.copy(old, os.path.join(OUT, "20_dino_sprites_194备份.h"))
    print("已输出到", OUT)
    for f in sorted(os.listdir(OUT)):
        print("  ", f, os.path.getsize(os.path.join(OUT, f)), "B")


if __name__ == "__main__":
    main()