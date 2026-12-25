# -*- coding: utf-8 -*-
"""词库统一打分（D590）。

口径（按 tools/thirdparty/README.md 第三节：rime 权重只作辅助信号，不当排序主依据）：

    score = wordfreq_zipf(word, 'zh')          # 多语料综合频率，0..8
          + 1.2  若 SUBTLEX-CH 收录             # 字幕语料 = 口语证据，这是关键一项
          + 0.3  若 jieba 词典收录              # 新闻语料佐证
          + 2.0  若在 USER_WHITELIST 里         # 人工白名单（实测发现被压制的词）

wordfreq 返回 0（未登录）时用 SUBTLEX / jieba 折算一个 0.5..3.0 的低分，
纯 rime 独有词给 0.3 垫底 —— 保证"有词频证据"的词稳定压过"只在上游词表里"的词。

为什么必须加 SUBTLEX：wordfreq 是书面语料为主，打 geda 时"各大"4.04 压住"疙瘩"3.33，
打 niandao 时"念到"3.53 压住"念叨"3.00。而字幕语料里"疙瘩/念叨"都有、"各大/念到"都没有
（各是"各"+"大"的组合、念到是"念"+"到"的组合，不是词）。加 1.2 的消息后
疙瘩 4.53 > 各大 4.04、念叨 4.20 > 念到 3.53，方向就正了。
"""
import functools
import math
import os
import sys

TOOLS = os.path.dirname(os.path.abspath(__file__))
SUBTLEX_PATH = os.path.join(TOOLS, "thirdparty", "subtlex", "SUBTLEX-CH-WF")
JIEBA_PATH = os.path.join(TOOLS, ".deps", "jieba", "dict.txt")

SUBTLEX_BONUS = 1.2
JIEBA_BONUS = 0.3
# 白名单只做"扶一把"：SUBtLEX+wordfreq 已经把疙瘩 4.83 / 各大 4.04 拉开，
# 加成取 2.0 会把"琢磨"顶到"今天"之上（7.17 > 7.15），没必要且失真。
WHITELIST_BONUS = 0.8
# 词频天然低估的口语/方言词（zipf < 2）单独给足，否则打 geying 时"膈应"(1.41)
# 会被"隔音"(3.5+) 挤出候选前八。
WHITELIST_LOW_BONUS = 3.6

# 由高频词根拼成的多字词加分（D590 第二轮）。
# 纯按词频排序时，"很好玩"3.35 / "很好奇"3.44 / "你好吗"3.68 会被 4.03 的门槛截断，
# 打 henha 就只剩"很好"+"分号/封号"这类垃圾候选；但要靠扩词覆盖它们，词库得撑到 20 万条
# （bundle 超 4MB 上限）。规律其实很清楚："很好"+"好玩"两个词根本身都常用，说明它是真词；
# "里巷之谈"的"里巷/巷之/之谈"全罕见，不是词。所以按"全部相邻二字子串都高频"判真词。
COMBO_BONUS = 1.0
COMBO_MIN_ZIPF = 3.0

# 实测被同音组合词/书面高频词压住、但用户明确要的词（可继续追加）
USER_WHITELIST = {
    "疙瘩", "念叨", "别扭", "唠叨", "馄饨", "夹克", "磨蹭", "嘟囔", "膈应",
    "折腾", "忽悠", "琢磨", "惦记", "凑合", "合计", "哩嗦", "邋遢", "搭讪",
    "害臊", "唠嗑", "溜达", "嘚瑟", "抠门", "捯饬", "埋汰", "稀罕", "待见",
}

_subtlex = None
_jieba = None
_zipf_fn = None


def load_subtlex():
    global _subtlex
    if _subtlex is not None:
        return _subtlex
    d = {}
    if os.path.exists(SUBTLEX_PATH):
        with open(SUBTLEX_PATH, encoding="gb18030") as f:
            for ln in f:
                p = ln.rstrip("\r\n").split("\t")
                if len(p) < 4 or p[0] == "Word" or p[0].startswith('"'):
                    continue
                try:
                    d[p[0]] = (int(p[1]), float(p[2]))
                except ValueError:
                    pass
    _subtlex = d
    return d


