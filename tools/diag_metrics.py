# -*- coding: utf-8 -*-
from PIL import ImageFont
import os

FONTS = {
    "fzx":  r"F:\esp32\typewriter-s3\tools\fonts\fzx_pixel24.ttf",
    "hm":   r"C:\Windows\Fonts\HarmonyOS_Sans_SC_Bold.ttf",
    "song": r"C:\Windows\Fonts\STZHONGS.TTF",
    "cuhei":r"C:\Windows\Fonts\方正粗黑宋简体.ttf",
}
for name, p in FONTS.items():
    if not os.path.exists(p):
        print(name, "missing", p); continue
    for sz in (20, 24, 28):
        f = ImageFont.truetype(p, sz)
        a, d = f.getmetrics()
        print(f"{name:6} sz={sz} ascent={a:2d} descent={d:2d} line_h={a+d:2d}")
    print()
