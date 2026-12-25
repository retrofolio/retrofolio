#!/usr/bin/env python3
"""从 Chromium 官方 offline-sprite 裁出 T-Rex 三帧，降采样成 25x26 1bpp，写 main/dino_sprites.h。

源：Chrome 离线小恐龙 sprite 图（200-offline-sprite.png）（2446x194 调色板图，
    由 PowerShell/WPF 转成 Bgra32 后 dump 成 sprite2x.raw）
hdpi 坐标表（components/neterror/resources/dino_game/offline_sprite_definitions.ts）：
    tRex hdpi = {x: 1678, y: 2}，帧尺寸 88x94，三帧连续排列。
"""
import os
import struct
import sys
import zlib

RAW = os.path.join(os.environ.get("TEMP", "."), "sprite2x.raw")
SRC_W, SRC_H = 2446, 194
FRAME_X, FRAME_Y, FRAME_W, FRAME_H = 1680, 2, 88, 94
# sprite 里 T-Rex 依次是 [idle, idle, run1, run2, run3, duck1, duck2]
# （实测帧0 与帧1 完全一致；帧5/6 是下蹲姿势），取 idle + run1 + run3
FRAME_IDX = [0, 2, 3]
EYE = (20, 3, 2, 1)          # 降采样后眼睛被平均吃掉，手动挖白：x, y, w, h
NFRAME = 3
OUT_W, OUT_H = 25, 26
BPR = 4                      # ceil(25/8)
TH = 96                      # alpha/浓度阈值（0~255，越小越瘦）
TARGET = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "main", "dino_sprites.h")

NAMES = ["dino_idle_data", "dino_walk_a_data", "dino_walk_b_data"]
DEFS = [("DINO_IDLE", "dino_idle_data"),
        ("DINO_WALK_A", "dino_walk_a_data"),
        ("DINO_WALK_B", "dino_walk_b_data")]


def load_raw():
    d = open(RAW, "rb").read()
    if len(d) != SRC_W * SRC_H * 4:
        raise SystemExit("raw 尺寸不符：%d" % len(d))
    return d


def frame_cov(raw, k):
    """裁出第 k 帧并做面积平均，返回 (cov[OUT_H][OUT_W] 0~255, alpha[OUT_H][OUT_W])。
    覆盖量 = 该输出像素覆盖区域内 alpha 之和 / 区域面积。"""
    x0 = FRAME_X + FRAME_IDX[k] * FRAME_W
    cov = [[0.0] * OUT_W for _ in range(OUT_H)]
    for oy in range(OUT_H):
        sy0 = FRAME_Y + oy * FRAME_H // OUT_H
        sy1 = FRAME_Y + (oy + 1) * FRAME_H // OUT_H
        if sy1 <= sy0:
            sy1 = sy0 + 1
        for ox in range(OUT_W):
            sx0 = x0 + ox * FRAME_W // OUT_W
            sx1 = x0 + (ox + 1) * FRAME_W // OUT_W
            if sx1 <= sx0:
                sx1 = sx0 + 1
            s = 0
            n = 0
            for y in range(sy0, sy1):
                base = y * SRC_W * 4
                for x in range(sx0, sx1):
                    s += raw[base + x * 4 + 3]      # Bgra32 的第 4 字节 = alpha
                    n += 1
            cov[oy][ox] = s / n
    return cov


def to_bits(cov, th=TH):
    bits = bytearray(BPR * OUT_H)
    dark = 0
    for y in range(OUT_H):
        for x in range(OUT_W):
            if cov[y][x] >= th:
                bits[y * BPR + (x >> 3)] |= 0x80 >> (x & 7)
                dark += 1
    ex, ey, ew, eh = EYE
    for y in range(ey, ey + eh):
        for x in range(ex, ex + ew):
            bits[y * BPR + (x >> 3)] &= ~(0x80 >> (x & 7))
    return bits, dark / (OUT_W * OUT_H)


def emit(name, bits):
    out = ["static const uint8_t %s[26][4] = {" % name]
    for y in range(OUT_H):
        out.append("    { " + ", ".join("0x%02x" % bits[y * BPR + i] for i in range(BPR)) + " },")
    out.append("};")
    return "\n".join(out)


def build_header():
    raw = load_raw()
    parts = ["""#pragma once
#include <stdint.h>

/* OLED 漫步恐龙点阵（Chromium offline-sprite 官方 T-Rex 三帧）。
   位=1 为点亮像素；每行 ceil(w/8) 字节，bit7=最左。
   dino_idle 站立/空中复用；dino_walk_a/b 两腿交替迈步帧。 */
"""]
    for i, (key, arr) in enumerate(DEFS):
        parts.append("#define %s_W %d" % (key, OUT_W))
        parts.append("#define %s_H %d" % (key, OUT_H))
        parts.append(emit(arr, to_bits(frame_cov(raw, i))[0]) + "\n")
    parts.append("""typedef struct { uint8_t w, h; const uint8_t *rows; } dino_sprite_t;

static const dino_sprite_t DINO_IDLE = {DINO_IDLE_W, DINO_IDLE_H, dino_idle_data[0]};
static const dino_sprite_t DINO_WALK_A = {DINO_WALK_A_W, DINO_WALK_A_H, dino_walk_a_data[0]};
static const dino_sprite_t DINO_WALK_B = {DINO_WALK_B_W, DINO_WALK_B_H, dino_walk_b_data[0]};
""")
    return "\n".join(parts)


def dump_png(path, scale=8):
    raw = load_raw()
    frames = [to_bits(frame_cov(raw, k))[0] for k in range(NFRAME)]
    gap = 12
    pw = OUT_W * scale * NFRAME + gap * (NFRAME - 1)
    ph = OUT_H * scale
    cv = [[255] * pw for _ in range(ph)]
    for k, bits in enumerate(frames):
        ox = k * (OUT_W * scale + gap)
        for y in range(OUT_H):
            for x in range(OUT_W):
                if (bits[y * BPR + (x >> 3)] >> (7 - (x & 7))) & 1:
                    for dy in range(scale):
                        for dx in range(scale):
                            cv[y * scale + dy][ox + x * scale + dx] = 0
    raw_out = b"".join(b"\x00" + bytes(r) for r in cv)

    def chunk(t, d):
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)

    png = b"\x89PNG\r\n\x1a\n"
    png += chunk(b"IHDR", struct.pack(">IIBBBBB", pw, ph, 8, 0, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(raw_out, 9))
    png += chunk(b"IEND", b"")
    open(path, "wb").write(png)
    print(path, pw, ph)


if __name__ == "__main__":
    arg = sys.argv[1] if len(sys.argv) > 1 else ""
    if arg == "write":
        open(TARGET, "w", encoding="utf-8", newline="\n").write(build_header())
        print("已写 %s" % TARGET)
    elif arg == "preview":
        raw = load_raw()
        for k in range(NFRAME):
            bits, dens = to_bits(frame_cov(raw, k))
            print("=== frame %d  %.1f%% ===" % (k, 100 * dens))
            for y in range(OUT_H):
                print("".join("#" if (bits[y * BPR + (x >> 3)] >> (7 - (x & 7))) & 1 else "."
                              for x in range(OUT_W)))
    elif arg == "png":
        dump_png(os.path.join(os.environ.get("TEMP", "."), "dino_chrome.png"))
    else:
        print(build_header())