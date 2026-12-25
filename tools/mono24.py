# -*- coding: utf-8 -*-
from PIL import Image, ImageDraw, ImageFont
import os
SH_REG = os.path.expandvars(r"%LOCALAPPDATA%\Microsoft\Windows\Fonts\SourceHanSansCN-Regular.otf")
SH_MED = os.path.expandvars(r"%LOCALAPPDATA%\Microsoft\Windows\Fonts\SourceHanSansCN-Medium.otf")

def cell_mono(path, cp, box=24):
    f = ImageFont.truetype(path, box)
    m = f.getmask(chr(cp), mode="1")
    w, h = m.size
    cell = [[False]*box for _ in range(box)]
    ox, oy = (box-w)//2, (box-h)//2
    for r in range(h):
        for c in range(w):
            if m.getpixel((c, r)):
                yy, xx = oy+r, ox+c
                if 0 <= yy < box and 0 <= xx < box:
                    cell[yy][xx] = True
    return cell

TXT = "灰烬王：亚瑟　第五幕　红衣与白鹳"
W, LH, top = 720, 34, 6
rows = [("思源 Regular MONO24", SH_REG), ("思源 Medium MONO24", SH_MED)]
H = top + len(rows)*LH + 4
img = Image.new("L", (W, H), 255)
d = ImageDraw.Draw(img)
lab = ImageFont.truetype(SH_REG, 13)
for i,(name,p) in enumerate(rows):
    y = top + i*LH
    d.text((4, y+4), name, font=lab, fill=0)
    x = 170
    for chx in TXT:
        if chx == "　": x += 24; continue
        cell = cell_mono(p, ord(chx))
        for r in range(24):
            for c in range(24):
                if cell[r][c]: img.putpixel((x+c, y+2+r), 0)
        x += 24
img.save(os.path.expandvars(r"%LOCALAPPDATA%\Temp\mono24.png"))
img.resize((W*3, H*3), Image.NEAREST).save(os.path.expandvars(r"%LOCALAPPDATA%\Temp\mono24_3x.png"))
# 打印"灰"的字形矩阵看干净程度
for name,p in rows:
    c = cell_mono(p, ord("灰"))
    print("---", name)
    for r in range(24):
        print("".join("#" if v else "." for v in c[r]))
