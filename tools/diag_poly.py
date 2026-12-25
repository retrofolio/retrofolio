# -*- coding: utf-8 -*-
"""诊断多音字次读音挂接现状：解析 font_cjk16x24.h + poly_pinyin.h。"""
import re, io, sys, os, collections

sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding="utf-8")
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FONT = os.path.join(ROOT, "main", "font_cjk16x24.h")
POLY = os.path.join(ROOT, "main", "poly_pinyin.h")


def block(t, name):
    return re.search(name + r"\[[^\]]*\]\s*=\s*\{(.*?)\};", t, re.S).group(1)


def load():
    t = io.open(FONT, encoding="utf-8").read()
    cp = [int(x, 16) for x in re.findall(r"0x[0-9a-fA-F]+", block(t, "cjk16_cp"))]
    pyid = [int(x) for x in re.findall(r"\d+", block(t, "cjk16_pyid"))]
    rank = [int(x) for x in re.findall(r"\d+", block(t, "cjk16_rank"))]
    pys = re.findall(r'"([a-z]+)"', block(t, "cjk16_py"))
    p = io.open(POLY, encoding="utf-8").read()
    head = [int(x) for x in re.findall(r"\d+", block(p, "poly_head"))]
    idx = [int(x) for x in re.findall(r"\d+", block(p, "poly_idx"))]
    return cp, pyid, rank, pys, head, idx


def main():
    cp, pyid, rank, pys, head, idx = load()
    cp_index = {c: i for i, c in enumerate(cp)}
    # 每个字下标挂在哪些次读音音节
    extra_of = collections.defaultdict(list)
    for pid in range(len(head) - 1):
        for k in range(head[pid], head[pid + 1]):
            extra_of[idx[k]].append(pys[pid])

    targets = "重长朝行乐了还血差地的和都着大没便省曾会给石传提系藏落调觉脚数亲解单弄熟叶弹折核吓乘绿炮角查劲恶术脉卡扎塞尾参露识番校薄圈埋抹壳颈臭勒尿臂颤辟召仇为中看相发倒得几假间降结卷空率难宁泊强切曲任散扇舍盛什宿吐鲜要应载转仔雀厦朴尉冯秘柏"
    print("字  主音  rank  已挂次读音")
    for ch in targets:
        c = ord(ch)
        if c not in cp_index:
            print(f"{ch}  (不在字库)")
            continue
        i = cp_index[c]
        main_py = pys[pyid[i]]
        ex = extra_of.get(i, [])
        print(f"{ch}  {main_py:6s} rank={rank[i]:5d}  次音={'/'.join(ex) if ex else '—'}")

    # 单独核对 重 下标与 chong 组
    i = cp_index[ord("重")]
    print("\n重: 下标", i, "主音", pys[pyid[i]], "rank", rank[i])
    if "chong" in pys:
        pid = pys.index("chong")
        grp = idx[head[pid]:head[pid + 1]]
        print("chong 组字数", len(grp), "含重?", i in grp)
        print("chong 组内字:", "".join(chr(cp[x]) for x in grp))


if __name__ == "__main__":
    main()
