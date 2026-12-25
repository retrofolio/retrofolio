# -*- coding: utf-8 -*-
"""把 ECDICT(英中) 与 CC-CEDICT(中英) 转成固件可直读的二进制词典（#426 / D210）。

输出两个文件放 SD 卡根目录（与 IME 词库 dict.bin 无关，互不影响）：
  dict_en.bin  英→中，键 = 小写词头
  dict_cn.bin  中→英，键 = 无声调拼音（dà xióng māo → daxiongmao）

布局（小端）：
  0x00  magic "RFD1"
  0x04  u32 ver=1 | u32 count | u32 krec=24 | u32 key_off=32 | u32 data_off | u32 0
  键区 count × [ key[20] 补 0 | u32 data_off_of_entry ]
  数据区 每条一串 NUL 结尾字段：
     EN: word \0 phonetic \0 translation(or definition) \0 flag
     CN: hanzi(简) \0 pinyin(带调) \0 english
"""
import argparse
import csv
import gzip
import os
import re
import struct
import sys
import unicodedata

MAGIC = b"RFD1"
KREC = 24
KEYLEN = 20


def write_dict(path, records):
    count = len(records)
    key_off = 32
    data_off = key_off + count * KREC
    tmp = path + ".tmp"
    with open(tmp, "wb") as f:
        f.write(MAGIC + struct.pack("<7I", 1, count, KREC, key_off, data_off, 0, 0))
        off = data_off
        keys = bytearray()
        for k, payload in records:
            kb = k.encode("utf-8")[:KEYLEN]
            keys += kb + b"\x00" * (KEYLEN - len(kb))
            keys += struct.pack("<I", off)
            off += len(payload)
        f.write(keys)
        for _, payload in records:
            f.write(payload)
    os.replace(tmp, path)
    return count, os.path.getsize(path)


def clean(s):
    return (s or "").replace("\r", "").strip()


def fold_ascii(s):
    """café → cafe：去重音、压到 ASCII，保证设备端键区是可 strcmp 的纯字节。"""
    s = unicodedata.normalize("NFD", s)
    s = "".join(c for c in s if not unicodedata.combining(c))
    return s.lower()


KEY_OK = re.compile(r"^[a-z0-9][a-z0-9 '\-\.]*$")

# 音标转写：设备只有 12x24 ASCII + 7811 字 CJK 点阵，没有 IPA 字形，
# 音标里 ә æ ɔ ʃ 这类符号会画成空白。统一折成读音近似的 ASCII 拼法
# （老电子词典的惯例写法），保证整行音标可见。
PHON_MAP = {
    "ә": "e", "ə": "e", "ɚ": "er", "ɜ": "er", "ɝ": "er", "ɛ": "e", "ε": "e", "є": "e", "ɵ": "e",
    "æ": "ae", "ã": "a",
    "ɔ": "o", "ɒ": "o",
    "ɪ": "i", "ʊ": "u",
    "ʃ": "sh", "ʒ": "zh",
    "ʌ": "a", "ɑ": "a",
    "ŋ": "ng", "ɡ": "g",
    "θ": "th", "ð": "dh",
    "ˈ": "'", "ˊ": "'", "ˌ": ",", "ː": ":",
    "\u00a0": " ",
}


def phon_ascii(s):
    out = []
    for c in s:
        if ord(c) < 0x7F:
            out.append(c)
        elif c in PHON_MAP:
            out.append(PHON_MAP[c])
        # 其余（如误入的汉字、全角标点）直接丢掉
    return "".join(out).strip()


EN_TAGS = ("zk", "gk", "cet4", "cet6", "ky", "toefl", "ielts", "gre")


def build_en(csv_path):
    rows = {}
    with open(csv_path, "r", encoding="utf-8", errors="replace", newline="") as f:
        r = csv.reader(f)
        header = next(r)
        col = {n: i for i, n in enumerate(header)}
        iw = col.get("word", 0)
        iph, ide, itr = col.get("phonetic", -1), col.get("definition", -1), col.get("translation", -1)
        itag, icol, iox = col.get("tag", -1), col.get("collins", -1), col.get("oxford", -1)
        for row in r:
            if len(row) <= iw:
                continue
            w = clean(row[iw])
            if not w or len(w) > 40:
                continue
            key = fold_ascii(w)
            # 纯符号/非 ASCII 词头（如「℃」「en dash」）跳过，设备端键区只放 ASCII
            if not key or not KEY_OK.match(key):
                continue
            if key in rows:
                continue
            tr = clean(row[itr]) if itr >= 0 else ""
            de = clean(row[ide]) if ide >= 0 else ""
            body = tr if tr else de
            if not body:
                continue
            ph = phon_ascii(clean(row[iph])) if iph >= 0 else ""
            tag = clean(row[itag]) if itag >= 0 else ""
            cols = clean(row[icol]) if icol >= 0 else ""
            ox = clean(row[iox]) if iox >= 0 else ""
            meta = []
            if cols.isdigit() and int(cols) > 0:
                meta.append("*" * min(int(cols), 5))
            if ox == "1":
                meta.append("OXF")
            for t in tag.split():
                if t.lower() in EN_TAGS:
                    meta.append(t.upper())
            flag = " ".join(meta)
            payload = b"\x00".join(x.encode("utf-8") for x in (w, ph, body, flag)) + b"\x00"
            rows[key] = payload
    return sorted(rows.items())


TONE_RE = re.compile(r"[0-9]")
LINE_RE = re.compile(r"^(\S+)\s+(\S+)\s+\[([^\]]*)\]\s+/(.*)/\s*$")


def build_cn(txt_gz):
    rows, seen = [], set()
    with gzip.open(txt_gz, "rt", encoding="utf-8", errors="replace") as f:
        for line in f:
            if line.startswith("#"):
                continue
            m = LINE_RE.match(line.strip())
            if not m:
                continue
            trad, simp, pinyin, defs = m.groups()   # CEDICT 列序：繁體 简体
            if len(simp) > 12:
                continue
            key = TONE_RE.sub("", pinyin).replace(" ", "").replace("u:", "v").lower()
            if not key or not key.isascii():
                continue
            body = "; ".join(d.strip() for d in defs.split("/") if d.strip())
            if not body:
                continue
            dedup = (key, simp)
            if dedup in seen:
                continue
            seen.add(dedup)
            payload = b"\x00".join(x.encode("utf-8") for x in (simp, pinyin, body)) + b"\x00"
            rows.append((key, payload))
    rows.sort(key=lambda x: x[0])
    return rows


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--en", required=True)
    ap.add_argument("--cn", required=True)
    ap.add_argument("--out-dir", required=True)
    a = ap.parse_args()

    os.makedirs(a.out_dir, exist_ok=True)
    recs = build_en(a.en)
    cnt, size = write_dict(os.path.join(a.out_dir, "dict_en.bin"), recs)
    print("dict_en.bin  %d entries  %.1f MB" % (cnt, size / 1e6))
    recs = None

    recs = build_cn(a.cn)
    cnt, size = write_dict(os.path.join(a.out_dir, "dict_cn.bin"), recs)
    print("dict_cn.bin  %d entries  %.1f MB" % (cnt, size / 1e6))


if __name__ == "__main__":
    sys.exit(main())