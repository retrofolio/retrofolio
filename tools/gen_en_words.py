# -*- coding: utf-8 -*-
"""
离线生成英文常用词补全表 en_words.h（固件 rodata，运行期不依赖本脚本）。

- 解析现有 main/en_words.h 的词与常用度档（tier 0=核心高频，1=常用），原样保留；
- 合并 NEW_WORDS 新增缺口词（重复词以现有档位为准）；
- 按字典序升序输出 en_words[] 与平行 en_tier[]，两数组严格对齐。

用法（系统 python 3.13，仅标准库）：
  python gen_en_words.py            # dry-run，打印统计与抽样
  python gen_en_words.py --write    # 落盘 main/en_words.h
"""
import re, os, sys, io, argparse, gzip

sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding="utf-8")

ROOT = r"F:\esp32\typewriter-s3\main"
EN_H = os.path.join(ROOT, "en_words.h")
# 全量验收基准（板上 T0 + SD T1 全量）；第三方 T1 增补先进全量基准，再由
# gen_dict_sd.py 拆板上 T0 层与 SD 扩容层，避免直接写板上 rodata 冲水位。
FULL_H = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))),
                      "backup", "dual", "headers-full", "en_words.h.full")

# wordfreq 英文词频数据目录（与 gen_words.WF_DEFAULT 同源；缺失则回退不收第三方）。
WF_DIR = os.path.expandvars(r"%LOCALAPPDATA%\Doubao\User Data\Default\.doubao\agent_mode\workspace\.sessions\38453799406352898\agents\m_0cwekUd9Z3c\tmp\wf")


def load_en_wb():
    """返回 {英文词: cB 桶索引}；找不到数据返回 None。"""
    if os.path.exists(WF_DIR):
        sys.path.insert(0, WF_DIR)
    if not os.path.exists(WF_DIR):
        return None
    import msgpack
    for name in ("large_en.msgpack.gz", "small_en.msgpack.gz"):
        p = os.path.join(WF_DIR, "wordfreq", "data", name)
        if os.path.exists(p):
            with gzip.open(p, "rb") as f:
                data = msgpack.load(f, raw=False)
            wb = {}
            for i, b in enumerate(data[1:]):
                for w in b:
                    wb[w] = i
            return wb
    return None

# tier 0：核心功能词（代词/介词/连词/情态助动/最常用副词）与最常用动词。
T0 = [
    # 代词 / 限定
    "anybody", "everybody", "everyone", "everything", "nobody", "somebody",
    "someone", "something", "neither", "either", "none", "whom", "whose",
    "yours", "yourself", "ourselves",
    # 介词
    "across", "behind", "beside", "beyond", "despite", "except", "onto",
    "opposite", "past", "since", "throughout", "toward", "towards",
    "underneath", "within",
    # 连词
    "although", "though", "unless", "whether",
    # 情态 / 助动
    "shall", "may", "need",
    # 常用副词
    "away", "besides", "certainly", "easily", "especially", "everywhere",
    "finally", "forever", "hardly", "hence", "highly", "instead", "lately",
    "mostly", "nearly", "perhaps", "pretty", "rather", "shortly", "somehow",
    "straight", "suddenly", "therefore", "tonight", "twice",
    # 最常用动词
    "borrow", "burn", "check", "clean", "close", "collect", "compare",
    "complete", "cost", "cry", "dance", "deal", "deliver", "depend", "die",
    "divide", "dream", "dry", "earn", "encourage", "enter", "escape",
    "feed", "fix", "force", "forgive", "form", "gather", "handle", "hear",
    "help", "hit", "hunt", "hurry", "join", "kick", "kill", "laugh", "lend",
    "light", "listen", "lose", "marry", "match", "matter", "mind", "obtain",
    "occur", "order", "pay", "perform", "please", "pour", "prepare",
    "present", "press", "pretend", "prevent", "promise", "realize", "repeat",
    "report", "request", "require", "rest", "result", "ring", "risk",
    "shake", "share", "shine", "shoot", "shop", "shut", "sing", "smoke",
    "solve", "sort", "sound", "store", "surprise", "survive", "swim",
    "switch", "thank", "treat", "turn", "warn", "wash", "wear", "win",
    "wonder", "worry",
]

