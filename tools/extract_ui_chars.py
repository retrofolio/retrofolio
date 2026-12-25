# -*- coding: utf-8 -*-
"""抽取固件 UI 固定文案（菜单/设置/提示）里的中文字符集，供单独绘制菜单点阵字用。
机制：剥离 C 注释 -> 抓字符串字面量 -> 只保留含汉字的串 -> 去重统计字符集。
"""
import re, os, glob, json, sys

MAIN = r"F:\esp32\typewriter-s3\main"
OUT  = r"F:\esp32\typewriter-s3\tools\fonts_out"

def strip_comments(src):
    out, i, n = [], 0, len(src)
    while i < n:
        c = src[i]
        if c == '"' or c == "'":
            q = c; out.append(c); i += 1
            while i < n:
                if src[i] == '\\':
                    out.append(src[i:i+2]); i += 2; continue
                out.append(src[i])
                if src[i] == q:
                    i += 1; break
                i += 1
            continue
        if src.startswith('/*', i):
            j = src.find('*/', i+2)
            i = n if j < 0 else j+2
            continue
        if src.startswith('//', i):
            j = src.find('\n', i)
            i = n if j < 0 else j
            continue
        out.append(c); i += 1
    return ''.join(out)

CJK = re.compile(r'[\u3400-\u9fff\u3000-\u303f\uff00-\uffef]')
def has_cjk(s):
    return any('\u4e00' <= ch <= '\u9fff' for ch in s)

entries = []   # (file, string)
for path in sorted(glob.glob(os.path.join(MAIN, '*.c'))):
    src = open(path, encoding='utf-8', errors='replace').read()
    src = strip_comments(src)
    for m in re.finditer(r'"((?:[^"\\]|\\.)*)"', src):
        s = m.group(1)
        if has_cjk(s):
            entries.append((os.path.basename(path), s))

# 去重（同一文案只留一次，保留首次出现）
seen, uniq = set(), []
for f, s in entries:
    if s not in seen:
        seen.add(s); uniq.append((f, s))

chars = {}
for f, s in uniq:
    for ch in s:
        if '\u4e00' <= ch <= '\u9fff':
            chars.setdefault(ch, 0)
            chars[ch] += 1

order = sorted(chars.keys())
print("词条数 %d  唯一汉字 %d" % (len(uniq), len(order)))

with open(os.path.join(OUT, 'ui_terms.txt'), 'w', encoding='utf-8') as fp:
    fp.write("# 固件 UI 固定文案词条（去重，按文件）\n")
    last = None
    for f, s in sorted(uniq, key=lambda x: (x[0], x[1])):
        if f != last:
            fp.write("\n## %s\n" % f); last = f
        fp.write(s + "\n")

with open(os.path.join(OUT, 'ui_chars.txt'), 'w', encoding='utf-8') as fp:
    fp.write("# 菜单点阵字表：UI 固定文案用到的唯一汉字，共 %d 字\n" % len(order))
    for i in range(0, len(order), 24):
        fp.write("".join(order[i:i+24]) + "\n")

json.dump({'terms': [s for _, s in uniq], 'chars': order},
          open(os.path.join(OUT, 'ui_chars.json'), 'w', encoding='utf-8'),
          ensure_ascii=False, indent=1)
print("".join(order))