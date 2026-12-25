# -*- coding: utf-8 -*-
"""
首字母简拼词库生成器（扩词 + 简拼索引 + bundle v2）。

产出三样东西，同源同口径：
  1. backup/dual/headers-full/words.h.full   全量词表（扩到 --target 条，含 rank 排序）
  2. main/words.h                             板上高频层（前 high-n 条 + 简拼索引段）
  3. tools/dict_out/dict.bin / dict.bak.bin   SD 扩容层 bundle v2（含简拼段）

相对 gen_dict_sd.py 的变化：bundle 由 v1 升到 v2，在 cn/en 之外多一段「简拼索引」，
每个词存一条「各音节首字母连写」串（shiyan→sy），供固件 ime.c 的简拼梯队二分。

用法：
  python gen_words_jp.py                    # dry-run，只打印统计
  python gen_words_jp.py --write             # 三样全部落盘
  python gen_words_jp.py --target 20000 --high-n 3000 --write
"""
import os, re, sys, io, time, struct, zlib, argparse, collections, shutil

sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding="utf-8")

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
MAIN = os.path.join(ROOT, "main")
FONT = os.path.join(MAIN, "font_cjk16x24.h")
WORDS_BOARD = os.path.join(MAIN, "words.h")
EN_BOARD = os.path.join(MAIN, "en_words.h")
FULL_DIR = os.path.join(ROOT, "backup", "dual", "headers-full")
WORDS_FULL = os.path.join(FULL_DIR, "words.h.full")
# D589：扩词后 words.h.full 不再等于"原始 2 万条"，它同时是输入又是输出，
# 直接读它会让 --target 失效（第二次跑 need=0）。原始基底单独存一份，读它、写 full。
WORDS_BASE = os.path.join(FULL_DIR, "words.h.base")
EN_FULL = os.path.join(FULL_DIR, "en_words.h.full")
RIME = os.path.join(ROOT, "tools", "thirdparty", "parsed", "zh_rimeice.txt")
OUT_DIR = os.path.join(ROOT, "tools", "dict_out")

PY_MAX = 15          # IME_PY_LEN-1
MAGIC = b"DICT"
VERSION = 3          # D589：v3 = v2 的 rec 里 cp_off / cn_idx 由 u16 升到 u32（扩词后 cp 池溢出 u16）
HDR_LEN = 32

# 与 gen_words.py 同口径的人工剔除表（新词走这张表，已在表里的旧词不受影响）
DROP_WORDS = {
    "地被", "口交", "女优", "射精", "性欲", "臀部", "荡妇", "贩毒", "越狱",
    "路易", "基辅", "网赚", "核弹", "核武", "枪支", "纵火", "大便",
    "毛主席", "装甲车",
    "三权分立", "五马分尸", "刑讯逼供", "反恐精英", "大开杀戒", "夺宝奇兵",
    "寻欢作乐", "干柴烈火", "想入非非", "扫黄打非", "断子绝孙", "新婚之夜",
    "暴力犯罪", "杀人灭口", "杀身之祸", "欲仙欲死", "污言秽语", "焚书坑儒",
    "男欢女爱", "留党察看", "碎尸万段", "突然袭击", "翻云覆雨", "自由思想",
    "自由言论", "草菅人命", "谋财害命", "贪污受贿", "赶尽杀绝", "跳楼自杀",
    "迫害致死", "逆我者亡", "雷锋精神", "非法占有", "非法拘禁", "革命先烈",
    "马其顿人", "魔兽争霸", "黑客攻击", "黑恶势力", "自寻死路",
}


def block(src, name):
    m = re.search(name + r"\[[^\]]*\]\s*=\s*\{(.*?)\};", src, re.S)
    return m.group(1) if m else ""


def parse_font():
    src = open(FONT, encoding="utf-8").read()
    cp = [int(x, 16) for x in re.findall(r"0x[0-9a-fA-F]+", block(src, "cjk16_cp"))]
    rank = [int(x) for x in re.findall(r"\d+", block(src, "cjk16_rank"))]
    pys = re.findall(r'"([a-z]+)"', block(src, "cjk16_py"))
    pyid = [int(x) for x in re.findall(r"\d+", block(src, "cjk16_pyid"))]
    cp_py = {}
    for i, c in enumerate(cp):
        if i < len(pyid) and pyid[i] < len(pys):
            cp_py[c] = pys[pyid[i]]
    return set(cp), set(pys), {c: rank[i] for i, c in enumerate(cp)}, cp_py


