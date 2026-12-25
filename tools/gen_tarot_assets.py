#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
塔罗牌素材生成器（模块 1）。

素材全部取自 1.54 占卜小玩具工程 oracle154，不引入其它工程的东西：
  牌面  <oracle154>/塔罗/成品_无外框/00_愚者.png ... 77_星币国王.png
        78 张 240x234 8bit 灰度成品图（圆角牌框 + 内部线稿 + 底部英文牌名条），
        是那个项目准备上机的定稿版本。
        弃用 tarot/200 那套：它带一圈装饰花纹外框，二值化后四角与上边框糊成黑块。
  牌背  F:/1.54 EINK PHONE/tarot/150/extract/cover_front.png
        （150x150 1bpp 的 TAROT 花纹封面，最近邻拉伸到 240x234）
  牌义  <oracle154>/main/ui/tarot_data.h + tarot_meaning.c
        78 条中文牌名（愚者/魔术师/…/星币国王）+ 正逆位各一句白话（≤12 汉字），
        已整体抄进 tools/tarot_meanings.txt，改文案改那个 txt 再重跑即可。

输出：
  main/tarot_cards.h   宏与声明
  main/tarot_cards.c   78 张 1bpp 位图 + 牌背（指针表 + 独立数组）
  main/tarot_meaning.h / .c   牌名 / 正位 / 逆位 三张字符串表

牌面位图约定与工程其它位图一致：每行 stride 字节，MSB 在左，bit=1 为黑点。
牌序：0-21 大牌，22-35 宝剑，36-49 权杖，50-63 星币，64-77 圣杯。

用法：
  python tools/gen_tarot_assets.py [--png 预览图路径] [--th 阈值]
