from PIL import Image
import os
src = Image.open(os.path.expandvars(r"%LOCALAPPDATA%\Temp\cmp24.png"))
crop = src.crop((160, 0, 160+24*10, src.height))
crop.resize((crop.width*3, crop.height*3), Image.NEAREST).save(os.path.expandvars(r"%LOCALAPPDATA%\Temp\cmp24_zoom.png"))
print("zoom", crop.size)
