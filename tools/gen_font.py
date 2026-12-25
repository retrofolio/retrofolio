# -*- coding: utf-8 -*-
"""
ESP32 中文字库生成器（方案 A：旧字模原样保留 + 追加 GBK 常用子集新字）。

- 旧 6763 字：cp/pyid/rank 元数据与 glyph 点阵全部从备份 .bak 原样复用（原 FZXS24 旧模，
  不重渲，避免字体 ascent/descent 裁切造成的高度缺笔）。
- 新增：gitee char_base.json frequency <= 上限；排除已在库；限 CJK 基本区；
  拼音去声调对齐 400 音节表；剔除人工错音字 PY_DROP；雅黑渲染（FZX24 不覆盖 GBK 新字）。
- 新字渲染：32px 画布出雅黑 -> 按实际墨迹 bbox 裁剪 -> 贴入 24x24 居中 -> 阈值 128 二值化
  -> 每行 3 字节 MSB。
- 写回：整体按 cp 升序；新字 rank 排在旧字之后。

用法（沙箱 py3.13 + PIL）：
  python tools/gen_font.py --freq-max 4            # dry-run 统计 + 清单
  python tools/gen_font.py --freq-max 4 --write    # 重生成 main/font_cjk16x24.h
"""
import re, os, sys, io, json, argparse
from PIL import Image, ImageFont, ImageDraw

sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding="utf-8")
ROOT = r"F:\esp32\typewriter-s3\main"
FONT = os.path.join(ROOT, "font_cjk16x24.h")
BAK  = FONT + ".bak"
BASE = os.path.expandvars(r"%LOCALAPPDATA%\Doubao\User Data\Default\.doubao\agent_mode\workspace\.sessions\38453799406352898\agents\m_0cwekUd9Z3c\tmp\poly\char_base.json")
MSYH = r"C:\Windows\Fonts\msyh.ttc"
FZX  = os.path.join(os.path.dirname(os.path.abspath(__file__)), "fzx_pixel24.ttf")

TONE = {'ā':'a','á':'a','ǎ':'a','à':'a','ē':'e','é':'e','ě':'e','è':'e',
        'ī':'i','í':'i','ǐ':'i','ì':'i','ō':'o','ó':'o','ǒ':'o','ò':'o',
        'ū':'u','ú':'u','ǔ':'u','ù':'u','ǖ':'v','ǘ':'v','ǚ':'v','ǜ':'v','ü':'v'}
def norm(s): return "".join(TONE.get(c, c) for c in s)

# 人工剔除：char_base 拼音标注错误，规范音与表内音节不符，避免挂错音节。
PY_DROP = {
    "瞭", "峣", "琤", "瞋", "俵", "羑", "眊", "魆", "棁", "鹐", "膙", "烜",
}

def in_basic(c): return 0x4E00 <= c <= 0x9FFF

# 全角/中文标点：无拼音、不进候选检索，单独渲染雅黑点阵并入字库（#127-I3）。
# pyid/rank 占位 0；render 只按 cp 查 glyph，ime 不会对标点查音节。
PUNCT = [
    (0xFF0C, "，"), (0x3002, "。"), (0x3001, "、"),
    (0xFF1B, "；"), (0xFF1A, "："), (0xFF1F, "？"), (0xFF01, "！"),
    (0x201C, "“"), (0x201D, "”"), (0x2018, "‘"), (0x2019, "’"),
    (0xFF08, "（"), (0xFF09, "）"),
    (0x300A, "《"), (0x300B, "》"), (0x3008, "〈"), (0x3009, "〉"),
    (0x300C, "「"), (0x300D, "」"),
    (0x2026, "…"), (0x2014, "—"), (0xFF5E, "～"), (0x30FB, "・"),
]

def block(src, name):
    m = re.search(name + r"(?:\[[^\]]*\])+\s*=\s*\{(.*?)\};", src, re.S)
    return m.group(1) if m else ""

def parse_old():
    src = open(BAK, encoding="utf-8").read()
    cp   = [int(x, 16) for x in re.findall(r"0x[0-9a-fA-F]+", block(src, "cjk16_cp"))]
    pyid = [int(x) for x in re.findall(r"\d+", block(src, "cjk16_pyid"))]
    rank = [int(x) for x in re.findall(r"\d+", block(src, "cjk16_rank"))]
    gly  = [int(x, 16) for x in re.findall(r"0x[0-9a-fA-F]+", block(src, "cjk16_glyph"))]
    pys  = re.findall(r'"([a-z]+)"', block(src, "cjk16_py"))
    py_block = re.search(r"(static const char \*const cjk16_py\[[^\]]*\]\s*=\s*\{.*?\};)", src, re.S).group(1)
    old_glyph = {cp[i]: gly[i*72:(i+1)*72] for i in range(len(cp))}
    return cp, pyid, rank, old_glyph, pys, py_block