def initials_from_font(word, cp_py):
    """切分失败时的兜底：逐字取字库主读音首字母（佛教 fo-jiao 这类音节表缺项）。"""
    out = []
    for ch in word:
        syl = cp_py.get(ord(ch))
        out.append(syl[0] if syl else "")
    return "".join(out)


def parse_word_header(path, want_full):
    """读 words.h 结构；返回 [(word, py, rank)]，按文件顺序。"""
    src = open(path, encoding="utf-8").read()
    cp = [int(x, 16) for x in re.findall(r"0x[0-9a-fA-F]+", block(src, "word_cp"))]
    chars = []
    for m in re.finditer(r"'(.)'|0x00", block(src, "word_py")):
        chars.append(m.group(1) if m.group(1) is not None else "\x00")
    py_pool = "".join(chars)
    out = []
    for line in block(src, "word_rec").splitlines():
        nums = re.findall(r"\d+", line)
        if len(nums) != 4:
            continue
        pyoff, cpoff, rank, ln = (int(x) for x in nums)
        word = "".join(chr(cp[cpoff + k]) for k in range(ln))
        p = py_pool[pyoff:pyoff + 16].split("\x00")[0]
        out.append((word, p, rank))
    return out


def parse_en_header(path):
    src = open(path, encoding="utf-8").read()
    words = re.findall(r'"([^"]*)"', block(src, "en_words"))
    tier = [int(x) for x in re.findall(r"\d+", block(src, "en_tier"))]
    if len(words) != len(tier):
        raise SystemExit("en_words 与 en_tier 条数不齐: %d vs %d" % (len(words), len(tier)))
    return list(zip(words, tier))


def split_syllables(py, n, valid):
    """把连写拼音切成 n 个合法音节；DFS + 记忆，优先长音节。切不出返回 None。"""
    memo = {}

    def go(i, k):
        if k == 0:
            return [] if i == len(py) else None
        keyv = (i, k)
        if keyv in memo:
            return memo[keyv]
        rest = len(py) - i
        if rest < k or rest > k * 6:
            memo[keyv] = None
            return None
        for L in range(min(6, rest - (k - 1)), 0, -1):
            seg = py[i:i + L]
            if seg not in valid:
                continue
            tail = go(i + L, k - 1)
            if tail is not None:
                memo[keyv] = [seg] + tail
                return memo[keyv]
        memo[keyv] = None
        return None

    return go(0, n)


def initials_of(syls):
    return "".join(s[0] for s in syls)


def load_rime(valid, allowed_cp, cp_rank, have, char_rank_max):
    """读 rime 中间文本，返回可补的新词 [(word, py, syls, initials, weight)]。"""
    keep = []
    skip = collections.Counter()
    seen = set(have)
    with open(RIME, encoding="utf-8", errors="replace") as f:
        for line in f:
            p = line.rstrip("\n").split("\t")
            if len(p) < 2:
                continue
            w, py = p[0].strip(), p[1].strip()
            wt = int(p[2]) if len(p) > 2 and p[2].strip().isdigit() else 0
            if not w or not py:
                continue
            if not (2 <= len(w) <= 4):
                skip["len"] += 1
                continue
            if w in seen or w in DROP_WORDS:
                skip["dup"] += 1
                continue
            if not re.fullmatch(r"[\u4e00-\u9fff]+", w):
                skip["noncn"] += 1
                continue
            bad = False
            for ch in w:
                o = ord(ch)
                if o not in allowed_cp or cp_rank.get(o, 9999) > char_rank_max:
                    bad = True
                    break
            if bad:
                skip["char"] += 1
                continue
            if not py.isascii() or not py.isalpha() or len(py) > PY_MAX:
                skip["py"] += 1
                continue
            syls = split_syllables(py, len(w), valid)
            if syls is None:
                skip["split"] += 1
                continue
            seen.add(w)
            keep.append((w, py, syls, initials_of(syls), wt))
    return keep, skip


