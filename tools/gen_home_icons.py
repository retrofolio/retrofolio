import os
# -*- coding: utf-8 -*-
"""
主页四图标点阵生成脚本（#80）。

从一张 2x2 排列的图标截图（米白底、黑色像素风图标）裁出四象限，二值化后
等比缩放到 56x56 居中，生成 main/home_icons.h（1bpp，MSB first，bit=1 黑墨）。

用法：
    python tools/gen_home_icons.py <截图路径>

四象限与主页入口顺序对应：
    左上 钢笔   -> 写作   home_icon_write
    右上 叠书   -> 文库   home_icon_library
    左下 文件夹+上箭头 -> 导出 home_icon_export
    右下 齿轮   -> 设置   home_icon_settings
"""
import sys
from PIL import Image

T = 44
THRESH = 128
BYTES_PER_ROW = (T + 7) // 8

def main():
    src = sys.argv[1] if len(sys.argv) > 1 else os.path.expandvars(r"%USERPROFILE%\Desktop\ScreenShot_2026-11-15_191043_470.png")
    out = r'F:\esp32\typewriter-s3\main\home_icons.h'

    im = Image.open(src).convert('L')
    W, H = im.size
    px = im.load()
    mx, my = W // 2, H // 2
    boxes = [(0, 0, mx, my), (mx, 0, W, my), (0, my, mx, H), (mx, my, W, H)]
    names = ['write', 'library', 'export', 'settings']

    def crop_tight(box):
        x0, y0, x1, y1 = box
        xs, ys = [], []
        for y in range(y0, y1):
            for x in range(x0, x1):
                if px[x, y] < THRESH:
                    xs.append(x); ys.append(y)
        return min(xs), min(ys), max(xs) + 1, max(ys) + 1

    grids = []
    for name, box in zip(names, boxes):
        tb = crop_tight(box)
        x0, y0, x1, y1 = tb
        cw, ch = x1 - x0, y1 - y0
        scale = min(T / cw, T / ch)
        nw, nh = max(1, round(cw * scale)), max(1, round(ch * scale))
        crop = im.crop(tb).resize((nw, nh), Image.NEAREST)
        cp = crop.load()
        ox, oy = (T - nw) // 2, (T - nh) // 2
        grid = [[0] * T for _ in range(T)]
        for y in range(nh):
            for x in range(nw):
                if cp[x, y] < THRESH:
                    grid[oy + y][ox + x] = 1
        grids.append((name, grid))
        print(name, 'tight', cw, ch, '->', nw, nh, 'dots', sum(sum(r) for r in grid))

    lines = []
    lines.append('#pragma once')
    lines.append('/* 主页四个位图图标，由 tools/gen_home_icons.py 从截图二值化生成。')
    lines.append(' * 1bpp 点阵，MSB first，bit=1 为黑墨；每图标 %dx%d，每行 %d 字节。 */' % (T, T, BYTES_PER_ROW))
    lines.append('#define HOME_ICON_W %d' % T)
    lines.append('#define HOME_ICON_H %d' % T)
    lines.append('')
    for name, grid in grids:
        lines.append('static const uint8_t home_icon_%s[HOME_ICON_H * %d] = {' % (name, BYTES_PER_ROW))
        for row in grid:
            bytes_row = []
            for b in range(BYTES_PER_ROW):
                v = 0
                for bit in range(8):
                    x = b * 8 + bit
                    if x < T and row[x]:
                        v |= 0x80 >> bit
                bytes_row.append('0x%02x' % v)
            lines.append('    ' + ', '.join(bytes_row) + ',')
        lines.append('};')
        lines.append('')

    with open(out, 'w', encoding='utf-8', newline='\n') as f:
        f.write('\n'.join(lines))
    print('written', out)

if __name__ == '__main__':
    main()
