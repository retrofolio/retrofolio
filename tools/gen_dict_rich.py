# -*- coding: utf-8 -*-
"""词典内容加厚版生成器（D228）：在 RFD1 格式、4 字段不变的前提下把词条做厚。

与 gen_pocket_dict.py 的差别只在内容，不改容器格式，所以老固件直接能读：
  EN: body 里补上 ECDICT 的英文释义(definition)、词形变化(exchange)，中文释义行在前
  CN: CC-CEDICT 同一 (拼音键, 汉字) 的多条记录不再只留第一条，全部义项合并

输出到独立目录，不覆盖当前在用的 tools\\dict_out。
"""
import csv
import gzip
import os
import re
import struct
import sys
import textwrap

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gen_pocket_dict import (  # noqa: E402
    KEY_OK, MAGIC, KREC, KEYLEN, clean, fold_ascii, phon_ascii,
)

BODY_MAX = 1200          # pdict_entry_t.body[1536]，留点余量
EXCHANGE_CN = {
    "p": "过去式", "d": "过去分词", "i": "现在分词", "3": "三单",
    "r": "比较级", "t": "最高级", "s": "复数",
}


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


def exch_text(raw, word):
    """ECDICT exchange: 'p:ran/i:running/d:run/3:runs/s:runs' → 中文词形行。

    0/1 是 ECDICT 的「原型 / 原型变换」占位，值经常是 'd' 这类残缺串，一律丢掉。
    """
    if not raw:
        return ""
    parts, seen = [], set()
    for seg in raw.split("/"):
        if ":" not in seg:
            continue
        code, val = seg.split(":", 1)
        code, val = code.strip(), val.strip()
        if not val or code in ("0", "1") or val.lower() == word.lower():
            continue
        label = EXCHANGE_CN.get(code)
        if not label or (label, val) in seen:
            continue
        seen.add((label, val))
        parts.append("%s %s" % (label, val))
    return "、".join(parts[:6])


def split_lines(s):
    """ECDICT 的 translation/definition 用「字面量 \\n」分词性/分义项（不是真换行），
    设备端 dx_build 只认真换行，所以这里统一先还原成真换行。"""
    s = (s or "").replace("\\n", "\n").replace("|", "\n")
    return [x.strip() for x in s.split("\n") if x.strip()]


POS_ABBR = re.compile(r"^(n|v|a|s|r|adj|adv|prep|conj|pron|num|int|vt|vi)\.\s+", re.I)


def en_def_line(d):
    """英文释义行：去掉行首词性缩写，并把 , ; 换成 / —— 固件会按 , ; 切义项，
    不换的话一句英文会被拆成好几个编号，读起来是断的。"""
    d = POS_ABBR.sub("", d.strip())
    d = d.replace(", ", " / ").replace(",", " / ").replace(";", " / ")
    d = re.sub(r"\s+", " ", d).strip(" /")
    return d[:150]


def wrap_en(text, width=46):
    """按空格折行（46 半角字符 ≈ 固件一行的安全宽度）。
    续行首字符打 '@'，固件 dx_build 见到它按「续行」处理：不编号、缩进对齐义项正文。"""
    out = textwrap.wrap(text, width=width, break_long_words=True, break_on_hyphens=False)
    return out or [text]


def build_en(csv_path):
    rows = {}
    with open(csv_path, "r", encoding="utf-8", errors="replace", newline="") as f:
        r = csv.reader(f)
        header = next(r)
        col = {n: i for i, n in enumerate(header)}
        iw = col.get("word", 0)
        iph, ide, itr = col.get("phonetic", -1), col.get("definition", -1), col.get("translation", -1)
        itag, icol, iox = col.get("tag", -1), col.get("collins", -1), col.get("oxford", -1)
        iex = col.get("exchange", -1)

        for row in r:
            if len(row) <= iw:
                continue
            w = clean(row[iw])
            if not w or len(w) > 40:
                continue
            key = fold_ascii(w)
            if not key or not KEY_OK.match(key) or key in rows:
                continue

            tr = clean(row[itr]) if itr >= 0 else ""
            de = clean(row[ide]) if ide >= 0 else ""
            ex = clean(row[iex]) if iex >= 0 else ""
            if not tr and not de:
                continue

            lines = []
            lines.extend(split_lines(tr))                       # 中文释义（含 [医] [计] 这类专科行）
            if de:
                defs = [en_def_line(x) for x in split_lines(de)]
                defs = [x for x in defs if x][:4]
                if defs:
                    lines.append("EN.")
                    for d in defs:
                        chunks = wrap_en(d)
                        lines.append(chunks[0])
                        for c in chunks[1:]:
                            lines.append("@" + c)
            forms = exch_text(ex, w)
            if forms:
                lines.append("WF. " + forms)

            body = "\n".join(lines)
            if len(body.encode("utf-8")) > BODY_MAX:
                body = body.encode("utf-8")[:BODY_MAX].decode("utf-8", "ignore")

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
                if t.lower() in ("zk", "gk", "cet4", "cet6", "ky", "toefl", "ielts", "gre"):
                    meta.append(t.upper())
            flag = " ".join(meta)[:47]

            payload = b"\x00".join(x.encode("utf-8") for x in (w, ph, body, flag)) + b"\x00"
            rows[key] = payload
    return sorted(rows.items())


LINE_RE = re.compile(r"^(\S+)\s+(\S+)\s+\[([^\]]*)\]\s+/(.*)/\s*$")
TONE_RE = re.compile(r"[0-9]")


def build_cn(txt_gz):
    """同一 (拼音键, 汉字) 的多条 CEDICT 记录全部合流，义项按出现顺序拼。"""
    merged = {}
    with gzip.open(txt_gz, "rt", encoding="utf-8", errors="replace") as f:
        for line in f:
            if line.startswith("#"):
                continue
            m = LINE_RE.match(line.strip())
            if not m:
                continue
            _trad, simp, pinyin, defs = m.groups()
            if len(simp) > 12:
                continue
            key = TONE_RE.sub("", pinyin).replace(" ", "").replace("u:", "v").lower()
            if not key or not key.isascii():
                continue
            senses = [d.strip() for d in defs.split("/") if d.strip()]
            if not senses:
                continue
            slot = merged.setdefault((key, simp), {"py": pinyin, "s": []})
            for s in senses:
                if s not in slot["s"]:
                    slot["s"].append(s)

    rows = []
    for (key, simp), v in merged.items():
        body = "; ".join(v["s"])
        if len(body.encode("utf-8")) > 900:
            body = body.encode("utf-8")[:900].decode("utf-8", "ignore")
        payload = b"\x00".join(x.encode("utf-8") for x in (simp, v["py"], body)) + b"\x00"
        rows.append((key, payload))
    rows.sort(key=lambda x: (x[0], x[1]))
    return rows


def main():
    base = os.path.dirname(os.path.abspath(__file__))
    ap_en = os.path.join(base, "dict_data", "ecdict.csv")
    ap_cn = os.path.join(base, "dict_data", "cedict.txt.gz")
    out = os.path.join(base, "dict_out_rich")
    os.makedirs(out, exist_ok=True)

    recs = build_en(ap_en)
    cnt, size = write_dict(os.path.join(out, "dict_en.bin"), recs)
    print("dict_en.bin  %d entries  %.1f MB" % (cnt, size / 1e6))
    del recs

    recs = build_cn(ap_cn)
    cnt, size = write_dict(os.path.join(out, "dict_cn.bin"), recs)
    print("dict_cn.bin  %d entries  %.1f MB" % (cnt, size / 1e6))


if __name__ == "__main__":
    sys.exit(main())