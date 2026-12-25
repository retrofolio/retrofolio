# -*- coding: utf-8 -*-
"""词典页版面预览（#426）：按 main/render.c 里 render_dict 的同一套坐标/字号，
把 792x272 的列表页与词条页画成 PNG，PC 端先看排版再上机。

用法：
  python tools/dict_page_mock.py --q abandon
  python tools/dict_page_mock.py --q daxiongmao --dir cn --out C:\\Temp\\dict_cn.png

只用标准库（zlib/struct）+ 工程里的两套点阵头文件 + tools/dict_out 里的 .bin，
不依赖 PIL。
"""
import argparse
import os
import re
import struct
import sys
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)

SCR_W, SCR_H = 792, 272
MW, MH = 12, 12
LINE_H = 24          # FONT14X24_H
HALF_PITCH, FULL_PITCH = 14, 28
HALF_W, FULL_W = 12, 24

# render.c 里的词典版面常量（D223）
DX_BOX_Y = MH
DX_BOX_H = 34
DX_BOX_R = 10
DX_LIST_Y = DX_BOX_Y + DX_BOX_H + 12
DX_ROW_H = 34
DX_ROWS = 5
DX_HEAD_H = 34
DX_HEAD_Y = MH - 2
DX_LINE_H = 27
DX_BODY_Y0 = MH + 38
DX_BODY_BOT = SCR_H - MH - 26
DX_PREVIEW_X = MW + 300
PREVIEW_MAXW = (SCR_W - 2 * MW) - 320


# ── 点阵头文件解析 ────────────────────────────────────────────────────────
def load_ascii():
    src = open(os.path.join(ROOT, "main", "font14x24.h"), encoding="utf-8").read()
    body = src.split("font14x24[95][48] = {", 1)[1]
    rows = {}
    for code, m in enumerate(re.finditer(r"\{([^{}]*)\}", body)):
        vals = [int(x, 16) for x in re.findall(r"0x([0-9A-Fa-f]{2})", m.group(1))]
        if len(vals) != 48:
            continue
        c = 0x20 + code
        rows[c] = [(vals[r * 2], vals[r * 2 + 1]) for r in range(24)]
        if c >= 0x7E:
            break
    return rows


def load_cjk():
    src = open(os.path.join(ROOT, "main", "font_cjk16x24.h"), encoding="utf-8").read()
    cp_seg = src.split("cjk16_cp[CJK16_COUNT] = {", 1)[1].split("};", 1)[0]
    cps = [int(x, 16) for x in re.findall(r"0x([0-9A-Fa-f]{4,6})", cp_seg)]
    bmp_seg = None
    m = re.search(r"cjk16_glyph[^=]*= \{", src)
    if m is None:
        raise SystemExit("cjk16_glyph 数组没找到")
    bmp_seg = src[m.end():]
    glyphs = {}
    for i, m in enumerate(re.finditer(r"\{([^{}]*)\}", bmp_seg)):
        if i >= len(cps):
            break
        vals = [int(x, 16) for x in re.findall(r"0x([0-9A-Fa-f]{2})", m.group(1))]
        if len(vals) != 72:
            continue
        glyphs[cps[i]] = [tuple(vals[r * 3:r * 3 + 3]) for r in range(24)]
    return glyphs


