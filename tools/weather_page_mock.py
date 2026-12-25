# -*- coding: utf-8 -*-
"""天气页版面预览（D222 定版）：按 main/render.c 的 render_weather 同一套坐标，
把 792x272 的上屏画成 PNG，PC 端先看排版再上机。

用法：
  python tools/weather_page_mock.py                    # 从 <device-ip> 拉实时数据
  python tools/weather_page_mock.py --out C:\\Temp\\wx.png
  python tools/weather_page_mock.py --txt C:\\Temp\\wx.txt   # 用已抓的 /wx 文本

只用标准库（zlib/struct/urllib）+ 工程里的 font14x24.h / font_cjk16x24.h /
weather_icons.h，不依赖 PIL。
"""
import argparse
import os
import re
import struct
import sys
import urllib.request
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)

SCR_W, SCR_H = 792, 272
MW, MH = 12, 12
LINE_H = 24
HALF_PITCH, FULL_PITCH = 14, 28

# render.c 里的天气版面常量
WX_HERO_X, WX_HERO_Y = 12, 16
WX_TXT_X = 148
WX_FC_X, WX_FC_COL, WX_FC_N = 312, 94, 5
WX_DIV_Y = 170
WH_W = WH_H = 128
WM_W = WM_H = 56

ICON_NAMES = [
    "sun", "cloud_sun", "cloudy", "cloud", "cloud_moon", "cloud_rain",
    "cloud_sun_rain", "cloud_moon_rain", "cloud_lightning", "cloud_hail",
    "snowflake", "sun_snow", "cloud_fog", "tornado", "wind", "droplets",
    "umbrella", "waves", "moon", "cloud_snow",
]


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
    m = re.search(r"cjk16_glyph[^=]*= \{", src)
    glyphs = {}
    for i, mm in enumerate(re.finditer(r"\{([^{}]*)\}", src[m.end():])):
        if i >= len(cps):
            break
        vals = [int(x, 16) for x in re.findall(r"0x([0-9A-Fa-f]{2})", mm.group(1))]
        if len(vals) != 72:
            continue
        glyphs[cps[i]] = [tuple(vals[r * 3:r * 3 + 3]) for r in range(24)]
    return glyphs


def load_icons():
    """解析 weather_icons.h 里的 wx_hug_<name> / wx_mid_<name> 点阵。"""
    src = open(os.path.join(ROOT, "main", "weather_icons.h"), encoding="utf-8").read()
    out = {}
    for size, bpr, w, h in (("hug", 16, 128, 128), ("mid", 7, 56, 56)):
        for name in ICON_NAMES:
            pat = r"wx_%s_%s\[[^\]]*\]\s*=\s*\{" % (size, name)
            m = re.search(pat, src)
            if not m:
                continue
            end = src.index("};", m.end())
            vals = [int(x, 16) for x in re.findall(r"0x([0-9A-Fa-f]{2})", src[m.end():end])]
            if len(vals) < bpr * h:
                continue
            out[(size, name)] = (w, h, bpr, vals[:bpr * h])
    return out


class Canvas:
    def __init__(self):
        self.px = bytearray(b"\xff" * (SCR_W * SCR_H))

    def set(self, x, y, black):
        if 0 <= x < SCR_W and 0 <= y < SCR_H:
            self.px[y * SCR_W + x] = 0 if black else 255

    def icon(self, x0, y0, size, name, icons):
        w, h, bpr, bits = icons[(size, name)]
        for r in range(h):
            for c in range(w):
                byte = bits[r * bpr + (c >> 3)]
                if (byte >> (7 - (c & 7))) & 1:
                    self.set(x0 + c, y0 + r, True)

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
ICONS = load_icons()


def glyph_w(ch):
    return FULL_PITCH if ord(ch) > 0x7F else HALF_PITCH


def text_width(s):
    return sum(glyph_w(c) for c in s)


def draw_text(cv, x, y, s):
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
                        if on:
                            cv.set(cx + c, y + r, True)
            cx += FULL_PITCH
    return cx