# tier 1：常用名词 / 形容词（生活与写作高频缺口）。
T1 = [
    "address", "apple", "article", "artist", "baby", "bank", "beach", "bear",
    "bedroom", "bell", "bicycle", "bill", "bird", "blood", "board", "boat",
    "bottle", "bottom", "box", "brain", "branch", "bridge", "brush", "butter",
    "button", "cable", "cake", "camera", "camp", "candle", "candy", "capital",
    "card", "carpet", "case", "castle", "cattle", "ceiling", "cent", "chain",
    "chamber", "chapter", "character", "charge", "chart", "cheese", "chest",
    "chicken", "chief", "circle", "citizen", "clerk", "climate", "clinic",
    "clock", "cloth", "cloud", "club", "coach", "coal", "coast", "coat",
    "coin", "collar", "college", "color", "comfort", "comment", "company",
    "computer", "concern", "condition", "conference", "connection", "control",
    "copper", "copy", "corner", "cotton", "cough", "couple", "courage",
    "course", "court", "cousin", "cow", "crack", "cream", "credit", "crime",
    "crisis", "crop", "crowd", "crown", "cup", "curtain", "curve", "custom",
    "customer", "danger", "dawn", "debt", "decade", "decision", "deer",
    "degree", "delay", "demand", "department", "deposit", "desert", "desk",
    "detail", "dialogue", "diamond", "diary", "diet", "difference",
    "difficulty", "dinner", "direction", "dirt", "disaster", "dish",
    "distance", "district", "doctor", "document", "dollar", "dot", "doubt",
    "draft", "drawer", "dress", "drum", "duck", "dust", "duty", "eagle",
    "ear", "earth", "edge", "education", "egg", "employee", "employer",
    "engine", "engineer", "entrance", "envelope", "environment", "error",
    "event", "exam", "example", "exchange", "excitement", "excuse",
    "exercise", "expense", "experience", "experiment", "expert",
    "expression", "extension", "fact", "factor", "factory", "failure", "fan",
    "farm", "farmer", "fashion", "fat", "fault", "favorite", "fear",
    "feather", "feature", "fee", "fence", "fever", "field", "finger", "fire",
    "fish", "fist", "flag", "flame", "flash", "flight", "float", "flood",
    "floor", "folk", "foot", "football", "forest", "fork", "fortune",
    "fountain", "frame", "freedom", "frog", "front", "frost", "fuel", "fur",
    "furniture", "future", "garage", "garlic", "gas", "gate", "gender",
    "gift", "glass", "globe", "goal", "goat", "gold", "goose", "government",
    "grade", "grain", "grammar", "grass", "gray", "grief", "guard", "guest",
    "guilt", "guitar", "gulf", "gun", "habit", "hair", "hall", "hammer",
    "harbor", "harm", "hat", "headache", "headline", "heat", "heaven",
    "heel", "height", "herb", "highway", "hill", "hip", "history", "hobby",
    "hole", "holiday", "honey", "hook", "horizon", "horn", "horse",
    "hospital", "host", "hotel", "hour", "housing", "humor", "hundred",
    "husband", "ice", "ideal", "illness", "image", "import", "income",
    "industry", "injury", "ink", "insect", "insight", "instruction",
    "instrument", "insurance", "intelligence", "interest", "interior",
    "interview", "introduction", "iron", "island", "issue", "item", "jacket",
    "jazz", "jewel", "joint", "journal", "journey", "joy", "judge", "juice",
    "junior", "jury", "justice", "kettle", "key", "keyboard", "kid",
    "kidney", "kind", "kingdom", "kitchen", "knee", "knife", "knot", "label",
    "labor", "lack", "lady", "lake", "lamp", "land", "language", "lap",
    "laser", "laughter", "laundry", "law", "lawn", "lawyer", "layer",
    "leader", "league", "leak", "leather", "leg", "lemon", "lunch", "lung",
    "machine", "magic", "magnet", "mailbox", "manager", "manner", "map",
    "marble", "march", "margin", "mark", "market", "marriage", "mask", "mass",
    "master", "material", "math", "maximum", "mayor", "meal", "meaning",
    "meat", "medal", "media", "medicine", "medium", "meeting", "member",
    "memory", "menu", "merchant", "mercy", "merit", "mess", "metal", "meter",
    "middle", "midnight", "mineral", "minister", "minority", "minute",
    "mirror", "mission", "mistake", "mixture", "mobile", "model", "mom",
    "monkey", "moon", "motion", "motor", "mountain", "mouse", "mouth",
    "movement", "movie", "mud", "muscle", "museum", "mushroom", "music",
    "nail", "nation", "nature", "navy", "neck", "needle", "neighbor",
    "nephew", "nerve", "nest", "net", "network", "news", "newspaper",
    "noise", "noodle", "noon", "north", "nose", "note", "notebook", "novel",
    "nuclear", "nurse", "nut", "object", "ocean", "officer", "oil", "onion",
    "online", "operation", "opinion", "orange", "organ", "origin", "oven",
    "owner", "oxygen",
]

