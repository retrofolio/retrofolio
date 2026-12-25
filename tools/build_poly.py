# -*- coding: utf-8 -*-
"""
B7 多音字白名单初稿生成（沙箱 PC，固件运行期不依赖）。

数据源：gitee chinese-dictionary polyphone.json（1589 条，frequency 0/1/2 常用、3 生僻）。
流程：
- 解析本机字库 6763 字（cp/pyid/rank/音节表）；
- 多音字表读音去声调、ü→v，对齐 400 合法音节；
- 仅保留 frequency<=2 且字在字库内的条目；主读音以字库当前音节为准，其余为次读音；
- 输出待复核清单（含 freq、rank、主音、次音），人工剔除古音/复姓/误标后再生成固件映射。

用法：
  python tools/build_poly.py
"""
import re, io, sys, os, json, collections

sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding="utf-8")
ROOT = r"F:\esp32\typewriter-s3\main"
FONT = ROOT + r"\font_cjk16x24.h"
POLY = os.path.expandvars(r"%LOCALAPPDATA%\Doubao\User Data\Default\.doubao\agent_mode\workspace\.sessions\38453799406352898\agents\m_0cwekUd9Z3c\tmp\poly\polyphone.json")
OUT  = os.path.expandvars(r"%LOCALAPPDATA%\Doubao\User Data\Default\.doubao\agent_mode\workspace\.sessions\38453799406352898\agents\m_0cwekUd9Z3c\tmp\poly\poly_candidates.txt")

TONE = {'ā':'a','á':'a','ǎ':'a','à':'a','ē':'e','é':'e','ě':'e','è':'e',
        'ī':'i','í':'i','ǐ':'i','ì':'i','ō':'o','ó':'o','ǒ':'o','ò':'o',
        'ū':'u','ú':'u','ǔ':'u','ù':'u','ǖ':'v','ǘ':'v','ǚ':'v','ǜ':'v',
        'ü':'v','ń':'n','ň':'n','ǹ':'n','ḿ':'m'}

# 数据源遗漏的常用多音字手工补挂：字 -> 次读音（无声调，ü 用 v）。主读音以字库为准。
# 注：声调不同的异读（如 中 zhong1/zhong4、为 wei2/wei4）在无声调拼音下同音节，无需补挂。
MANUAL_EXTRA = {
    "长": ["chang"],
    "降": ["xiang"],
    "率": ["shuai"],
    "盛": ["cheng"],
}

# 高频常用多音字参考表（用于核对数据源覆盖率，缺的纳入手工补漏）
COMMON_CHECK = list("长重行乐了还朝血差地的和都着大没便省曾会给石传提系藏落调觉脚数亲解单弄熟叶弹折核吓乘绿炮角查劲恶术脉卡扎塞尾参露识番校薄圈埋抹壳颈臭勒尿臂颤辟召仇为中看相发倒得几假间降结卷空率难宁泊强切曲任散扇舍盛什宿吐鲜要应载转仔雀厦朴尉冯秘柏")

