# -*- coding: utf-8 -*-
"""24 号字候选对比：现行方正像素24 / 方舟像素12x2 / 缝合像素12x2 / Zpix12x2 / 思源黑体24。
同时统计各字体对固件 7811 码位的覆盖。"""
import io, re, os, struct
from PIL import Image, ImageDraw, ImageFont

LIB = os.path.expandvars(r"%USERPROFILE%\字体库")
MAIN = r"F:\esp32\typewriter-s3\main"
OUT = os.path.expandvars(r"%LOCALAPPDATA%\Temp\cmp24.png")
SH_REG = os.path.expandvars(r"%LOCALAPPDATA%\Microsoft\Windows\Fonts\SourceHanSansCN-Regular.otf")
SH_MED = os.path.expandvars(r"%LOCALAPPDATA%\Microsoft\Windows\Fonts\SourceHanSansCN-Medium.otf")
SH_BOLD = os.path.expandvars(r"%LOCALAPPDATA%\Microsoft\Windows\Fonts\SourceHanSansCN-Bold.otf")


def parse_bdf(path):
    lines = io.open(path, encoding="latin-1").read().split("\n")
    chars = {}
    i, n, cur = 0, len(lines), None
    while i < n:
        L = lines[i].strip()
        if L.startswith("ENCODING "):
            cur = int(L.split()[1])
        elif L.startswith("BBX ") and cur is not None:
            w, h, xo, yo = [int(t) for t in L.split()[1:5]]
            j = i + 2
            rows = []
            while j < n and not lines[j].strip().startswith("ENDCHAR"):
                if lines[j].strip():
                    rows.append(lines[j].strip())
                j += 1
            chars[cur] = (w, h, xo, yo, rows)
            cur = None
            i = j
        i += 1
    return chars


