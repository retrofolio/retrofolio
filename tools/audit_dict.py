# -*- coding: utf-8 -*-
"""词库完整性审计（D590）。

检查 tools/dict_out/dict.bin（bundle v3）的每一项结构约束，并抽样核对
「全量词表 / 板上层 / SD 层」三者拼起来是否等于全部词、有无重叠遗漏。
另外用 SUBTLEX-CH 高频段做一次覆盖率体检。

用法: python tools/audit_dict.py [dict.bin 路径]
"""
import collections
import os
import re
import struct
import sys
import zlib

sys.stdout.reconfigure(encoding="utf-8")

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT = os.path.join(ROOT, "tools", "dict_out", "dict.bin")
WORDS_FULL = os.path.join(ROOT, "backup", "dual", "headers-full", "words.h.full")
WORDS_BOARD = os.path.join(ROOT, "main", "words.h")
SUBTLEX_PATH = os.path.join(ROOT, "tools", "thirdparty", "subtlex", "SUBTLEX-CH-WF")


def load_bundle(path):
    b = open(path, "rb").read()
    magic, ver, flags, cn_n, en_n, jp_n, hlen, crc, _r = struct.unpack("<4sHHIIIIII", b[:32])
    assert magic in (b"DICT", b"IMED"), magic
    body = b[hlen:]
    crc_ok = (zlib.crc32(body) & 0xFFFFFFFF) == crc
    rec = 11 if ver == 3 else 9
    wide = ver == 3
    rec_off = hlen
    cp_off_base = rec_off + cn_n * rec
    cp_total = 0
    for i in range(cn_n):
        o = rec_off + i * rec
        cp_off = struct.unpack_from("<I", b, o + 4)[0] if wide else struct.unpack_from("<H", b, o + 4)[0]
        ln = b[o + (10 if wide else 8)]
        cp_total = max(cp_total, cp_off + ln)
    py_base = cp_off_base + cp_total * 2
    return dict(raw=b, ver=ver, flags=flags, cn_n=cn_n, en_n=en_n, jp_n=jp_n,
                hlen=hlen, crc_ok=crc_ok, rec_off=rec_off, rec=rec, wide=wide,
                cp_off_base=cp_off_base, cp_total=cp_total, py_base=py_base)


def cn_at(d, i):
    b, o = d["raw"], d["rec_off"] + i * d["rec"]
    if d["wide"]:
        py_off, cp_off, rank, ln = struct.unpack_from("<IIHB", b, o)
    else:
        py_off, cp_off, rank, ln = struct.unpack_from("<IHHB", b, o)
    py_end = b.find(b"\x00", d["py_base"] + py_off)
    py = b[d["py_base"] + py_off:py_end].decode("ascii", "replace")
    cps = [struct.unpack_from("<H", b, d["cp_off_base"] + (cp_off + k) * 2)[0] for k in range(ln)]
    word = "".join(chr(c) for c in cps)
    return py, word, rank, ln


def parse_words_h(path):
    """从 words.h 里抽出 (word, py, rank) —— 只取 word_rec 段。"""
    txt = open(path, encoding="utf-8", errors="replace").read()
    cnt = int(re.search(r"#define WORD_COUNT (\d+)", txt).group(1))
    rec_m = re.search(r"static const word_rec_t word_rec\[WORD_COUNT\] = \{(.*?)\n\};", txt, re.S)
    cps = [int(x, 16) for x in re.findall(r"0x([0-9A-F]{4})", txt.split("word_py")[0])]
    pys = re.findall(r"'([^'])'", txt.split("static const char word_py")[1].split("};")[0])
    py_pool = "".join("\x00" if v == "0x00" else v for v in
                      [m if m else "\x00" for m in
                       re.findall(r"'([^'])'|(0x00)", txt.split("static const char word_py")[1].split("};")[0])[0:0]] or [])
    # 简易池解析：直接按 'x' 与 0x00 顺序还原
    pool = []
    for tok in re.findall(r"'(.)'|(0x00)", txt.split("static const char word_py")[1].split("};")[0]):
        pool.append("\x00" if tok[1] else tok[0])
    pool = "".join(pool)
    out = []
    for line in rec_m.group(1).strip().splitlines():
        nums = [int(x.strip()) for x in line.strip().strip("{},").split(",")]
        py_off, cp_off, rank, ln = nums
        py = pool[py_off:py_off + ln + 8].split("\x00")[0]
        word = "".join(chr(cps[cp_off + k]) for k in range(ln))
        out.append((word, py, rank))
    return cnt, out


