# DEPRECATED（D195 起）：界面图标已改用 F:\墨水屏项目\logo 的 Lucide PNG，由
# tools/gen_icons_from_logo.py 生成并 patch main/home_icons.h。本脚本仅留作旧手绘参数记录，
# 不要再跑它的 patch 模式，否则会把图标覆盖回手绘版。
#!/usr/bin/env python3
"""生成应用层图标（44x44 1bpp），风格对齐 home_icons.h。

规范（与现有主页图标一致）：
  - 44x44，MSB first，bit=1 为黑墨，每行 6 字节；
  - 描边线稿，线宽 2~3px（2026-12-15 起统一从 4px 收细到 3px 以内）；
  - 圆角矩形四角切 1/4 圆，半径 5px；
  - 有效区留 3~4px 边距，避免贴边。

用法：
  python tools/gen_app_icons.py            # 打印 C 数组文本
  python tools/gen_app_icons.py preview    # ASCII 预览
  python tools/gen_app_icons.py patch      # 直接改写 main/home_icons.h 里这 5 个数组
"""
import math
import os
import re
import sys

W = H = 44
BPR = (W + 7) // 8
HOME_ICONS = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "main", "home_icons.h")


def _in_round_rect(x, y, x0, y0, x1, y1, r):
    """点是否落在圆角矩形内（r=0 即普通矩形）。"""
    if x < x0 or x > x1 or y < y0 or y > y1:
        return False
    if r <= 0:
        return True
    cx = x0 + r if x < x0 + r else (x1 - r if x > x1 - r else None)
    cy = y0 + r if y < y0 + r else (y1 - r if y > y1 - r else None)
    if cx is not None and cy is not None:
        return (x - cx) ** 2 + (y - cy) ** 2 <= r * r
    return True


class Canvas:
    def __init__(self):
        self.p = [[0] * W for _ in range(H)]

    def rect(self, x0, y0, x1, y1, v=1):
        if x0 > x1:
            x0, x1 = x1, x0
        if y0 > y1:
            y0, y1 = y1, y0
        for y in range(max(0, y0), min(H - 1, y1) + 1):
            for x in range(max(0, x0), min(W - 1, x1) + 1):
                self.p[y][x] = v

    def hollow(self, x0, y0, x1, y1, t=3, v=1):
        self.rect(x0, y0, x1, y0 + t - 1, v)
        self.rect(x0, y1 - t + 1, x1, y1, v)
        self.rect(x0, y0, x0 + t - 1, y1, v)
        self.rect(x1 - t + 1, y0, x1, y1, v)

    def hollow_asym(self, x0, y0, x1, y1, t=2, lr=3, v=1):
        """非对称描边：上下 t px、左右 lr px。

        用来做"介于 2px 和 3px 之间"的观感——竖长的书脊靠左右竖边定重量，
        顶底横边收细就不会整块发闷。
        """
        self.rect(x0, y0, x1, y0 + t - 1, v)
        self.rect(x0, y1 - t + 1, x1, y1, v)
        self.rect(x0, y0, x0 + lr - 1, y1, v)
        self.rect(x1 - lr + 1, y0, x1, y1, v)

    def round_hollow(self, x0, y0, x1, y1, t=3, r=5, v=1):
        """圆角矩形描边：外圆角矩形减去内缩 t、半径 r-t 的圆角矩形。

        按像素判距生成，四个角是连续 1/4 圆，不会像"先画直角框再切角"那样
        在拐角处留下阶梯断层。
        """
        for y in range(max(0, y0), min(H - 1, y1) + 1):
            for x in range(max(0, x0), min(W - 1, x1) + 1):
                if (_in_round_rect(x, y, x0, y0, x1, y1, r)
                        and not _in_round_rect(x, y, x0 + t, y0 + t,
                                               x1 - t, y1 - t, max(0, r - t))):
                    self.p[y][x] = v

    def hline(self, x0, x1, y, t=3, v=1):
        self.rect(x0, y, x1, y + t - 1, v)

    def vline(self, x, y0, y1, t=3, v=1):
        self.rect(x, y0, x + t - 1, y1, v)

    def line(self, x0, y0, x1, y1, t=3, v=1):
        """粗线段：沿主轴逐列/逐行盖章，t 为笔宽（近似方形笔尖）。"""
        dx, dy = x1 - x0, y1 - y0
        steps = max(abs(dx), abs(dy))
        if steps == 0:
            self.rect(x0, y0, x0 + t - 1, y0 + t - 1, v)
            return
        for s in range(steps + 1):
            x = round(x0 + dx * s / steps)
            y = round(y0 + dy * s / steps)
            self.rect(x, y, x + t - 1, y + t - 1, v)

    def rows(self):
        out = []
        for y in range(H):
            bs = []
            for bx in range(BPR):
                b = 0
                for i in range(8):
                    x = bx * 8 + i
                    if x < W and self.p[y][x]:
                        b |= 0x80 >> i
                bs.append(b)
            out.append(bs)
        return out


