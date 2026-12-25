# -*- coding: utf-8 -*-
"""#330 词组模糊音离线回测：解析板上 words.h，评估连写拼音切分成功率、
可混淆音节覆盖面，以及声母混淆输入经变体枚举能否回匹配原词。仅离线评估，不入库固件。"""
import re, os, sys

ROOT = r"F:\esp32\typewriter-s3"
WORDS = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, "main", "words.h")
MODE = sys.argv[2] if len(sys.argv) > 2 else "old"   # old: 平翘舌/n·l/f·h；new: 再并 r/l、in/ing、en/eng
FONT = os.path.join(ROOT, "main", "font_cjk16x24.h")

src = open(WORDS, encoding="utf-8").read()
font = open(FONT, encoding="utf-8").read()

def block(name):
    m = re.search(name + r"\s*=\s*\{(.*?)\};", src, re.S)
    return m.group(1)

# 音节全集
pys = re.findall(r'"([^"]+)"', re.search(
    r"cjk16_py\[CJK16_PY_COUNT\] = \{(.*?)\};", font, re.S).group(1))
VALID = set(pys)

# 词库 cp / py / rec
cp_block = block(r"word_cp\[WORD_CP_TOTAL\]")
cps = [int(x, 16) for x in re.findall(r"0x[0-9a-fA-F]+", cp_block)]

py_block = block(r"word_py\[\d+\]")
py_chars = []
for m in re.finditer(r"'(.)'|0x00", py_block):
    py_chars.append(m.group(1) if m.group(1) else "\x00")
py = "".join(py_chars)

rec_block = block(r"word_rec\[WORD_COUNT\]")
recs = [(int(a), int(b), int(c), int(d)) for a, b, c, d in
        re.findall(r"\{\s*(\d+)\s*,\s*(\d+)\s*,\s*(\d+)\s*,\s*(\d+)\s*\}", rec_block)]

def norm(s):
    t = s
    if t[:2] in ("zh", "ch", "sh"):
        t = t[0] + t[2:]
    if MODE == "new":
        if t[0] in "nlr":
            t = "l" + t[1:]
    else:
        if t[0] in "nl":
            t = "l" + t[1:]
    if t[0] in "fh":
        t = "f" + t[1:]
    if MODE == "new":
        if t.endswith("ing"):
            t = t[:-3] + "in"
        elif t.endswith("eng"):
            t = t[:-3] + "en"
    return t

def equiv(syl):
    k = norm(syl)
    return [p for p in pys if norm(p) == k]

def split_syl(s):
    out, p = [], s
    while p:
        L = 0
        for l in range(min(6, len(p)), 1, -1):
            if p[:l] in VALID:
                L = l; break
        if L == 0 and p[0] in VALID:
            L = 1
        if L == 0:
            return None
        out.append(p[:L]); p = p[L:]
    return out

def variants(s):
    syls = split_syl(s)
    if syls is None:
        return None
    opts = [equiv(x) for x in syls]
    res = []
    # 朴素笛卡尔积（词组音节少，封顶 16 支供评估）
    def rec(i, cur):
        if len(res) >= 16: return
        if i == len(opts):
            res.append(cur); return
        for o in opts[i]:
            rec(i + 1, cur + o)
    rec(0, "")
    return syls, res

n_word = 0
n_multi = 0
split_ok = 0
split_fail = 0
has_confuse = 0          # 含至少一个可混淆音节的词组
hit_back = 0            # 混淆输入变体回匹配原词成功
confuse_pairs = []
fail_samples = []
hit_samples = []

for pyoff, cpoff, rank, length in recs:
    n_word += 1
    end = py.index("\x00", pyoff)
    s = py[pyoff:end]
    if length < 2:
        continue
    n_multi += 1
    syls = split_syl(s)
    if syls is None or "".join(syls) != s:
        split_fail += 1
        if len(fail_samples) < 15: fail_samples.append(s)
        continue
    split_ok += 1
    conf_idx = [i for i, x in enumerate(syls) if len(equiv(x)) > 1]
    if not conf_idx:
        continue
    has_confuse += 1
    # 逐个可混淆音节换成等价另一个，生成误输入，检验变体是否含原词
    ok_any = False
    for ci in conf_idx:
        alt = [e for e in equiv(syls[ci]) if e != syls[ci]]
        for a in alt:
            wrong = syls[:ci] + [a] + syls[ci + 1:]
            wrong_s = "".join(wrong)
            v = variants(wrong_s)
            if v and s in v[1]:
                ok_any = True
                if len(hit_samples) < 15:
                    hit_samples.append((wrong_s, s))
    if ok_any:
        hit_back += 1
    else:
        if len(confuse_pairs) < 15:
            confuse_pairs.append((s, syls))

print(f"规则 {MODE}｜词表 {os.path.basename(WORDS)}")
print(f"总记录 {n_word}，多字词组 {n_multi}")
print(f"切分成功 {split_ok}，切分失败 {split_fail}（失败率 {split_fail/n_multi*100:.1f}%）")
print(f"含可混淆音节词组 {has_confuse}（占多字词 {has_confuse/n_multi*100:.1f}%）")
print(f"混淆输入变体回匹配原词成功 {hit_back}（占有混淆音节词组 {hit_back/max(1,has_confuse)*100:.1f}%）")
print("\n切分失败样本:", fail_samples)
print("\n回匹配成功样本 (误输入 -> 原词):")
for w, s in hit_samples: print(f"  {w} -> {s}")
print("\n含混淆但未回匹配样本:", confuse_pairs)
