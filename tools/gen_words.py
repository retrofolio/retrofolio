# -*- coding: utf-8 -*-
"""
离线生成 ESP32 拼音输入法词表 words.h。
- 保留现有 words.h 已验收词（沿用既定拼音，避免多音字取错）；
- 候选来自 jieba 内置词典（成词 + 词性可过滤），用 wordfreq 中文 cB 词频桶
  作为常用度排序（cB 越小越常用）；只收词频表命中、字在 GB2312 6763 字库内、
  音节合法、长度 2..4 的纯中文词。
- wordfreq 仅为生成期离线依赖，固件运行期不需要。

用法（沙箱 python 3.13，自带 pypinyin/jieba；wordfreq/msgpack 装到临时目录）：
  python gen_words.py --target 8000            # dry-run，只打印统计与抽样
  python gen_words.py --target 8000 --write    # 落盘 main/words.h
"""
import re, os, sys, io, argparse, collections
from pypinyin import lazy_pinyin, Style

sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding="utf-8")

ROOT = r"F:\esp32\typewriter-s3\main"
FONT = os.path.join(ROOT, "font_cjk16x24.h")
WORDS = os.path.join(ROOT, "words.h")
PY_MAX = 15  # IME_PY_LEN-1
# 人工订正的新词拼音（pypinyin 多音字取错时覆盖；现有词不经过此表）
PY_OVERRIDE = {
    "重回": "chonghui",
    "着实": "zhuoshi",   # 着 zhuó，非 zhe
}
# 人工剔除：jieba 误切/非词，以及不雅、违法犯罪、武器、政治敏感、音译地名/
# 专名、游戏名等不宜出现在写作候选里的词条（现有旧词不经过此表，不受影响）。
DROP_WORDS = {
    "地被",
    # 2 字：不雅 / 违法 / 武器 / 音译地名 / 灰产
    "口交", "女优", "射精", "性欲", "臀部", "荡妇", "贩毒", "越狱",
    "路易", "基辅", "网赚", "核弹", "核武", "枪支", "纵火", "大便",
    # 3 字：政治人物称谓 / 武器
    "毛主席", "装甲车",
    # 4 字：酷刑暴力 / 色情暗示 / 违法犯罪 / 政治敏感 / 专名 / 游戏
    "三权分立", "五马分尸", "刑讯逼供", "反恐精英", "大开杀戒", "夺宝奇兵",
    "寻欢作乐", "干柴烈火", "想入非非", "扫黄打非", "断子绝孙", "新婚之夜",
    "暴力犯罪", "杀人灭口", "杀身之祸", "欲仙欲死", "污言秽语", "焚书坑儒",
    "男欢女爱", "留党察看", "碎尸万段", "突然袭击", "翻云覆雨", "自由思想",
    "自由言论", "草菅人命", "谋财害命", "贪污受贿", "赶尽杀绝", "跳楼自杀",
    "迫害致死", "逆我者亡", "雷锋精神", "非法占有", "非法拘禁", "革命先烈",
    "马其顿人", "魔兽争霸", "黑客攻击", "黑恶势力", "自寻死路",
}
WF_DEFAULT = os.path.expandvars(r"%LOCALAPPDATA%\Doubao\User Data\Default\.doubao\agent_mode\workspace\.sessions\38453799406352898\agents\m_0cwekUd9Z3c\tmp\wf")

def block(src, name):
    m = re.search(name + r"\[[^\]]*\]\s*=\s*\{(.*?)\};", src, re.S)
    return m.group(1) if m else ""

def parse_font():
    src = open(FONT, encoding="utf-8").read()
    cp = [int(x, 16) for x in re.findall(r"0x[0-9a-fA-F]+", block(src, "cjk16_cp"))]
    rank = [int(x) for x in re.findall(r"\d+", block(src, "cjk16_rank"))]
    pys = re.findall(r'"([a-z]+)"', block(src, "cjk16_py"))
    cp_rank = {c: rank[i] for i, c in enumerate(cp)}
    return set(cp), set(pys), cp_rank