def write_board_cn(entries, path):
    """entries: [(word, py, rank, initials)]，写成板上层头（拼音升序 + 简拼升序两套索引）。

    简拼索引的 cp_off 字段存的是「该词在拼音表里的序号」（cn_idx），不是码位偏移：
    会话层拿候选 word_id 一律按拼音表取词，简拼表若另存码位偏移就会串词，
    所以这里让两套索引指向同一个 id 空间，fill_static_word 无需区分来源。"""
    by_py = sorted(entries, key=lambda e: (e[1], e[0]))
    cp_list, py_list, rec_list, py_off, cp_off = [], [], [], 0, 0
    for w, py, rank, jp in by_py:
        cp_list.extend(ord(c) for c in w)
        py_list.extend(list(py) + ["\x00"])
        rec_list.append((py_off, cp_off, rank, len(w)))
        py_off += len(py) + 1
        cp_off += len(w)

    # 简拼索引：按简拼串升序，cn_idx 指拼音表序号
    idx = {}
    for k, (w, py, rank, jp) in enumerate(by_py):
        idx[w] = (k, rank, len(w))
    by_jp = sorted(entries, key=lambda e: (e[3], e[2], e[0]))
    jp_list, jp_rec, jp_off = [], [], 0
    for w, py, rank, jp in by_jp:
        cn_idx, rank_, ln = idx[w]
        jp_list.extend(list(jp) + ["\x00"])
        jp_rec.append((jp_off, cn_idx, rank_, ln))
        jp_off += len(jp) + 1

    out = ["#pragma once", "#include <stdint.h>", "",
           "/* 板上高频层中文词：%d 条，拼音升序；简拼索引按首字母串升序。 */" % len(by_py),
           "/* 由 tools/gen_words_jp.py 生成，勿手改。 */",
           "#define WORD_COUNT %d" % len(by_py),
           "#define WORD_CP_TOTAL %d" % len(cp_list),
           "#define WORD_JP_TOTAL %d" % len(jp_list), ""]

    def dump_u16(name, vals):
        out.append("static const uint16_t %s[%d] = {" % (name, len(vals)))
        line = "    "
        for i, v in enumerate(vals):
            line += "0x%04X, " % v
            if i % 16 == 15:
                out.append(line.rstrip()); line = "    "
        if line.strip():
            out.append(line.rstrip())
        out.append("};"); out.append("")

    def dump_chars(name, vals):
        out.append("static const char %s[%d] = {" % (name, len(vals)))
        line = "    "
        for i, ch in enumerate(vals):
            line += "0x00, " if ch == "\x00" else "'%s', " % ch
            if i % 16 == 15:
                out.append(line.rstrip()); line = "    "
        if line.strip():
            out.append(line.rstrip())
        out.append("};"); out.append("")

    dump_u16("word_cp", cp_list)
    dump_chars("word_py", py_list)
    dump_chars("word_jp", jp_list)

    out.append("typedef struct { uint32_t py_off; uint16_t cp_off; uint16_t rank; uint8_t len; } word_rec_t;")
    out.append("static const word_rec_t word_rec[WORD_COUNT] = {")
    for a, b, c, d in rec_list:
        out.append("    { %d, %d, %d, %d }," % (a, b, c, d))
    out.append("};")
    out.append("")
    out.append("/* 简拼索引：py_off 指向 word_jp（首字母串池），cp_off/rank 沿用 word_cp 与原词一致。 */")
    out.append("static const word_rec_t word_jp_rec[WORD_COUNT] = {")
    for a, b, c, d in jp_rec:
        out.append("    { %d, %d, %d, %d }," % (a, b, c, d))
    out.append("};")

    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(out) + "\n")


def write_words_full(entries, path):
    """全量词表（拼音升序），沿用 words.h 结构，固件不编译，仅作拆层与再生成输入。"""
    by_py = sorted(entries, key=lambda e: (e[1], e[0]))
    cp_list, py_list, rec_list, py_off, cp_off = [], [], [], 0, 0
    for w, py, rank, jp in by_py:
        cp_list.extend(ord(c) for c in w)
        py_list.extend(list(py) + ["\x00"])
        rec_list.append((py_off, cp_off, rank, len(w)))
        py_off += len(py) + 1
        cp_off += len(w)
    out = ["#pragma once", "#include <stdint.h>", "",
           "/* 全量验收词表 %d 条（板上 %s 层的源），拼音升序。 */" % (len(by_py), "high-n"),
           "#define WORD_COUNT %d" % len(by_py),
           "#define WORD_CP_TOTAL %d" % len(cp_list),
           "",
           "static const uint16_t word_cp[WORD_CP_TOTAL] = {"]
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
    for a, b, c, d in rec_list:
        out.append("    { %d, %d, %d, %d }," % (a, b, c, d))
    out.append("};")
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(out) + "\n")


