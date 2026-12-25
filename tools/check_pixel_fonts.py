# -*- coding: utf-8 -*-
"""统计三款合规候选字体对固件内置 7811 码位的覆盖。"""
import io
import os
import re
from fontTools.ttLib import TTFont

HDR = r"F:\esp32\typewriter-s3\main\font_cjk16x24.h"
RAW = open(HDR, encoding="utf-8", errors="ignore").read()

m = re.search(r"cjk16_cp\[[^\]]*\]\s*=\s*\{(.*?)\};", RAW, re.S)
cps = [int(x, 16) for x in re.findall(r"0x([0-9A-Fa-f]{4,5})", m.group(1))]
print("固件内置码位:", len(cps))

def bdf_cps(path):
    txt = io.open(path, encoding="latin-1").read()
    return set(int(x) for x in re.findall(r"^ENCODING (\d+)", txt, re.M))

def ttf_cps(path):
    f = TTFont(path)
    return set(f.getBestCmap().keys())

CAND = {
    "柳宋 gb24st": bdf_cps(os.path.expandvars(r"%LOCALAPPDATA%\Temp\fonts_dl\isas\font-isas-misc-1.0.3\gb24st.bdf")),
    "粗柳坊新24x": ttf_cps(os.path.expandvars(r"%LOCALAPPDATA%\Temp\fonts_dl\CLFN24.ttf")),
    "缝合像素12": bdf_cps(os.path.expandvars(r"%USERPROFILE%\字体库\fusion12.bdf")),
    "方舟像素12": bdf_cps(os.path.expandvars(r"%USERPROFILE%\字体库\ark12.bdf")),
}
for name, s in CAND.items():
    miss = [c for c in cps if c not in s]
    sample = "".join(chr(c) for c in miss[:24])
    print("%-12s 覆盖 %d/%d 缺 %d  例:%s" % (name, len(cps) - len(miss), len(cps), len(miss), sample))

# 两款点阵字体互相补齐的可能性
a = CAND["柳宋 gb24st"]
b = CAND["粗柳坊新24x"]
miss_both = [c for c in cps if c not in a and c not in b]
print("柳宋+粗柳坊新 互补后仍缺:", len(miss_both), "".join(chr(c) for c in miss_both[:24]))