# ── 画布 ─────────────────────────────────────────────────────────────────
class Canvas:
    def __init__(self):
        self.px = bytearray(b"\xff" * (SCR_W * SCR_H))   # 255=白

    def set(self, x, y, black):
        if 0 <= x < SCR_W and 0 <= y < SCR_H:
            self.px[y * SCR_W + x] = 0 if black else 255

    def rect(self, x0, y0, x1, y1, black, fill=False):
        if fill:
            for y in range(y0, y1 + 1):
                for x in range(x0, x1 + 1):
                    self.set(x, y, black)
            return
        for x in range(x0, x1 + 1):
            self.set(x, y0, black)
            self.set(x, y1, black)
        for y in range(y0, y1 + 1):
            self.set(x0, y, black)
            self.set(x1, y, black)

    def dash_hline(self, x0, x1, y, on=3, off=3, black=True):
        x = x0
        while x <= x1:
            for k in range(on):
                if x + k <= x1:
                    self.set(x + k, y, black)
            x += on + off

    def round_frame(self, x0, y0, x1, y1, r, black=True):
        """与 render.c draw_round_frame 同口径：圆角向外鼓，不是往里凹。"""
        self.rect(x0 + r, y0, x1 - r, y0, black)
        self.rect(x0 + r, y1, x1 - r, y1, black)
        self.rect(x0, y0 + r, x0, y1 - r, black)
        self.rect(x1, y0 + r, x1, y1 - r, black)
        for dy in range(r):
            t = r - dy
            dx = int(round((r * r - t * t) ** 0.5 + 0.5))
            xl = x0 + r - dx
            xr = x1 - r + dx
            for (x, y) in ((xl, y0 + dy), (xr, y0 + dy), (xl, y1 - dy), (xr, y1 - dy)):
                self.set(x, y, black)

    def png(self, path):
        raw = bytearray()
        for y in range(SCR_H):
            raw.append(0)
            raw += self.px[y * SCR_W:(y + 1) * SCR_W]
        comp = zlib.compress(bytes(raw), 9)

        def chunk(tag, data):
            c = struct.pack(">I", len(data)) + tag + data
            return c + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)

        out = b"\x89PNG\r\n\x1a\n"
        out += chunk(b"IHDR", struct.pack(">IIBBBBB", SCR_W, SCR_H, 8, 0, 0, 0, 0))
        out += chunk(b"IDAT", comp)
        out += chunk(b"IEND", b"")
        open(path, "wb").write(out)


ASCII = load_ascii()
CJK = load_cjk()


def glyph_w(ch):
    return FULL_PITCH if ord(ch) > 0x7F else HALF_PITCH


def text_width(s):
    return sum(glyph_w(c) for c in s)


def draw_text(cv, x, y, s, invert=False, fill_bg=True):
    """与 render.c draw_mixed 同口径：半角 12x24/步进 14，全角 24x24/步进 28。"""
    cx = x
    for ch in s:
        o = ord(ch)
        if o < 0x80:
            rows = ASCII.get(o)
            if rows:
                for r, (b0, b1) in enumerate(rows):
                    for c in range(12):
                        on = ((b0 >> (7 - c)) & 1) if c < 8 else ((b1 >> (15 - c)) & 1)
                        if invert:
                            cv.set(cx + c, y + r, not on)   # 反白：字底全黑、笔画留白
                        elif on:
                            cv.set(cx + c, y + r, True)
            cx += HALF_PITCH
        else:
            rows = CJK.get(o)
            if rows:
                for r, (b0, b1, b2) in enumerate(rows):
                    for c in range(24):
                        if c < 8:
                            on = (b0 >> (7 - c)) & 1
                        elif c < 16:
                            on = (b1 >> (15 - c)) & 1
                        else:
                            on = (b2 >> (23 - c)) & 1
                        if fill_bg:
                            cv.set(cx + c, y + r, (not on) if invert else on)
                        elif invert:
                            cv.set(cx + c, y + r, not on)   # 反白：整格反转（与 C 侧一致）
                        elif on:
                            cv.set(cx + c, y + r, True)
            cx += FULL_PITCH
    return cx