NEW_WORDS = {w: 0 for w in T0}
NEW_WORDS.update({w: 1 for w in T1})

EN_THIRD_RE = re.compile(r"^[a-z][a-z\-]*$")
VOWELS = set("aeiou")
# 派生/屈折后缀（仅供 eval 评估脚本 _stem 参考；生成期不再做后缀剥离——
# 英文 -er/-ing/-ed/-s 边界模糊，剥离会误伤 worker/order/meeting/morning 等
# 常用名词与原形，代价大于变形重复。生成期只做基础合规过滤。）
DERIV_SUF = ("ation", "tions", "ment", "ness", "ity", "able", "ible", "ous",
              "ive", "ally", "ably")
INFL_SUF = ("edly", "ing", "ed", "es", "er", "est", "ly", "s")

# 整词硬剔除（精确匹配，不做子串）：粗口/冒犯、武器暴力、毒品自伤。
# death/dead/dying 等中性常用词不在此列。
BAD_STRIP = {
    "fuck", "shit", "ass", "bitch", "bastard", "cunt", "asshole",
    "nigga", "nigger", "slut", "whore", "porn",
    "gun", "knife", "bomb", "weapon", "rifle", "pistol",
    "rape", "murder", "torture",
    "heroin", "cocaine", "drug", "suicide",
}

# 粗口词根安全子串（这些词根不构成任何中性常用词，做子串匹配剔派生词形）。
BAD_SUBSTR = {"fuck", "shit", "bitch", "bastard", "whore", "slut", "porn", "piss", "cock", "tits", "sexy"}

# 专名/人名/地名/机构缩写硬剔除（精确匹配）。长尾专名随 cB 沉底，
# 导出清单后按尾部抽样继续补；不在此列的常见名词不因后缀被误剔。
BAD_NAME = {
    # 机构 / 品牌 / 赛事 / 网络与度量缩写
    "abc", "espn", "fbi", "fda", "gop", "ibm", "irs", "isis", "lgbt", "nasa",
    "nba", "ncaa", "nsa", "sony", "usd", "url", "usb", "wifi", "xbox", "ufc",
    "wwe", "asap", "aka", "diy", "dna", "hiv", "http", "idk", "inc", "lol",
    "omg", "spam", "espn", "nfl", "mlb", "nhl", "cdc", "cia", "kfc",
    # 国名 / 地名 / 城市
    "ussr", "massachusetts", "belgian", "archbishop", "chicago", "boston",
    "london", "paris", "berlin", "tokyo", "moscow", "washington",
    "america", "americas", "europe", "africa", "asia", "canada", "australia",
    "england", "scotland", "ireland", "france", "spain", "italy", "germany",
    "china", "japan", "korea", "india", "mexico", "brazil", "russia",
    "finland", "poland", "holland", "thailand", "switzerland", "zealand",
    "maryland", "oxford", "stanford", "princeton", "birmingham", "brighton",
    "burton", "cleveland", "clinton", "crawford", "hamilton", "hampshire",
    "houston", "louisville", "manchester", "milton", "nashville", "newton",
    "oakland", "portland", "queensland", "rochester", "sheffield",
    "southampton", "winston", "yorkshire", "aberdeen", "abbey", "york",
    "english", "british", "american", "united", "states", "arab", "gaza",
    "hong", "kong", "hongkong", "taiwan", "iran", "iraq", "syria", "israel",
    "turkey", "egypt", "nigeria", "kenya", "germany", "sweden", "norway",
    "denmark", "netherlands", "belgium", "portugal", "greece", "turkey",
    # 高频人名（常见男/女名一批；长尾人名随 cB 沉底，本轮不求清干净）
    "adam", "alan", "amy", "ana", "andy", "ann", "anna", "anthony", "beth",
    "bets", "bob", "brad", "bro", "carl", "chad", "chan", "chen", "chris",
    "dan", "david", "den", "drew", "fred", "gene", "gary", "glen", "greg",
    "han", "hans", "hart", "hugh", "jay", "jeff", "jill", "jim", "jin",
    "jon", "josh", "karl", "kay", "ken", "kent", "khan", "kim", "kirk",
    "kurt", "kyle", "lily", "lin", "liz", "lucy", "lynn", "marc", "matt",
    "maya", "mel", "mick", "nash", "nick", "norm", "pat", "pete", "phil",
    "rick", "rob", "ron", "ross", "roy", "ruth", "ryan", "sam", "sara",
    "seth", "shah", "shaw", "stan", "ted", "tim", "todd", "vic", "von",
    "walt", "wang", "yang", "apollo", "calvin", "christina", "dana", "eden",
    "fraser", "sandra", "trent", "james", "john", "robert", "michael",
    "william", "richard", "joseph", "thomas", "charles", "mary", "patricia",
    "jennifer", "linda", "elizabeth", "barbara", "susan", "jessica", "sarah",
    "karen", "nancy", "lisa", "betty", "margaret", "dorothy", "ashley",
    "kimberly", "emily", "megan", "amanda", "stephanie", "melissa", "boyd",
    "bush", "cox", "cruz", "fred", "gary", "god", "lord", "jesus",
    # 漏网人名
    "abraham", "graham", "wellington", "lyon", "troy", "rex", "penn", "lang",
    "mac", "sim", "sri", "penn",
    # 脏/冒犯/成人（整词；词根子串已在 BAD_SUBSTR）
    "anal", "crap", "cum", "suck", "jerk", "pee", "jew", "jews",
    # 月份三字母缩写
    "jan", "feb", "mar", "apr", "jun", "jul", "aug", "sep", "oct", "nov",
    "dec", "sept",
    # 网络语气词 / 缩写式碎片（ contractions 不进补全表）
    "dont", "isnt", "lets", "hes", "wont", "cant", "cuz", "tho", "thru",
    "til", "huh", "nah", "ugh", "yep", "yup", "blah", "ahh", "haha", "hehe",
}

