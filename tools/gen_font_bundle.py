# -*- coding: utf-8 -*-
"""
写作页多字体/多字号 SD 字库 bundle 生成器。

板上侧格式（与 main/font_provider.c 同口径）：
  Header 24B（小端）：
    0..3  magic "FNTF"
    4..5  version u16 = 1
    6     family u8
    7     size_px u8
    8     cjk_w, 9 cjk_h, 10 ascii_w, 11 ascii_h
    12..15 cjk_n u32
    16..19 ascii_n u32
    20..23 crc32 u32（zlib 口径，校验 body = header 之后全部字节）
  Body：
    CJK cp 段：cjk_n × u16（升序）
    CJK glyph 段：cjk_n × cjk_h × bpc_cjk
    ASCII glyph 段：ascii_n × ascii_h × bpc_ascii（索引 0 = 0x20）
  每字 bpc = ceil(w/8)，每行 bit7=左，位=1 墨点。

字框规格（对齐板上 SPEC）：
  20 档：CJK 20x20，ASCII 10x20
  24 档：CJK 24x24，ASCII 12x24（默认档，内置旧模兜底）
  28 档：CJK 28x28，ASCII 14x28

用法（系统 py3.13 + PIL）：
  python tools/gen_font_bundle.py            # 渲染并写到 tools/fonts_out/
  python tools/gen_font_bundle.py --check    # 仅统计缺字，不写盘
"""
import re, os, sys, io, struct, zlib, argparse
from PIL import Image, ImageFont, ImageDraw

sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding="utf-8")

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
MAIN = os.path.join(ROOT, "main")
FONTDIR = os.path.join(ROOT, "tools", "fonts")
OUTDIR = os.path.join(ROOT, "tools", "fonts_out")
CJK_HDR = os.path.join(MAIN, "font_cjk16x24.h")

# 字号档规格：cjk_px, ascii_w（ascii_h = cjk_px）。
SIZE_20 = (20, 10)
SIZE_24 = (24, 12)
SIZE_28 = (28, 14)

# 字体族：SD bundle 族号, 键名, 字源候选（按顺序兜底）, 允许字号档列表。
# #374 筛选：移除雅黑粗(f1)；方正点阵(f0)只保留 24；鸿蒙黑/华文中宋/粗黑宋三档全留。
FAMILIES = [
    (0, "fzx",    [os.path.join(FONTDIR, "fzx_pixel24.ttf"),
                   r"C:\Windows\Fonts\msyh.ttc"], [SIZE_24]),
    (2, "heihm",  [r"C:\Windows\Fonts\HarmonyOS_Sans_SC_Bold.ttf"],
                   [SIZE_20, SIZE_24, SIZE_28]),
    (3, "zhsong", [r"C:\Windows\Fonts\STZHONGS.TTF",
                   r"C:\Windows\Fonts\simsun.ttc",
                   r"C:\Windows\Fonts\msyh.ttc"],
                  [SIZE_20, SIZE_24, SIZE_28]),
    (4, "cuheisong", [r"C:\Windows\Fonts\方正粗黑宋简体.ttf"],
                  [SIZE_20, SIZE_24, SIZE_28]),
]

ASCII_FIRST = 0x20
ASCII_LAST   = 0x7E
VERSION = 1


def parse_cjk_cps():
    """从内置中文字库头文件解析 cjk16_cp 码位列表（已升序）。"""
    src = io.open(CJK_HDR, encoding="utf-8").read()
    m = re.search(r"cjk16_cp\[CJK16_COUNT\]\s*=\s*\{(.*?)\};", src, re.S)
    if not m:
        raise SystemExit("未找到 cjk16_cp 数组")
    return [int(x, 16) for x in re.findall(r"0x[0-9a-fA-F]+", m.group(1))]


def pack_glyph(mask, w, h):
    """灰度 mask -> MSB 点阵字节，每行 bpc=ceil(w/8)。"""
    bpc = (w + 7) // 8
    out = bytearray()
    for r in range(h):
        row = [0] * bpc
        for c in range(w):
            if mask[c, r] < 128:
                byte, bit = divmod(c, 8)
                bit = 7 - bit
                row[byte] |= 1 << bit
        out += bytes(row)
    return bytes(out)