def icon_apps():
    """四宫格：2x2 圆角方框，3px 线宽、r=4。

    格子 19、间距 2（原 17/4）；线宽回到 3px 跟首页其他图标一个重量，
    r=4 让 3px 边在拐角处仍有一圈连续圆弧，不会变成切角方块。
    """
    c = Canvas()
    s, g = 19, 2
    x0 = (W - (2 * s + g)) // 2   # 2
    y0 = (H - (2 * s + g)) // 2   # 2
    for i in range(2):
        for j in range(2):
            bx = x0 + j * (s + g)
            by = y0 + i * (s + g)
            c.round_hollow(bx, by, bx + s - 1, by + s - 1, t=3, r=4)
    return c


def icon_dict():
    """词典：空心书轮廓 + 书脊竖线 + 两条行纹。外轮廓粗细与待办统一 3px。"""
    c = Canvas()
    c.hollow(8, 5, 35, 38, t=3)       # 书轮廓
    c.vline(14, 10, 33, 2)            # 书脊
    for y in (14, 22):                # 行纹
        c.hline(19, 31, y, 3)
    return c


def icon_todo():
    """待办：方框 22x30 + 框内黑勾 + 右侧三条横线。

    比词典（5..38，34 高）矮 4px，左边框内收到 5、底边提到 36，整体不再显细长；
    三条线 y=14/21/28（间距 7）在框内居中。
    """
    c = Canvas()
    c.hollow(5, 7, 26, 36, t=3)       # 22x30，矮于词典
    c.line(10, 23, 14, 27, 3)         # 对勾短臂
    c.line(14, 27, 21, 16, 3)         # 对勾长臂
    for y in (14, 21, 28):            # 三条线：间距 7，上下不越框
        c.hline(30, 41, y, 3)
    return c


def icon_tarot():
    """塔罗：六芒星，R=18，线宽 2（3px 在 36 直径的六芒星上会糊成一团）。"""
    c = Canvas()
    cx = cy = 21.0
    r = 18.0
    up = [(cx + r * math.cos(math.radians(a)), cy + r * math.sin(math.radians(a)))
          for a in (-90, 30, 150)]
    dn = [(cx + r * math.cos(math.radians(a)), cy + r * math.sin(math.radians(a)))
          for a in (90, 210, 330)]
    for tri in (up, dn):
        for i in range(3):
            x0, y0 = tri[i]
            x1, y1 = tri[(i + 1) % 3]
            c.line(round(x0), round(y0), round(x1), round(y1), t=2)
    return c


def icon_book():
    """书架：托板 3px + 三本"2.5px"空心书（左右 3px、上下 2px）。

    纯 2px 三本书比托板轻得像虚线，纯 3px 又发闷；书是竖长的，重量主要看左右
    竖边，故左右 3px、顶底 2px。书底压到 35 坐在托板（35~37）上，书顶 4/10/7 错落。
    """
    c = Canvas()
    c.rect(3, 35, 41, 37)             # 托板 3px
    c.hollow_asym(4, 4, 14, 35, t=2, lr=3)
    c.hollow_asym(17, 10, 27, 35, t=2, lr=3)
    c.hollow_asym(30, 7, 40, 35, t=2, lr=3)
    return c


ICONS = [
    ("home_icon_apps", icon_apps),
    ("app_icon_dict", icon_dict),
    ("app_icon_todo", icon_todo),
    ("app_icon_tarot", icon_tarot),
    ("app_icon_book", icon_book),
]


def emit(name, canvas):
    lines = []
    for bs in canvas.rows():
        lines.append("    " + ", ".join("0x%02x" % b for b in bs) + ",")
    return ("static const uint8_t %s[HOME_ICON_H * 6] = {\n" % name) + "\n".join(lines) + "\n};\n"


def preview(canvas):
    for y in range(H):
        sys.stdout.write("".join("#" if canvas.p[y][x] else "." for x in range(W)) + "\n")


def patch_home_icons():
    with open(HOME_ICONS, "r", encoding="utf-8") as f:
        src = f.read()
    for name, fn in ICONS:
        body = emit(name, fn())
        pat = re.compile(r"static const uint8_t " + name + r"\[HOME_ICON_H \* 6\] = \{.*?\n\};",
                         re.S)
        if not pat.search(src):
            raise SystemExit("home_icons.h 里找不到 %s" % name)
        src = pat.sub(body.rstrip("\n"), src)
    with open(HOME_ICONS, "w", encoding="utf-8", newline="\n") as f:
        f.write(src)
    print("已改写 %s" % HOME_ICONS)


if __name__ == "__main__":
    arg = sys.argv[1] if len(sys.argv) > 1 else ""
    if arg == "preview":
        for name, fn in ICONS:
            print("=== %s ===" % name)
            preview(fn())
            print()
    elif arg == "patch":
        patch_home_icons()
    else:
        for name, fn in ICONS:
            print(emit(name, fn()))