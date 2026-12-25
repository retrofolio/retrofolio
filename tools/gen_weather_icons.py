#!/usr/bin/env python3
"""天气图标：F:/墨水屏项目/logo/weather 的 48x48 Lucide 线稿 → 固件点阵。

输出 main/weather_icons.h，三套尺寸：
  big  48x48 1bpp（288 B/张）—— 天气页主图标，显示时按整数 2x 放大到 96
  sml  24x24 1bpp（ 72 B/张）—— 三日预报行内小图标
  app  44x44 1bpp（264 B  ）—— 应用页「天气」图标，口径与 home_icons.h 一致

用法：
  python tools/gen_weather_icons.py            # 写 main/weather_icons.h
  python tools/gen_weather_icons.py preview    # ASCII 打 24x24 缩略
  python tools/gen_weather_icons.py png        # 出放大对照图（Temp）
"""
import os
import struct
import sys
import zlib

SRC_DIR = r"F:/墨水屏项目/logo/weather"
SRC128_DIR = r"F:/墨水屏项目/logo/weather/128"
OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "main", "weather_icons.h")

# 顺序即 C 侧枚举顺序，改动要同步 render.c 的 wx_icon_index()。
ICONS = [
    ("sun",              "sun"),
    ("cloud_sun",        "cloud-sun"),
    ("cloudy",           "cloudy"),
    ("cloud",            "cloud"),
    ("cloud_moon",       "cloud-moon"),
    ("cloud_rain",       "cloud-rain"),
    ("cloud_sun_rain",   "cloud-sun-rain"),
    ("cloud_moon_rain",  "cloud-moon-rain"),
    ("cloud_lightning",  "cloud-lightning"),
    ("cloud_hail",       "cloud-hail"),
    ("snowflake",        "snowflake"),
    ("sun_snow",         "sun-snow"),
    ("cloud_fog",        "cloud-fog"),
    ("tornado",          "tornado"),
    ("wind",             "wind"),
    ("droplets",         "droplets"),
    ("umbrella",         "umbrella"),
    ("waves",            "waves-horizontal"),
    # 追加项（D221）——上面的顺序不能动，索引被 render.c / weather.c 引用。
    # 「晴（夜）」要有月亮，不能借用太阳；雨夹雪/阵雨夹雪云加雪比太阳加雪清楚。
    ("moon",             "moon"),
    ("cloud_snow",       "cloud-snow"),
]

APP_ICON_SRC = os.path.join(SRC_DIR, "cloud-sun52.png")   # 应用页「天气」：52 原生不缩放（D207 定的观感，D342 恢复）
HUG = (128, 128, 16, 150)       # 天气页主图标：128px 原生直读，1:1 不放大（D216）
MID = (56, 56, 7, 150)          # 预报列图标：从 128 源面积平均降到 56
BIG = (48, 48, 6, 160)          # 锁屏天气面板 / 老布局兼容，原尺寸直读
SML = (24, 24, 3, 128)          # 面积平均降采样（保留给紧凑布局）
APP = (52, 52, 7, 122)          # 52x52/7B，阈值压低一档加粗线条


def _paeth(a, b, c):
    p = a + b - c
    pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
    if pa <= pb and pa <= pc:
        return a
    return b if pb <= pc else c


def read_png_rgba(path):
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
            else:
                px.append((line[i], line[i], line[i], 255))
        rows.append(px)
        prev = line
    return w, h, rows


def src48(fn):
    """48 源优先；没有 48 的（moon / cloud-snow）退回 128 源做面积平均。"""
    p = os.path.join(SRC_DIR, fn + ".png")
    return p if os.path.exists(p) else os.path.join(SRC128_DIR, fn + ".png")


def to_bits(path, spec):
    """RGBA → w x h 1bpp，面积平均后二值化；透明按白底。"""
    W, H, bpr, th = spec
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


def emit(name, bits, w_bytes, h, bpr):
    lines = []
    for y in range(h):
        vals = ", ".join("0x%02x" % bits[y * bpr + i] for i in range(bpr))
        lines.append("    " + vals + ",")
    return "static const uint8_t %s[%s] = {\n%s\n};\n" % (name, w_bytes, "\n".join(lines))


