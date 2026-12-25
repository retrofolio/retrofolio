# -*- coding: utf-8 -*-
"""样例：按"扩充后"的字段拼装词条，看看比现在厚多少（不生成 bin，只打印）。"""
import csv, gzip, re, sys

csv.field_size_limit(10 ** 9)
EN = r"tools\dict_data\ecdict.csv"
CN = r"tools\dict_data\cedict.txt.gz"

WANT_EN = {"abandon", "run", "efficiency", "resilient"}
WANT_CN = {"shijie", "xuexi"}


def fmt_exchange(ex):
    """: -> 词形变化人话版"""
    if not ex:
        return ""
    names = {"p": "过去式", "d": "过去分词", "i": "现在分词", "3": "三单",
             "r": "比较级", "t": "最高级", "s": "复数"}
    out = []
    for part in ex.split("/"):
        if ":" not in part:
            continue
        k, v = part.split(":", 1)
        if k in names:
            out.append("%s %s" % (names[k], v))
    return "；".join(out)


def en_rows():
    r = csv.reader(open(EN, encoding="utf-8", errors="replace", newline=""))
    h = next(r)
    c = {n: i for i, n in enumerate(h)}
    for row in r:
        w = (row[c["word"]] or "").strip()
        if w.lower() in WANT_EN:
            yield w, row, c


for w, row, c in en_rows():
    tr = (row[c["translation"]] or "").strip()
    de = (row[c["definition"]] or "").strip()
    pos = (row[c["pos"]] or "").strip()
    ex = fmt_exchange((row[c["exchange"]] or "").strip())
    cols = (row[c["collins"]] or "").strip()
    ox = (row[c["oxford"]] or "").strip()
    bnc, frq = (row[c["bnc"]] or "").strip(), (row[c["frq"]] or "").strip()
    print("=" * 60)
    print("词头:", w, " 音标:", (row[c["phonetic"]] or "").strip())
    print("标签: 柯林斯", cols or "-", " 牛津3000", "是" if ox == "1" else "否",
          " 词频 bnc", bnc or "-", " frq", frq or "-")
    print("词性:", pos or "-")
    print("中文释义:", tr)
    print("英文释义:", de.replace("\n", " / ") if de else "(缺)")
    print("词形:", ex or "-")

print()
print("=" * 60)
LINE_RE = re.compile(r"^(\S+)\s+(\S+)\s+\[([^\]]*)\]\s+/(.*)/\s*$")
acc = {}
with gzip.open(CN, "rt", encoding="utf-8", errors="replace") as f:
    for line in f:
        if line.startswith("#"):
            continue
        m = LINE_RE.match(line.strip())
        if not m:
            continue
        trad, simp, py, defs = m.groups()
        key = re.sub(r"[0-9]", "", py).replace(" ", "").lower()
        if key in WANT_CN:
            acc.setdefault((key, simp), []).extend(
                [d.strip() for d in defs.split("/") if d.strip()])
for (key, simp), defs in acc.items():
    print("=" * 60)
    print("拼音键:", key, " 汉字:", simp, " 义项数:", len(defs))
    for i, d in enumerate(defs, 1):
        print("  %d. %s" % (i, d))