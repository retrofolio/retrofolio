# -*- coding: utf-8 -*-
"""
把现有 Flash 词表拆成「板上高频层」+「SD 扩容层」，并生成 SD 词库 bundle(dict.bin)。

纯标准库（re/struct/zlib/argparse/os/sys/io），系统 Python 即可跑；
不依赖 jieba / wordfreq / pypinyin。输入是 main/words.h 与 main/en_words.h，
与固件当前在用的词表严格同源，避免注音/词面漂移。

用法:
  python gen_dict_sd.py                  # dry-run，只打印两层统计与抽样，不落盘
  python gen_dict_sd.py --write          # 落盘 tools/dict_out/dict.bin(+ .bak)
  python gen_dict_sd.py --high-n 3000    # 板上保留中文高频词数（rank 小=常用）

bundle 二进制布局（小端，与板上 words.h 同构，dict 读取层复用同一套解析）:
  Header:
    magic   4B  'DICT'
    version u16 =1
    flags   u16 =0
    cn_count u32   扩容层中文词条数
    en_count u32   扩容层英文词条数
    reserved u32
    crc32   u32   覆盖 body(CN rec 起至文件尾)
  Body:
    CN rec[cn_count]: py_off u32, cp_off u16, rank u16, len u8  (9B, struct <IHHB 无填充)
    CN cp[cn_cp_total] u16
    CN py 平铺，每词以 NUL 结尾
    EN str[en_count]，每词以 NUL 结尾
    EN tier[en_count] u8
"""
import re, os, sys, io, struct, zlib, argparse

sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding="utf-8")

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
# 工具输入必须是「全量验收词表」基准；main/ 下的 words.h/en_words.h 已是板上精简层，
# 不能再作为拆分输入。全量源备份在 backup/dual/headers-full/（由切换精简层时留存）。
FULL = os.path.join(ROOT, "backup", "dual", "headers-full")
WORDS = os.path.join(FULL, "words.h.full")
EN = os.path.join(FULL, "en_words.h.full")
OUT_DIR = os.path.join(ROOT, "tools", "dict_out")

MAGIC = b"DICT"
VERSION = 1


def block(src, name):
    m = re.search(name + r"\[[^\]]*\]\s*=\s*\{(.*?)\};", src, re.S)
    return m.group(1) if m else ""


def parse_words():
    """返回中文词条列表: [{'py','cp':[...],'rank','len'}]，顺序与 words.h 一致。"""
    src = open(WORDS, encoding="utf-8").read()
    cp = [int(x, 16) for x in re.findall(r"0x[0-9a-fA-F]+", block(src, "word_cp"))]

    # word_py 为字符平铺，'x' 与 0x00 交替；拼回字符串，NUL 作词边界。
    py_raw = block(src, "word_py")
    py_chars = []
    for m in re.finditer(r"'([^'])'|0x00", py_raw):
        if m.group(1) is not None:
            py_chars.append(m.group(1))
        else:
            py_chars.append("\x00")
    py = "".join(py_chars)

    recs = []
    for m in re.finditer(r"\{\s*(\d+),\s*(\d+),\s*(\d+),\s*(\d+)\s*\}",
                         block(src, "word_rec")):
        py_off, cp_off, rank, ln = map(int, m.groups())
        end = py.find("\x00", py_off)
        pys = py[py_off:end] if end > 0 else py[py_off:]
        cps = cp[cp_off:cp_off + ln]
        recs.append({"py": pys, "cp": cps, "rank": rank, "len": ln})
    return recs


def parse_en():
    """返回 [(word, tier)]，tier 0=核心高频(留板上)，1=常用(扩容)。"""
    src = open(EN, encoding="utf-8").read()
    words = re.findall(r'"([^"]*)"', block(src, "en_words"))
    tier = [int(x) for x in re.findall(r"\d+", block(src, "en_tier"))]
    if len(words) != len(tier):
        raise SystemExit("en_words 与 en_tier 条数不齐: %d vs %d" % (len(words), len(tier)))
    return list(zip(words, tier))


