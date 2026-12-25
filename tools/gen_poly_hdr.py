# -*- coding: utf-8 -*-
"""
重建多音字次读音邻接表 poly_pinyin.h（#379）。

数据源：tools/thirdparty/polyphone.json（chinese-dictionary，frequency 0/1/2 常用段，
读音规范、带声调）；对齐字库 400 合法音节表；主读音以字库 cjk16_pyid 为准，
其余合法音节作为次读音补挂。json 遗漏的常用字走 MANUAL 补漏。

用法:
  python tools/gen_poly_hdr.py            # dry-run，打印清单 + 核查，不写头
  python tools/gen_poly_hdr.py --write    # 写回 main/poly_pinyin.h
"""
import re, io, sys, os, json, collections

sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding="utf-8")
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FONT = os.path.join(ROOT, "main", "font_cjk16x24.h")
JSON = os.path.join(ROOT, "tools", "thirdparty", "polyphone.json")
OUT = os.path.join(ROOT, "main", "poly_pinyin.h")

# 只给常用字补次读音：rank 超过阈值的生僻字异读/古音一律不挂，压噪声。
MAX_RANK = 1500

# json 遗漏的常用多音字手工补挂：字 -> 次读音（无声调，ü 用 v）。主读音以字库为准。
MANUAL_EXTRA = {
    "长": ["chang"],
    "降": ["xiang"],
    "率": ["shuai"],
    "盛": ["cheng"],
}

# 显式剔除（字, 次读音）：古音 / 通假 / 方言白读 / 复姓，不进候选。
DROP = {
    ("朝", "zhu"),
    ("差", "cuo"), ("差", "jie"),
    ("核", "gai"), ("核", "kai"),
    ("番", "bo"), ("番", "po"), ("番", "pi"),
    ("假", "ge"),
    ("宿", "qi"),
    ("辟", "mi"),
    ("仇", "ju"),
    # 古音 / 通假 / 噪声异读（rank<=1500 段甄别）
    ("不", "fou"), ("她", "jie"), ("从", "zong"), ("被", "pi"), ("能", "nai"),
    ("其", "ji"), ("内", "na"), ("副", "pi"), ("万", "mo"), ("呢", "ni"),
    ("女", "ru"), ("县", "xuan"), ("区", "ou"), ("南", "na"), ("难", "nuo"),
    ("些", "suo"), ("若", "re"), ("红", "gong"), ("信", "shen"), ("且", "ju"),
    ("喝", "ye"), ("体", "ben"), ("朱", "shu"), ("抢", "cheng"),
    ("厂", "an"), ("厂", "han"), ("追", "dui"), ("读", "dou"), ("港", "jiang"),
    ("旁", "bang"), ("冒", "mo"), ("射", "ye"), ("射", "yi"), ("咱", "za"),
    ("份", "bin"), ("广", "an"), ("孙", "xun"), ("坏", "pei"), ("坏", "pi"),
    ("齐", "ji"), ("齐", "zi"), ("齐", "zhai"), ("毒", "dai"), ("汤", "shang"),
    ("岂", "kai"), ("丁", "zheng"), ("侧", "ze"), ("侧", "zhai"), ("谷", "yu"),
    ("弟", "ti"), ("弟", "tui"), ("洗", "xian"), ("佛", "bi"), ("莫", "mu"),
    ("戏", "hu"), ("许", "hu"), ("思", "sai"), ("氏", "zhi"), ("俩", "liang"),
    ("蛇", "yi"), ("休", "xu"), ("亡", "wu"), ("助", "chu"), ("奥", "yu"),
    ("缩", "su"), ("景", "ying"), ("邪", "ya"), ("邪", "ye"), ("邪", "yu"),
    ("邪", "xu"), ("净", "cheng"), ("拆", "ca"), ("摄", "nie"), ("瞒", "men"),
    ("砌", "qie"), ("枝", "qi"),
    ("说", "yue"), ("大", "tai"), ("那", "nei"), ("么", "yao"), ("么", "mo"),
    ("跳", "tao"), ("调", "zhou"), ("句", "gou"), ("著", "zhe"), ("员", "yun"),
    ("食", "yi"), ("佛", "bo"), ("羊", "xiang"), ("夹", "ga"), ("夹", "xia"),
    ("浅", "jian"), ("参", "san"), ("涌", "chong"), ("铅", "yan"), ("伯", "ba"),
}

TONE = {'ā':'a','á':'a','ǎ':'a','à':'a','ē':'e','é':'e','ě':'e','è':'e',
        'ī':'i','í':'i','ǐ':'i','ì':'i','ō':'o','ó':'o','ǒ':'o','ò':'o',
        'ū':'u','ú':'u','ǔ':'u','ù':'u','ǖ':'v','ǘ':'v','ǚ':'v','ǜ':'v',
        'ü':'v','ń':'n','ň':'n','ǹ':'n','ḿ':'m'}


