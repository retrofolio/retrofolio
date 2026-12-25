# -*- coding: utf-8 -*-
"""查看 SUBTLEX-CH 字幕词频（GB18030 / tab 分隔）里指定词的频次。"""
import sys

sys.stdout.reconfigure(encoding="utf-8")

PATH = r"F:\esp32\typewriter-s3\tools\thirdparty\subtlex\SUBTLEX-CH-WF"


def load():
    rows = {}
    with open(PATH, encoding="gb18030") as f:
        for ln in f:
            p = ln.rstrip("\r\n").split("\t")
            if len(p) < 4 or p[0] == "Word" or p[0].startswith('"'):
                continue
            try:
                rows[p[0]] = (int(p[1]), float(p[2]))
            except ValueError:
                pass
    return rows


if __name__ == "__main__":
    rows = load()
    print("SUBTLEX-CH 总词条:", len(rows))
    kw = ["疙瘩", "各大", "念叨", "念到", "念道", "磨蹭", "嘟囔", "膈应", "馄饨", "唠叨",
          "别扭", "惦记", "忽悠", "琢磨", "你好", "今天", "很好", "很好玩", "你好吗",
          "今天天气", "里巷之谈", "唐僧", "一七一七"]
    for w in kw:
        v = rows.get(w)
        if v:
            print("%-6s 次数=%-8d 每百万=%8.2f" % (w, v[0], v[1]))
        else:
            print("%-6s —" % w)