def build_bundle(cn_ext, en_ext):
    """按 #310 布局打包 bundle，返回 bytes。"""
    body = bytearray()

    # CN rec 段（先占位偏移，后填）
    rec_off = 0
    cp_total = sum(len(w["cp"]) for w in cn_ext)
    py_total = sum(len(w["py"]) + 1 for w in cn_ext)
    en_total = sum(len(w) + 1 for w, _ in en_ext)

    # 先写 CN rec
    cp_off = 0
    py_off = 0
    for w in cn_ext:
        body += struct.pack("<I", py_off)
        body += struct.pack("<H", cp_off)
        body += struct.pack("<H", w["rank"])
        body += struct.pack("<B", w["len"])
        cp_off += len(w["cp"])
        py_off += len(w["py"]) + 1

    # CN cp 平铺
    for w in cn_ext:
        for c in w["cp"]:
            body += struct.pack("<H", c)

    # CN py 平铺（NUL 结尾）
    for w in cn_ext:
        body += w["py"].encode("ascii")
        body += b"\x00"

    # EN 字符串平铺（NUL 结尾）
    for w, _ in en_ext:
        body += w.encode("ascii")
        body += b"\x00"

    # EN tier 平铺
    for _, t in en_ext:
        body += struct.pack("<B", t)

    crc = zlib.crc32(bytes(body)) & 0xFFFFFFFF

    header = struct.pack("<4sHHIII I".replace(" ", ""),
                         MAGIC, VERSION, 0,
                         len(cn_ext), len(en_ext), 0, crc)
    return header + bytes(body)


def gen_board_cn_header(cn_board):
    """生成板上高频层中文头（结构与 words.h 同名同构），按拼音升序。"""
    cn_board = sorted(cn_board, key=lambda w: w["py"])
    cp_list, py_list, rec_list = [], [], []
    py_off = cp_off = 0
    for w in cn_board:
        cp_list.extend(w["cp"])
        py_list.extend(list(w["py"]) + ["\x00"])
        rec_list.append((py_off, cp_off, w["rank"], w["len"]))
        py_off += len(w["py"]) + 1
        cp_off += len(w["cp"])

    out = ["#pragma once", "#include <stdint.h>", "",
           "/* 板上高频层中文词，由 gen_dict_sd.py 按 rank 截取前 high-n，拼音升序。 */",
           "#define WORD_COUNT %d" % len(cn_board),
           "#define WORD_CP_TOTAL %d" % len(cp_list), ""]
    out.append("static const uint16_t word_cp[WORD_CP_TOTAL] = {")
    line = "    "
    for i, c in enumerate(cp_list):
        line += "0x%04X, " % c
        if i % 16 == 15:
            out.append(line.rstrip()); line = "    "
    if line.strip():
        out.append(line.rstrip())
    out.append("};"); out.append("")
    out.append("static const char word_py[%d] = {" % len(py_list))
    line = "    "
    for i, ch in enumerate(py_list):
        line += "0x00, " if ch == "\x00" else "'%s', " % ch
        if i % 16 == 15:
            out.append(line.rstrip()); line = "    "
    if line.strip():
        out.append(line.rstrip())
    out.append("};"); out.append("")
    out.append("typedef struct { uint32_t py_off; uint16_t cp_off; uint16_t rank; uint8_t len; } word_rec_t;")
    out.append("static const word_rec_t word_rec[WORD_COUNT] = {")
    for pyoff, cpoff, rank, ln in rec_list:
        out.append("    { %d, %d, %d, %d }," % (pyoff, cpoff, rank, ln))
    out.append("};")
    return "\n".join(out) + "\n"


def gen_board_en_header(en_board):
    """生成板上高频层英文头（结构与 en_words.h 同名同构），字典序；板上档恒为 0。"""
    en_board = sorted(en_board, key=lambda wt: wt[0])
    out = ["#pragma once", "#include <stdint.h>", "",
           "/* 板上 T0 核心高频英文词，由 gen_dict_sd.py 生成，字典序升序。 */",
           "#define EN_WORD_COUNT %d" % len(en_board), ""]
    out.append("static const char *const en_words[EN_WORD_COUNT] = {")
    line = "    "
    for i, (w, _) in enumerate(en_board):
        line += '"%s", ' % w
        if i % 8 == 7:
            out.append(line.rstrip()); line = "    "
    if line.strip():
        out.append(line.rstrip())
    out.append("};"); out.append("")
    out.append("static const uint8_t en_tier[EN_WORD_COUNT] = {")
    line = "    "
    for i in range(len(en_board)):
        line += "0, "
        if i % 16 == 15:
            out.append(line.rstrip()); line = "    "
    if line.strip():
        out.append(line.rstrip())
    out.append("};")
    return "\n".join(out) + "\n"