# 合规词长范围（书面长词如 international/responsibility 需放宽到 16）。
MIN_LEN, MAX_LEN = 3, 16


def _stem(w):
    """粗略去后缀返回词根；无后缀返回原词。"""
    for suf in DERIV_SUF:
        if w.endswith(suf) and len(w) - len(suf) >= 3:
            return w[: -len(suf)]
    for suf in INFL_SUF:
        if w.endswith(suf) and len(w) - len(suf) >= 3:
            return w[: -len(suf)]
    return w


def _junk(w):
    """无意义字母组合：短词全辅音、三字母重复。"""
    if len(w) <= 3 and not (set(w) & VOWELS):
        return True
    if len(w) == 3 and len(set(w)) == 1:
        return True
    return False


def _clean_en(w, wb, cb_max):
    """基础合规过滤：正则/长度/乱码/黑名单/词频门槛。返回 cB 或 None。
    不做后缀剥离：派生名词(-tion/-ment/-ity)与 -er 名词、名词复数一律保留。"""
    if not EN_THIRD_RE.match(w) or not (MIN_LEN <= len(w) <= MAX_LEN):
        return None
    if _junk(w) or w in BAD_STRIP or w in BAD_NAME:
        return None
    if any(b in w for b in BAD_SUBSTR):
        return None
    cb = wb.get(w, 9999) if wb else 9999
    if cb > cb_max:
        return None
    return cb


def load_thirdparty_en(path, wb, cb_max):
    """读第三方英文中间文本 -> {lower 词: cB}。
    剔除：原词大写(人名/专名/缩写)、撇缩写、乱码、黑名单、词频冷词；
    保留派生名词与常见屈折词形，长度 3..16、常用度 cB≤cb_max。"""
    words = {}
    if not path or not os.path.exists(path):
        return words
    with open(path, encoding="utf-8") as f:
        for line in f:
            p = line.rstrip("\n").rstrip("\r").split("\t")
            if len(p) < 1 or not p[0].strip():
                continue
            raw = p[0].strip()
            if raw != raw.lower():  # 原词含大写：专名/人名/缩写，不取
                continue
            w = raw.lower()
            cb = _clean_en(w, wb, cb_max)
            if cb is not None:
                words[w] = cb
    return words