def load_jieba():
    global _jieba
    if _jieba is not None:
        return _jieba
    d = {}
    if os.path.exists(JIEBA_PATH):
        with open(JIEBA_PATH, encoding="utf-8", errors="replace") as f:
            for ln in f:
                p = ln.split()
                if len(p) >= 2 and p[1].isdigit():
                    d[p[0]] = int(p[1])
    _jieba = d
    return d


@functools.lru_cache(maxsize=None)
def _zipf(word):
    global _zipf_fn
    if _zipf_fn is None:
        try:
            from wordfreq import zipf_frequency
            _zipf_fn = zipf_frequency
        except Exception:
            _zipf_fn = lambda w, l: 0.0
    try:
        return float(_zipf_fn(word, "zh"))
    except Exception:
        return 0.0


def combo_bonus(word):
    """3 字及以上的词：全部相邻二字子串都足够常用，判定为"高频词根拼出的真词"。"""
    if len(word) < 3:
        return 0.0
    for i in range(len(word) - 1):
        if _zipf(word[i:i + 2]) < COMBO_MIN_ZIPF:
            return 0.0
    return COMBO_BONUS


def base_score(word):
    """不含"词根组合"加分的纯词频分。进库名额按它排，避免组合词挤占常用词的位置。"""
    sub = load_subtlex()
    jie = load_jieba()
    z_raw = _zipf(word)
    wl = word in USER_WHITELIST

    if z_raw <= 0.0:
        # 语料未登录：用 SUBTLEX / jieba 折算一个低位分，纯上游独有词垫底
        # 注意用 [0] 是"出现次数"，[1] 是"每百万频次"。早前误用 [1] 时，
        # 嘟囔(30 次/0.89 per-million)的 log10(0.89+0.1)≈0，折算值退化成 2.0。
        if word in sub:
            z = 2.0 + math.log10(sub[word][0] + 0.1)
        elif word in jie:
            z = 2.0 + math.log10(jie[word]) / 2.0
        else:
            return 0.3
        if wl:
            z += WHITELIST_BONUS
        return z

    s = z_raw
    if word in sub:
        s += SUBTLEX_BONUS
    if word in jie:
        s += JIEBA_BONUS
    if wl:
        # 词频体系天生低估的方言口语词（膈应 zipf 1.41、被"隔音"压出候选）要给足；
        # 已经在 3 分以上的白名单词（疙瘩 3.33、念叨 3.00）只轻推，别把常用度排序搞乱。
        s += WHITELIST_LOW_BONUS if z_raw < 2.0 else WHITELIST_BONUS
    return s


def score(word):
    """综合分（越大越常用）= 纯词频分 + 词根组合加分。"""
    b = base_score(word)
    if b <= 0.31:          # 纯上游独有词不给组合加分，保持垫底
        return b
    return b + combo_bonus(word)


def reason(word):
    """给单条打分做可读解释，便于人工核对。"""
    sub = load_subtlex()
    jie = load_jieba()
    z0 = _zipf(word)
    s = score(word)
    tags = []
    if word in sub:
        tags.append("字幕%d次" % sub[word][0])
    if word in jie:
        tags.append("jieba%d" % jie[word])
    if word in USER_WHITELIST:
        tags.append("白名单")
    return "zipf=%.2f score=%.2f %s" % (z0, s, " ".join(tags) if tags else "(仅rime)")


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8")
    print("SUBTLEX 词条", len(load_subtlex()), "/ jieba 词条", len(load_jieba()))
    for w in sys.argv[1:] or ["疙瘩", "各大", "念叨", "念到", "念道", "磨蹭", "嘟囔",
                              "膈应", "馄饨", "唠叨", "别扭", "惦记", "忽悠", "琢磨",
                              "你好", "今天", "很好", "很好玩"]:
        print("%-6s %s" % (w, reason(w)))