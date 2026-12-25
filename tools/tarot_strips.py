# -*- coding: utf-8 -*-
"""塔罗牌面核对用：把 78 张 202x200 1bpp 牌面的「底部牌名条」裁出来，
按序号 3 列排成一张对照图，一眼核对「图片内印的名字」和「文件序号/预期牌序」是否一致。

用法：
  python tools/tarot_strips.py --src <牌面目录> --out <输出.png> [--top 168]

--top 是名条起始行（默认 168，202x200 这套牌的名条在 168..199）。
"""
import argparse
import glob
import os
import re
import struct
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)


# ── 1bpp PNG 解码（只用标准库）────────────────────────────────────────────
def read_png_1bit(path):
    data = open(path, "rb").read()
    assert data[:8] == b"\x89PNG\r\n\x1a\n"
    pos = 8
    w = h = bitdepth = ctype = None
    idat = b""
    while pos < len(data):
        ln = struct.unpack(">I", data[pos:pos + 4])[0]
        tag = data[pos + 4:pos + 8]
        body = data[pos + 8:pos + 8 + ln]
        pos += 12 + ln
        if tag == b"IHDR":
            w, h, bitdepth, ctype = struct.unpack(">IIBB", body[:10])
        elif tag == b"IDAT":
            idat += body
        elif tag == b"IEND":
            break
    if ctype != 0:
        raise SystemExit("%s: 只支持灰度 PNG，实际 type=%s" % (path, ctype))
    raw = zlib.decompress(idat)
    if bitdepth == 8:
        stride = w
        rows = []
        prev = bytearray(stride)
        p = 0
        for y in range(h):
            f = raw[p]
            p += 1
            cur = bytearray(raw[p:p + stride])
            p += stride
            if f == 1:
                for i in range(1, stride):
                    cur[i] = (cur[i] + cur[i - 1]) & 0xFF
            elif f == 2:
                for i in range(stride):
                    cur[i] = (cur[i] + prev[i]) & 0xFF
            elif f == 3:
                for i in range(stride):
                    left = cur[i - 1] if i else 0
                    cur[i] = (cur[i] + ((left + prev[i]) >> 1)) & 0xFF
            elif f == 4:
                for i in range(stride):
                    aa = cur[i - 1] if i else 0
                    bb = prev[i]
                    cc = prev[i - 1] if i else 0
                    pa, pb, pc = abs(bb - cc), abs(aa - cc), abs(aa + bb - 2 * cc)
                    pr = aa if (pa <= pb and pa <= pc) else (bb if pb <= pc else cc)
                    cur[i] = (cur[i] + pr) & 0xFF
            rows.append(cur)
            prev = cur
        return w, h, [[0 if v < 128 else 255 for v in r] for r in rows]
    if bitdepth != 1:
        raise SystemExit("%s: 不支持的位深 %s" % (path, bitdepth))
    stride = (w + 7) // 8
    rows = []
    prev = bytearray(stride)
    p = 0
    for y in range(h):
        f = raw[p]
        p += 1
        cur = bytearray(raw[p:p + stride])
        p += stride
        if f == 1:
            for i in range(1, stride):
                cur[i] = (cur[i] + cur[i - 1]) & 0xFF
        elif f == 2:
            for i in range(stride):
                cur[i] = (cur[i] + prev[i]) & 0xFF
        elif f == 3:
            for i in range(stride):
                left = cur[i - 1] if i else 0
                cur[i] = (cur[i] + ((left + prev[i]) >> 1)) & 0xFF
        elif f == 4:
            for i in range(stride):
                a = cur[i - 1] if i else 0
                b = prev[i]
                c = prev[i - 1] if i else 0
                pa, pb, pc = abs(b - c), abs(a - c), abs(a + b - 2 * c)
                pr = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
                cur[i] = (cur[i] + pr) & 0xFF
        rows.append(cur)
        prev = cur
    # 展开成 0(黑)/255(白)
    px = []
    for cur in rows:
        line = []
        for x in range(w):
            bit = (cur[x >> 3] >> (7 - (x & 7))) & 1
            line.append(255 if bit else 0)   # PNG 灰度：1=白 0=黑
        px.append(line)
    return w, h, px


# ── ASCII 字体（画序号用，与固件同一套点阵）──────────────────────────────
def load_ascii():
    src = open(os.path.join(ROOT, "main", "font14x24.h"), encoding="utf-8").read()
    body = src.split("font14x24[95][48] = {", 1)[1]
    out = {}
    for code, m in enumerate(re.finditer(r"\{([^{}]*)\}", body)):
        vals = [int(x, 16) for x in re.findall(r"0x([0-9A-Fa-f]{2})", m.group(1))]
        if len(vals) != 48:
            continue
        out[0x20 + code] = [(vals[r * 2], vals[r * 2 + 1]) for r in range(24)]
        if 0x20 + code >= 0x7E:
            break
    return out


ASCII = load_ascii()


