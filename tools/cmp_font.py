import io, os
from PIL import Image, ImageDraw, ImageFont

BDF=os.path.expandvars(r"%USERPROFILE%\字体库\zpix.bdf")
lines=io.open(BDF,encoding="latin-1").read().split("\n")
chars={}
i=0; n=len(lines); cur=None
while i<n:
    L=lines[i].strip()
    if L.startswith("ENCODING "): cur=int(L.split()[1])
    elif L.startswith("BBX ") and cur is not None:
        w,h,xo,yo=[int(t) for t in L.split()[1:5]]
        j=i+1; rows=[]
        j+=1
        while j<n and not lines[j].strip().startswith("ENDCHAR"):
            if lines[j].strip(): rows.append(lines[j].strip())
            j+=1
        chars[cur]=(w,h,xo,yo,rows); cur=None; i=j
    i+=1

def glyph_img(cp):
    w,h,xo,yo,rows=chars[cp]
    bpc=(w+7)//8
    im=Image.new("L",(w,h),255)
    px=im.load()
    for r,hr in enumerate(rows):
        vals=[int(hr[k:k+2],16) for k in range(0,len(hr),2)]
        for c in range(w):
            byte=vals[c//8]
            if (byte>>(7-c%8))&1: px[c,r]=0
    return im

def zpix_line(s, h=24):
    ims=[]
    for ch in s:
        cp=ord(ch)
        if cp in chars and chars[cp][0]>0:
            g=glyph_img(cp)
            g2=g.resize((g.width*2,g.height*2), Image.NEAREST)
            cell=Image.new("L",(24,24),255)
            cell.paste(g2, ((24-g2.width)//2 + (0 if g2.width==24 else 0), (24-g2.height)//2))
            ims.append((cell, g.width*2))
        else:
            cell=Image.new("L",(24,24),255); ims.append((cell,24))
    return ims

txt="王座 灰烬王：亚瑟 宁"
fzx=ImageFont.truetype("fonts/fzx_pixel24.ttf",24)
W=len(txt)*26+20
img=Image.new("L",(W,120),255); d=ImageDraw.Draw(img)
d.text((10,10), txt, font=fzx, fill=0)
x=10
for ch in txt:
    if ch==" ":
        x+=12; continue
    cell,_=zpix_line(ch)[0]
    img.paste(cell,(x,66)); x+=26
img.resize((img.width*3, img.height*3), Image.NEAREST).save(os.path.expandvars(r"%LOCALAPPDATA%\Temp\zpix_vs_fzx.png"))
print("ok")