def load_subtlex_top(n):
    rows = []
    with open(SUBTLEX_PATH, encoding="gb18030") as f:
        for ln in f:
            p = ln.rstrip("\r\n").split("\t")
            if len(p) < 4 or p[0] == "Word" or p[0].startswith('"'):
                continue
            if not re.fullmatch(r"[\u4e00-\u9fff]{2,4}", p[0]):
                continue
            try:
                rows.append((int(p[1]), p[0]))
            except ValueError:
                pass
    rows.sort(key=lambda x: -x[0])
    return [w for _c, w in rows[:n]]


def main():
    path = sys.argv[1] if len(sys.argv) > 1 else DEFAULT
    print("== 审计 %s ==" % path)
    d = load_bundle(path)
    print("版本 v%d / 32B 头 / rec %dB / cn=%d en=%d jp=%d / CRC32 %s" %
          (d["ver"], d["rec"], d["cn_n"], d["en_n"], d["jp_n"], "OK" if d["crc_ok"] else "**失败**"))

    words, pys, ranks = [], [], []
    bad_py = bad_len = bad_cp = 0
    dup = collections.Counter()
    for i in range(d["cn_n"]):
        py, word, rank, ln = cn_at(d, i)
        words.append(word)
        pys.append(py)
        ranks.append(rank)
        dup[word] += 1
        if not py or not re.fullmatch(r"[a-z]+", py):
            bad_py += 1
        if not (2 <= ln <= 4):
            bad_len += 1
        if any(not (0x4E00 <= ord(c) <= 0x9FFF) for c in word):
            bad_cp += 1

    print("词条 %d；拼音非法 %d / 长度越界 %d / 非汉字 %d" % (len(words), bad_py, bad_len, bad_cp))
    print("重复词 %d 个（最多重复 %s）" % (sum(1 for v in dup.values() if v > 1),
                                    max(dup.values()) if dup else 0))

    breaks = [(i, pys[i - 1], pys[i]) for i in range(1, len(pys)) if pys[i] < pys[i - 1]]
    print("拼音升序中断 %d 处%s" % (len(breaks), ("，首个 %s" % (breaks[0],)) if breaks else ""))
    print("rank 范围 %d..%d（u16 上限 65535，%s）" %
          (min(ranks), max(ranks), "安全" if max(ranks) < 65536 else "**溢出**"))
    print("rank 与拼音序一致性: 同拼音内 rank 单调 %s" %
          ("跳过（rank 是全局常用度，不随拼音序）",))

    # 分层核对
    if os.path.exists(WORDS_BOARD) and os.path.exists(WORDS_FULL):
        bcnt, board = parse_words_h(WORDS_BOARD)
        fcnt, full = parse_words_h(WORDS_FULL)
        print("\n== 分层 ==")
        print("板上层 %d 条（words.h）/ 全量 %d 条（words.h.full）" % (bcnt, fcnt))
        bset = {w for w, _p, _r in board}
        fset = {w for w, _p, _r in full}
        sset = set(words)
        print("板上 ⊆ 全量: %s" % ("是" if bset <= fset else "**否**，多出 %d" % len(bset - fset)))
        print("板上 + SD == 全量: %s（板上 %d + SD %d = %d，全量 %d）" %
              ("是" if len(bset | sset) == len(fset) and not (bset & sset) else "**否**",
               len(bset), len(sset), len(bset | sset), len(fset)))

    # 覆盖率体检（必须算上板上层 3000 条，否则我们/什么/知道 这类最高频词会被误判为漏收）
    print("\n== SUBTLEX-CH 高频段覆盖（SD + 板上层）==")
    allw = set(dup) | (bset if os.path.exists(WORDS_BOARD) else set())
    for n in (1000, 3000, 5000, 10000):
        top = load_subtlex_top(n)
        hit = sum(1 for w in top if w in allw)
        print("  字幕最高频 %5d 词：命中 %5d（%.1f%%）" % (n, hit, 100.0 * hit / max(1, len(top))))

    # 同音竞争抽查
    print("\n== 同音组排序抽查（rank 小=优先）==")
    for probe in ("geda", "niandao", "moceng", "dunang", "geying", "henhao"):
        grp = sorted([(ranks[i], words[i]) for i in range(len(words)) if pys[i] == probe])
        if grp:
            print("  %-8s %s" % (probe, " ".join("%s(%d)" % (w, r) for r, w in grp[:8])))


if __name__ == "__main__":
    main()