def build():
    head = [
        "/* 天气图标点阵（tools/gen_weather_icons.py 生成，勿手改）。",
        "   源图：F:/墨水屏项目/logo/weather 下的 48x48 Lucide 线稿 PNG。",
        "   big 48x48 给天气页主图标（2x 整数放大到 96），sml 24x24 给三日预报，",
        "   app_icon_weather 52x52 给应用页「天气」，比其余应用图标（44）大一圈。 */",
        "#pragma once",
        "#include <stdint.h>",
        "",
        "#define WT_W 48",
        "#define WT_H 48",
        "#define WT_BPR 6",
        "#define WS_W 24",
        "#define WS_H 24",
        "#define WS_BPR 3",
        "/* 天气页主图标：128x128 原生点阵，1:1 显示不缩放。 */",
        "#define WH_W 128",
        "#define WH_H 128",
        "#define WH_BPR 16",
        "/* 预报列图标：56x56（128 源面积平均降到 56）。 */",
        "#define WM_W 56",
        "#define WM_H 56",
        "#define WM_BPR 7",
        "/* 应用页「天气」单图标：52x52，比其余四个应用图标（44）大一圈。 */",
        "#define APP_ICON_W 52",
        "#define APP_ICON_H 52",
        "#define APP_ICON_BPR 7",
        "",
        "enum {",
    ]
    for i, (cid, _) in enumerate(ICONS):
        head.append("    WX_ICON_%-14s = %d," % (cid.upper(), i))
    head.append("    WX_ICON_N")
    head.append("};")
    head.append("")

    body = ["\n".join(head)]
    for cid, fn in ICONS:
        b, bd = to_bits(src48(fn), BIG)
        s, sd = to_bits(src48(fn), SML)
        h, hd = to_bits(os.path.join(SRC128_DIR, fn + ".png"), HUG)
        m, md = to_bits(os.path.join(SRC128_DIR, fn + ".png"), MID)
        body.append(emit("wx_big_" + cid, b, "WT_H * WT_BPR", 48, 6))
        body.append(emit("wx_sml_" + cid, s, "WS_H * WS_BPR", 24, 3))
        body.append(emit("wx_hug_" + cid, h, "WH_H * WH_BPR", 128, 16))
        body.append(emit("wx_mid_" + cid, m, "WM_H * WM_BPR", 56, 7))
        print("%-18s hug %.1f%%  mid %.1f%%" % (fn, 100 * hd, 100 * md))

    body.append("static const uint8_t *const wx_big[WX_ICON_N] = {")
    for cid, _ in ICONS:
        body.append("    wx_big_%s," % cid)
    body.append("};\n")
    body.append("static const uint8_t *const wx_sml[WX_ICON_N] = {")
    for cid, _ in ICONS:
        body.append("    wx_sml_%s," % cid)
    body.append("};\n")
    body.append("static const uint8_t *const wx_hug[WX_ICON_N] = {")
    for cid, _ in ICONS:
        body.append("    wx_hug_%s," % cid)
    body.append("};\n")
    body.append("static const uint8_t *const wx_mid[WX_ICON_N] = {")
    for cid, _ in ICONS:
        body.append("    wx_mid_%s," % cid)
    body.append("};\n")

    a, ad = to_bits(APP_ICON_SRC, APP)
    body.append(emit("app_icon_weather", a, "APP_ICON_H * APP_ICON_BPR", 52, 7))
    print("app_icon_weather <- %s %.1f%%" % (APP_ICON_SRC, 100 * ad))

    open(OUT, "w", encoding="utf-8", newline="\n").write("\n".join(body))
    print("已写 %s" % OUT)


def preview():
    for cid, fn in ICONS:
        bits, d = to_bits(os.path.join(SRC_DIR, fn + ".png"), SML)
        print("=== %-18s %.1f%% ===" % (fn, 100 * d))
        for y in range(24):
            print("".join("#" if (bits[y * 3 + (x >> 3)] >> (7 - (x & 7))) & 1 else "."
                          for x in range(24)))
        print()


def dump_png(path):
    """18 张 big 图标 2 倍放大后 6x3 排布，方便目检。"""
    S, COLS, GAP = 2, 6, 12
    W, H, bpr = BIG[0], BIG[1], BIG[2]
    rows_n = (len(ICONS) + COLS - 1) // COLS
    pw = COLS * (W * S + GAP)
    ph = rows_n * (H * S + GAP)
    canvas = [[255] * pw for _ in range(ph)]
    for k, (cid, fn) in enumerate(ICONS):
        bits, _ = to_bits(os.path.join(SRC_DIR, fn + ".png"), BIG)
        ox = (k % COLS) * (W * S + GAP)
        oy = (k // COLS) * (H * S + GAP)
        for y in range(H):
            for x in range(W):
                if (bits[y * bpr + (x >> 3)] >> (7 - (x & 7))) & 1:
                    for dy in range(S):
                        for dx in range(S):
                            canvas[oy + y * S + dy][ox + x * S + dx] = 0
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
    if arg == "preview":
        preview()
    elif arg == "png":
        dump_png(os.path.join(os.environ.get("TEMP", "."), "weather_icons_202.png"))
    else:
        build()



