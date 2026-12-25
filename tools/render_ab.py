# -*- coding: utf-8 -*-
import io, struct
import os
from PIL import Image

def load(path):
    b = open(path, "rb").read()
    magic,ver,fam,px,cw,ch,aw,ah,cn,an = struct.unpack("<4sHBBBBBBII", b[:20])
    cps = struct.unpack("<%dH"%cn, b[24:24+2*cn])
    gl = b[24+2*cn:]
    bpc = (cw+7)//8
    abpc = (aw+7)//8
    ascii_off = cn*ch*bpc
    return dict(cw=cw,ch=ch,aw=aw,ah=ah,cps=cps,gl=gl,bpc=bpc,abpc=abpc,
                ascii_off=ascii_off, an=an)

def draw_text(img, F, s, x0, y0, lh, cjk_step=None):
    cw,ch,aw,ah,bpc,abpc = F['cw'],F['ch'],F['aw'],F['ah'],F['bpc'],F['abpc']
    cps=F['cps']; gl=F['gl']; aoff=F['ascii_off']
    px = img.load()
    x, y = x0, y0
    for chx in s:
        if chx == "\n":
            x = x0; y += lh; continue
        cp = ord(chx)
        if cp == 0x3000:
            x += cw; continue
        if cp < 0x7F:
            if cp == 0x20:
                x += aw//2 + 2; continue
            i = cp - 0x20
            off = aoff + i*ah*abpc
            gw, gh, gp, gb, go = aw, ah, abpc, gl, off
        else:
            if cp not in cps: x += cw; continue
            idx = cps.index(cp)
            gw, gh, gp, gb, go = cw, ch, bpc, gl, idx*ch*bpc
        for r in range(gh):
            for c in range(gw):
                byte = gb[go + r*gp + c//8]
                if (byte >> (7 - c%8)) & 1:
                    xx, yy = x + c, y + r
                    if 0 <= xx < img.width and 0 <= yy < img.height:
                        px[xx, yy] = 0
        x += gw
    return x

txt = ("灰烬王：亚瑟　　第五幕　红衣与白鹳\n"
       "二十年前那场火从北门烧到钟楼时，没有人想到王座会空着。\n"
       "The Throne stays cold, and the bells keep their silence.\n"
       "宁肯跪着活，也不肯站着死的人，最后都成了灰。")

W,H=792,272
for name,path,out in [("fzx","fonts_out/f0p24.bin",os.path.expandvars(r"%LOCALAPPDATA%\Temp\fz_24.png")),
                      ("zpix","fonts_out/f0p24_zpix.bin",os.path.expandvars(r"%LOCALAPPDATA%\Temp\zp_24.png"))]:
    F=load(path)
    im=Image.new("L",(W,H),255)
    draw_text(im,F,txt,8,8,36)
    im.save(out)
    print(name,"ok")
