# -*- coding: utf-8 -*-
"""
font14x24.h 半角 ASCII 纵向结构修正（D404）。

问题：缝合像素 12px 的小写字母里，a/o/e 等 x-height 占 12..23 行，
而 p/g/q/y/j 为了挤下伸部，把整个字形抬到 8..23（圈 8..19 + 尾 20..23）。
结果同一个单词里 p/y 的顶比 a/l 高 4px——"play" 里 P、Y 往上飘。

修正：分两类各自归位，让所有字母共享同一条 x-height 和基线
  - 非下伸字符：整体上移 2 行（a 12..23 -> 10..21，大写/数字 8..23 -> 6..21）
  - 下伸字符 g j p q y：整体下移 2 行（圈 8..19 -> 10..21，尾 20..23 -> 22..23）
                         超出 24 行的部分裁掉
效果：x-height 10..21、上伸 6..21、下伸 22..23、基线 21，四线齐。

用法：python tools/fix_ascii_baseline.py [--write]
"""
import re, io, os, sys, argparse

ROOT = os.path.dirname(os.path.abspath(__file__))
CJK = os.path.join(ROOT, "..", "main", "font14x24.h")

DESC = set("gjpqy")


def shift_rows(g, delta):
    """delta>0 下移，<0 上移；返回新的 48 字节。"""
    new = [0] * 48
    for r in range(24):
        src = r - delta
        if 0 <= src < 24:
            new[r * 2] = g[src * 2]
            new[r * 2 + 1] = g[src * 2 + 1]
    return new


def rows_of(g):
    out = []
    for r in range(24):
        b0, b1 = g[r * 2], g[r * 2 + 1]
        bits = [((b0 >> (7 - c)) & 1) if c < 8 else ((b1 >> (7 - (c - 8))) & 1) for c in range(12)]
        out.append("".join("#" if b else "." for b in bits))
    return out


def show(g, title):
    print("===", title)
    for i, row in enumerate(rows_of(g)):
        if "#" in row:
            print("%2d %s" % (i, row))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--write", action="store_true")
    args = ap.parse_args()

    src = io.open(CJK, encoding="utf-8").read()
    m = re.search(r"(font14x24\[95\]\[48\]\s*=\s*\{)(.*?)(\n\};)", src, re.S)
    body = m.group(2)
    lines = body.strip("\n").split("\n")
    glyphs = []
    for ln in lines:
        glyphs.append([int(v, 16) for v in re.findall(r"0x[0-9a-fA-F]+", ln)])
    assert len(glyphs) == 95, len(glyphs)

    out = []
    for i, g in enumerate(glyphs):
        ch = chr(0x20 + i)
        out.append(shift_rows(g, 0 if ch in DESC else -4))

    for probe in ("play", "gyjq", "A0["):
        for ch in probe:
            if ch == " ":
                continue
            i = ord(ch) - 0x20
            show(glyphs[i], ch + " 旧")
            show(out[i], ch + " 新")

    if not args.write:
        print("\ndry-run，未写盘。")
        return

    new_lines = []
    for i, g in enumerate(out):
        comment = lines[i].split("//")[1] if "//" in lines[i] else ""
        new_lines.append("    { " + ", ".join("0x%02X" % b for b in g) + " }, //" + comment)
    new_body = "\n" + "\n".join(new_lines)
    io.open(CJK, "w", encoding="utf-8", newline="\n").write(src[:m.start(2)] + new_body + src[m.end(2):])
    print("\n已写回", CJK)


if __name__ == "__main__":
    main()