"""
import os
import re
import sys
import zlib
import struct

CARD_DIR = os.path.expandvars(r"%USERPROFILE%\塔罗素材\导出_现役_200高")  # 作者本地导出目录，按需修改
# 牌背源图：AI 重绘的粗线稿（1536x1536 灰度 PNG），按同语义重画后降到 202x200。
# 用户原始封面（1001x992 复繁花纹）密度过高，直接降采样必碎成噪点。
BACK_SRC = os.path.join(os.path.dirname(os.path.abspath(__file__)), "tarot_back_user2.png")
BACK_TH = 128
BACK_SMOOTH = False   # 源图若已是纯黑白线稿就不做 3x3 平滑，保持锐利
MEANING_SRC = os.path.join(os.path.dirname(os.path.abspath(__file__)), "tarot_meanings.txt")
OUT_DIR = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "main")

# 现役素材本身就是 202x200 1bpp（原工程 200x200 屏的定稿导出版），
# 直接按位拷贝，不做缩放、不做二值化——线稿一旦重采样就糊。
CARD_W, CARD_H = 202, 200
STRIDE = (CARD_W + 7) // 8
COUNT = 78

# 线稿二值化阈值（0-255，越小越保守、越细的线会丢）。线稿不做抖动，
# 抖动会在白底上撒黑点，墨水屏上很脏。
THRESHOLD = 140


# ───────────────────────── PNG（colorType=0, bitDepth=1）解码 ─────────────────────────

def _paeth(a, b, c):
    p = a + b - c
    pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
    if pa <= pb and pa <= pc:
        return a
    return b if pb <= pc else c


def read_png_gray8(path):
    """解 8bit 灰度/彩色 PNG，返回 (w, h, rows)，每行 bytes 每元素是灰度值。"""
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
        raise ValueError("只支持 8bit，得到 %s" % bd)
    d = zlib.decompress(idat)
    nch = {0: 1, 2: 3, 4: 2, 6: 4}[ct]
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
        rows.append(bytes(line[i] for i in range(0, bpr, nch)) if nch > 1 else bytes(line))
        prev = line
    return w, h, rows


def read_png_1bpp(path):
    """解 1bpp 灰度 PNG，返回 (w, h, bits, stride)，MSB 左，1=黑。

    PNG 灰度里 1=白、0=黑，与固件位图约定（1=墨点）相反，故统一取反。
    stride 为源图自身的行字节数（牌面 200 宽 = 25，牌背 150 宽 = 19）。
    """
    with open(path, "rb") as f:
        data = f.read()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError("not png: " + path)
    pos = 8
    w = h = bitdepth = colortype = None
    idat = bytearray()
    while pos < len(data):
        ln = struct.unpack(">I", data[pos:pos + 4])[0]
        typ = data[pos + 4:pos + 8]
        body = data[pos + 8:pos + 8 + ln]
        pos += 12 + ln
        if typ == b"IHDR":
            w, h, bitdepth, colortype = struct.unpack(">IIBB", body[:10])
        elif typ == b"IDAT":
            idat += body
        elif typ == b"IEND":
            break
    if bitdepth != 1 or colortype != 0:
        raise ValueError("%s: expect 1bpp gray, got depth=%s type=%s" % (path, bitdepth, colortype))

    raw = zlib.decompress(bytes(idat))
    bpr = (w + 7) // 8          # 源行字节数（filter 按字节算，bpp=1）
    out = bytearray(h * bpr)
    prev = bytearray(bpr)
    p = 0
    for y in range(h):
        ft = raw[p]
        p += 1
        line = bytearray(raw[p:p + bpr])
        p += bpr
        if ft == 0:
            pass
        elif ft == 1:                      # Sub
            for i in range(1, bpr):
                line[i] = (line[i] + line[i - 1]) & 0xFF
        elif ft == 2:                      # Up
            for i in range(bpr):
                line[i] = (line[i] + prev[i]) & 0xFF
        elif ft == 3:                      # Average
            for i in range(bpr):
                a = line[i - 1] if i else 0
                line[i] = (line[i] + ((a + prev[i]) >> 1)) & 0xFF
        elif ft == 4:                      # Paeth
            for i in range(bpr):
                a = line[i - 1] if i else 0
                b = prev[i]
                c = prev[i - 1] if i else 0
                pa, pb, pc = abs(b - c), abs(a - c), abs(a + b - 2 * c)
                pr = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
                line[i] = (line[i] + pr) & 0xFF
        else:
            raise ValueError("bad filter %d at row %d in %s" % (ft, y, path))
        prev = line
        out[y * bpr:y * bpr + bpr] = line
    for i in range(len(out)):
        out[i] ^= 0xFF                 # PNG: 1=白 → 固件: 1=黑
    if w % 8:                          # 行尾多余位本来不属于图像，取反后置 0
        mask = (0xFF << (8 - (w % 8))) & 0xFF
        for y in range(h):
            out[y * bpr + bpr - 1] &= mask
    return w, h, out, bpr


# ─────────────────── PNG（colorType=2/6, bitDepth=8）解码 ───────────────────

def read_png_rgb8(path):
    """解 8bit 灰度/RGB/RGBA PNG，返回 (w, h, channels, pixels)。

    channels=1（灰度）/3（RGB）/4（RGBA），pixels 为 h*w*channels 字节序列。
    """
    with open(path, "rb") as f:
        data = f.read()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError("not png: " + path)
    pos = 8
    w = h = bitdepth = colortype = None
    idat = bytearray()
    while pos < len(data):
        ln = struct.unpack(">I", data[pos:pos + 4])[0]
        typ = data[pos + 4:pos + 8]
        body = data[pos + 8:pos + 8 + ln]
        pos += 12 + ln
        if typ == b"IHDR":
            w, h, bitdepth, colortype = struct.unpack(">IIBB", body[:10])
        elif typ == b"IDAT":
            idat += body
        elif typ == b"IEND":
            break
    if bitdepth != 8 or colortype not in (0, 2, 6):
        raise ValueError("%s: expect 8bit gray/RGB/RGBA, got depth=%s type=%s"
                         % (path, bitdepth, colortype))

    ch = 1 if colortype == 0 else (3 if colortype == 2 else 4)
    raw = zlib.decompress(bytes(idat))
    bpr = w * ch
    out = bytearray(h * bpr)
    prev = bytearray(bpr)
    p = 0
    for y in range(h):
        ft = raw[p]
        p += 1
        line = bytearray(raw[p:p + bpr])
        p += bpr
        if ft == 0:
            pass
        elif ft == 1:                      # Sub
            for i in range(ch, bpr):
                line[i] = (line[i] + line[i - ch]) & 0xFF
        elif ft == 2:                      # Up
            for i in range(bpr):
                line[i] = (line[i] + prev[i]) & 0xFF
        elif ft == 3:                      # Average
            for i in range(bpr):
                a = line[i - ch] if i >= ch else 0
                line[i] = (line[i] + ((a + prev[i]) >> 1)) & 0xFF
        elif ft == 4:                      # Paeth
            for i in range(bpr):
                a = line[i - ch] if i >= ch else 0
                b = prev[i]
                c = prev[i - ch] if i >= ch else 0
                pa, pb, pc = abs(b - c), abs(a - c), abs(a + b - 2 * c)
                pr = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
                line[i] = (line[i] + pr) & 0xFF
        else:
            raise ValueError("bad filter %d at row %d in %s" % (ft, y, path))
        prev = line
        out[y * bpr:(y + 1) * bpr] = line
    return w, h, ch, out


def rgb_to_card_bits(w, h, ch, px, th=THRESHOLD):
    """灰度/RGB 原图 → CARD_W x CARD_H 固件位图（1=黑）。

    源图尺寸可能是 240x234 或 241x234（成品导出时边界差 1px），统一做最近邻
    采样映射到目标尺寸，既不改构图也不裁边。
    线稿按亮度硬阈值二值化，不做抖动。
    """
    bits = bytearray(STRIDE * CARD_H)
    for y in range(CARD_H):
        sy = y * h // CARD_H
        row = sy * w * ch
        base = y * STRIDE
        for x in range(CARD_W):
            sx = x * w // CARD_W
            o = row + sx * ch
            if ch == 1:
                lum = px[o]
            else:
                lum = (px[o] * 299 + px[o + 1] * 587 + px[o + 2] * 114) // 1000
            if lum < th:
                bits[base + (x >> 3)] |= 0x80 >> (x & 7)
    return bits


def _png_header(path):
    raw = open(path, "rb").read(33)
    w, h, bd, ct = struct.unpack(">IIBB", raw[16:26])
    return w, h, bd, ct


def place_bits(src, sw, sh, sstride, xoff, yoff):
    """把源位图（1=黑）居中放进 CARD_W x CARD_H，白底补齐。"""
    out = bytearray(STRIDE * CARD_H)
    for y in range(sh):
        ty = y + yoff
        if ty < 0 or ty >= CARD_H:
            continue
        for x in range(sw):
            tx = x + xoff
            if tx < 0 or tx >= CARD_W:
                continue
            if src[y * sstride + (x >> 3)] & (0x80 >> (x & 7)):
                out[ty * STRIDE + (tx >> 3)] |= 0x80 >> (tx & 7)
    return out


def read_card_bits(path, th=THRESHOLD):
    """读一张牌面，返回 202x200 固件位图（bit=1 为黑）。

    兼容两种导出口径：现役的 202x200 1bpp（按位直拷）和后来重绘替换的
    200x200 8bit 灰度（线稿阈值二值化后居中补白边），两者都不做重采样。
    """
    w, h, bd, ct = _png_header(path)
    if bd == 1 and ct == 0:
        sw, sh, bits, sstride = read_png_1bpp(path)
    elif bd == 8 and ct == 0:
        sw, sh, rows = read_png_gray8(path)
        sstride = (sw + 7) // 8
        bits = bytearray(sstride * sh)
        for y in range(sh):
            row = rows[y]
            for x in range(sw):
                if row[x] < th:
                    bits[y * sstride + (x >> 3)] |= 0x80 >> (x & 7)
    else:
        raise ValueError("%s: 不支持的 PNG 口径 depth=%s type=%s" % (path, bd, ct))
    if (sw, sh) == (CARD_W, CARD_H) and sstride == STRIDE:
        return bytearray(bits)
    return place_bits(bits, sw, sh, sstride, (CARD_W - sw) // 2, (CARD_H - sh) // 2)


def repack_1bpp(src, sw, sh, sstride):
    """源 1bpp → CARD_W x CARD_H 固件位图。

    现役素材是 202x200，与目标同尺寸，直接原样拷贝（不重采样）。
    只有将来换别的尺寸源图才会走最近邻分支。
    """
    if (sw, sh) == (CARD_W, CARD_H) and sstride == STRIDE:
        return bytearray(src)
    out = bytearray(STRIDE * CARD_H)
    for y in range(CARD_H):
        sy = y * sh // CARD_H
        for x in range(CARD_W):
            sx = x * sw // CARD_W
            if src[sy * sstride + (sx >> 3)] & (0x80 >> (sx & 7)):
                out[y * STRIDE + (x >> 3)] |= 0x80 >> (x & 7)
    return out


# ───────────────────────── 牌义表 ─────────────────────────

def parse_meanings(path):
    names, ups, revs = [], [], []
    with open(path, "r", encoding="utf-8") as f:
        for ln, raw in enumerate(f, 1):
            line = raw.strip()
            if not line or line.startswith("#"):
                continue
            parts = line.split("|")
            if len(parts) != 4:
                raise ValueError("第 %d 行应为 4 段：%s" % (ln, line))
            idx, nm, up, rev = parts
            if int(idx) != len(names):
                raise ValueError("第 %d 行序号 %s 不连续（应为 %d）" % (ln, idx, len(names)))
            names.append(nm.strip())
            ups.append(up.strip())
            revs.append(rev.strip())
    if len(names) != COUNT:
        raise ValueError("牌义条数 %d，应为 %d" % (len(names), COUNT))
    return names, ups, revs


# 这套原图的文件名自带全局编号：00_..21_ 大牌，22..35 权杖，36..49 圣杯，
# 50..63 宝剑，64..77 星币，按小牌花色顺序（不是大牌-宝剑-权杖-星币-圣杯的
# 常规排法），所以不能按花色推算，直接靠编号前缀定位。
def file_for_index(idx, files):
    pref = "%02d_" % idx
    for f in files:
        if f.startswith(pref):
            return f
    raise ValueError("missing card %d" % idx)


# ───────────────────────── 牌背：自绘（白底黑框 + 六芒星）─────────────────────────

def _in_rr(x, y, x0, y0, x1, y1, r):
    """点是否在圆角矩形内（r<=0 即直角）。"""
    if x < x0 or x > x1 or y < y0 or y > y1:
        return False
    if r <= 0:
        return True
    cx = x0 + r if x < x0 + r else (x1 - r if x > x1 - r else None)
    cy = y0 + r if y < y0 + r else (y1 - r if y > y1 - r else None)
    if cx is not None and cy is not None:
        return (x - cx) ** 2 + (y - cy) ** 2 <= r * r
    return True


def build_back():
    """牌背：用户给的 200x200 线稿原图（双线框 + 卷草 + 中央八角星太阳 + 月亮 + 四角星）。

    原图线宽只有 1px、带抗锯齿灰边，直接硬阈值会断成虚线；先做一次 3x3 均值
    平滑把灰边摊匀，再按 BACK_TH 二值化，1:1 放进 CARD_W x CARD_H 画布
    （左右各留 1px 白边，不缩放）。源图尺寸若不是 200x200，退回最近邻缩放。
    """
    w, h, ch, px = read_png_rgb8(BACK_SRC)

    gray = [[0] * w for _ in range(h)]
    for y in range(h):
        for x in range(w):
            i = (y * w + x) * ch
            if ch == 1:
                gray[y][x] = px[i]
            else:
                gray[y][x] = (299 * px[i] + 587 * px[i + 1] + 114 * px[i + 2]) // 1000

    # 3x3 均值平滑（仅当源图带抗锯齿时需要）
    if BACK_SMOOTH:
        sm = [[0] * w for _ in range(h)]
        for y in range(h):
            for x in range(w):
                s = n = 0
                for dy in (-1, 0, 1):
                    yy = y + dy
                    if 0 <= yy < h:
                        for dx in (-1, 0, 1):
                            xx = x + dx
                            if 0 <= xx < w:
                                s += gray[yy][xx]
                                n += 1
                sm[y][x] = s // n
    else:
        sm = gray

    bits = bytearray(STRIDE * CARD_H)
    fit = (w <= CARD_W and h <= CARD_H)
    ox, oy = (CARD_W - w) // 2, (CARD_H - h) // 2
    for y in range(CARD_H):
        ty = oy + y if fit else y * h // CARD_H
        if not (0 <= ty < h):
            continue
        for x in range(CARD_W):
            tx = ox + x if fit else x * w // CARD_W
            if not (0 <= tx < w):
                continue
            if sm[ty][tx] < BACK_TH:
                bits[y * STRIDE + (x >> 3)] |= 0x80 >> (x & 7)
    return CARD_W, CARD_H, bits


def write_png_1bpp(path, w, h, black_bits):
    """把固件位图（1=黑）写成 1bpp 灰度 PNG（内部 1=白，故取反），便于肉眼校对。"""
    bpr = (w + 7) // 8
    raw = bytearray()
    for y in range(h):
        raw.append(0)                                    # filter None
        raw += bytes(b ^ 0xFF for b in black_bits[y * bpr:(y + 1) * bpr])

    def chunk(typ, data):
        return (struct.pack(">I", len(data)) + typ + data +
                struct.pack(">I", zlib.crc32(typ + data) & 0xFFFFFFFF))

    ihdr = struct.pack(">IIBBBBB", w, h, 1, 0, 0, 0, 0)
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) +
                chunk(b"IDAT", zlib.compress(bytes(raw), 9)) + chunk(b"IEND", b""))


def dump_preview(png_path, items):
    """items: [(label, bits)]，横向拼接成一张 PNG。"""
    gap = 20
    n = len(items)
    W = n * CARD_W + (n - 1) * gap
    H = CARD_H
    wbpr = (W + 7) // 8
    packed = bytearray(wbpr * H)
    for k, (_, bits) in enumerate(items):
        x0 = k * (CARD_W + gap)
        for y in range(CARD_H):
            for x in range(CARD_W):
                if bits[y * STRIDE + x // 8] & (0x80 >> (x % 8)):
                    packed[y * wbpr + (x0 + x) // 8] |= 0x80 >> ((x0 + x) % 8)
    write_png_1bpp(png_path, W, H, packed)
    print("预览图 -> %s（%dx%d）" % (png_path, W, H))


# ───────────────────────── 输出 ─────────────────────────

def emit_c_array(name, bits, per_line=20, static=True):
    lines = ["%s const uint8_t %s[%d] = {" % ("static" if static else "", name, len(bits))]
    for i in range(0, len(bits), per_line):
        chunk = bits[i:i + per_line]
        lines.append("  " + ",".join("0x%02X" % b for b in chunk) + ",")
    lines.append("};")
    return "\n".join(lines)


def main():
    png_path = None
    if "--png" in sys.argv:
        png_path = sys.argv[sys.argv.index("--png") + 1]
    th = THRESHOLD
    if "--th" in sys.argv:
        th = int(sys.argv[sys.argv.index("--th") + 1])

    files = [f for f in os.listdir(CARD_DIR) if f.endswith(".png")]
    names, ups, revs = parse_meanings(MEANING_SRC)
    print("牌义 %d 条，牌面文件 %d 个（1bpp 直读，不缩放不二值化）" % (len(names), len(files)))

    cards = []
    total_black = 0
    for i in range(COUNT):
        fn = file_for_index(i, files)
        bits = read_card_bits(os.path.join(CARD_DIR, fn), th)
        cards.append((i, fn, names[i], bits))
        total_black += sum(bin(b).count("1") for b in bits)
    dens = total_black / float(COUNT * CARD_W * CARD_H)
    print("牌面 %dx%d，平均黑点占比 %.1f%%" % (CARD_W, CARD_H, dens * 100))

    bsw, bsh, back = build_back()
    back_dens = sum(bin(b).count("1") for b in back) / float(CARD_W * CARD_H)
    print("牌背自绘 %dx%d，黑点占比 %.1f%%" % (bsw, bsh, back_dens * 100))
    if png_path:
        dump_preview(png_path, [("愚者", cards[0][3]), ("星星", cards[17][3]),
                                ("圣杯王后", cards[76][3]), ("牌背", back)])

    # ── tarot_cards.h（只有声明；数据放 .c，避免多编译单元重复定义）──
    hdr = """/**
 * @file tarot_cards.h
 * @brief 塔罗 78 张牌面 + 牌背（1bpp 位图）声明。
 *
 * 由 tools/gen_tarot_assets.py 生成，勿手改；数据本体在 tarot_cards.c。
 * 牌面素材：1.54 占卜小玩具的现役导出版
 *   <塔罗素材_现役导出>/导出_现役_200高 的 78 张图，两种口径混放：
 *   59 张 202x200 1bpp（按位直读）、19 张 200x200 8bit 灰度（线稿阈值二值化后居中补白边），
 *   都不做重采样。牌名条是画在牌面里的，所以牌面与序号必须一一对应。
 *   牌背自绘（build_back()），逐像素 1:1 生成，不缩放。
 *
 * 位图约定：每行 %d 字节（stride），MSB 在左，bit=1 为黑点。
 * 牌序：0-21 大牌，22-35 权杖，36-49 圣杯，50-63 宝剑，64-77 星币。
 */
