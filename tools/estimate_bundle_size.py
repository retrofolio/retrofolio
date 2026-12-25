# -*- coding: utf-8 -*-
"""按 SD bundle 实际结构估算第三方词表各档体积（只读，不落盘）。
中文每条 = 9B 记录 + 2*字数(cp u16) + (拼音长+1)；英文每条 = (词长+1) + 1B tier。
对照板子 8MB PSRAM、16MB Flash。"""
import os, re, sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gen_words as gw

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PARSED = os.path.join(ROOT, "tools", "thirdparty", "parsed")
CN_RE = re.compile(r"^[\u4e00-\u9fff]+$")
EN_RE = re.compile(r"^[a-z][a-z'\-]*$")


def read_lines(path):
    out = []
    with open(path, encoding="utf-8") as f:
        for line in f:
            p = line.rstrip("\n").rstrip("\r").split("\t")
            if len(p) < 2 or not p[0].strip():
                continue
            out.append((p[0].strip(), p[1].strip()))
    return out


def kb(n): return n / 1024.0


def main():
    wb = gw.load_wordfreq(gw.WF_DEFAULT)
    wb_en = gw.load_wordfreq("en") if hasattr(gw, "WF_DEFAULT") else None
    if wb_en is None:
        import gzip, msgpack
        for name in ("large_en.msgpack.gz", "small_en.msgpack.gz"):
            p = os.path.join(gw.WF_DEFAULT, "wordfreq", "data", name)
            if os.path.exists(p):
                with gzip.open(p, "rb") as f:
                    data = msgpack.load(f, raw=False)
                wb_en = {}
                for i, b in enumerate(data[1:]):
                    for w in b: wb_en[w] = i
                break

    cn = read_lines(os.path.join(PARSED, "zh_rimeice.txt"))
    en = read_lines(os.path.join(PARSED, "en_rimeice.txt"))

    # 中文三档
    cn_all = cn
    cn_coarse = [(w, py) for w, py in cn if CN_RE.match(w) and 2 <= len(w) <= 4]
    cn_hit = [(w, py) for w, py in cn_coarse if (wb.get(w, 9999) if wb else 9999) <= 520]

    def cn_bytes(items):
        b = 0
        for w, py in items:
            b += 9 + 2 * len(w) + len(py) + 1
        return b

    print("=== 中文第三方 bundle 体积估算 ===")
    for label, items in [("全量", cn_all), ("粗筛(纯中文2..4字)", cn_coarse),
                         ("常用度命中(cB≤520)", cn_hit)]:
        print(f"  {label:22s} 条数={len(items):7d}  体积={kb(cn_bytes(items)):8.1f} KB "
              f"({cn_bytes(items)/1024/1024:.2f} MB)")

    # 英文三档：全小写 / 去派生组合 / 命中
    en_low = [(w, py) for w, py in en if w == w.lower() and EN_RE.match(w) and 3 <= len(w) <= 12]
    en_hit = [(w, py) for w, py in en_low if (wb_en.get(w, 9999) if wb_en else 9999) <= 520]

    def en_bytes(items):
        return sum(len(w) + 1 + 1 for w, _ in items)

    print("\n=== 英文第三方 bundle 体积估算 ===")
    for label, items in [("全量", en), ("小写形态合规", en_low), ("常用度命中(cB≤520)", en_hit)]:
        print(f"  {label:22s} 条数={len(items):7d}  体积={kb(en_bytes(items)):8.1f} KB")

    print("\n对照：当前线上 bundle 202,705 B（中文 8500 + 英文 750）；板子 PSRAM 8MB、Flash 16MB。")


if __name__ == "__main__":
    main()