def load_wb_pool(wb, cb_max):
    """直接从 wordfreq 高频池取合规英文词 -> {word: cB}。
    主候选池：覆盖 rime 源缺失的书面常用词（efficiency/quality/technology…）。"""
    words = {}
    if not wb:
        return words
    for w, cb in wb.items():
        if cb > cb_max:
            continue
        c = _clean_en(w, wb, cb_max)
        if c is not None:
            words[w] = c
    return words


def parse_existing(path):
    src = open(path, encoding="utf-8").read()
    mw = re.search(r"en_words\[[^\]]*\]\s*=\s*\{(.*?)\};", src, re.S)
    mt = re.search(r"en_tier\[[^\]]*\]\s*=\s*\{(.*?)\};", src, re.S)
    words = re.findall(r'"([^"]+)"', mw.group(1))
    tiers = [int(x) for x in re.findall(r"\d+", mt.group(1))]
    assert len(words) == len(tiers), f"words {len(words)} != tiers {len(tiers)}"
    return dict(zip(words, tiers))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--write", action="store_true")
    ap.add_argument("--thirdparty", default=os.path.join(os.path.dirname(__file__),
                    "thirdparty", "parsed", "en_rimeice.txt"))
    ap.add_argument("--cb-max", type=int, default=520, help="第三方英文词频 cB 上限")
    ap.add_argument("--tp-max", type=int, default=20000, help="英文增补名额上限（实际受池规模限制）")
    ap.add_argument("--base", choices=("full", "main"), default="full",
                    help="existing 基准/落盘目标：full=全量验收基准(默认)，main=板上精简层")
    args = ap.parse_args()
    base_h = FULL_H if args.base == "full" else EN_H

    existing = parse_existing(base_h)
    merged = dict(existing)
    added = 0
    for w, t in NEW_WORDS.items():
        if w not in merged:
            merged[w] = t
            added += 1

    # 英文候选池（#325c）：wordfreq 高频词为主池，覆盖 rime 源缺失的书面常用词；
    # rime 源补充 wb 未覆盖的口语词。已剔大写专名/撇缩写/乱码/黑名单/冷词，
    # 保留派生名词与常见词形；按 cB 升序取前 tp-max 补 tier1，不冲现有与 NEW_WORDS。
    wb = load_en_wb()
    pool = load_wb_pool(wb, args.cb_max)
    for w, cb in load_thirdparty_en(args.thirdparty, wb, args.cb_max).items():
        pool.setdefault(w, cb)
    pool_sorted = sorted(pool.items(), key=lambda kv: kv[1])
    tp_added = 0
    for w, _cb in pool_sorted:
        if tp_added >= args.tp_max:
            break
        if w not in merged:
            merged[w] = 1
            tp_added += 1
    print(f"en pool loaded={len(pool)} added={tp_added} "
          f"(cb_max={args.cb_max}, tp_max={args.tp_max})")

    words = sorted(merged.keys())
    tiers = [merged[w] for w in words]

    t0 = sum(1 for t in tiers if t == 0)
    print(f"existing={len(existing)} added={added} total={len(words)} tier0={t0} tier1={len(words)-t0}")

    if not args.write:
        print("sample head:", words[:12])
        print("(dry-run, no file written)")
        return

    out = []
    out.append("#pragma once")
    out.append("#include <stdint.h>")
    out.append("")
    out.append("/* 常用英文词，小写、字典序升序供前缀二分；en_tier 平行存常用度档，0=核心高频，1=常用。")
    out.append("   由 tools/gen_en_words.py 生成，请勿手改两数组对齐。 */")
    out.append(f"#define EN_WORD_COUNT {len(words)}")
    out.append("")
    out.append("static const char *const en_words[EN_WORD_COUNT] = {")
    for i in range(0, len(words), 8):
        out.append("    " + ", ".join(f'"{w}"' for w in words[i:i+8]) + ",")
    out.append("};")
    out.append("")
    out.append("static const uint8_t en_tier[EN_WORD_COUNT] = {")
    for i in range(0, len(tiers), 12):
        out.append("    " + ", ".join(str(t) for t in tiers[i:i+12]) + ",")
    out.append("};")
    out.append("")

    with open(base_h, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(out))
    print(f"written {base_h}: words={len(words)}")


if __name__ == "__main__":
    main()