def load_new(rows, old_cp, pset, pid_of):
    added, skip_ext, skip_syl, skip_drop = [], 0, 0, 0
    for r in rows:
        ch = r["char"]; c = ord(ch)
        if c in old_cp: continue
        if ch in PY_DROP: skip_drop += 1; continue
        if r["frequency"] > args.freq_max: continue
        if not in_basic(c): skip_ext += 1; continue
        py = norm(r["pinyin"][0])
        if py not in pset: skip_syl += 1; continue
        added.append((r["frequency"], c, ch, py, pid_of[py]))
    added.sort(key=lambda x: (x[0], x[3], x[1]))
    return added, dict(ext=skip_ext, syl=skip_syl, drop=skip_drop)

def render_new(font, ch):
    """32px 画布渲染 -> 阈值二值化 -> 按墨迹行列裁剪 -> 24x24 居中打包。返回 (72字节, 墨点数)。"""
    S = 32
    img = Image.new('L', (S, S), 255)
    d = ImageDraw.Draw(img)
    d.text((4, 4), ch, font=font, fill=0)
    px = img.load()
    # 先二值化，再按真正墨迹行列取 bbox（避免抗锯齿浅灰撑大边界）
    rows = [r for r in range(S) for c in range(S) if px[c, r] < 128]
    cols = [c for c in range(S) for r in range(S) if px[c, r] < 128]
    if not rows: return None, 0
    r0, r1, c0, c1 = min(rows), max(rows), min(cols), max(cols)
    crop = img.crop((c0, r0, c1+1, r1+1))
    w, h = crop.size
    if w > 24 or h > 24:
        scale = min(24/w, 24/h)
        crop = crop.resize((max(1, round(w*scale)), max(1, round(h*scale))))
        w, h = crop.size
    canvas = Image.new('L', (24, 24), 255)
    canvas.paste(crop, ((24-w)//2, (24-h)//2))
    cp = canvas.load()
    out, ink = [], 0
    for r in range(24):
        b0=b1=b2=0
        for c in range(24):
            if cp[c, r] < 128:
                ink += 1
                byte, bit = divmod(c, 8); bit = 7-bit
                if byte == 0: b0 |= 1 << bit
                elif byte == 1: b1 |= 1 << bit
                else: b2 |= 1 << bit
        out += [b0, b1, b2]
    return out, ink

def _pack24(canvas):
    """24x24 灰度图 -> 72 字节 MSB 点阵；返回 (bytes, 墨点数)。"""
    cp = canvas.load()
    out, ink = [], 0
    for r in range(24):
        b0=b1=b2=0
        for c in range(24):
            if cp[c, r] < 128:
                ink += 1
                byte, bit = divmod(c, 8); bit = 7-bit
                if byte == 0: b0 |= 1 << bit
                elif byte == 1: b1 |= 1 << bit
                else: b2 |= 1 << bit
        out += [b0, b1, b2]
    return out, ink

def render_punct_fzx(font, ch):
    """方正像素24：24px 画布直出（像素字体不再缩放），返回 (72字节, 墨点数)。"""
    img = Image.new('L', (24, 24), 255)
    d = ImageDraw.Draw(img)
    d.text((0, 0), ch, font=font, fill=0)
    return _pack24(img)

def render_punct(font, ch):
    """标点兜底（雅黑）：不做 bbox 裁剪，整格 32->24 等比缩放，保留字体原生基线/象限位置。"""
    S = 32
    img = Image.new('L', (S, S), 255)
    d = ImageDraw.Draw(img)
    d.text((4, 4), ch, font=font, fill=0)
    cv = img.resize((24, 24), Image.LANCZOS)
    return _pack24(cv)

def main():
    global args
    ap = argparse.ArgumentParser()
    ap.add_argument("--freq-max", type=int, default=4)
    ap.add_argument("--write", action="store_true")
    args = ap.parse_args()

    cp, pyid, rank, old_glyph, pys, py_block = parse_old()
    old_cp = set(cp); pset = set(pys); pid_of = {s: i for i, s in enumerate(pys)}
    OLD_N = len(cp)

    rows = []
    for line in io.open(BASE, encoding="utf-8"):
        line = line.strip().rstrip(",")
        if line: rows.append(json.loads(line))

    added, skip = load_new(rows, old_cp, pset, pid_of)
    font = ImageFont.truetype(MSYH, 24)
    fzx  = ImageFont.truetype(FZX, 24)

    # 记录：cp, pyid, rank, ch, py, freq(旧=-1), glyph
    rec = []
    for i in range(OLD_N):
        rec.append([cp[i], pyid[i], rank[i], chr(cp[i]), pys[pyid[i]], -1, old_glyph[cp[i]]])
    empty = []
    for k, (fq, c, ch, py, pid) in enumerate(added):
        g, ink = render_new(font, ch)
        if g is None or ink == 0:
            empty.append(ch); continue
        rec.append([c, pid, OLD_N + k, ch, py, fq, g])

    # 全角/中文标点：优先方正像素24（与正文同源、笔画饱满），缺字回退雅黑；pyid/rank 占位。
    punct_n = 0
    for c, ch in PUNCT:
        if c in old_cp: continue
        g, ink = render_punct_fzx(fzx, ch)
        if g is None or ink == 0:
            g, ink = render_punct(font, ch)   # 方正缺字（如片假名中点）回退雅黑
        if g is None or ink == 0:
            empty.append(ch); continue
        rec.append([c, 0, 0, ch, "", -1, g])
        punct_n += 1

    rec.sort(key=lambda x: x[0])
    NEW_N = len(rec) - OLD_N
    print(f"旧字 {OLD_N}；新增 {NEW_N}（其中标点 {punct_n}）；合并 {len(rec)} 字")
    print(f"跳过: 非基本区 {skip['ext']}，音节表外 {skip['syl']}，错音剔除 {skip['drop']}")
    print(f"渲染空 mask {len(empty)}: {''.join(empty)[:40]}")
    print(f"glyph 体积 {len(rec)*72} 字节；+{NEW_N*72}B")

    cl = io.open(os.path.expandvars(r"%LOCALAPPDATA%\Doubao\User Data\Default\.doubao\agent_mode\workspace\.sessions\38453799406352898\agents\m_0cwekUd9Z3c\tmp\poly\gap_add.txt"), "w", encoding="utf-8")
    for fq, c, ch, py, pid in added:
        cl.write(f"f{fq} {ch} {py}\n")
    cl.close()

    if not args.write:
        print("dry-run，未写盘。加 --write 重生成字库头文件。")
        return

    def hex2(x): return "0x%02X" % x
    L = []
    L.append("#pragma once")
    L.append("#include <stdint.h>")
    L.append("")
    L.append(f"/* 中文 24x24 点阵，共 {len(rec)} 字（旧 {OLD_N} 沿用 FZXS24 旧模 + 新增 {NEW_N} 雅黑），按 Unicode 码位升序。")
    L.append("   每字 24 行；每行 3 字节：byte0=列0..7, byte1=列8..15, byte2=列16..23(bit7=左)。位=1 为墨点(黑)。")
    L.append("   cjk16_pyid 为拼音下标，进 cjk16_py 取无声调小写音节。 */")
    L.append("#define CJK16_W 24")
    L.append("#define CJK16_H 24")
    L.append(f"#define CJK16_COUNT {len(rec)}")
    L.append("#define CJK16_PY_COUNT 400")
    L.append("")

    L.append("static const uint16_t cjk16_cp[CJK16_COUNT] = {")
    for i in range(0, len(rec), 12):
        L.append("    " + ", ".join("0x%04X" % r[0] for r in rec[i:i+12]) + ",")
    L.append("};"); L.append("")
    L.append("static const uint16_t cjk16_pyid[CJK16_COUNT] = {")
    for i in range(0, len(rec), 16):
        L.append("    " + ", ".join(str(r[1]) for r in rec[i:i+16]) + ",")
    L.append("};"); L.append("")
    L.append("static const uint16_t cjk16_rank[CJK16_COUNT] = {")
    for i in range(0, len(rec), 16):
        L.append("    " + ", ".join(str(r[2]) for r in rec[i:i+16]) + ",")
    L.append("};"); L.append("")
    L.append(py_block); L.append("")
    L.append("static const uint8_t cjk16_glyph[CJK16_COUNT][72] = {")
    for r in rec:
        g = ", ".join(hex2(b) for b in r[6])
        L.append(f"    {{ {g} }}, // U+{r[0]:04X} '{r[3]}' {r[4]} rk{r[2]}")
    L.append("};"); L.append("")

    io.open(FONT, "w", encoding="utf-8", newline="\n").write("\n".join(L))
    print(f"已写回 {FONT}，{len(rec)} 字。")

if __name__ == "__main__":
    main()
