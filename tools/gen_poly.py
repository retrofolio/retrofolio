# -*- coding: utf-8 -*-
"""
B7 多音字补挂离线原型（沙箱 PC，固件运行期不依赖）。

现状：font_cjk16x24.h 一字一条 cjk16_pyid，多音字只挂主读音，另一个读音检索不到
（朝挂 chao，打 zhao 找不到；长挂 zhang，打 chang 找不到）。

阶段一 dry-run：
- 解析字库 6763 字，pypinyin heteronym 取全部读音；
- 与 400 合法音节表对齐，剔古音/表外读音；
- 主读音=字库当前音节，其余为次读音；统计多音字数、次读音条目、映射体积。

用法（沙箱 python 3.13，需 pypinyin）：
  python tools/gen_poly.py
"""
import re, io, sys, collections
import os
import pypinyin as pinyin

sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding="utf-8")
ROOT = r"F:\esp32\typewriter-s3\main"
FONT = ROOT + r"\font_cjk16x24.h"

def block(t, name):
    return re.search(name + r"\[[^\]]*\]\s*=\s*\{(.*?)\};", t, re.S).group(1)

def load():
    t = io.open(FONT, encoding="utf-8").read()
    cp = [int(x, 16) for x in re.findall(r"0x[0-9a-fA-F]+", block(t, "cjk16_cp"))]
    pyid = [int(x) for x in re.findall(r"\d+", block(t, "cjk16_pyid"))]
    rank = [int(x) for x in re.findall(r"\d+", block(t, "cjk16_rank"))]
    pys = re.findall(r'"([a-z]+)"', block(t, "cjk16_py"))
    return cp, pyid, rank, pys

def main():
    cp, pyid, rank, pys = load()
    pyset = set(pys)
    pid_of = {s: i for i, s in enumerate(pys)}
    style = pinyin.Style.NORMAL

    poly = []          # (cp, main_pys, [extra_pys])
    extra_by_pid = collections.defaultdict(list)
    dropped = []
    for i, c in enumerate(cp):
        ch = chr(c)
        ps = pinyin.pinyin(ch, style=style, heteronym=True)[0]
        ps = [x for x in ps if x in pyset]
        main = pys[pyid[i]]
        extras = [x for x in ps if x != main]
        if extras:
            poly.append((c, main, extras))
            for e in extras:
                extra_by_pid[pid_of[e]].append(c)
        # 记录表外读音（古音/异读）供核查
        raw = pinyin.pinyin(ch, style=style, heteronym=True)[0]
        for x in raw:
            if x not in pyset:
                dropped.append((ch, x))

    print(f"字库总字: {len(cp)}")
    print(f"多音字(表内次读音≥1): {len(poly)}")
    total_extra = sum(len(e) for _, _, e in poly)
    print(f"次读音条目: {total_extra}")
    print(f"映射体积扁平(cp u16 + pid u8 = 3B): {total_extra*3}B ({total_extra*3/1024:.1f} KB)")
    print(f"表外/古音读音条目: {len(dropped)}，抽样: {dropped[:15]}")

    print("\n多音字抽样 (字 主音 次音):")
    for c, main, ex in poly[:25]:
        print(f"  {chr(c)}  {main}  ->  {'/'.join(ex)}")

    # 目标字核对
    for target in "朝长行乐":
        row = [x for x in poly if chr(x[0]) == target]
        print(f"  核对 {target}: {row}")

    # 按主字字频 rank 分档裁剪：只给常用字补次读音，生僻字异读不补
    print("\n按主字 rank 阈值裁剪:")
    for thr in (800, 1200, 1800, 2500, 3500, 6763):
        sel = [(c, m, e) for c, m, e in poly if rank[cp.index(c)] <= thr]
        extra = sum(len(e) for _, _, e in sel)
        print(f"  rank<={thr}: 多音字 {len(sel)}，次读音 {extra} 条，映射 {extra*3}B ({extra*3/1024:.1f}KB)")

    # 导出推荐档 rank<=1800 清单供抽查噪声
    sel1800 = sorted(((rank[cp.index(c)], chr(c), m, "/".join(e)) for c, m, e in poly if rank[cp.index(c)] <= 1800))
    out = os.path.expandvars(r"%LOCALAPPDATA%\Doubao\User Data\Default\.doubao\agent_mode\workspace\.sessions\38453799406352898\agents\m_0cwekUd9Z3c\tmp\poly_1800.txt")
    io.open(out, "w", encoding="utf-8").write("\n".join(f"{rk:5d} {ch} {m} -> {ex}" for rk, ch, m, ex in sel1800))
    print(f"\nrank<=1800 清单已写: {out}（{len(sel1800)} 字）")

    print("\n各音节次读音挂字数 top:")
    for pid, lst in sorted(extra_by_pid.items(), key=lambda kv: -len(kv[1]))[:12]:
        print(f"  {pys[pid]}: {len(lst)} 字")

if __name__ == "__main__":
    main()
