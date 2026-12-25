#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""塔罗牌义生成器（D369）：只生成 main/tarot_meaning.c / .h，不碰牌面位图。

输入：tools/tarot_meaning_*.txt（5 个分组文件，顺序 arcana/wands/cups/swords/pents）
格式：序号|牌名|正位短句|逆位短句|单张详解
输出四张字符串表：
  tarot_name[78]    牌名
  tarot_up[78]      正位短句（一行放得下，≤16 汉字）
  tarot_rev[78]     逆位短句
  tarot_detail[78]  单张详解（≈90 汉字，详解页 6 行内放得下）

用法：python tools/gen_tarot_meaning.py
"""
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
OUT_DIR = os.path.join(HERE, "..", "main")
GROUPS = ["arcana", "wands", "cups", "swords", "pents"]


def load_rows():
    rows = {}
    for g in GROUPS:
        path = os.path.join(HERE, "tarot_meaning_%s.txt" % g)
        with open(path, encoding="utf-8") as f:
            for ln in f:
                ln = ln.strip()
                if not ln or ln.startswith("#"):
                    continue
                parts = ln.split("|")
                if len(parts) != 5:
                    raise SystemExit("字段数不是 5：%s" % ln)
                idx = int(parts[0])
                if idx in rows:
                    raise SystemExit("序号重复：%d" % idx)
                rows[idx] = parts[1:]
    if sorted(rows) != list(range(78)):
        missing = [i for i in range(78) if i not in rows]
        raise SystemExit("序号不齐，缺：%s" % missing)
    return [rows[i] for i in range(78)]


def cstr(s):
    return '"' + s.replace("\\", "\\\\").replace('"', '\\"') + '"'


def main():
    rows = load_rows()
    names = [r[0] for r in rows]
    ups = [r[1] for r in rows]
    revs = [r[2] for r in rows]
    dets = [r[3] for r in rows]

    hdr = """/**
 * @file tarot_meaning.h
 * @brief 塔罗 78 张牌名 / 正逆位短句 / 单张详解的声明。
 *
 * 由 tools/gen_tarot_meaning.py 从 tools/tarot_meaning_*.txt 生成，勿手改。
 */
#pragma once

#include "tarot_cards.h"

#define TAROT_MEANING_COUNT TAROT_CARD_COUNT

extern const char *const tarot_name[TAROT_MEANING_COUNT];
extern const char *const tarot_up[TAROT_MEANING_COUNT];
extern const char *const tarot_rev[TAROT_MEANING_COUNT];
/* D369：单张牌详解（牌义页回车进详解页时显示）。 */
extern const char *const tarot_detail[TAROT_MEANING_COUNT];
"""
    with open(os.path.join(OUT_DIR, "tarot_meaning.h"), "w", encoding="utf-8", newline="\n") as f:
        f.write(hdr)

    c = ["""/**
 * @file tarot_meaning.c
 * @brief 78 张塔罗牌中文名、正/逆位短句与单张详解。
 *
 * 由 tools/gen_tarot_meaning.py 从 tools/tarot_meaning_*.txt 生成，勿手改
 * （改文案请改那些 txt 再重跑脚本）。牌序与 tarot_cards.c 一致：
 * 0-21 大牌，22-35 权杖，36-49 圣杯，50-63 宝剑，64-77 星币。
 */
#include "tarot_meaning.h"
"""]
    for var, arr in (("tarot_name", names), ("tarot_up", ups),
                     ("tarot_rev", revs), ("tarot_detail", dets)):
        c.append("")
        c.append("const char *const %s[TAROT_MEANING_COUNT] = {" % var)
        for s in arr:
            c.append("  %s," % cstr(s))
        c.append("};")
    with open(os.path.join(OUT_DIR, "tarot_meaning.c"), "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(c) + "\n")

    up_max = max(len(s) for s in ups)
    rev_max = max(len(s) for s in revs)
    det_max = max(len(s) for s in dets)
    det_min = min(len(s) for s in dets)
    print("写出 tarot_meaning.c/.h：78 条")
    print("  正位短句最长 %d 字，逆位最长 %d 字（一行上限约 27 字）" % (up_max, rev_max))
    print("  详解 %d~%d 字（6 行 × 27 字 = 162 字上限）" % (det_min, det_max))


if __name__ == "__main__":
    main()