def build_bundle(cn_ext, en_ext):
    """bundle v3：cn(rec/cp/py) + jp(rec/pool) + en(str/tier)，小端，CRC32 覆盖 body。

    v3 相对 v2 只改 rec 布局：cp_off（cn）与 cn_idx（jp）从 u16 升到 u32，
    记录由 9B（<IHHB）变 11B（<IIHB）。原因是扩到 5 万词后 cp 池约 11 万字，
    2 万词时的 44867 已经吃掉 u16 上限的三分之二，再补词必然溢出。
    头部字段与 v2 完全一致，固件按 VERSION 选记录步长与字段宽度。"""
    body = bytearray()
    cp_total = sum(len(e[0]) for e in cn_ext)

    # cn rec
    cp_off = py_off = 0
    for w, py, rank, jp in cn_ext:
        body += struct.pack("<IIHB", py_off, cp_off, rank & 0xFFFF, len(w))
        cp_off += len(w)
        py_off += len(py) + 1
    # cn cp
    for w, py, rank, jp in cn_ext:
        for ch in w:
            body += struct.pack("<H", ord(ch))
    # cn py
    for w, py, rank, jp in cn_ext:
        body += py.encode("ascii") + b"\x00"

    # jp rec：按简拼串升序；第二字段存该词在 cn_rec 里的序号（同一 id 空间）
    by_jp = sorted(cn_ext, key=lambda e: (e[3], e[2], e[0]))
    cn_pos = {e[0]: i for i, e in enumerate(cn_ext)}
    jp_pool_off = 0
    for w, py, rank, jp in by_jp:
        cn_idx = cn_pos[w]
        body += struct.pack("<IIHB", jp_pool_off, cn_idx, rank & 0xFFFF, len(w))
        jp_pool_off += len(jp) + 1
    for w, py, rank, jp in by_jp:
        body += jp.encode("ascii") + b"\x00"

    # en
    for w, t in en_ext:
        body += w.encode("ascii") + b"\x00"
    for w, t in en_ext:
        body += struct.pack("<B", t)

    crc = zlib.crc32(bytes(body)) & 0xFFFFFFFF
    hdr = struct.pack("<4sHHIIIIII", MAGIC, VERSION, 0,
                      len(cn_ext), len(en_ext), len(cn_ext), HDR_LEN, crc, 0)
    return hdr + bytes(body)


