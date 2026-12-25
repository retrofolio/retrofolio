# -*- coding: utf-8 -*-
"""从内置字库 header 直接抽字形，打成 FNTF bundle（不重新栅格化，逐字节一致）。
用途：把 SD 上的 f0p24.bin 换成纯思源（内置同源），用于界面统一观感验证。
"""
import io, os, re, struct, zlib

MAIN = r"F:\esp32\typewriter-s3\main"
OUT  = r"F:\esp32\typewriter-s3\tools\fonts_out"
CJK_W = CJK_H = 24
ASC_W, ASC_H = 12, 24
ASCII_FIRST, ASCII_LAST = 0x20, 0x7E


def hexbytes(body):
    return bytes(int(x, 16) for x in re.findall(r"0x([0-9A-Fa-f]{2})", body))


def main():
    raw = io.open(os.path.join(MAIN, "font_cjk16x24.h"), encoding="utf-8", errors="ignore").read()
    cps = [int(x, 16) for x in re.findall(
        r"0x([0-9A-Fa-f]{4,5})",
        re.search(r"cjk16_cp\[[^\]]*\]\s*=\s*\{(.*?)\};", raw, re.S).group(1))]
    glyph = hexbytes(re.search(r"cjk16_glyph\[[^\]]*\](?:\[[^\]]*\])?\s*=\s*\{(.*?)\};", raw, re.S).group(1))
    assert len(glyph) == len(cps) * 72, (len(glyph), len(cps) * 72)

    raw2 = io.open(os.path.join(MAIN, "font14x24.h"), encoding="utf-8", errors="ignore").read()
    asci = hexbytes(re.search(r"font14x24\[[^\]]*\](?:\[[^\]]*\])?\s*=\s*\{(.*?)\};", raw2, re.S).group(1))
    assert len(asci) == 95 * 48, len(asci)

    blob = b"".join(struct.pack("<H", c) for c in cps) + glyph + asci
    hdr = b"FNTF" + struct.pack("<HBBBBBBII", 1, 0, 24, CJK_W, CJK_H, ASC_W, ASC_H,
                                len(cps), 95) + struct.pack("<I", zlib.crc32(blob) & 0xFFFFFFFF)
    out = os.path.join(OUT, "f0p24_siyuan.bin")
    open(out, "wb").write(hdr + blob)
    print("%s  %d B  cjk=%d ascii=95" % (os.path.basename(out), os.path.getsize(out), len(cps)))


main()