def norm(s):
    return "".join(TONE.get(ch, ch) for ch in s)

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

    data = json.load(io.open(POLY, encoding="utf-8"))
    rows = []
    dropped_outside = []
    for item in data:
        ch = item["char"]
        c = ord(ch)
        if c not in cp_index:
            continue
        if item.get("frequency", 3) > 2:      # 只取常用段 0/1/2
            continue
        i = cp_index[c]
        main_py = pys[pyid[i]]
        readings = [norm(x) for x in item["pinyin"]]
        extras = [x for x in readings if x != main_py]
        extras_valid = [x for x in extras if x in pyset]
        dropped = [x for x in extras if x not in pyset]
        if dropped:
            dropped_outside.append((ch, main_py, dropped))
        if not extras_valid:
            continue
        rows.append((rank[i], ch, main_py, extras_valid, item["frequency"]))

    # 并入手工补漏（数据源遗漏的常用多音字）
    for ch, exs in MANUAL_EXTRA.items():
        c = ord(ch)
        if c not in cp_index:
            continue
        i = cp_index[c]; main_py = pys[pyid[i]]
        ev = [x for x in exs if x in pyset and x != main_py]
        if ev and not any(r[1] == ch for r in rows):
            rows.append((rank[i], ch, main_py, ev, 0))

    rows.sort()

    # 高频多音字覆盖率检查：参考表里既不在自动表、也不在手工表的字
    covered = {r[1] for r in rows}
    missing = [ch for ch in COMMON_CHECK if ord(ch) in cp_index and ch not in covered]
    print(f"高频参考表 {len(COMMON_CHECK)} 字，未覆盖 {len(missing)}: {''.join(missing)}")

    io.open(OUT, "w", encoding="utf-8").write(
        "\n".join(f"{rk:5d} f{fq} {ch}  {main} -> {'/'.join(ex)}"
                  for rk, ch, main, ex, fq in rows))

    # 按次读音音节分组：extra_pid -> [字库下标]，供固件邻接表生成
    by_pid = collections.defaultdict(list)
    dup = 0
    for rk, ch, main, ex, fq in rows:
        i = cp_index[ord(ch)]
        for e in ex:
            pid = pid_of[e]
            if i in by_pid[pid]:
                dup += 1
                continue
            by_pid[pid].append(i)
    total_extra = sum(len(v) for v in by_pid.values())
    print(f"\n按音节分组: {len(by_pid)} 个音节有补挂，条目 {total_extra}，重复 {dup}")
    print(f"邻接表体积: poly_head {len(pys)+1}*2B + poly_idx {total_extra}*2B = "
          f"{(len(pys)+1)*2 + total_extra*2}B")
    print(f"清单已写: {OUT}")

    # 抽样：目标多音字补挂到哪些音节
    for target in "朝长行乐了还血差":
        i = cp_index.get(ord(target))
        if i is None: continue
        belong = [pys[pid] for pid, lst in by_pid.items() if i in lst]
        print(f"  {target} 补挂到: {'/'.join(belong)}")

    # 对照此前 pypinyin 噪声字：这份表是否仍收录错误读音
    print("\n噪声字对照（字: 本表读音）:")
    for ch in "是有她最市吃事而以于能或已其见才内听至无":
        hit = [r for r in rows if r[1] == ch]
        if hit:
            rk, c, main, ex, fq = hit[0]
            print(f"  {c} {main} -> {'/'.join(ex)}")
        else:
            print(f"  {ch} 未收录（已排除）")

    if "--write" in sys.argv:
        write_header(rank, pys, by_pid)

def write_header(rank, pys, by_pid):
    n_pid = len(pys)
    flat = []
    head = [0] * (n_pid + 1)
    for pid in range(n_pid):
        lst = sorted(by_pid.get(pid, []), key=lambda i: rank[i])
        head[pid] = len(flat)
        flat.extend(lst)
    head[n_pid] = len(flat)

    def fmt(arr, per=16):
        out = []
        for k in range(0, len(arr), per):
            out.append("    " + ", ".join(str(x) for x in arr[k:k + per]))
        return ",\n".join(out)

    hdr = []
    hdr.append("#pragma once")
    hdr.append("#include <stdint.h>")
    hdr.append('#include "font_cjk16x24.h"')
    hdr.append("")
    hdr.append("/* 多音字次读音补挂（自动生成，勿手改；源 tools/build_poly.py）。")
    hdr.append("   按音节 pid 分组邻接表：[poly_head[pid], poly_head[pid+1]) 内为次读音等于该音节的字库下标。")
    hdr.append("   条目字主读音在 cjk16_pyid 另挂；候选 pyid 记当前输入音节 pid，供收词取音节。 */")
    hdr.append(f"#define POLY_COUNT {len(flat)}")
    hdr.append("")
    hdr.append(f"static const uint16_t poly_head[CJK16_PY_COUNT + 1] = {{")
    hdr.append(fmt(head))
    hdr.append("};")
    hdr.append("")
    hdr.append(f"static const uint16_t poly_idx[POLY_COUNT] = {{")
    hdr.append(fmt(flat))
    hdr.append("};")
    hdr.append("")

    out = r"F:\esp32\typewriter-s3\main\poly_pinyin.h"
    io.open(out, "w", encoding="utf-8").write("\n".join(hdr))
    print(f"\n头文件已写: {out}（条目 {len(flat)}，head {len(head)}）")

if __name__ == "__main__":
    main()