def draw_center(cv, x, box_w, y, s):
    draw_text(cv, x + (box_w - text_width(s)) // 2, y, s)


# ── 数据 ─────────────────────────────────────────────────────────────────
def fetch_txt(host):
    url = "http://%s/wx?wait=1" % host
    with urllib.request.urlopen(url, timeout=30) as r:
        return r.read().decode("utf-8", "replace")


def parse_txt(txt):
    d = {"days": []}
    for line in txt.splitlines():
        line = line.strip()
        if line.startswith("city="):
            body = line[5:]
            toks = body.split(" ")
            if toks and toks[0] and "=" not in toks[0]:
                d["city"] = toks[0]
            for kv in body.split(" "):
                if "=" not in kv:
                    continue
                k, v = kv.split("=", 1)
                if k == "wind":
                    m = re.match(r"(.*?)(\d+)$", v)
                    if m:
                        d["wind_dir"], d["wind_scale"] = m.group(1), m.group(2)
                    continue
                d[k] = v.replace("%", "")
        elif re.match(r"^d\d ", line):
            parts = line.split()
            lo_hi = parts[3].split("~") if len(parts) > 3 else ["", ""]
            d["days"].append({"date": parts[1], "text": parts[2]
                              if len(parts) > 2 else "", "tmin": lo_hi[0],
                              "tmax": lo_hi[-1]})
        elif line.startswith("sun="):
            sr, ss = line[4:].split("/")
            d["sunrise"], d["sunset"] = sr, ss
    return d


# 与 weather.c weather_icon_index 同口径（用文字兜底反推，够 mock 用）
def icon_of(text, code=None):
    t = text or ""
    for kw, name in (("雷", "cloud_lightning"), ("雹", "cloud_hail"),
                     ("雪", "snowflake"), ("雾", "cloud_fog"), ("霾", "cloud_fog"),
                     ("沙", "wind"), ("尘", "wind"), ("雨夹雪", "cloud_snow")):
        if kw in t:
            return name
    if "雨" in t:
        return "cloud_rain"
    if "阴" in t:
        return "cloudy"
    if "云" in t:
        return "cloud_sun"
    if "晴" in t:
        return "sun"
    return "cloud_sun"


def care_text(d):
    t = d.get("text", "")
    try:
        tmin = int(d["days"][0]["tmin"])
        tmax = int(d["days"][0]["tmax"])
    except Exception:
        tmin = tmax = 0
    try:
        wind = int(d.get("wind_scale", "0"))
    except Exception:
        wind = 0
    try:
        humi = int(d.get("hum", "0"))
    except Exception:
        humi = 0
    if "雹" in t:
        return "有冰雹  注意防护"
    if "雪" in t:
        return "有雪  路面湿滑慢行"
    if "雷" in t:
        return "有雷雨  避开空旷处"
    if "雨" in t:
        return "有雨  出门记得带伞"
    if "雾" in t or "霾" in t:
        return "能见度低  出行留神"
    if "沙" in t or "尘" in t:
        return "有浮尘  关好门窗"
    if d["days"] and d["days"][0]["tmax"] and tmax <= 0:
        return "严寒  注意防冻"
    if d["days"] and d["days"][0]["tmax"] and tmax >= 33:
        return "高温  注意补水防晒"
    if wind >= 5:
        return "风大  注意防风"
    if len(d["days"]) > 1 and d["days"][1]["tmax"] and d["days"][0]["tmax"]:
        diff = int(d["days"][1]["tmax"]) - tmax
        if diff <= -5:
            return "明日降温 %d 度  注意添衣" % (-diff)
    if d["days"] and d["days"][0]["tmin"] and tmin <= 3:
        return "早晚偏冷  注意添衣"
    if humi >= 85:
        return "湿度偏大  注意通风"
    return "天气平稳  适合外出"


def render(d, out):
    cv = Canvas()
    days = d["days"]

    cv.icon(WX_HERO_X, WX_HERO_Y, "hug", icon_of(d.get("text", "")), ICONS)

    draw_text(cv, WX_TXT_X, 12, d.get("city", ""))
    draw_text(cv, WX_TXT_X, 42, "%s度" % d.get("temp", ""))
    draw_text(cv, WX_TXT_X, 72, d.get("text", ""))
    if days and days[0]["tmax"]:
        # 低温在前：1度/5度
        draw_text(cv, WX_TXT_X, 102, "%s度/%s度" % (days[0]["tmin"], days[0]["tmax"]))

    for i in range(WX_FC_N):
        if i + 1 >= len(days):
            break
        day = days[i + 1]
        cx = WX_FC_X + i * WX_FC_COL
        draw_center(cv, cx, WX_FC_COL, 12, day["date"])
        cv.icon(cx + (WX_FC_COL - WM_W) // 2, 44, "mid", icon_of(day["text"]), ICONS)
        draw_center(cv, cx, WX_FC_COL, 106, day["text"][:3])
        # 温度区间：分隔横线画在字高中点（'~' 在字模里偏高，看着像压在数字顶上）
        lo, hi = day["tmin"], day["tmax"]
        wl, wh = text_width(lo), text_width(hi)
        pad, dash = 4, 9
        total = wl + pad * 2 + dash + wh
        x0 = cx + (WX_FC_COL - total) // 2
        draw_text(cv, x0, 136, lo)
        for x in range(x0 + wl + pad, x0 + wl + pad + dash):
            cv.set(x, 136 + LINE_H // 2 - 1, True)
            cv.set(x, 136 + LINE_H // 2, True)
        draw_text(cv, x0 + wl + pad + dash + pad, 136, hi)

    for x in range(MW, SCR_W - MW):
        cv.set(x, WX_DIV_Y, True)

    draw_text(cv, MW + 4, 180, "湿度 %s%%" % d.get("hum", ""))
    wd = d.get("wind_dir", "")
    if wd.endswith("风"):
        wind_s = "%s%s级" % (wd, d.get("wind_scale", ""))
    else:
        wind_s = "%s风%s级" % (wd, d.get("wind_scale", ""))
    draw_text(cv, 280, 180, wind_s)
    if d.get("upd"):
        s = "更新 %s" % d["upd"]
        draw_text(cv, SCR_W - MW - 4 - text_width(s), 180, s)

    draw_text(cv, MW + 4, 212, "日出 %s" % d.get("sunrise", ""))
    draw_text(cv, 280, 212, "日落 %s" % d.get("sunset", ""))
    draw_text(cv, MW + 4, 244, care_text(d))

    cv.png(out)
    print("written", out)


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--host", default="<device-ip>")
    ap.add_argument("--txt", default="")
    ap.add_argument("--out", default=os.path.join(os.environ.get("TEMP", "."), "wx_page_mock.png"))
    a = ap.parse_args()
    txt = open(a.txt, encoding="utf-8", errors="replace").read() if a.txt else fetch_txt(a.host)
    render(parse_txt(txt), a.out)