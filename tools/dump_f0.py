import io, struct, re, zlib
from PIL import ImageFont, Image, ImageDraw
f=ImageFont.truetype("fonts/fzx_pixel24.ttf",24)
try:
    print("family:", f.getname())
except Exception as e:
    print("getname fail", e)
# 读 f0p24.bin 头部
b=open("fonts_out/f0p24.bin","rb").read()
magic,ver,fam,px,cw,ch,aw,ah,cn,an = struct.unpack("<4sHBBBBBBII", b[:20])
print(magic,ver,fam,px,cw,ch,aw,ah,cn,an)
cps=struct.unpack("<%dH"%cn, b[24:24+2*cn])
gl=b[24+2*cn:]
bpc=(cw+7)//8
def glyph(cp):
    i=cps.index(cp)
    off=i*ch*bpc
    rows=[]
    for r in range(ch):
        line=""
        for c in range(cw):
            byte=gl[off+r*bpc+c//8]
            line += "#" if (byte>>(7-c%8))&1 else "."
        rows.append(line)
    return rows
for cp in (0x738B,):
    print("--- f0p24.bin U+%04X ---"%cp)
    print("\n".join(glyph(cp)))
