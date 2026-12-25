# -*- coding: utf-8 -*-
"""真机 IME 探针：注入拼音串、抓下屏候选图。
用法: python probe_ime.py <起始需清空的拼音长度> <py1> <py2> ...
每个拼音注入后抓 d589_<py>.png，然后按该串长度精确清空，不会误删正文。
"""
import io
import sys
import time
import urllib.request

from PIL import Image

sys.stdout.reconfigure(encoding="utf-8")
HOST = "http://<device-ip>"
OUT = r"F:\esp32\typewriter-s3\tools\fonts_out"


def key(k):
    try:
        urllib.request.urlopen(HOST + "/key?k=" + k, timeout=8).read()
    except Exception as e:
        print("key %s 失败: %s" % (k, e))


def keys(seq, gap=0.33):
    for k in seq:
        key(k)
        time.sleep(gap)


def grab(name, scale=2):
    raw = urllib.request.urlopen(HOST + "/oled", timeout=10).read()
    assert raw[:2] == b"P5", raw[:20]
    idx = 2
    vals = []
    while len(vals) < 3:
        while raw[idx:idx + 1].isspace():
            idx += 1
        if raw[idx:idx + 1] == b"#":
            while raw[idx:idx + 1] != b"\n":
                idx += 1
            continue
        st = idx
        while not raw[idx:idx + 1].isspace():
            idx += 1
        vals.append(int(raw[st:idx]))
    idx += 1
    w, h, _mx = vals
    im = Image.frombytes("L", (w, h), raw[idx:idx + w * h])
    im = im.resize((w * scale, h * scale), Image.NEAREST)
    out = OUT + "\\d590_%s.png" % name
    im.save(out)
    print(out)


start_clear = int(sys.argv[1])
pys = sys.argv[2:]

keys(["bsp"] * start_clear, 0.18)
time.sleep(0.4)
for py in pys:
    keys(list(py))
    time.sleep(0.95)
    grab(py)
    keys(["bsp"] * len(py), 0.18)
    time.sleep(0.5)