#!/usr/bin/env python3
"""把 Lucide 风格的 48x48 PNG 图标转成固件用的 1bpp 点阵。

源目录：F:/墨水屏项目/logo（48x48 Bgra32，带透明通道的黑线稿）
目标：main/home_icons.h 里 9 个数组
  5 个主页图标 44x44（HOME_ICON_W/H）
  4 个应用图标 52x52（APP_ICON_W/H，D207 放大，和天气应用图标同尺寸）

用法：
  python tools/gen_icons_from_logo.py            # 打印 C 数组
  python tools/gen_icons_from_logo.py preview     # ASCII 预览
  python tools/gen_icons_from_logo.py patch       # 改写 main/home_icons.h
  python tools/gen_icons_from_logo.py png         # 出放大对照图（Temp）
"""
import os
import re
import struct
import sys
import zlib

SRC_DIR = r"F:/墨水屏项目/logo"
HOME_ICONS = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "main", "home_icons.h")

# 全部 44x44（应用页只有天气图标单独放大到 52，见 gen_weather_icons.py）。
HOME_SIZE = (44, 44, 132)
APP_SIZE = (44, 44, 132)

# 数组名 → (源文件名, 尺寸)。位置按"图标含义"对齐，不按文件名顺序。
MAP = [
    ("home_icon_write",    "notebook-pen",           HOME_SIZE),
    ("home_icon_library",  "package",                HOME_SIZE),
    ("home_icon_export",   "square-arrow-up-exit",   HOME_SIZE),
    ("home_icon_settings", "settings",               HOME_SIZE),
    ("home_icon_apps",     "layout-grid",            HOME_SIZE),
    ("app_icon_dict",      "book-a",                 APP_SIZE),
    ("app_icon_todo",      "list-todo",              APP_SIZE),
    ("app_icon_tarot",     "playing-cards",          APP_SIZE),
    ("app_icon_book",      "library-big",            APP_SIZE),
]


def _paeth(a, b, c):
    p = a + b - c
    pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
    if pa <= pb and pa <= pc:
        return a
    return b if pb <= pc else c


def read_png_rgba(path):
    """解 8bit PNG，统一返回 (w, h, [(r,g,b,a)...]) 每行一个 list。"""
    raw = open(path, "rb").read()
    pos, idat = 8, b""
    w = h = bd = ct = None
    while pos < len(raw):
        ln = struct.unpack(">I", raw[pos:pos + 4])[0]
        typ = raw[pos + 4:pos + 8]
        ch = raw[pos + 8:pos + 8 + ln]
        if typ == b"IHDR":
            w, h, bd, ct = struct.unpack(">IIBB", ch[:10])
        elif typ == b"IDAT":
            idat += ch
        elif typ == b"IEND":
            break
        pos += 12 + ln
    if bd != 8:
        raise ValueError("%s: 只支持 8bit，得到 %s" % (path, bd))
    nch = {0: 1, 2: 3, 4: 2, 6: 4}[ct]
    d = zlib.decompress(idat)
    bpr = w * nch
    rows, prev, p = [], bytearray(bpr), 0
    for _ in range(h):
        f = d[p]; p += 1
        line = bytearray(d[p:p + bpr]); p += bpr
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
                c = prev[i - nch] if i >= nch else 0
                line[i] = (line[i] + _paeth(a, prev[i], c)) & 255
        px = []
        for i in range(0, bpr, nch):
            if nch == 4:
                px.append((line[i], line[i + 1], line[i + 2], line[i + 3]))
            elif nch == 3:
                px.append((line[i], line[i + 1], line[i + 2], 255))
            elif nch == 1:
                px.append((line[i], line[i], line[i], 255))
            else:
                px.append((line[i], line[i], line[i], line[i + 1]))
        rows.append(px)
        prev = line
    return w, h, rows