#pragma once
#include <stdint.h>

#define TAROT_CARD_COUNT  %d
#define TAROT_CARD_W      %d
#define TAROT_CARD_H      %d
#define TAROT_CARD_STRIDE %d

/* 第 idx 张牌的位图（TAROT_CARD_STRIDE * TAROT_CARD_H 字节）。 */
extern const uint8_t *const tarot_card_bits[TAROT_CARD_COUNT];

/* 牌背位图（同尺寸）。 */
extern const uint8_t tarot_back_bits[TAROT_CARD_H * TAROT_CARD_STRIDE];
""" % (STRIDE, COUNT, CARD_W, CARD_H, STRIDE)
    path = os.path.join(OUT_DIR, "tarot_cards.h")
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(hdr)
    print("写出 %s" % path)

    # ── tarot_cards.c（数据本体）──
    data = ["/**",
            " * @file tarot_cards.c",
            " * @brief 塔罗 78 张牌面 + 牌背的 1bpp 位图数据。",
            " *",
            " * 由 tools/gen_tarot_assets.py 生成，勿手改。",
            " */",
            '#include "tarot_cards.h"',
            ""]
    for i, fn, nm, bits in cards:
        data.append("/* %02d %s <- %s */" % (i, nm, fn))
        data.append(emit_c_array("s_card_%02d" % i, bits))
    data.append("/* 牌背：自绘白底圆角框 + 六芒星（build_back），%dx%d */" % (CARD_W, CARD_H))
    data.append(emit_c_array("tarot_back_bits", back, static=False))
    data.append("const uint8_t *const tarot_card_bits[TAROT_CARD_COUNT] = {")
    for i in range(COUNT):
        data.append("  s_card_%02d," % i)
    data.append("};")
    cpath = os.path.join(OUT_DIR, "tarot_cards.c")
    with open(cpath, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(data) + "\n")
    print("写出 %s（%.2f MB）" % (cpath, os.path.getsize(cpath) / 1048576))

    # ── tarot_meaning.c ──
    def cstr(s):
        return '"' + s.replace("\\", "\\\\").replace('"', '\\"') + '"'

    m = ["""/**
 * @file tarot_meaning.c
 * @brief 78 张塔罗牌中文名与正/逆位释义。
 *
 * 由 tools/gen_tarot_assets.py 从 tools/tarot_meanings.txt 生成，勿手改
 * （改文案请改那个 txt 再重跑脚本）。牌序与 tarot_cards.c 一致。
 */