def draw_ink(cv, x, y, s, black=True):
    """只叠墨点、不动背景（对应 C 侧 draw_cp_ink），用来模拟加粗。"""
    cx = x
    for ch in s:
        o = ord(ch)
        if o < 0x80:
            rows = ASCII.get(o)
            if rows:
                for r, (b0, b1) in enumerate(rows):
                    for c in range(12):
                        on = ((b0 >> (7 - c)) & 1) if c < 8 else ((b1 >> (15 - c)) & 1)
                        if on:
                            cv.set(cx + c, y + r, black)
            cx += HALF_PITCH
        else:
            rows = CJK.get(o)
            if rows:
                for r, (b0, b1, b2) in enumerate(rows):
                    for c in range(24):
                        if c < 8:
                            on = (b0 >> (7 - c)) & 1
                        elif c < 16:
                            on = (b1 >> (15 - c)) & 1
                        else:
                            on = (b2 >> (23 - c)) & 1
                        if on:
                            cv.set(cx + c, y + r, black)
            cx += FULL_PITCH


def draw_bold(cv, x, y, s, invert=False):
    """对应 C 侧 draw_mixed_bold：正常画一遍 + 右移 1px 叠墨。"""
    draw_text(cv, x, y, s, invert=invert, fill_bg=invert)
    draw_ink(cv, x + 1, y, s, black=not invert)


def truncate(s, max_w):
    out, w = "", 0
    for ch in s:
        g = glyph_w(ch)
        if w + g > max_w:
            break
        out += ch
        w += g
    return out


def wrap_lines(body, max_w):
    lines = []
    for para in body.split("\n"):
        cur, w = "", 0
        for ch in para:
            g = glyph_w(ch)
            if w + g > max_w:
                lines.append(cur)
                cur, w = "", 0
            cur += ch
            w += g
        lines.append(cur)
    return lines


# ── .bin 读取（与 app_dict.c 同格式） ────────────────────────────────────
KEYLEN, KREC = 20, 24


class DictBin:
    def __init__(self, path):
        self.f = open(path, "rb")
        h = self.f.read(32)
        assert h[:4] == b"RFD1", "bad magic"
        _, self.count, self.krec, self.key_off, self.data_off, _, _ = struct.unpack("<7I", h[4:])
        self.keys = []
        for i in range(self.count):
            self.f.seek(self.key_off + i * self.krec)
            rec = self.f.read(self.krec)
            self.keys.append((rec[:KEYLEN].split(b"\0")[0].decode("ascii", "ignore"),
                              struct.unpack("<I", rec[KEYLEN:KEYLEN + 4])[0]))

    def hits(self, q, limit=48):
        import bisect
        i = bisect.bisect_left([k for k, _ in self.keys], q)
        out = []
        while i < self.count and len(out) < limit and self.keys[i][0].startswith(q):
            out.append(self.keys[i])
            i += 1
        return out

    def entry(self, off, nfields=4):
        self.f.seek(off)
        fields = []
        for _ in range(nfields):
            buf = b""
            while True:
                c = self.f.read(1)
                if not c or c == b"\0":
                    break
                buf += c
            fields.append(buf.decode("utf-8", "ignore"))
        fields += [""] * (4 - len(fields))
        word, phon, body, flag = fields[:4]
        body = body.replace("\\n", "\n")
        return word, phon, body, flag

    def preview(self, off, nfields=4):
        """列表右侧那一行预览：只取释义第一行。"""
        body = self.entry(off, nfields)[2]
        return body.split("\n")[0]


