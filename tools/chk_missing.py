# -*- coding: utf-8 -*-
"""列出 SUBTLEX-CH 高频段里词库没有收录的多字词，按频次排列，便于判断漏的是
"真常用词"还是"人名/口语碎片/被黑名单剔除的词"。"""
import re
import struct
import sys

sys.stdout.reconfigure(encoding="utf-8")

ROOT = r"F:\esp32\typewriter-s3"
BUNDLE = ROOT + r"\tools\dict_out\dict.bin"
SUBTLEX = ROOT + r"\tools\thirdparty\subtlex\SUBTLEX-CH-WF"
FONT = ROOT + r"\main\font_cjk16x24.h"


def bundle_words():
    b = open(BUNDLE, "rb").read()
    _m, ver, _f, cn_n, _en, _jp, hlen, _crc, _r = struct.unpack("<4sHHIIIIII", b[:32])
    rec = 11 if ver == 3 else 9
    wide = ver == 3
    cp_base = hlen + cn_n * rec
    cp_total = 0
    for i in range(cn_n):
        o = hlen + i * rec
        cp_off = struct.unpack_from("<I", b, o + 4)[0] if wide else struct.unpack_from("<H", b, o + 4)[0]
        ln = b[o + (10 if wide else 8)]
        cp_total = max(cp_total, cp_off + ln)
    py_base = cp_base + cp_total * 2
    out = set()
    for i in range(cn_n):
        o = hlen + i * rec
        if wide:
            py_off, cp_off, rank, ln = struct.unpack_from("<IIHB", b, o)
        else:
            py_off, cp_off, rank, ln = struct.unpack_from("<IHHB", b, o)
        out.add("".join(chr(struct.unpack_from("<H", b, cp_base + (cp_off + k) * 2)[0]) for k in range(ln)))
    return out


def font_cps():
    txt = open(FONT, encoding="utf-8", errors="replace").read()
    return {int(x, 16) for x in re.findall(r"0x([0-9A-Fa-f]{4})", txt)}


def subtlex_rows():
    rows = []
    with open(SUBTLEX, encoding="gb18030") as f:
        for ln in f:
            p = ln.rstrip("\r\n").split("\t")
            if len(p) < 4 or p[0] == "Word" or p[0].startswith('"'):
                continue
            try:
                rows.append((int(p[1]), p[0]))
            except ValueError:
                pass
    rows.sort(key=lambda x: -x[0])
    return rows


def board_words():
    """板上层 3000 条来自 main/words.h（word_rec + word_cp 池）。"""
    txt = open(ROOT + r"\main\words.h", encoding="utf-8", errors="replace").read()
    cp_part = txt.split("static const char word_py")[0]
    cps = [int(x, 16) for x in re.findall(r"0x([0-9A-Fa-f]{4})", cp_part)]
    rec_m = re.search(r"static const word_rec_t word_rec\[WORD_COUNT\] = \{(.*?)\n\};", txt, re.S)
    out = set()
    for line in rec_m.group(1).strip().splitlines():
        nums = [int(x.strip()) for x in line.strip().strip("{},").split(",")]
        _py_off, cp_off, _rank, ln = nums
        out.add("".join(chr(cps[cp_off + k]) for k in range(ln)))
    return out


if __name__ == "__main__":
    topn = int(sys.argv[1]) if len(sys.argv) > 1 else 3000
    have = bundle_words() | board_words()
    cps = font_cps()
    rows = subtlex_rows()
    multi = [(c, w) for c, w in rows if re.fullmatch(r"[\u4e00-\u9fff]{2,4}", w)]
    print("SUBTLEX 多字词 %d 条；词库 %d 条" % (len(multi), len(have)))
    miss_font = []
    miss_inrange = []
    for c, w in multi[:topn]:
        if w in have:
            continue
        if all(ord(ch) in cps for ch in w):
            miss_inrange.append((c, w))
        else:
            miss_font.append((c, w))
    print("\n前 %d 高频多字词：库内命中 %d，漏 %d" %
          (topn, topn - len(miss_inrange) - len(miss_font), len(miss_inrange) + len(miss_font)))
    print("  其中「字都在字库、该能补」: %d" % len(miss_inrange))
    print("  其中「字不在字库、补不了」: %d" % len(miss_font))
    print("\n== 能补但漏掉的 Top60（频次 词）==")
    for c, w in miss_inrange[:60]:
        print("  %6d %s" % (c, w))
    print("\n== 字不在字库的 Top20 ==")
    for c, w in miss_font[:20]:
        print("  %6d %s" % (c, w))