#include "tarot_meaning.h"
"""]
    for var, rows in (("tarot_name", names), ("tarot_up", ups), ("tarot_rev", revs)):
        m.append("const char *const %s[TAROT_MEANING_COUNT] = {" % var)
        for s in rows:
            m.append("  " + cstr(s) + ",")
        m.append("};")
        m.append("")
    with open(os.path.join(OUT_DIR, "tarot_meaning.c"), "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(m) + "\n")

    mh = """/**
 * @file tarot_meaning.h
 * @brief 塔罗牌名与正/逆位释义表（由 tools/gen_tarot_assets.py 生成）。
 */
#pragma once

#include "tarot_cards.h"

#define TAROT_MEANING_COUNT TAROT_CARD_COUNT

extern const char *const tarot_name[TAROT_MEANING_COUNT];
extern const char *const tarot_up[TAROT_MEANING_COUNT];
extern const char *const tarot_rev[TAROT_MEANING_COUNT];
"""
    with open(os.path.join(OUT_DIR, "tarot_meaning.h"), "w", encoding="utf-8", newline="\n") as f:
        f.write(mh)
    print("写出 main/tarot_meaning.c / .h")
    print("最长牌名 %d 字，最长正位 %d 字，最长逆位 %d 字"
          % (max(len(s) for s in names), max(len(s) for s in ups), max(len(s) for s in revs)))


if __name__ == "__main__":
    main()