def to_bits(path, size):
    """RGBA → size 指定的 1bpp 点阵（面积平均灰度后二值化，透明按白底）。"""
    W, H, th = size
    bpr = (W + 7) // 8
    sw, sh, rows = read_png_rgba(path)

    gray = []
    for r in rows:
        gray.append([(int(0.299 * p[0] + 0.587 * p[1] + 0.114 * p[2]) * p[3]
                      + 255 * (255 - p[3])) // 255 for p in r])

    acc = [[0] * W for _ in range(H)]
    cnt = [[0] * W for _ in range(H)]
    for y in range(sh):
        ty = y * H // sh
        for x in range(sw):
            tx = x * W // sw
            acc[ty][tx] += gray[y][x]
            cnt[ty][tx] += 1

    bits = bytearray(bpr * H)
    dark = 0
    for y in range(H):
        for x in range(W):
            v = acc[y][x] // cnt[y][x]
            if v < th:
                bits[y * bpr + (x >> 3)] |= 0x80 >> (x & 7)
                dark += 1
    return bits, dark / (W * H)


def decl_of(name):
    """数组长度声明跟 home_icons.h 的宏对齐（全部 44x44）。"""
    return "HOME_ICON_H * 6"


def emit(name, bits, size):
    W, H, _ = size
    bpr = (W + 7) // 8
    lines = []
    for y in range(H):
        vals = ", ".join("0x%02x" % bits[y * bpr + i] for i in range(bpr))
        lines.append("    " + vals + ",")
    return ("static const uint8_t %s[%s] = {\n" % (name, decl_of(name))) + "\n".join(lines) + "\n};\n"


def patch():
    src = open(HOME_ICONS, "r", encoding="utf-8").read()
    for name, fn, size in MAP:
        bits, dens = to_bits(os.path.join(SRC_DIR, fn + ".png"), size)
        body = emit(name, bits, size)
        pat = re.compile(r"static const uint8_t " + name + r"\[[^\]]*\] = \{.*?\n\};", re.S)
        if not pat.search(src):
            raise SystemExit("home_icons.h 里找不到 %s" % name)
        src = pat.sub(lambda m: body.rstrip("\n"), src)
        print("%-20s <- %-20s %dx%d 黑点 %.1f%%" % (name, fn, size[0], size[1], 100 * dens))
    open(HOME_ICONS, "w", encoding="utf-8", newline="\n").write(src)
    print("已改写 %s" % HOME_ICONS)


def dump_png(path):
    """9 个图标 4 倍放大拼成一行，方便目检（各自按自己的尺寸）。"""
    S, GAP = 4, 10
    n = len(MAP)
    pw = sum(size[0] * S for _, _, size in MAP) + GAP * (n - 1)
    ph = max(size[1] for _, _, size in MAP) * S
    canvas = [[255] * pw for _ in range(ph)]
    ox = 0
    for _, fn, size in MAP:
        W, H, _ = size
        bpr = (W + 7) // 8
        bits, _ = to_bits(os.path.join(SRC_DIR, fn + ".png"), size)
        for y in range(H):
            for x in range(W):
                if (bits[y * bpr + (x >> 3)] >> (7 - (x & 7))) & 1:
                    for dy in range(S):
                        for dx in range(S):
                            canvas[y * S + dy][ox + x * S + dx] = 0
        ox += W * S + GAP
    raw = b"".join(b"\x00" + bytes(r) for r in canvas)

    def chunk(t, d):
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)

    png = b"\x89PNG\r\n\x1a\n"
    png += chunk(b"IHDR", struct.pack(">IIBBBBB", pw, ph, 8, 0, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(raw, 9))
    png += chunk(b"IEND", b"")
    open(path, "wb").write(png)
    print(path, pw, ph)


if __name__ == "__main__":
    arg = sys.argv[1] if len(sys.argv) > 1 else ""
    if arg == "patch":
        patch()
    elif arg == "png":
        dump_png(os.path.join(os.environ.get("TEMP", "."), "icons_logo_207.png"))
    elif arg == "preview":
        for name, fn, size in MAP:
            W, H, _ = size
            bpr = (W + 7) // 8
            bits, dens = to_bits(os.path.join(SRC_DIR, fn + ".png"), size)
            print("=== %s (%s) %dx%d %.1f%% ===" % (name, fn, W, H, 100 * dens))
            for y in range(H):
                print("".join("#" if (bits[y * bpr + (x >> 3)] >> (7 - (x & 7))) & 1 else "."
                              for x in range(W)))
            print()
    else:
        for name, fn, size in MAP:
            bits, _ = to_bits(os.path.join(SRC_DIR, fn + ".png"), size)
            print(emit(name, bits, size))