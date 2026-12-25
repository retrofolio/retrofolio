"""从 gemini 生成的 160 场景 HTML 里，按序号抽出用户挑的 21 个场景的 JS 源码。
addPreset(category, name, desc, (buf,t,p)=>{...}) 的顺序即编号 001..160。"""
import re, os, sys

SRC = r'F:\墨水屏项目\256x64_1_bit_gif_160.html'
OUT = os.path.expandvars(r"%LOCALAPPDATA%\Temp\fx_scenes_src.js")
WANT = [21, 26, 35, 41, 42, 43, 45, 48, 51, 60, 62, 65, 81, 94, 96, 98, 123, 124, 126, 129, 140]

text = open(SRC, encoding='utf-8').read()
# 从第一个 addPreset(' 开始切块，按括号配平截取每个调用
start = text.index("addPreset('")
blocks, i = [], start
while True:
    j = text.find("addPreset('", i)
    if j < 0:
        break
    k = j + len('addPreset(')
    depth, m = 1, k
    while m < len(text) and depth:
        c = text[m]
        if c in '(':
            depth += 1
        elif c == ')':
            depth -= 1
        elif c in '\'"`':
            q = c
            m += 1
            while m < len(text) and text[m] != q:
                if text[m] == '\\':
                    m += 1
                m += 1
        m += 1
    blocks.append(text[j:m])
    i = m

print('total presets parsed:', len(blocks))
out = []
for n in WANT:
    if n - 1 >= len(blocks):
        print('missing', n); continue
    b = blocks[n - 1]
    name = re.search(r"addPreset\('([^']*)',\s*'([^']*)',\s*'([^']*)'", b)
    out.append(f"\n/* ==================== {n:03d} | {name.group(2)} | {name.group(3)} | cat={name.group(1)} */\n{b}\n")
open(OUT, 'w', encoding='utf-8').write(''.join(out))
print('wrote', OUT, os.path.getsize(OUT), 'B')