# ── 两个版面 ─────────────────────────────────────────────────────────────
def page_list(cv, q, hits, sel=0, dir_label="英中", hint=None,
              db=None, nfield=4):
    """列表页：顶部只有圆角搜索框，方向标压左下角（与 render_dict 一致）。"""
    cv.round_frame(MW, DX_BOX_Y, SCR_W - MW - 1, DX_BOX_Y + DX_BOX_H - 1, DX_BOX_R)
    draw_text(cv, MW + 12, DX_BOX_Y + 5, q + "|")
    if len(hits):
        cnt = "%d 条" % len(hits)
        draw_text(cv, SCR_W - MW - 10 - text_width(cnt), DX_BOX_Y + 5, cnt)
    for r in range(min(DX_ROWS, len(hits))):
        y = DX_LIST_Y + r * DX_ROW_H
        key = hits[r][0]
        if db is not None and nfield == 3:
            key = db.word(hits[r][1])
        if r == sel:
            cv.rect(MW, y - 4, MW + text_width(key) + 12, y + LINE_H + 2, True, fill=True)
        draw_text(cv, MW + 6, y, key, invert=(r == sel))
        if db is not None:
            body = db.preview(hits[r][1])
            draw_text(cv, DX_PREVIEW_X, y, truncate(body, PREVIEW_MAXW))
        cv.dash_hline(MW, SCR_W - MW, y + LINE_H + 6)
    # 左下角方向标：当前方向反白
    x = MW
    y = SCR_H - MH - LINE_H - 2
    a, b = "英中", "中英"
    a_on = (dir_label == "英中")
    if a_on:
        cv.rect(x - 6, y - 3, x + text_width(a) + 5, y + LINE_H + 2, True, fill=True)
    draw_text(cv, x, y, a, invert=a_on)
    x += text_width(a) + 14
    draw_text(cv, x, y, "Tab")
    x += text_width("Tab") + 14
    if not a_on:
        cv.rect(x - 6, y - 3, x + text_width(b) + 5, y + LINE_H + 2, True, fill=True)
    draw_text(cv, x, y, b, invert=not a_on)


def _split_senses(s, no):
    """按 , ; ， ； 切义项，返回 [(编号, 文本)]。"""
    out, buf = [], ""
    i = 0
    while i < len(s):
        ch = s[i]
        if (ch == "," and (i + 1 >= len(s) or s[i + 1] == " ")) or ch == ";" \
                or ch in "，；":
            if buf.strip():
                no[0] += 1
                out.append((no[0], buf.strip(" ")))
            buf = ""
            i += 1
            continue
        buf += ch
        i += 1
    if buf.strip():
        no[0] += 1
        out.append((no[0], buf.strip(" ")))
    return out


def _wrap(text, maxw, prefix=""):
    lines, cur = [], ""
    w = text_width(prefix)          # 前缀宽度只算一次（旧写法每个字都加一次，导致首行被腰斩）
    first = True
    for ch in text:
        cw = glyph_w(ch)
        if w + cw > maxw and cur:
            lines.append((prefix + cur) if first else cur)
            first = False
            cur, w = ch, glyph_w(ch)
            continue
        cur += ch
        w += cw
    lines.append((prefix + cur) if first else cur)
    return lines


def entry_lines(body, dir_="en"):
    """把 body 拆成 [(ind, num, text)]，与 render.c dx_build 同口径。"""
    rows = []
    no = [0]
    for raw in body.split("\n"):
        ln = raw.rstrip(" ")
        if not ln:
            continue
        if ln.startswith("@"):          # D228 续行：不编号，缩进对齐义项正文
            rows.append((2, 0, ln[1:]))
            continue
        senses = ln
        if dir_ == "en":
            m = re.match(r"^([A-Za-z.]{1,8}\.) ?", ln)
            if m and m.group(1).endswith("."):
                rows.append((0, 0, m.group(1)))
                no[0] = 0
                senses = ln[m.end():]
        for num, txt in _split_senses(senses, no):
            if num > 10:
                continue
            for k, w in enumerate(_wrap(txt, SCR_W - 2 * MW - 28, "%d. " % num)):
                rows.append((1, 1 if k == 0 else 0, w))
    return rows


