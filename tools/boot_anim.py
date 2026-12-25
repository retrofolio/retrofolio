# -*- coding: utf-8 -*-
"""
开机动画预览生成器（# 待立项）。

方案：素材取自 main/font_splash.h 待机 logo 字模，按 4 列 x 5 行固定网格聚成
等大正方形粗块（块位贴原笔画骨架，r≈10、e≈11 块）。H1：整串方块按幂函数节奏
全局随机点亮，末帧满幅方块点阵字定格——全程同一套方块，不切细字模、不做过渡。

画布与真机同比例 792x272，白底黑块，1bpp 硬边。GIF 放大 2x 最近邻。
输出到 assets/boot_anim/。

用法：
  python tools/boot_anim.py            # 静态图 + H1 GIF
  python tools/boot_anim.py --static   # 只出静态方块字图
"""
import os, re, io, sys, argparse, random
from PIL import Image, ImageDraw

sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding="utf-8")
ROOT = os.path.dirname(os.path.abspath(__file__))
MAIN = os.path.join(ROOT, "..", "main")
HEADER = os.path.join(MAIN, "font_splash.h")
OUTDIR = os.path.join(ROOT, "..", "assets", "boot_anim")

SCR_W, SCR_H = 792, 272
CELL_W, CELL_H, ROW_BYTES, ADV = 41, 56, 6, 40
WORD = "retrofolio"
UNIQ = "retofli"
SCALE = 2

# 粗块聚合网格
BLOCK_COLS, BLOCK_ROWS, BLOCK_THRESH = 4, 5, 0.18
BLOCK_SIZE = 9
RAMP_K = 2.0          # 出场节奏幂次：k>1 前期慢、后期越来越快（凸函数）


def load_glyphs():
    text = io.open(HEADER, encoding="utf-8").read()
    m = re.search(r"splash_glyph\[SPLASH_COUNT\].*?\{(.*?)\};", text, re.S)
    if not m:
        raise SystemExit("未在 font_splash.h 找到 splash_glyph 块")
    data = bytes(int(x, 16) for x in re.findall(r"0x([0-9A-Fa-f]{2})", m.group(1)))
    expect = len(UNIQ) * CELL_H * ROW_BYTES
    if len(data) != expect:
        raise SystemExit(f"字模字节数不符：{len(data)} != {expect}")
    return [data[i * CELL_H * ROW_BYTES:(i + 1) * CELL_H * ROW_BYTES]
            for i in range(len(UNIQ))]


