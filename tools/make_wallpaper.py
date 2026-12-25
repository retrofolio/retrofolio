#!/usr/bin/env python3
"""把任意图片转成 Retrofolio 锁屏壁纸能吃的 1bit PNG。

设备侧 wp_render() 只认这一种格式（wallpaper.c:220）：
    尺寸 792x272、位深 1、颜色类型 0（灰度）、压缩/滤波 0、无隔行、无调色板、无 alpha。
不满足就渲染失败、锁屏回退默认 logo——所以随手丢一张 jpg 进去是"能选到但显示不出来"。

用法：
    python make_wallpaper.py 输入图 [-o 输出.png] [--no-dither] [--gamma 1.0]
    python make_wallpaper.py 某目录/*.jpg -o 输出目录/     # 批量，保留原名

默认按 cover 裁切（等比放大到铺满 792x272，居中裁掉多余），不拉伸变形；
灰度后走 Floyd–Steinberg 抖动，1bit 下过渡最自然。--no-dither 走硬阈值，适合本来就是
黑白线条/文字的图，边缘更干净。
"""
import argparse
import os
import sys

from PIL import Image

W, H = 792, 272


def cover_resize(im):
    """等比放大到铺满 WxH 后居中裁切。"""
    iw, ih = im.size
    scale = max(W / iw, H / ih)
    nw, nh = max(W, int(round(iw * scale))), max(H, int(round(ih * scale)))
    im = im.resize((nw, nh), Image.LANCZOS)
    left = (nw - W) // 2
    top = (nh - H) // 2
    return im.crop((left, top, left + W, top + H))


def check_ihdr(path):
    """照设备侧的做法校验 PNG 头：只有 depth=1 / ctype=0 / interlace=0 才认。"""
    with open(path, "rb") as f:
        head = f.read(33)
    if head[:8] != b"\x89PNG\r\n\x1a\n":
        return False, "not png"
    if head[12:16] != b"IHDR":
        return False, "no IHDR"
    w = int.from_bytes(head[16:20], "big")
    h = int.from_bytes(head[20:24], "big")
    depth, ctype, _, _, inter = head[24], head[25], head[26], head[27], head[28]
    if (w, h) != (W, H):
        return False, f"size {w}x{h}"
    if not (depth == 1 and ctype == 0 and inter == 0):
        return False, f"depth={depth} ctype={ctype} interlace={inter}"
    return True, f"{w}x{h} depth={depth} ctype={ctype} interlace=0"


def convert(src, dst, dither=True, gamma=1.0):
    im = Image.open(src)
    if im.mode in ("RGBA", "LA", "P"):
        im = im.convert("RGBA")
        bg = Image.new("RGBA", im.size, (255, 255, 255, 255))
        im = Image.alpha_composite(bg, im)
    im = im.convert("RGB")
    im = cover_resize(im)
    g = im.convert("L")
    if gamma != 1.0:
        lut = [min(255, int(255 * ((i / 255) ** gamma))) for i in range(256)]
        g = g.point(lut)
    out = g.convert("1") if dither else g.point(lambda v: 255 if v > 128 else 0).convert("1")
    out.save(dst, "PNG", optimize=True)
    ok, info = check_ihdr(dst)
    return ok, info


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("inputs", nargs="+")
    ap.add_argument("-o", "--out", default=None)
    ap.add_argument("--no-dither", action="store_true")
    ap.add_argument("--gamma", type=float, default=1.0)
    a = ap.parse_args()

    files = []
    for p in a.inputs:
        if os.path.isdir(p):
            files += [os.path.join(p, f) for f in sorted(os.listdir(p))
                      if f.lower().endswith((".png", ".jpg", ".jpeg", ".bmp", ".webp", ".tif", ".tiff"))]
        else:
            files.append(p)

    outdir = a.out
    if outdir and len(files) > 1 and not os.path.isdir(outdir):
        os.makedirs(outdir, exist_ok=True)

    bad = 0
    for p in files:
        if outdir and (len(files) > 1 or os.path.isdir(outdir)):
            dst = os.path.join(outdir, os.path.splitext(os.path.basename(p))[0] + ".png")
        elif outdir:
            dst = outdir
        else:
            dst = os.path.splitext(p)[0] + "_wp.png"
        ok, info = convert(p, dst, not a.no_dither, a.gamma)
        tag = "OK " if ok else "BAD"
        print(f"{tag} {os.path.basename(p)} -> {dst}  [{info}]  {os.path.getsize(dst):,} B")
        bad += 0 if ok else 1
    if bad:
        print(f"!! {bad} 个文件头不合规，设备会渲染失败", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())