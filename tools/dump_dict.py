# -*- coding: utf-8 -*-
"""
导出固件当前在用的全部词条：板上内置层(main/words.h, en_words.h) + SD 扩容层(dict_out/dict.bin)。
纯标准库；输出到 tools/dict_dump/，utf-8。
"""
import os, re, io, struct, zlib, sys

sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding="utf-8")

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
MAIN = os.path.join(ROOT, "main")
DUMP = os.path.join(ROOT, "tools", "dict_dump")
os.makedirs(DUMP, exist_ok=True)


def block(src, name):
    m = re.search(name + r"\[[^\]]*\]\s*=\s*\{(.*?)\};", src, re.S)
    return m.group(1) if m else ""


def parse_board_cn():
    src = open(os.path.join(MAIN, "words.h"), encoding="utf-8").read()
    cp = [int(x, 16) for x in re.findall(r"0x[0-9a-fA-F]+", block(src, "word_cp"))]
    py_raw = block(src, "word_py")
    py_chars = []
    for m in re.finditer(r"'([^'])'|0x00", py_raw):
        py_chars.append(m.group(1) if m.group(1) is not None else "\x00")
    py = "".join(py_chars)
    recs = []
    for m in re.finditer(r"\{\s*(\d+),\s*(\d+),\s*(\d+),\s*(\d+)\s*\}",
                         block(src, "word_rec")):
        py_off, cp_off, rank, ln = map(int, m.groups())
        end = py.find("\x00", py_off)
        pys = py[py_off:end] if end > 0 else py[py_off:]
        cps = cp[cp_off:cp_off + ln]
        recs.append(("".join(chr(c) for c in cps), pys, rank))
    return recs


def parse_board_en():
    src = open(os.path.join(MAIN, "en_words.h"), encoding="utf-8").read()
    words = re.findall(r'"([^"]*)"', block(src, "en_words"))
    tier = [int(x) for x in re.findall(r"\d+", block(src, "en_tier"))]
    if not tier:
        tier = [0] * len(words)
    return list(zip(words, tier))


def parse_sd_bin(path):
    data = open(path, "rb").read()
    magic, ver, flags, cn_n, en_n, _resv, crc = struct.unpack("<4sHHIIII", data[:24])
    assert magic == b"DICT", "magic 不符"
    body = data[24:]
    assert (zlib.crc32(body) & 0xFFFFFFFF) == crc, "CRC 不符"
    pos = 0
    recs = []
    for _ in range(cn_n):
        py_off, cp_off, rank, ln = struct.unpack_from("<IHHB", body, pos)
        pos += 9
        recs.append((py_off, cp_off, rank, ln))
    cp_total = sum(r[3] for r in recs)
    cps = list(struct.unpack_from("<%dH" % cp_total, body, pos))
    pos += 2 * cp_total
    py_start = pos
    # 收集拼音区到 EN 串起点：先算 py_total
    py_total = 0
    for i, (py_off, _cp_off, _rank, ln) in enumerate(recs):
        end = body.index(0, py_start + py_off)
        py_total = max(py_total, end - py_start + 1)
    py_region = body[py_start:py_start + py_total]
    en_str_start = py_start + py_total

    cn = []
    for py_off, cp_off, rank, ln in recs:
        e = py_region.index(0, py_off)
        pys = py_region[py_off:e].decode("ascii")
        word_cps = cps[cp_off:cp_off + ln]
        cn.append(("".join(chr(c) for c in word_cps), pys, rank))

    en = []
    p = en_str_start
    for _ in range(en_n):
        e = body.index(0, p)
        en.append((body[p:e].decode("ascii"),))
        p = e + 1
    return cn, en


def write_lines(fname, header, rows, fmt):
    with open(os.path.join(DUMP, fname), "w", encoding="utf-8", newline="\n") as f:
        f.write(header + "\n")
        for r in rows:
            f.write(fmt(r) + "\n")


def main():
    bcn = parse_board_cn()
    ben = parse_board_en()
    sd_path = os.path.join(ROOT, "tools", "dict_out", "dict.bin")
    scn, sen = parse_sd_bin(sd_path)

    write_lines("board_cn.txt", "# 板上内置 中文词（%d）  列：词面 拼音 rank" % len(bcn),
                bcn, lambda r: "%s\t%s\t%d" % r)
    write_lines("board_en.txt", "# 板上内置 英文词（%d）  列：词 tier" % len(ben),
                ben, lambda r: "%s\t%d" % r)
    write_lines("sd_cn.txt", "# SD 扩容 中文词（%d）  列：词面 拼音 rank" % len(scn),
                scn, lambda r: "%s\t%s\t%d" % r)
    write_lines("sd_en.txt", "# SD 扩容 英文词（%d）  列：词" % len(sen),
                sen, lambda r: r[0])

    print("板上中文 %d；板上英文 %d" % (len(bcn), len(ben)))
    print("SD 中文 %d；SD 英文 %d" % (len(scn), len(sen)))
    print("合计中文 %d；合计英文 %d" % (len(bcn) + len(scn), len(ben) + len(sen)))
    print("输出目录: %s" % DUMP)
    print("\n板上中文抽样: " + "、".join(w for w, _, _ in bcn[:15]))
    print("SD 中文抽样:   " + "、".join(w for w, _, _ in scn[:15]))
    print("板上英文抽样: " + "、".join(w for w, _ in ben[:15]))
    print("SD 英文抽样:   " + "、".join(w for (w,) in sen[:15]))


if __name__ == "__main__":
    main()