def norm(s):
    s = "".join(TONE.get(ch, ch) for ch in s)
    return s.replace("lüe", "lve").replace("nüe", "nve")


def block(t, name):
    return re.search(name + r"\[[^\]]*\]\s*=\s*\{(.*?)\};", t, re.S).group(1)


def load_font():
    t = io.open(FONT, encoding="utf-8").read()
    cp = [int(x, 16) for x in re.findall(r"0x[0-9a-fA-F]+", block(t, "cjk16_cp"))]
    pyid = [int(x) for x in re.findall(r"\d+", block(t, "cjk16_pyid"))]
    rank = [int(x) for x in re.findall(r"\d+", block(t, "cjk16_rank"))]
    pys = re.findall(r'"([a-z]+)"', block(t, "cjk16_py"))
    return cp, pyid, rank, pys


def main():
    cp, pyid, rank, pys = load_font()
    pyset = set(pys)
    pid_of = {s: i for i, s in enumerate(pys)}
    cp_index = {c: i for i, c in enumerate(cp)}

    data = json.load(io.open(JSON, encoding="utf-8"))
    rows = []
    outside = []

    def add(ch, extras_src):
        c = ord(ch)
        if c not in cp_index:
            return
        i = cp_index[c]
        if rank[i] > MAX_RANK:
            return
        main_py = pys[pyid[i]]
        extras, dropped = [], []
        for x in extras_src:
            x = norm(x)
            if x == main_py or (ch, x) in DROP:
                continue
            if x in pyset:
                if x not in extras:
                    extras.append(x)
            else:
                dropped.append(x)
        if extras:
            rows.append((rank[i], ch, main_py, extras))
        for x in dropped:
            outside.append((ch, main_py, x))

    for item in data:
        if item.get("frequency", 3) > 2:      # 只取常用段 0/1/2
            continue
        add(item["char"], item["pinyin"])

    covered = {r[1] for r in rows}
    for ch, exs in MANUAL_EXTRA.items():
        if ch not in covered:
            add(ch, exs)

    rows.sort()
    print(f"字库总字 {len(cp)}；补挂多音字 {len(rows)}；次读音条目 {sum(len(e) for _,_,_,e in rows)}")
    print(f"表外/剔除读音 {len(outside)} 条，抽样: {outside[:20]}")

    print("\n全部补挂清单（rank 升序）:")
    for rk, ch, main, ex in rows:
        print(f"  {rk:5d} {ch}  {main} -> {'/'.join(ex)}")

    if "--write" not in sys.argv:
        print("\n(dry-run，未写头文件；确认清单后加 --write)")
        return

    by_pid = collections.defaultdict(list)
    for rk, ch, main, ex in rows:
        i = cp_index[ord(ch)]
        for e in ex:
            pid = pid_of[e]
            if i not in by_pid[pid]:
                by_pid[pid].append(i)

    n_pid = len(pys)
    flat, head = [], [0] * (n_pid + 1)
    for pid in range(n_pid):
        lst = sorted(by_pid.get(pid, []), key=lambda i: rank[i])
        head[pid] = len(flat)
        flat.extend(lst)
    head[n_pid] = len(flat)

    def fmt(arr, per=16):
        return ",\n".join("    " + ", ".join(str(x) for x in arr[k:k + per])
                          for k in range(0, len(arr), per))

    hdr = [
        "#pragma once",
        "#include <stdint.h>",
        '#include "font_cjk16x24.h"',
        "",
        "/* 多音字次读音补挂（自动生成，勿手改；源 tools/gen_poly_hdr.py + thirdparty/polyphone.json）。",
        "   按音节 pid 分组邻接表：[poly_head[pid], poly_head[pid+1]) 内为次读音等于该音节的字库下标。",
        "   条目字主读音在 cjk16_pyid 另挂；候选 pyid 记当前输入音节 pid，供收词取音节。 */",
        f"#define POLY_COUNT {len(flat)}",
        "",
        f"static const uint16_t poly_head[CJK16_PY_COUNT + 1] = {{",
        fmt(head),
        "};",
        "",
        f"static const uint16_t poly_idx[POLY_COUNT] = {{",
        fmt(flat),
        "};",
        "",
    ]
    io.open(OUT, "w", encoding="utf-8").write("\n".join(hdr))
    print(f"\n头文件已写: {OUT}（条目 {len(flat)}，head {len(head)}）")


if __name__ == "__main__":
    main()
