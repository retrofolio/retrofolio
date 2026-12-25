# -*- coding: utf-8 -*-
import re, io, sys
sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding="utf-8")
s = open(r"F:\esp32\typewriter-s3\main\en_words.h", encoding="utf-8").read()
w = re.findall(r'"([^"]+)"', re.search(r"en_words\[.*?\]\s*=\s*\{(.*?)\};", s, re.S).group(1))
t = re.findall(r"\d+", re.search(r"en_tier\[.*?\]\s*=\s*\{(.*?)\};", s, re.S).group(1))
print("words", len(w), "tiers", len(t), "aligned", len(w) == len(t),
      "sorted", w == sorted(w), "nonalpha", [x for x in w if not x.isalpha()],
      "dup", len(w) != len(set(w)))
