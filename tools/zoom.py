# -*- coding: utf-8 -*-
from PIL import Image, ImageDraw, ImageFont
import os
src = Image.open(os.path.expandvars(r"%LOCALAPPDATA%\Temp\cmp24.png"))
# 裁前 9 个字（x 150..366），整高
crop = src.crop((146, 0, 150+24*9, src.height))
crop.resize((crop.width*4, crop.height*4), Image.NEAREST).save(os.path.expandvars(r"%LOCALAPPDATA%\Temp\cmp24_zoom.png"))
print(crop.size)