class Canvas:
    def __init__(self, w, h):
        self.w, self.h = w, h
        self.px = [[255] * w for _ in range(h)]

    def blit(self, px, x0, y0, hmax=None):
        for y, row in enumerate(px):
            if hmax is not None and y >= hmax:
                break
            for x, v in enumerate(row):
                if 0 <= x0 + x < self.w and 0 <= y0 + y < self.h:
                    self.px[y0 + y][x0 + x] = v

    def text(self, x, y, s, scale=1):
        cx = x
        for ch in s:
            rows = ASCII.get(ord(ch))
            if rows:
                for r, (b0, b1) in enumerate(rows):
                    for c in range(12):
                        on = ((b0 >> (7 - c)) & 1) if c < 8 else ((b1 >> (15 - c)) & 1)
                        if on:
                            for sy in range(scale):
                                for sx in range(scale):
                                    yy, xx = y + r * scale + sy, cx + c * scale + sx
                                    if 0 <= yy < self.h and 0 <= xx < self.w:
                                        self.px[yy][xx] = 0
            cx += 14 * scale

    def save(self, path):
        raw = bytearray()
        for row in self.px:
            raw.append(0)
            raw += bytes(row)
        comp = zlib.compress(bytes(raw), 9)

        def chunk(tag, data):
            return (struct.pack(">I", len(data)) + tag + data +
                    struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF))

        out = b"\x89PNG\r\n\x1a\n"
        out += chunk(b"IHDR", struct.pack(">IIBBBBB", self.w, self.h, 8, 0, 0, 0, 0))
        out += chunk(b"IDAT", comp)
        out += chunk(b"IEND", b"")
        open(path, "wb").write(out)


def load_fw_cards(cpath):
    """从 tarot_cards.c 取 s_card_NN[5200] 的字节，键为序号。bit=1 为黑。"""
    txt = open(cpath, encoding="utf-8").read()
    out = {}
    for m in re.finditer(r"static const uint8_t s_card_(\d\d)\[5200\] = \{(.*?)\};", txt, re.S):
        out[int(m.group(1))] = bytes(int(x, 16) for x in re.findall(r"0x([0-9A-Fa-f]{2})", m.group(2)))
    return out


def bits_to_px(buf, stride=26, w=202, h=200):
    px = []
    for y in range(h):
        row = []
        base = y * stride
        for x in range(w):
            on = (buf[base + (x >> 3)] >> (7 - (x & 7))) & 1
            row.append(0 if on else 255)   # 固件 bit=1 为黑
        px.append(row)
    return px


def strip_sheet(cards, out, top=168, cols=3):
    """cards: {idx: px}"""
    strip_h = 200 - top
    cell_w, cell_h = 202 + 46, strip_h + 10
    idxs = sorted(cards)
    rows = (len(idxs) + cols - 1) // cols
    cv = Canvas(cols * cell_w, rows * cell_h)
    for i, k in enumerate(idxs):
        col, row = i % cols, i // cols
        x0, y0 = col * cell_w, row * cell_h
        cv.text(x0 + 2, y0 + 4, "%02d" % k, scale=1)
        cv.blit(cards[k][top:top + strip_h], x0 + 44, y0 + 2)
    cv.save(out)
    print("wrote %s  (%d cards from firmware)" % (out, len(idxs)))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--src", default=None)
    ap.add_argument("--from-c", dest="from_c", default=None, help="从 tarot_cards.c 出图")
    ap.add_argument("--out", required=True)
    ap.add_argument("--top", type=int, default=168)
    ap.add_argument("--cols", type=int, default=3)
    a = ap.parse_args()

    if a.from_c:
        raw = load_fw_cards(a.from_c)
        strip_sheet({k: bits_to_px(v) for k, v in raw.items()}, a.out, a.top, a.cols)
        return
    if not a.src:
        raise SystemExit("需要 --src 或 --from-c")
    files = sorted(glob.glob(os.path.join(a.src, "*.png")))
    files = [f for f in files if re.match(r"^\d\d_", os.path.basename(f))]
    if len(files) != 78:
        print("警告：找到 %d 张（预期 78）" % len(files))

    strip_h = 200 - a.top
    cell_w, cell_h = 202 + 46, strip_h + 10
    rows = (len(files) + a.cols - 1) // a.cols
    cv = Canvas(a.cols * cell_w, rows * cell_h)
    for i, f in enumerate(files):
        w, h, px = read_png_1bit(f)
        col, row = i % a.cols, i // a.cols
        x0, y0 = col * cell_w, row * cell_h
        cv.text(x0 + 2, y0 + 4, "%02d" % i, scale=1)
        cv.blit([r for r in px[a.top:a.top + strip_h]], x0 + 44, y0 + 2)
    cv.save(a.out)
    print("wrote %s  (%d cards, strip y=%d..199)" % (a.out, len(files), a.top))


if __name__ == "__main__":
    main()