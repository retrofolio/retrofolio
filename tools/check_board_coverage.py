# -*- coding: utf-8 -*-
"""只读检查：高频双字词在「板上内置词库 / SD 词库」里的覆盖情况。

用法：
    python check_board_coverage.py [样本量，默认 2500]

数据源：
    dict_dump/board_cn.txt   板上内置中文词（词面 / 拼音 / rank）
    dict_dump/sd_cn.txt      SD 扩容层中文词
    .deps/jieba/dict.txt     词频表（词 词频 词性）

输出三档：
    内置有            —— 正常
    仅 SD 有          —— SD 词库不可用/读失败时打不出
    两边都没有        —— 真打不出来，需要进词库

只读，不改任何文件。
"""
import os
import sys

sys.stdout.reconfigure(encoding="utf-8")

ROOT = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(ROOT, ".deps"))

from pypinyin import lazy_pinyin, Style  # noqa: E402

BOARD = os.path.join(ROOT, "dict_dump", "board_cn.txt")
SD = os.path.join(ROOT, "dict_dump", "sd_cn.txt")
JIEBA = os.path.join(ROOT, ".deps", "jieba", "dict.txt")

TOP = int(sys.argv[1]) if len(sys.argv) > 1 else 2500


def load_words(path):
    words = set()
    with open(path, encoding="utf-8") as f:
        for line in f:
            if line.startswith("#") or not line.strip():
                continue
            parts = line.rstrip("\n").split("\t")
            if len(parts) >= 2:
                words.add(parts[0])
    return words


def py_of(w):
    return "".join(lazy_pinyin(w, style=Style.NORMAL))


def main():
    board = load_words(BOARD)
    sd = load_words(SD)

    rows = []
    with open(JIEBA, encoding="utf-8") as f:
        for line in f:
            p = line.split()
            if len(p) < 2:
                continue
            w = p[0]
            if len(w) != 2:
                continue
            if not all("\u4e00" <= c <= "\u9fff" for c in w):
                continue
            try:
                freq = int(p[1])
            except ValueError:
                continue
            rows.append((freq, w))

    rows.sort(reverse=True)
    seen = set()
    top = []
    for freq, w in rows:
        if w in seen:
            continue
        seen.add(w)
        top.append((freq, w))
        if len(top) >= TOP:
            break

    ok = 0
    sd_only = []
    both_miss = []
    for freq, w in top:
        if w in board:
            ok += 1
        elif w in sd:
            sd_only.append((freq, w))
        else:
            both_miss.append((freq, w))

    print(f"样本：jieba 高频双字词前 {len(top)} 条")
    print(f"  内置有      : {ok}  ({ok * 100.0 / len(top):.1f}%)")
    print(f"  仅 SD 有    : {len(sd_only)}  ({len(sd_only) * 100.0 / len(top):.1f}%)")
    print(f"  两边都没有  : {len(both_miss)}  ({len(both_miss) * 100.0 / len(top):.1f}%)")
    print()

    print("=== 两边都没有（SD 挂了也打不出来，按词频降序）===")
    for freq, w in both_miss[:60]:
        print(f"  {w}\t{py_of(w)}\t{freq}")
    print()

    print("=== 仅 SD 有（SD 词库不可用就打不出）===")
    for freq, w in sd_only[:60]:
        print(f"  {w}\t{py_of(w)}\t{freq}")


if __name__ == "__main__":
    main()