def verify_bundle(data, cn_ext, en_ext):
    """按固件 dict 层同一布局回读 bundle，校验 magic/version/CRC/条数。"""
    if len(data) < 24:
        raise SystemExit("bundle 太短，头不完整")
    magic, version, flags, cn_n, en_n, _resv, crc = struct.unpack(
        "<4sHHIIII", data[:24])
    if magic != MAGIC:
        raise SystemExit("magic 不符: %r" % magic)
    if version != VERSION:
        raise SystemExit("version 不符: %d" % version)
    body = data[24:]
    if (zlib.crc32(body) & 0xFFFFFFFF) != crc:
        raise SystemExit("CRC32 校验失败")
    if cn_n != len(cn_ext) or en_n != len(en_ext):
        raise SystemExit("条数不符: cn %d/%d, en %d/%d" %
                         (cn_n, len(cn_ext), en_n, len(en_ext)))
    return True


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--high-n", type=int, default=3000,
                    help="板上保留中文高频词数（rank 小=常用），默认 3000")
    ap.add_argument("--write", action="store_true", help="落盘 bundle 到 tools/dict_out/")
    args = ap.parse_args()

    cn = parse_words()
    en = parse_en()

    # 中文按 rank 升序拆：前 high-n 板上，其余扩容
    cn_sorted = sorted(cn, key=lambda w: w["rank"])
    cn_board = cn_sorted[:args.high_n]
    cn_ext = cn_sorted[args.high_n:]

    # 英文按 tier 拆：0 板上，1 扩容
    en_board = [(w, t) for w, t in en if t == 0]
    en_ext = [(w, t) for w, t in en if t == 1]

    # 固件二分要求扩容层自身有序：中文按拼音升序、英文按字典序重排后打包。
    cn_ext.sort(key=lambda w: w["py"])
    en_ext.sort(key=lambda wt: wt[0])

    print("=== 中文词表 ===")
    print("板上高频层: %d 词；SD 扩容层: %d 词（合计 %d）" %
          (len(cn_board), len(cn_ext), len(cn)))
    print("=== 英文词表 ===")
    print("板上 T0: %d 词；SD T1: %d 词（合计 %d）" %
          (len(en_board), len(en_ext), len(en)))

    # 抽样核查
    print("\n板上高频层抽样(前 12):")
    for w in cn_board[:12]:
        print("  rank=%-5d %s  [%s]" % (w["rank"], "".join(chr(c) for c in w["cp"]), w["py"]))
    print("SD 扩容层抽样(前 12):")
    for w in cn_ext[:12]:
        print("  rank=%-5d %s  [%s]" % (w["rank"], "".join(chr(c) for c in w["cp"]), w["py"]))

    bundle = build_bundle(cn_ext, en_ext)
    verify_bundle(bundle, cn_ext, en_ext)
    print("bundle 自检通过: magic/version/CRC32/条数一致")
    print("bundle 体积: %.1f KB (%d B)" % (len(bundle) / 1024.0, len(bundle)))

    if not args.write:
        print("\n(dry-run，未落盘；加 --write 生成 dict.bin)")
        return

    os.makedirs(OUT_DIR, exist_ok=True)
    main_bin = os.path.join(OUT_DIR, "dict.bin")
    bak_bin = os.path.join(OUT_DIR, "dict.bak.bin")
    with open(main_bin, "wb") as f:
        f.write(bundle)
    with open(bak_bin, "wb") as f:
        f.write(bundle)

    # 板上精简层头文件（先落 tools/dict_out/board/ 供核对，确认后再替换 main/ 下原头）
    board_dir = os.path.join(OUT_DIR, "board")
    os.makedirs(board_dir, exist_ok=True)
    cn_h = os.path.join(board_dir, "words_board.h")
    en_h = os.path.join(board_dir, "en_words_board.h")
    with open(cn_h, "w", encoding="utf-8", newline="\n") as f:
        f.write(gen_board_cn_header(cn_board))
    with open(en_h, "w", encoding="utf-8", newline="\n") as f:
        f.write(gen_board_en_header(en_board))

    print("\n已生成:")
    print("  %s" % main_bin)
    print("  %s（双份备份，主文件校验失败时固件回退此份）" % bak_bin)
    print("  板上精简层头: %s" % cn_h)
    print("                %s" % en_h)
    print("\n烧录到 SD 卡路径: /sdcard/ime/dict.bin 与 /sdcard/ime/dict.bak.bin")


if __name__ == "__main__":
    main()