def ink(g, r, c):
    b = g[r * ROW_BYTES + c // 8]
    return bool(b & (1 << (7 - c % 8)))


def layout_origin():
    n = len(WORD)
    return (SCR_W - n * ADV) // 2, (SCR_H - CELL_H) // 2


def aggregate_blocks(glyphs):
    """固定网格聚成等大正方粗块，返回 [(cx, cy, size)]；块位贴原笔画骨架。"""
    order = [UNIQ.index(ch) for ch in WORD]
    x0, y0 = layout_origin()
    cw, ch = CELL_W / BLOCK_COLS, CELL_H / BLOCK_ROWS
    units = []
    for wi in range(len(WORD)):
        g = glyphs[order[wi]]
        for ry in range(BLOCK_ROWS):
            for cx in range(BLOCK_COLS):
                xA, xB = int(cx * cw), int((cx + 1) * cw)
                yA, yB = int(ry * ch), int((ry + 1) * ch)
                hit = tot = 0
                for r in range(yA, yB):
                    for c in range(xA, xB):
                        tot += 1
                        if ink(g, r, c):
                            hit += 1
                if tot and hit / tot >= BLOCK_THRESH:
                    units.append((x0 + wi * ADV + (xA + xB) // 2,
                                  y0 + (yA + yB) // 2, BLOCK_SIZE))
    return units


def ramp_times(n, seed, k=RAMP_K):
    """幂函数出场时刻：均匀随机排名 u，时刻 t=u^(1/k)。
    k>1 前期点亮少、后期集中补全，数量随进度越来越快。返回 0.05~0.95。"""
    rand = random.Random(seed)
    us = [rand.random() for _ in range(n)]
    return [0.05 + 0.80 * (u ** (1.0 / k)) for u in us]


def base_canvas():
    return Image.new("L", (SCR_W, SCR_H), 255)


def draw_unit(d, cx, cy, size):
    d.rectangle([cx - size // 2, cy - size // 2, cx + size // 2, cy + size // 2], fill=0)


def zoom(img):
    return img.resize((SCR_W * SCALE, SCR_H * SCALE), Image.NEAREST)


def save_gif(frames, name, durations, hold_last=2000):
    if len(durations) == len(frames) - 1:
        durations = durations + [hold_last]
    out = [zoom(f).convert("P", palette=Image.ADAPTIVE, colors=2) for f in frames]
    for f, ms in zip(out, durations):
        f.info["duration"] = ms
    path = os.path.join(OUTDIR, name)
    out[0].save(path, save_all=True, append_images=out[1:], duration=durations,
                loop=0, disposal=1, optimize=False)
    print("GIF ->", os.path.relpath(path, ROOT))


def block_image(units):
    img = base_canvas(); d = ImageDraw.Draw(img)
    for cx, cy, b in units:
        draw_unit(d, cx, cy, b)
    return img


def build_fade(units, k=RAMP_K, name="anim_H1_points_fade.gif",
               frames=22, frame_ms=110, hold_ms=2000, seed=3):
    """H1：方块全局随机点亮，末帧满幅方块字定格；全程同一套方块。
    k=2 幂节奏（前疏后密、越来越快）；k=1 匀速。"""
    times = ramp_times(len(units), seed, k=k)
    out, durs = [], []
    for f in range(frames):
        p = f / (frames - 1)
        img = base_canvas(); d = ImageDraw.Draw(img)
        for (cx, cy, b), t in zip(units, times):
            if t <= p:
                draw_unit(d, cx, cy, b)
        out.append(img); durs.append(frame_ms if f < frames - 1 else hold_ms)
    save_gif(out, name, durs, hold_last=hold_ms)


LEVELS = 3          # 真机局刷档位（帧数受限，硬切 3 档）


def export_header(units, seed=3):
    """按匀速随机出场顺序排序方块，分 LEVELS 档前缀，导出固件 C 头文件。"""
    n = len(units)
    times = ramp_times(n, seed, k=1.0)
    order = sorted(range(n), key=lambda i: times[i])
    ordered = [units[i] for i in order]
    counts = [round(n * (j + 1) / LEVELS) for j in range(LEVELS)]
    half = BLOCK_SIZE // 2

    lines = []
    lines.append("#pragma once")
    lines.append("#include <stdint.h>")
    lines.append(f"/* 开机动画方块（由 tools/boot_anim.py 自动生成，勿手改）。")
    lines.append(f"   {n} 个等大方块，按匀速出场顺序排列；分 {LEVELS} 档前缀点亮。 */")
    lines.append(f"#define BOOT_ANIM_BLOCKS {n}")
    lines.append(f"#define BOOT_ANIM_LEVELS {LEVELS}")
    lines.append(f"#define BOOT_ANIM_BLOCK_HALF {half}")
    lines.append("")
    lines.append("static const uint16_t boot_block_x[BOOT_ANIM_BLOCKS] = {")
    lines.append("    " + ", ".join(str(u[0]) for u in ordered))
    lines.append("};")
    lines.append("static const uint16_t boot_block_y[BOOT_ANIM_BLOCKS] = {")
    lines.append("    " + ", ".join(str(u[1]) for u in ordered))
    lines.append("};")
    lines.append("static const uint8_t boot_level_count[BOOT_ANIM_LEVELS] = {")
    lines.append("    " + ", ".join(str(c) for c in counts))
    lines.append("};")
    lines.append("")

    path = os.path.join(MAIN, "boot_anim_blocks.h")
    io.open(path, "w", encoding="utf-8").write("\n".join(lines))
    print("固件头文件 ->", os.path.relpath(path, ROOT), f" 档位数={counts}")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--static", action="store_true")
    args = ap.parse_args()
    os.makedirs(OUTDIR, exist_ok=True)
    glyphs = load_glyphs()
    units = aggregate_blocks(glyphs)
    print(f"粗块总数={len(units)}  块边长={BLOCK_SIZE}px")

    sp = os.path.join(OUTDIR, "logo_static.png")
    zoom(block_image(units)).save(sp)
    print("静态方块字 ->", os.path.relpath(sp, ROOT))

    export_header(units)
    if args.static:
        return

    # 定稿：匀速节奏，过程加速 1.25x（110/1.25=88ms/帧），末帧停 1.5s
    build_fade(units, k=1.0, name="anim_H1_points_fade.gif",
               frame_ms=88, hold_ms=1500)


if __name__ == "__main__":
    main()