def bdf_mask(chars, cp):
    w, h, xo, yo, rows = chars[cp]
    if w <= 0 or h <= 0:
        return None
    m = [[False] * w for _ in range(h)]
    for r, hr in enumerate(rows[:h]):
        vals = [int(hr[k:k + 2], 16) for k in range(0, len(hr) - 1, 2)]
        for c in range(min(w, len(vals) * 8)):
            if (vals[c // 8] >> (7 - c % 8)) & 1:
                m[r][c] = True
    return w, h, xo, yo, m


def cell_12x2(chars, cp, box=24):
    """12px 位图 -> 2x 最近邻 -> 24x24 格子，底对齐留 2px。"""
    g = bdf_mask(chars, cp)
    cell = [[False] * box for _ in range(box)]
    if not g:
        return cell
    w, h, xo, yo, m = g
    W2, H2 = w * 2, h * 2
    x = (box - W2) // 2
    y = box - 2 - H2
    if y < 0:
        y = 0
    for r in range(h):
        for c in range(w):
            if not m[r][c]:
                continue
            for dy in range(2):
                for dx in range(2):
                    yy, xx = y + r * 2 + dy, x + c * 2 + dx
                    if 0 <= yy < box and 0 <= xx < box:
                        cell[yy][xx] = True
    return cell


def cell_vec(path, cp, box=24):
    """矢量字体 24px 渲染 -> 阈值二值 -> bbox 居中。"""
    try:
        f = ImageFont.truetype(path, box)
    except Exception:
        f = ImageFont.truetype(path, box, index=0)
    S = box + 12
    im = Image.new("L", (S, S), 255)
    ImageDraw.Draw(im).text((6, 4), chr(cp), font=f, fill=0)
    px = im.load()
    xs = [c for c in range(S) for r in range(S) if px[c, r] < 128]
    ys = [r for r in range(S) for c in range(S) if px[c, r] < 128]
    cell = [[False] * box for _ in range(box)]
    if not xs:
        return cell
    crop = im.crop((min(xs), min(ys), max(xs) + 1, max(ys) + 1))
    cw, chh = crop.size
    if cw > box or chh > box:
        s = min(box / cw, box / chh)
        crop = crop.resize((max(1, round(cw * s)), max(1, round(chh * s))), Image.LANCZOS)
        cw, chh = crop.size
    ox, oy = (box - cw) // 2, (box - chh) // 2
    p2 = crop.load()
    for r in range(chh):
        for c in range(cw):
            if p2[c, r] < 128:
                cell[oy + r][ox + c] = True
    return cell


def cell_mono(path, cp, box=24):
    """矢量字体 24px MONO（FreeType 无抗锯齿）渲染 -> 纯二值点阵，边缘比阈值法干净。"""
    f = ImageFont.truetype(path, box)
    m = f.getmask(chr(cp), mode="1")
    w, h = m.size
    cell = [[False] * box for _ in range(box)]
    ox, oy = (box - w) // 2, (box - h) // 2
    for r in range(h):
        for c in range(w):
            if m.getpixel((c, r)):
                yy, xx = oy + r, ox + c
                if 0 <= yy < box and 0 <= xx < box:
                    cell[yy][xx] = True
    return cell


def load_f0():
    b = open(os.path.join(r"F:\esp32\typewriter-s3\tools\fonts_out", "f0p24.bin"), "rb").read()
    magic, ver, fam, px, cw, ch, aw, ah, cn, an = struct.unpack("<4sHBBBBBBII", b[:20])
    cps = struct.unpack("<%dH" % cn, b[24:24 + 2 * cn])
    gl = b[24 + 2 * cn:]
    bpc = (cw + 7) // 8
    return cps, gl, cw, ch, bpc


def cell_f0(cp):
    cps, gl, cw, ch, bpc = F0
    if cp not in cps:
        return [[False] * 24 for _ in range(24)]
    off = cps.index(cp) * ch * bpc
    return [[bool((gl[off + r * bpc + c // 8] >> (7 - c % 8)) & 1) for c in range(24)] for r in range(ch)]


src = io.open(os.path.join(MAIN, "font_cjk16x24.h"), encoding="utf-8").read()
m = re.search(r"cjk16_cp\[CJK16_COUNT\]\s*=\s*\{(.*?)\};", src, re.S)
NEED = [int(x, 16) for x in re.findall(r"0x[0-9a-fA-F]+", m.group(1))]

ZP = parse_bdf(os.path.join(LIB, "zpix.bdf"))
AK = parse_bdf(os.path.join(LIB, "ark12.bdf"))
FU = parse_bdf(os.path.join(LIB, "fusion12.bdf"))
F0 = load_f0()

def cov(chars):
    miss = [c for c in NEED if c not in chars]
    return len(NEED) - len(miss), miss

print("内置需要 %d 码位" % len(NEED))
for name, ch in (("Zpix", ZP), ("方舟像素 Ark", AK), ("缝合像素 Fusion", FU)):
    ok, miss = cov(ch)
    print("  %-14s 覆盖 %d/%d  缺 %d  %s" % (name, ok, len(NEED), len(miss),
                                            " ".join("U+%04X" % c for c in miss[:8])))

# 思源覆盖（读 cmap）
def cov_ttf(path):
    try:
        from fontTools.ttLib import TTFont
        tt = TTFont(path, fontNumber=0, lazy=True)
        cmap = set()
        for t in tt["cmap"].tables:
            if t.isUnicode():
                cmap |= set(t.cmap.keys())
        tt.close()
        miss = [c for c in NEED if c not in cmap]
        return len(NEED) - len(miss), miss
    except Exception as e:
        return -1, []

for name, p in (("思源黑体 Regular", SH_REG), ("思源黑体 Medium", SH_MED)):
    ok, miss = cov_ttf(p)
    print("  %-14s 覆盖 %s  缺 %d" % (name, ok, len(miss)))

# ── 渲染 ─────────────────────────────────────────────
TXT = "灰烬王：亚瑟　第五幕　红衣与白鹳　二十年前那场火从北门烧到钟楼"
ROWS = [
    ("现行·方正像素24", lambda cp: cell_f0(cp)),
    ("缝合像素 12×2", lambda cp: cell_12x2(FU, cp)),
    ("方舟像素 12×2", lambda cp: cell_12x2(AK, cp)),
    ("Zpix 12×2", lambda cp: cell_12x2(ZP, cp)),
    ("思源黑体 Regular MONO24", lambda cp: cell_mono(SH_REG, cp)),
    ("思源黑体 Medium MONO24", lambda cp: cell_mono(SH_MED, cp)),
]

W = 960
LH = 44
top = 10
H = top + len(ROWS) * LH + 10
img = Image.new("L", (W, H), 255)
d = ImageDraw.Draw(img)
lab = ImageFont.truetype(SH_REG, 13)
for i, (name, fn) in enumerate(ROWS):
    y = top + i * LH
    d.text((4, y + 10), name, font=lab, fill=0)
    x = 208
    for chx in TXT:
        if chx == "　":
            x += 24
            continue
        cell = fn(ord(chx))
        for r in range(24):
            for c in range(24):
                if cell[r][c]:
                    img.putpixel((x + c, y + 12 + r), 0)
        x += 24
        if x > W - 30:
            break
img.save(OUT)
img.resize((W * 2, H * 2), Image.NEAREST).save(OUT.replace(".png", "_2x.png"))
print("saved", OUT)