def page_entry(cv, word, phon, body, flag, page, pages, dir_="en"):
    """词条页：反白词头条（加粗）+ 音标右对齐 + 分层级释义。"""
    cv.rect(MW, DX_HEAD_Y, SCR_W - MW - 1, DX_HEAD_Y + DX_HEAD_H - 1, True, fill=True)
    draw_bold(cv, MW + 10, DX_HEAD_Y + 5, word, invert=True)
    if phon:
        ph = "/" + phon + "/"
        x = SCR_W - MW - 12 - text_width(ph)
        if x > MW + 14 + text_width(word) + 12:
            draw_text(cv, x, DX_HEAD_Y + 5, ph, invert=True, fill_bg=False)

    rows = entry_lines(body, dir_)
    per = max(1, (DX_BODY_BOT - DX_BODY_Y0) // DX_LINE_H)
    pages = max(1, (len(rows) + per - 1) // per)
    for k, (ind, num, txt) in enumerate(rows[page * per:(page + 1) * per]):
        y = DX_BODY_Y0 + k * DX_LINE_H
        x = MW + ind * 28
        if ind == 0 or num:
            draw_bold(cv, x, y, txt)
        else:
            draw_text(cv, x, y, txt)
    pg = "%d/%d" % (page + 1, pages)
    draw_text(cv, SCR_W - MW - text_width(pg), SCR_H - MH - LINE_H + 2, pg)
    if flag:
        draw_text(cv, MW, SCR_H - MH - LINE_H + 2, flag)
    return pages


class _View:
    """把字段数包一层，供 page_list 取预览行（英中 4 字段 / 中英 3 字段）。"""

    def __init__(self, db, nfields):
        self.db = db
        self.nf = nfields

    def word(self, off):
        return self.db.entry(off, self.nf)[0]

    def preview(self, off):
        return self.db.preview(off, self.nf)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--q", default="abandon")
    ap.add_argument("--dir", default="en", choices=["en", "cn"])
    ap.add_argument("--out", default=os.path.join(os.environ.get("TEMP", "."), "dict_page_mock.png"))
    ap.add_argument("--bin-dir", default=os.path.join(HERE, "dict_out"))
    ap.add_argument("--page", type=int, default=0)
    a = ap.parse_args()

    d = DictBin(os.path.join(a.bin_dir, "dict_%s.bin" % a.dir))
    hits = d.hits(a.q)
    if not hits:
        print("no hit for %r" % a.q)
        return 1

    cv = Canvas()
    page_list(cv, a.q, hits,
              dir_label="英中" if a.dir == "en" else "中英",
              db=_View(d, 4 if a.dir == "en" else 3), nfield=(4 if a.dir == "en" else 3))
    word, phon, body, flag = d.entry(hits[0][1], 4 if a.dir == "en" else 3)
    rows = entry_lines(body, a.dir)
    per = max(1, (DX_BODY_BOT - DX_BODY_Y0) // DX_LINE_H)
    pages = max(1, (len(rows) + per - 1) // per)

    # 两页上下拼成一张 792x560（中间 16px 间隔线）
    cv2 = Canvas()
    pages = page_entry(cv2, word, phon, body, flag, max(0, min(a.page, pages - 1)), pages, a.dir)

    merged = Canvas()
    merged.px = cv.px + bytearray(b"\x80" * (SCR_W * 16)) + cv2.px
    merged_h = SCR_H * 2 + 16
    # 直接改高度输出
    raw = bytearray()
    for y in range(merged_h):
        raw.append(0)
        raw += merged.px[y * SCR_W:(y + 1) * SCR_W]
    comp = zlib.compress(bytes(raw), 9)

    def chunk(tag, data):
        c = struct.pack(">I", len(data)) + tag + data
        return c + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)

    out = b"\x89PNG\r\n\x1a\n"
    out += chunk(b"IHDR", struct.pack(">IIBBBBB", SCR_W, merged_h, 8, 0, 0, 0, 0))
    out += chunk(b"IDAT", comp)
    out += chunk(b"IEND", b"")
    open(a.out, "wb").write(out)
    print("hits=%d pages=%d -> %s" % (len(hits), pages, a.out))
    print("word=%s phon=%s flag=%s" % (word, phon, flag))
    print("body_rows=%d" % len(rows))
    for ind, num, ln in rows[:10]:
        print("  %s|%s" % ("  " * ind, ln))
    return 0


if __name__ == "__main__":
    sys.exit(main())
