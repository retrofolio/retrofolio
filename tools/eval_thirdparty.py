# -*- coding: utf-8 -*-
"""
第三方词表离线规模评估（#325a，只读不写固件）。

- 读全量基准 backup/dual/headers-full/ 现有词表，去重；
- 读 thirdparty/parsed/ 标准化中间文本；
- 中文：纯中文 2..4 字，复用 gen_words 黑名单；按 wordfreq cB 命中分桶；
- 英文：小写字母 3..12，原词含大写(人名/专名)剔除；
- 输出可并入存量、命中/未命中分布与抽样，供门槛裁剪与名额决策。

用法：python eval_thirdparty.py [--cb-max 520]
"""
import os, re, sys, argparse, collections

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gen_words as gw  # 其顶层已配置 UTF-8 stdout

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FULL = os.path.join(ROOT, "backup", "dual", "headers-full")
PARSED = os.path.join(ROOT, "tools", "thirdparty", "parsed")

CN_RE = re.compile(r"^[\u4e00-\u9fff]+$")
EN_RE = re.compile(r"^[a-z][a-z'\-]*$")


def block(src, name):
    m = re.search(name + r"\[[^\]]*\]\s*=\s*\{(.*?)\};", src, re.S)
    return m.group(1) if m else ""


def load_existing_cn():
    """从全量 words.h.full 解析现有中文词面集合。"""
    src = open(os.path.join(FULL, "words.h.full"), encoding="utf-8").read()
    cp = [int(x, 16) for x in re.findall(r"0x[0-9a-fA-F]+", block(src, "word_cp"))]
    py_raw = block(src, "word_py")
    py_chars = []
    for m in re.finditer(r"'([^'])'|0x00", py_raw):
        py_chars.append(m.group(1) if m.group(1) is not None else "\x00")
    py = "".join(py_chars)
    words = set()
    for m in re.finditer(r"\{\s*(\d+),\s*(\d+),\s*(\d+),\s*(\d+)\s*\}", block(src, "word_rec")):
        py_off, cp_off, _rank, ln = map(int, m.groups())
        words.add("".join(chr(cp[cp_off + k]) for k in range(ln)))
    return words


def load_existing_en():
    src = open(os.path.join(FULL, "en_words.h.full"), encoding="utf-8").read()
    return set(re.findall(r'"([^"]*)"', block(src, "en_words")))


def read_lines(path):
    items = []
    with open(path, encoding="utf-8") as f:
        for line in f:
            p = line.rstrip("\n").rstrip("\r").split("\t")
            if len(p) < 2 or not p[0].strip():
                continue
            w, py = p[0].strip(), p[1].strip()
            wt = int(p[2]) if len(p) > 2 and p[2].strip().isdigit() else 0
            items.append((w, py, wt))
    return items


def load_wb(lang):
    """通用 wordfreq 桶加载：large_<lang>.msgpack.gz；失败返 None。"""
    if os.path.exists(gw.WF_DEFAULT):
        sys.path.insert(0, gw.WF_DEFAULT)
    import gzip, msgpack
    for name in (f"large_{lang}.msgpack.gz", f"small_{lang}.msgpack.gz"):
        p = os.path.join(gw.WF_DEFAULT, "wordfreq", "data", name)
        if os.path.exists(p):
            with gzip.open(p, "rb") as f:
                data = msgpack.load(f, raw=False)
            wb = {}
            for i, b in enumerate(data[1:]):
                for w in b:
                    wb[w] = i
            print(f"wordfreq loaded {name}: {len(wb)} words")
            return wb
    print(f"warn: {lang} wordfreq not found")
    return None


DERIV_SUF = ("ation", "tions", "ment", "ness", "ity", "able", "ible", "ous",
              "ive", "ally", "ably")
PLAIN_SUF = ("ed", "ing", "es", "ly", "er", "est", "s", "y")


def stem(w):
    """粗略去常见屈折/派生后缀，返回词根候选列表。"""
    out = [w]
    for suf in DERIV_SUF:
        if w.endswith(suf) and len(w) - len(suf) >= 3:
            out.append(w[: -len(suf)])
    for suf in PLAIN_SUF:
        if w.endswith(suf) and len(w) - len(suf) >= 3:
            out.append(w[: -len(suf)])
    return out