def render_one(path, ch, box_w, box_h):
    """大画布渲染 -> 二值化 -> bbox 裁剪 -> 等比缩入框内 -> 居中打包。空 mask 返回 None。"""
    try:
        font = ImageFont.truetype(path, box_h)
    except Exception:
        return None
    S = box_h + 10
    img = Image.new("L", (S, S), 255)
    d = ImageDraw.Draw(img)
    d.text((5, 4), ch, font=font, fill=0)
    px = img.load()
    rows = [r for r in range(S) for c in range(S) if px[c, r] < 128]
    if not rows:
        return None
    cols = [c for c in range(S) for r in range(S) if px[c, r] < 128]
    crop = img.crop((min(cols), min(rows), max(cols) + 1, max(rows) + 1))
    w, h = crop.size
    if w > box_w or h > box_h:
        sc = min(box_w / w, box_h / h)
        crop = crop.resize((max(1, round(w * sc)), max(1, round(h * sc))), Image.LANCZOS)
        w, h = crop.size
    canvas = Image.new("L", (box_w, box_h), 255)
    canvas.paste(crop, ((box_w - w) // 2, (box_h - h) // 2))
    return pack_glyph(canvas.load(), box_w, box_h)


def render_any(paths, ch, bw, bh):
    for p in paths:
        if not os.path.exists(p):
            continue
        g = render_one(p, ch, bw, bh)
        if g:
            return g
    return None


def render_ascii_one(path, ch, box_w, box_h):
    """拉丁字母固定基线渲染（#383）：水平按单字墨迹 bbox 裁剪；垂直按字体基线对齐贴入
    框内，不做独立 bbox 居中，也不把整行行高纵向压进框高——后者会用 LANCZOS 重采样
    笔画边缘，把边缘压得一边粗一边细。上伸(b/d/h)、下伸(g/p/y) 与普通字母共享同一基线。"""
    try:
        font = ImageFont.truetype(path, box_h)
    except Exception:
        return None
    ascent, descent = font.getmetrics()
    pad = 4
    S = box_h + 2 * pad
    img = Image.new("L", (S, S), 255)
    ImageDraw.Draw(img).text((pad, pad), ch, font=font, fill=0)
    px = img.load()
    cols = [c for c in range(S) for r in range(S) if px[c, r] < 128]
    rows = [r for r in range(S) for c in range(S) if px[c, r] < 128]
    if not cols:
        return None
    c0, c1, r0, r1 = min(cols), max(cols), min(rows), max(rows)
    crop = img.crop((c0, r0, c1 + 1, r1 + 1))
    w, h = crop.size
    base_src = pad + ascent - r0          # 基线在裁剪图内的行
    base_dst = box_h - 3                   # 框内基线行（留 3 行给下伸尾巴）
    y = base_dst - base_src
    if h > box_h:                          # 字身总高超框才等比缩，正常不压笔画
        sc = box_h / h
        crop = crop.resize((max(1, round(w * sc)), box_h), Image.LANCZOS)
        y = 0
    if y < 0:
        y = 0
    canvas = Image.new("L", (box_w, box_h), 255)
    canvas.paste(crop, ((box_w - crop.size[0]) // 2, y))
    return pack_glyph(canvas.load(), box_w, box_h)


def render_ascii_any(paths, ch, bw, bh):
    for p in paths:
        if not os.path.exists(p):
            continue
        g = render_ascii_one(p, ch, bw, bh)
        if g:
            return g
    return None


def build_bundle(fam_id, fam_name, paths, sz_idx, px, aw, cjk_cps, write):
    ah = px
    bpc_cjk = (px + 7) // 8
    bpc_ascii = (aw + 7) // 8

    cjk_entries = []   # (cp, glyph)
    miss_cjk = []
    for cp in cjk_cps:
        g = render_any(paths, chr(cp), px, px)
        if g is None:
            miss_cjk.append(cp)
        else:
            cjk_entries.append((cp, g))

    ascii_glyphs = []
    miss_ascii = []
    for cp in range(ASCII_FIRST, ASCII_LAST + 1):
        g = render_ascii_any(paths, chr(cp), aw, ah)
        if g is None:
            miss_ascii.append(cp)
            g = bytes(ah * bpc_ascii)  # 空槽位，板上回退内置
        ascii_glyphs.append(g)

    cjk_n = len(cjk_entries)
    ascii_n = len(ascii_glyphs)

    body = bytearray()
    for cp, _ in cjk_entries:
        body += struct.pack("<H", cp)
    for _, g in cjk_entries:
        body += g
    for g in ascii_glyphs:
        body += g

    crc = zlib.crc32(bytes(body)) & 0xFFFFFFFF
    head = struct.pack("<4sHBBBBBBII",
                       b"FNTF", VERSION, fam_id, px,
                       px, px, aw, ah, cjk_n, ascii_n)
    head += struct.pack("<I", crc)
    blob = head + bytes(body)

    size_kb = len(blob) / 1024
    print(f"  fam{fam_id} {fam_name:<7} px{px}: CJK {cjk_n}/{len(cjk_cps)}"
          f"  缺CJK {len(miss_cjk)}  缺ASCII {len(miss_ascii)}  {size_kb:.1f} KB")

    if write:
        os.makedirs(OUTDIR, exist_ok=True)
        out = os.path.join(OUTDIR, f"f{fam_id}p{px}.bin")
        io.open(out, "wb").write(blob)

    return len(miss_cjk), len(miss_ascii)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--check", action="store_true", help="只统计缺字，不写盘")
    args = ap.parse_args()

    cjk_cps = parse_cjk_cps()
    print(f"内置中文码位 {len(cjk_cps)}；ASCII {ASCII_LAST - ASCII_FIRST + 1} 字")

    total_miss = 0
    for fam_id, fam_name, paths, sizes in FAMILIES:
        for px, aw in sizes:
            mc, ma = build_bundle(fam_id, fam_name, paths, 0, px, aw,
                                  cjk_cps, write=not args.check)
            total_miss += mc + ma

    if args.check:
        print(f"\n[--check] 未写盘；合计缺字槽位 {total_miss}。")
    else:
        print(f"\n已输出到 {OUTDIR}")
        print("拷到 SD 卡 /sdcard/fonts/ 目录；板上按 f<族>p<字号>.bin 读取（8.3 短名，适配未开 LFN 的 FATFS），缺字自动回退内置。")


if __name__ == "__main__":
    main()