def verify_bundle(data, cn_ext, en_ext):
    if len(data) < HDR_LEN:
        raise SystemExit("bundle 太短")
    magic, ver, flags, cn_n, en_n, jp_n, hlen, crc, _r = struct.unpack("<4sHHIIIIII", data[:HDR_LEN])
    if magic != MAGIC or ver != VERSION or hlen != HDR_LEN:
        raise SystemExit("头部不符: %r v%d hlen=%d" % (magic, ver, hlen))
    body = data[HDR_LEN:]
    if (zlib.crc32(body) & 0xFFFFFFFF) != crc:
        raise SystemExit("CRC32 校验失败")
    if cn_n != len(cn_ext) or en_n != len(en_ext) or jp_n != len(cn_ext):
        raise SystemExit("条数不符")
    return True


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--target", type=int, default=50000, help="全量中文词表目标条数")
    ap.add_argument("--high-n", type=int, default=3000, help="板上高频层条数")
    ap.add_argument("--char-rank-max", type=int, default=7811,
                    help="新词组成字的常用度上限（字库共 7811 字；3000 会砍掉疙瘩/馄饨/唠叨这类含次常用字的常用词）")
    ap.add_argument("--write", action="store_true")
    args = ap.parse_args()

    allowed_cp, valid_py, cp_rank, cp_py = parse_font()
    if not os.path.exists(WORDS_BASE):
        shutil.copyfile(WORDS_FULL, WORDS_BASE)   # 首次：把现有 full 固化为基底
    existing = parse_word_header(WORDS_BASE, True)
    en_all = parse_en_header(EN_FULL)
    print("字库: 允许字=%d 合法音节=%d 有音字=%d" % (len(allowed_cp), len(valid_py), len(cp_py)))
    print("现有全量词表: %d 条 | 英文: %d 条" % (len(existing), len(en_all)))

    have = {w for w, _, _ in existing}
    entries, fallback = [], []
    for w, py, rank in existing:
        syls = split_syllables(py, len(w), valid_py)
        if syls is None:
            jp = initials_from_font(w, cp_py)
            fallback.append((w, py, jp))
            entries.append((w, py, rank, jp))
            continue
        entries.append((w, py, rank, initials_of(syls)))
    print("现有词音节切分: 正常 %d / 走字库兜底 %d" % (len(entries) - len(fallback), len(fallback)))
    for w, py, jp in fallback[:10]:
        print("   兜底: %s [%s] -> %s" % (w, py, jp))

    max_rank = max(r for _, _, r in existing)
    need = args.target - len(entries)
    print("需要补词: %d 条（目标 %d）" % (need, args.target))

    new, skip = load_rime(valid_py, allowed_cp, cp_rank, have, args.char_rank_max)
    print("rime 候选可用: %d 条，丢弃统计: %s" % (len(new), dict(skip)))
    # [D590] 补词筛选也改成统一 score，不再用 rime 第三列权重。
    # 反例：「嫉妒」在 rime 里 weight=1（最低档，降序时落在末尾被截断），但字幕语料 1122 次、
    # wordfreq zipf 4.03 —— 明显是常用词却补不进来；「里巷之谈」weight 同样是 1，score 只有 0.0x。
    # 单看上游权重根本分不开这两类，所以把整池候选都算一遍分再取前 need 条：
    # 常用词靠分数自己上来，生僻四字组合自然沉底。
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    import rank_words

    t0 = time.time()
    # [D590 二轮] 名额分两池：
    #   主池 —— 按 base_score（纯词频）取，保证"隔音"这类正常词不被组合词挤掉；
    #   组合池 —— 从主池落选的词里挑"词根组合"加分的（很好玩/很好奇/你好吗 这类
    #             词频偏低但打一半拼音就想整词上屏的口语短语），单独给名额。
    COMBO_QUOTA = 9000
    pool = []
    for (w, py, syls, jp, wt) in new:
        b = rank_words.base_score(w)
        pool.append((w, py, syls, jp, wt, rank_words.score(w), b))
    pool.sort(key=lambda x: (-x[6], x[0]))
    main_n = max(0, need - COMBO_QUOTA)
    main = pool[:main_n]
    seen = set(e[0] for e in main)
    rest = [e for e in pool if e[0] not in seen and e[5] > e[6] + 0.01]
    rest.sort(key=lambda x: (-x[5], x[0]))
    combo_pick = rest[:max(0, min(COMBO_QUOTA, need - len(main)))]
    new = main + combo_pick
    print("补词池 %d 条算分 %.0fs；主池 %d 条（末位 base=%.2f）+ 组合池 %d 条（末位 score=%.2f）" %
          (len(pool), time.time() - t0, len(main), main[-1][6] if main else 0.0,
           len(combo_pick), combo_pick[-1][5] if combo_pick else 0.0))

    for i, (w, py, syls, jp, wt, _f, _b) in enumerate(new):
        entries.append((w, py, max_rank + 1 + i, jp))
    print("补入 %d 条，全量合计 %d 条" % (len(new), len(entries)))

    # [D590] 统一打分重排 —— 上一步的 order 只决定"进谁"，这一步决定"谁排前面"。
    # 旧实现是两套口径混排：老词沿用原表 rank，补词按 rime 权重递增排；而且 rank 字段
    # 是 u16，8.8 万条时 build_bundle 的 `rank & 0xFFFF` 会让 65536 以后的词绕回前排，
    # 整个排序失真（这是疙瘩/念叨被同音组合词压住的第二个原因）。
    # 现在统一按 tools/rank_words.py 的分数排序，再把名次压缩到 u16 安全范围。
    scored = [(w, py, rank_words.score(w), jp) for w, py, rank, jp in entries]
    scored.sort(key=lambda e: (-e[2], e[1], e[0]))
    n_all = len(scored)
    stride = max(1, (n_all + 65534) // 65535)
    entries = [(w, py, i // stride, jp) for i, (w, py, _s, jp) in enumerate(scored)]
    print("统一打分重排: %d 条，rank 压缩步长 %d，rank 上限 %d" %
          (n_all, stride, entries[-1][2]))
    print("   分数最高 12: " + " ".join("%s%.2f" % (w, s) for w, _p, s, _j in scored[:12]))
    print("   分数最低 6:  " + " ".join("%s%.2f" % (w, s) for w, _p, s, _j in scored[-6:]))

    # 简拼码统计
    jp_map = collections.defaultdict(list)
    for w, py, rank, jp in entries:
        jp_map[jp].append(w)
    multi = [(k, v) for k, v in jp_map.items() if len(v) > 1]
    multi.sort(key=lambda kv: -len(kv[1]))
    print("简拼码唯一 %d 个；同码多词 %d 组，最多一组 %d 词" %
          (len(jp_map), len(multi), (len(multi[0][1]) if multi else 0)))
    for k, v in multi[:8]:
        print("   %-6s %d 词: %s" % (k, len(v), " ".join(v[:6])))
    lens = collections.Counter(len(e[3]) for e in entries)
    print("简拼码长度分布:", dict(sorted(lens.items())))

    # 分层
    by_rank = sorted(entries, key=lambda e: e[2])
    board = by_rank[:args.high_n]
    ext = by_rank[args.high_n:]
    en_board = [(w, t) for w, t in en_all if t == 0]
    en_ext = [(w, t) for w, t in en_all if t == 1]
    print("板上层 %d 条 / SD 层 %d 条；英文板上 %d / SD %d" %
          (len(board), len(ext), len(en_board), len(en_ext)))

    # 抽样：目标词位次
    for probe in ("实验", "所以", "开心", "北京", "我们"):
        hits = [(k, len(v)) for k, v in jp_map.items() if probe in v]
        if hits:
            k = hits[0][0]
            grp = sorted(jp_map[k], key=lambda x: next(e[2] for e in entries if e[0] == x))
            print("   %s 简拼码=%s 同码 %d 词，rank 序: %s" %
                  (probe, k, len(grp), " ".join(grp[:8])))

    # [D587] SD 层必须按拼音升序写：固件 sd_dict_cn_lower_bound() 走二分，前提是 rec 数组
    # 按 py 升序。原来这里直接把按 rank 排好的 ext 交给 build_bundle，17000 条里 8412 处逆序，
    # 二分落点随机（查 niha 落到 tongming），前缀词/精确词几乎收不到 —— 表现就是"打长词
    # 只剩单字候选、要按好几次空格"。板上层 write_board_cn 内部已经按 py 排，所以只有 SD 层坏。
    ext = sorted(ext, key=lambda e: (e[1], e[0]))
    bundle = build_bundle(ext, en_ext)
    verify_bundle(bundle, ext, en_ext)
    print("bundle v2 自检通过，体积 %.1f KB" % (len(bundle) / 1024.0))

    cp_b = sum(len(e[0]) for e in board) * 2
    py_b = sum(len(e[1]) + 1 for e in board)
    jp_b = sum(len(e[3]) + 1 for e in board)
    rec_b = len(board) * 9 * 2
    print("板上层 rodata 估算: cp=%d py=%d jp=%d rec=%d 合计≈%d B (%.0f KB)" %
          (cp_b, py_b, jp_b, rec_b, cp_b + py_b + jp_b + rec_b,
           (cp_b + py_b + jp_b + rec_b) / 1024.0))

    if not args.write:
        print("\n(dry-run，未落盘；加 --write 生成三样产物)")
        return

    os.makedirs(FULL_DIR, exist_ok=True)
    os.makedirs(OUT_DIR, exist_ok=True)
    write_words_full(entries, WORDS_FULL)
    write_board_cn(board, os.path.join(OUT_DIR, "words_board.h"))
    write_board_cn(board, WORDS_BOARD)
    for name in ("dict.bin", "dict.bak.bin"):
        with open(os.path.join(OUT_DIR, name), "wb") as f:
            f.write(bundle)
    print("\n已写出:")
    print("  %s（全量 %d 条）" % (WORDS_FULL, len(entries)))
    print("  %s（板上 %d 条 + 简拼索引）" % (WORDS_BOARD, len(board)))
    print("  %s/dict.bin (+ .bak.bin) %.1f KB" % (OUT_DIR, len(bundle) / 1024.0))
    print("推送路径: /sdcard/ime/dict.bin 与 /sdcard/ime/dict.bak.bin")


if __name__ == "__main__":
    main()