def junk_en(w):
    """无意义字母组合：全辅音 3 字母、重复/顺序字母串。"""
    if len(w) <= 3 and not re.search(r"[aeiou]", w):
        return True
    if len(w) == 3 and len(set(w)) == 1:
        return True
    return False


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--cb-max", type=int, default=520)
    args = ap.parse_args()

    ex_cn = load_existing_cn()
    ex_en = load_existing_en()
    wb = load_wb("zh")
    wb_en = load_wb("en")

    # ── 中文 ──
    tp_cn = read_lines(os.path.join(PARSED, "zh_rimeice.txt"))
    cn_new, cn_hit, cn_cold = [], [], []
    skip = collections.Counter()
    for w, py, wt in tp_cn:
        if w in ex_cn or w in gw.DROP_WORDS:
            continue
        if not CN_RE.match(w):
            skip["noncn"] += 1; continue
        if not (2 <= len(w) <= 4):
            skip["len"] += 1; continue
        cb = wb.get(w, 9999) if wb else 9999
        rec = (w, py, cb, wt)
        cn_new.append(rec)
        if cb <= args.cb_max:
            cn_hit.append(rec)
        else:
            cn_cold.append(rec)

    print("=== 中文第三方 ===")
    print(f"载入 {len(tp_cn)}；去重现有/黑名单后新增 {len(cn_new)}")
    print(f"  wordfreq 命中(cB≤{args.cb_max}): {len(cn_hit)}；未命中/冷词: {len(cn_cold)}")
    print(f"  跳过: {dict(skip)}")
    ld = collections.Counter(len(w) for w, _, _, _ in cn_new)
    print(f"  长度分布: {dict(sorted(ld.items()))}")
    cn_hit.sort(key=lambda x: (x[2], -x[3]))
    print("  命中头部抽样(前 30):")
    for w, py, cb, wt in cn_hit[:30]:
        print(f"    {w:10s} {py:16s} cB={cb}")

    # ── 英文 ──
    tp_en = read_lines(os.path.join(PARSED, "en_rimeice.txt"))
    en_new, en_upper = [], 0
    skip_en = collections.Counter()
    for w, _py, wt in tp_en:
        if w in ex_en:
            continue
        if w != w.lower():
            en_upper += 1; continue  # 人名/专名/缩写
        if not EN_RE.match(w) or not (3 <= len(w) <= 12):
            skip_en["form"] += 1; continue
        en_new.append((w, wt))
    en_words = {w for w, _ in en_new}
    en_hit, en_cold, en_junk, en_deriv = [], [], [], []
    for w, wt in en_new:
        if junk_en(w):
            en_junk.append((w, wt)); continue
        roots = stem(w)
        if any(r != w and (r in en_words or r in ex_en) for r in roots):
            en_deriv.append((w, wt)); continue
        cb = wb_en.get(w, 9999) if wb_en else 9999
        if cb <= args.cb_max:
            en_hit.append((w, cb, wt))
        else:
            en_cold.append((w, cb, wt))
    print("\n=== 英文第三方 ===")
    print(f"载入 {len(tp_en)}；剔除原词大写 {en_upper}；去重现有后新增 {len(en_new)}；形态跳过 {dict(skip_en)}")
    print(f"  无意义组合: {len(en_junk)}；派生词(词根已在表/候选): {len(en_deriv)}")
    print(f"  wordfreq 命中(cB≤{args.cb_max}): {len(en_hit)}；未命中/冷词: {len(en_cold)}")
    led = collections.Counter(len(w) for w, _, _ in en_hit)
    print(f"  命中长度分布: {dict(sorted(led.items()))}")
    en_hit.sort(key=lambda x: (x[1], x[0]))
    print("  命中头部抽样(前 30):")
    for w, cb, _ in en_hit[:30]:
        print(f"    {w:14s} cB={cb}")

    print("\n=== 并入规模结论(粗筛，字模/拼音合法性由 gen_words 通道二次把关) ===")
    print(f"中文可补(命中常用度): {len(cn_hit)}；冷词备选: {len(cn_cold)}")
    print(f"英文可补(命中常用度、去派生/组合): {len(en_hit)}；冷词 {len(en_cold)}；派生 {len(en_deriv)}；组合 {len(en_junk)}")

    out_dir = os.path.join(os.path.dirname(PARSED), "eval")
    os.makedirs(out_dir, exist_ok=True)
    with open(os.path.join(out_dir, "cn_hit.tsv"), "w", encoding="utf-8") as f:
        for w, py, cb, wt in cn_hit:
            f.write(f"{w}\t{py}\t{cb}\t{wt}\n")
    with open(os.path.join(out_dir, "en_hit.tsv"), "w", encoding="utf-8") as f:
        for w, cb, wt in en_hit:
            f.write(f"{w}\t{cb}\t{wt}\n")
    print(f"\n清单已导出: {out_dir}\\cn_hit.tsv / en_hit.tsv")


if __name__ == "__main__":
    main()
