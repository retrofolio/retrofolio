# -*- coding: utf-8 -*-
"""
第三方 Rime 词表解析器（生成期离线工具，固件运行期不依赖）。

把 rime-ice / 万象等上游 *.dict.yaml 解析成标准化中间条目，供 gen_words.py /
gen_en_words.py 作为额外候选源读取。本脚本只做格式归一化与基础统计，
常用字 / 拼音合法性 / 黑名单 / 词频排序等裁剪规则仍在 gen_words 管线内复用。

dict.yaml 条目格式（正文在 `---` 与 `...` 之后）：
    词条\t音节1 音节2 ...\t权重
  - 音节无声调，空格分隔；ü 规范为 v（rime 内已写作 nve/lve）。
  - 多音字在音节位可能给多组读音；本解析器取第一组，存疑标记交管线复核。

用法（系统 python，仅标准库）：
  python parse_thirdparty_dict.py <dict.yaml> [<dict.yaml> ...] --stats
  python parse_thirdparty_dict.py <dict.yaml> ... --out parsed/zh.txt
输出中间文本每行：  词条\t连写拼音\t权重\t来源文件
"""
import os, re, sys, io, argparse, collections

sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding="utf-8")

CN_RE = re.compile(r"^[\u4e00-\u9fff]+$")
EN_RE = re.compile(r"^[a-z][a-z'\-]*$")


def norm_syl(s: str) -> str:
    return s.replace("ü", "v").replace("Ü", "v")


def parse_file(path: str):
    """返回条目列表 dict(word, py, weight, multi, source)。"""
    items = []
    in_body = False  # `---`/`name/version/sort` 表头跳过，遇 `...` 后才是正文
    with open(path, encoding="utf-8") as f:
        for raw in f:
            line = raw.rstrip("\n").rstrip("\r")
            if line.strip() == "---":
                continue
            if line.strip() == "...":
                in_body = True
                continue
            if not in_body:
                continue
            if not line.strip() or line.lstrip().startswith("#"):
                continue
            parts = line.split("\t")
            if len(parts) < 2:
                continue
            word = parts[0].strip()
            syl_str = parts[1].strip()
            weight = int(parts[2]) if len(parts) > 2 and parts[2].strip().isdigit() else 0
            if not word or not syl_str:
                continue
            syls = syl_str.split()
            # 多音字：音节数 > 字数 视为多音（取首组读音）
            multi = len(syls) > len(word)
            py = "".join(norm_syl(s) for s in syls)
            items.append({
                "word": word, "py": py, "weight": weight,
                "multi": multi, "source": os.path.basename(path),
            })
    return items


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("files", nargs="+")
    ap.add_argument("--out", help="标准化中间文本输出路径")
    ap.add_argument("--stats", action="store_true", help="只打印统计")
    args = ap.parse_args()

    all_items = []
    for p in args.files:
        its = parse_file(p)
        all_items.extend(its)
        print(f"[{os.path.basename(p)}] entries={len(its)}")

    cn, en, other = [], [], []
    for x in all_items:
        if CN_RE.match(x["word"]):
            cn.append(x)
        elif EN_RE.match(x["word"].lower()):
            en.append(x)
        else:
            other.append(x)

    print("\n-- 中文条目长度分布 --")
    ld = collections.Counter(len(x["word"]) for x in cn)
    for k in sorted(ld):
        print(f"  {k} 字: {ld[k]}")

    print(f"\n合计: 总={len(all_items)} 纯中文={len(cn)} 英文={len(en)} 其它(混拼/符号)={len(other)}")
    print(f"多音字(音节>字数)标记: {sum(x['multi'] for x in all_items)}")

    print("\n-- 中文 2..4 字抽样(按权重降序前 30) --")
    pool = [x for x in cn if 2 <= len(x["word"]) <= 4]
    pool.sort(key=lambda x: -x["weight"])
    for x in pool[:30]:
        print(f"  {x['word']:10s} {x['py']:18s} w={x['weight']}")

    if args.out:
        os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
        with open(args.out, "w", encoding="utf-8") as f:
            for x in all_items:
                f.write(f"{x['word']}\t{x['py']}\t{x['weight']}\t{x['source']}\n")
        print(f"\n已写出 {len(all_items)} 条 -> {args.out}")


if __name__ == "__main__":
    main()