def parse_existing():
    src = open(WORDS, encoding="utf-8").read()
    cp = [int(x, 16) for x in re.findall(r"0x[0-9a-fA-F]+", block(src, "word_cp"))]
    chars = []
    for m in re.finditer(r"'(.)'|0x00", block(src, "word_py")):
        chars.append(m.group(1) if m.group(1) is not None else "\x00")
    py = "".join(chars)
    recs = []
    for line in block(src, "word_rec").splitlines():
        nums = re.findall(r"\d+", line)
        if len(nums) == 4:
            recs.append(tuple(int(x) for x in nums))
    existing = {}
    order = []
    for pyoff, cpoff, rank, ln in recs:
        word = "".join(chr(cp[cpoff + k]) for k in range(ln))
        p = py[pyoff:pyoff + 16].split("\x00")[0]
        existing[word] = (p, rank)
        order.append(word)
    return existing, order

def load_wordfreq(wf_dir):
    """返回 {词: cB 桶索引}；找不到数据返回 None。"""
    if not wf_dir:
        return None
    if os.path.exists(wf_dir):
        sys.path.insert(0, wf_dir)
    for name in ("large_zh.msgpack.gz", "small_zh.msgpack.gz"):
        p = os.path.join(wf_dir, "wordfreq", "data", name)
        if os.path.exists(p):
            import gzip, msgpack
            with gzip.open(p, "rb") as f:
                data = msgpack.load(f, raw=False)
            buckets = data[1:]
            wb = {}
            for i, b in enumerate(buckets):
                for w in b:
                    wb[w] = i
            print(f"wordfreq loaded {name}: {len(wb)} words")
            return wb
    print("warn: wordfreq data not found, fall back to jieba freq")
    return None

def load_thirdparty(path):
    """读第三方标准化中间文本 -> [(word, py, weight)]；文件缺失/留空返回空表。
    拼音沿用上游 rime 注音（连写、无声调、ü 已作 v），不再用 pypinyin 重取，避免多音字取错。"""
    items = []
    if not path or not os.path.exists(path):
        return items
    with open(path, encoding="utf-8") as f:
        for line in f:
            p = line.rstrip("\n").rstrip("\r").split("\t")
            if len(p) < 2:
                continue
            w, py = p[0].strip(), p[1].strip()
            wt = int(p[2]) if len(p) > 2 and p[2].strip().isdigit() else 0
            if w and py:
                items.append((w, py, wt))
    return items

def norm_syl(s):
    return s.replace("ü", "v")

