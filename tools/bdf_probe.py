import io, re, os, collections
BDF=os.path.expandvars(r"%USERPROFILE%\字体库\zpix.bdf")
lines=io.open(BDF,encoding="latin-1").read().split("\n")
chars={}
i=0
n=len(lines)
cur=None
while i<n:
    L=lines[i].strip()
    if L.startswith("ENCODING "):
        cur=int(L.split()[1])
    elif L.startswith("BBX ") and cur is not None:
        w,h,xo,yo=[int(t) for t in L.split()[1:5]]
        # 读 BITMAP
        j=i+1
        hexrows=[]
        assert lines[j].strip()=="BITMAP", lines[j]
        j+=1
        while j<n and not lines[j].strip().startswith("ENDCHAR"):
            if lines[j].strip(): hexrows.append(lines[j].strip())
            j+=1
        chars[cur]=(w,h,xo,yo,hexrows)
        cur=None
        i=j
    i+=1
print("parsed glyphs:", len(chars))
# ASCII 尺寸
print("--- ascii bbx ---")
for cp in [ord(c) for c in "AWiMWgpy1-"]:
    if cp in chars:
        w,h,xo,yo,_=chars[cp]
        print(repr(chr(cp)), w,h,xo,yo)
# 汉字尺寸分布
hw=collections.Counter()
for cp,(w,h,xo,yo,_) in chars.items():
    if cp>=0x3400:
        hw[(w,h,xo,yo)]+=1
print("--- cjk bbx top8 ---")
for k,v in hw.most_common(8):
    print(k,v)
# 覆盖：内置 cjk16_cp
src=io.open(r"F:\esp32\typewriter-s3\main\font_cjk16x24.h",encoding="utf-8").read()
m=re.search(r"cjk16_cp\[CJK16_COUNT\]\s*=\s*\{(.*?)\};",src,re.S)
cps=[int(x,16) for x in re.findall(r"0x[0-9a-fA-F]+",m.group(1))]
miss=[c for c in cps if c not in chars]
print("need cps:",len(cps),"miss:",len(miss))
print("miss sample:", [hex(c) for c in miss[:20]])
# 缺字但 zpix 里有没有该字符（0xFFFF 之类）