def to_pinyin(word, valid_py):
    syl = lazy_pinyin(word, style=Style.NORMAL)
    syl = [norm_syl(s) for s in syl]
    if any(s not in valid_py for s in syl):
        return None
    joined = "".join(syl)
    if len(joined) > PY_MAX:
        return None
    return joined

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--target", type=int, default=10000)
    ap.add_argument("--idiom", type=int, default=1000, help="额外并入的四字成语/四字常用词条数")
    ap.add_argument("--write", action="store_true")
    ap.add_argument("--wf-dir", default=WF_DEFAULT)
    ap.add_argument("--cb-max", type=int, default=520)
    ap.add_argument("--thirdparty", default=os.path.join(os.path.dirname(__file__),
                    "thirdparty", "parsed", "zh_rimeice.txt"),
                    help="第三方纯文本词表中间文本（词条\\t连写拼音\\t权重\\t来源）；留空关闭")
    args = ap.parse_args()

    allowed_cp, valid_py, cp_rank = parse_font()
    existing, ex_order = parse_existing()
    wb = load_wordfreq(args.wf_dir)
    CHAR_RANK_MAX = 3000  # 组成字须为前 3000 常用字
    print(f"allowed chars={len(allowed_cp)} valid syllables={len(valid_py)} existing words={len(existing)}")

    import jieba, os as _os
    d = _os.path.join(_os.path.dirname(jieba.__file__), "dict.txt")
    cand = []
    with open(d, encoding="utf-8") as f:
        for line in f:
            parts = line.split()
            if len(parts) < 2:
                continue
            pos = parts[2] if len(parts) > 2 else "?"
            cand.append((parts[0], int(parts[1]), pos))
    # jieba dict 本身按词频降序，保险起见再排一次
    cand.sort(key=lambda x: -x[1])

    # 剔除专名/人名/地名/机构/数词/语素/待查等；保留常用实词与虚词
    POS_BLACK = {"nr", "nrt", "nrfg", "ns", "nt", "nz", "m", "mq",
                 "zg", "x", "f", "s", "q", "j", "k", "u", "e", "o",
                 "y", "g", "dg", "mg", "bg", "i", "l"}

    def ok_word(w):
        if not (2 <= len(w) <= 4):
            return False
        for ch in w:
            o = ord(ch)
            if not (0x4e00 <= o <= 0x9fff):
                return False
            if o not in allowed_cp:
                return False
            if cp_rank[o] > CHAR_RANK_MAX:
                return False
        return True

    seen = set(existing.keys())

    # ── 成语 / 四字常用词通道：jieba 标记 i；四字纯中文；字在 GB2312 全量字库（不限常用字 rank）；
    #    拼音合法且 ≤15 字符；按 wordfreq cB 升序（无频桶按 jieba freq 降序）取头部。 ──
    idiom = []
    idm_skip = collections.Counter()
    for w, freq, pos in cand:
        if pos != "i":
            continue
        if w in seen or w in DROP_WORDS:
            continue
        if len(w) != 4 or not re.fullmatch(r"[\u4e00-\u9fff]+", w):
            idm_skip["noncn"] += 1; continue
        if any(ord(c) not in allowed_cp for c in w):
            idm_skip["font"] += 1; continue
        py = PY_OVERRIDE.get(w) or to_pinyin(w, valid_py)
        if py is None or len(py) > PY_MAX:
            idm_skip["py"] += 1; continue
        cb = wb.get(w, 9999) if wb else 9999
        idiom.append((w, py, cb, freq))
        seen.add(w)
    idiom.sort(key=lambda x: (x[2], -x[3]))
    idiom = idiom[:args.idiom]

    # ── 普通高频词通道：2..4 字常用实词/虚词，组成字限前 3000 常用字，cB ≤ 上限 ──
    new = []  # (word, py, cb, freq)
    skip_noncn = skip_char = skip_py = skip_pos = skip_cb = 0
    for w, freq, pos in cand:
        if pos == "i":
            continue  # 成语已分流
        if w in seen or w in DROP_WORDS:
            continue
        if not re.fullmatch(r"[\u4e00-\u9fff]+", w):
            skip_noncn += 1
            continue
        if pos in POS_BLACK:
            skip_pos += 1
            continue
        if not ok_word(w):
            skip_char += 1
            continue
        py = PY_OVERRIDE.get(w) or to_pinyin(w, valid_py)
        if py is None or len(py) > PY_MAX:
            skip_py += 1
            continue
        cb = wb.get(w, 9999) if wb else 9999
        if cb > args.cb_max:
            skip_cb += 1
            continue
        new.append((w, py, cb, freq))
        seen.add(w)

    # ── 第三方词表通道（rime-ice 等，#325）：沿用上游注音，复用字库/黑名单过滤；
    #    无 wordfreq cB 命中，cb 置 9999 落常用词之后，不抢现有常用词位置。 ──
    tp_items = load_thirdparty(args.thirdparty)
    tp_skip = collections.Counter()
    tp_added = 0
    for w, py, wt in tp_items:
        if w in seen or w in DROP_WORDS:
            continue
        if not re.fullmatch(r"[\u4e00-\u9fff]+", w):
            tp_skip["noncn"] += 1; continue
        if not ok_word(w):
            tp_skip["char"] += 1; continue
        if len(py) > PY_MAX or not py.isascii() or not py.isalpha():
            tp_skip["py"] += 1; continue
        new.append((w, py, 9999, wt))
        seen.add(w)
        tp_added += 1
    print(f"thirdparty loaded={len(tp_items)} added={tp_added} skip={dict(tp_skip)}")

    # 排序：cB 升序（常用在前），同桶按 jieba freq 降序；普通词名额 = 目标 - 现有 - 成语
    new.sort(key=lambda x: (x[2], -x[3]))
    norm_quota = max(0, args.target - len(existing) - len(idiom))
    new = new[:norm_quota]

    print(f"skipped non-cn={skip_noncn} pos-black={skip_pos} char-not-in-font={skip_char} "
          f"bad-pinyin={skip_py} cb-above-max={skip_cb}")
    print(f"idiom kept={len(idiom)} skip={dict(idm_skip)}")
    print(f"normal new={len(new)} total would be={len(existing)+len(new)+len(idiom)}")

    # 合并：现有词保留原 rank；普通新词接其后；成语排最后（静态兜底靠后，不抢常用词位置）
    max_old_rank = max(r for _, r in existing.values())
    entries = []  # (word, py, rank)
    for w in ex_order:
        p, r = existing[w]
        entries.append((w, p, r))
    for i, (w, py, cb, freq) in enumerate(new):
        entries.append((w, py, max_old_rank + 1 + i))
    idm_base = max_old_rank + len(new)
    for i, (w, py, cb, freq) in enumerate(idiom):
        entries.append((w, py, idm_base + 1 + i))

    # 长度分布
    from collections import Counter
    print("len dist:", dict(sorted(Counter(len(w) for w, _, _ in entries).items())))

    print("\n-- sample new words (by cB, top 40) --")
    for w, py, cb, freq in new[:40]:
        print(f"  {w:8s} {py:16s} cB={cb}")

    print("\n-- sample new words tail around cutoff --")
    for w, py, cb, freq in new[-20:]:
        print(f"  {w:8s} {py:16s} cB={cb}")

    print("\n-- sample idiom top 40 --")
    for w, py, cb, freq in idiom[:40]:
        print(f"  {w:8s} {py:16s} cB={cb}")
    print("\n-- sample idiom tail around cutoff --")
    for w, py, cb, freq in idiom[-20:]:
        print(f"  {w:8s} {py:16s} cB={cb}")

    # 体积估算
    cp_bytes = sum(len(w) for w, _, _ in entries) * 2
    py_bytes = sum(len(py) + 1 for _, py, _ in entries)
    rec_bytes = len(entries) * 8
    print(f"\nestimate rodata: cp={cp_bytes} py={py_bytes} rec={rec_bytes} total={cp_bytes+py_bytes+rec_bytes} bytes")

    if not args.write:
        print("\n(dry-run, no file written)")
        return

    # 按拼音升序排序（与现有文件一致，便于人工核对）
    entries.sort(key=lambda e: (e[1], e[0]))

    cp_list, py_list, rec_list = [], [], []
    py_off = 0
    cp_off = 0
    for w, py, rank in entries:
        cps = [ord(c) for c in w]
        cp_list.extend(cps)
        py_list.extend(list(py) + ["\x00"])
        rec_list.append((py_off, cp_off, rank, len(w)))
        py_off += len(py) + 1
        cp_off += len(w)

    out = []
    out.append("#pragma once")
    out.append("#include <stdint.h>")
    out.append("")
    out.append(f"/* 高频词组 {len(entries)} 个，按拼音串升序。拼音=无声调音节连写；码位 uint16。 */")
    out.append(f"#define WORD_COUNT {len(entries)}")
    out.append(f"#define WORD_CP_TOTAL {len(cp_list)}")
    out.append("")
    out.append("static const uint16_t word_cp[WORD_CP_TOTAL] = {")
    line = "    "
    for i, c in enumerate(cp_list):
        line += f"0x{c:04X}, "
        if i % 16 == 15:
            out.append(line.rstrip()); line = "    "
    if line.strip():
        out.append(line.rstrip())
    out.append("};")
    out.append("")
    out.append(f"static const char word_py[{len(py_list)}] = {{")
    line = "    "
    for i, ch in enumerate(py_list):
        if ch == "\x00":
            line += "0x00, "
        else:
            line += f"'{ch}', "
        if i % 16 == 15:
            out.append(line.rstrip()); line = "    "
    if line.strip():
        out.append(line.rstrip())
    out.append("};")
    out.append("")
    out.append("typedef struct { uint32_t py_off; uint16_t cp_off; uint16_t rank; uint8_t len; } word_rec_t;")
    out.append(f"static const word_rec_t word_rec[WORD_COUNT] = {{")
    for pyoff, cpoff, rank, ln in rec_list:
        out.append(f"    {{ {pyoff}, {cpoff}, {rank}, {ln} }},")
    out.append("};")
    out.append("")

    with open(WORDS, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(out))
    print(f"\nwritten {WORDS}: words={len(entries)} cp={len(cp_list)} py={len(py_list)}")

if __name__ == "__main__":
    main()
