/**
 * @file todo_parse.c
 * @brief 待办一句话本地解析实现（D251）。详见 todo_parse.h。
 *
 * 设计原则：
 *   1) 只认「确定能算死」的说法（今天/明天/后天/周X/下周X/M月D号 + H点M分）；
 *   2) 一旦句子出现模糊时间词（月底、下下周、过两天、每周…）立刻放弃，
 *      交回 LLM 兜底——宁可慢一次，也不要把日期算错；
 *   3) 无时间词但有时间点：按「今天，过了就明天」处理；
 *   4) 有日期无钟点：默认 09:00；只有「上午/下午/晚上」时给 9/15/20 点。
 */
#include "todo_parse.h"
#include "app_todo.h"
#include "time_sync.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

/* ── UTF-8 小工具 ───────────────────────────────────────────────────────── */

static int u8_len(uint8_t b)
{
    if (b < 0x80) return 1;
    if ((b & 0xE0) == 0xC0) return 2;
    if ((b & 0xF0) == 0xE0) return 3;
    return 4;
}

/* 从 end 往回退 n 个 UTF-8 字符，返回起点（越界返回 -1）。 */
static int back_chars(const char *s, int end, int n)
{
    int p = end;
    while (n-- > 0) {
        if (p <= 0) return -1;
        p--;
        while (p > 0 && ((uint8_t)s[p] & 0xC0) == 0x80) p--;
    }
    return p;
}

/* 字符串 s 是否以 suf 结尾（s 长度 len 字节）。 */
/* ── 数字：ASCII 或 汉字（零~九十九）────────────────────────────────────── */

static int cn_digit_at(const char *s)
{
    static const struct { const char *w; int v; } d[] = {
        {"零", 0}, {"一", 1}, {"二", 2}, {"两", 2}, {"三", 3}, {"四", 4},
        {"五", 5}, {"六", 6}, {"七", 7}, {"八", 8}, {"九", 9},
    };
    if (!s[0]) return -1;
    for (int i = 0; i < (int)(sizeof(d) / sizeof(d[0])); i++)
        if (strncmp(s, d[i].w, 3) == 0) return d[i].v;
    return -1;
}

/* 解析一个数，返回数值；无法解析返回 -1。*used 为占用字节数。 */
static int parse_num(const char *s, int *used)
{
    *used = 0;
    if (s[0] >= '0' && s[0] <= '9') {
        int v = 0, n = 0;
        while (s[n] >= '0' && s[n] <= '9' && n < 3) { v = v * 10 + (s[n] - '0'); n++; }
        *used = n;
        return v;
    }
    if (strncmp(s, "十", 3) == 0) {              /* 十 / 十二 */
        int u = 3, v = 10;
        if (cn_digit_at(s + 3) > 0) { v = 10 + cn_digit_at(s + 3); u = 6; }
        *used = u;
        return v;
    }
    int d = cn_digit_at(s);
    if (d < 0) return -1;
    if (strncmp(s + 3, "十", 3) == 0) {          /* 二十 / 二十五 */
        int u = 6, v = d * 10;
        int e = cn_digit_at(s + 6);
        if (e > 0) { v += e; u = 9; }
        *used = u;
        return v;
    }
    *used = 3;
    return d;
}

/* 找出「紧贴在 end 前面」的那个数，返回数值与起点。
   必须从长到短试：反过来的话「20号」「12月」「15:30」都会被只读最后一位（0/2/5）。 */
static int num_before(const char *s, int end, int *start_out)
{
    for (int n = 3; n >= 1; n--) {
        int st = back_chars(s, end, n);
        if (st < 0) continue;
        int used = 0;
        int v = parse_num(s + st, &used);
        if (v >= 0 && st + used == end) { *start_out = st; return v; }
    }
    return -1;
}

/* ── 星期字 ─────────────────────────────────────────────────────────────── */

/* 返回 1~7（周一=1…周日=7），*adv 为占用字节；不是星期字返回 -1。 */
static int weekday_at(const char *s, int *adv)
{
    static const char *w[] = {"一", "二", "三", "四", "五", "六", "日", "天"};
    *adv = 0;
    for (int i = 0; i < 8; i++) {
        if (s[0] && strncmp(s, w[i], 3) == 0) { *adv = 3; return (i < 7) ? i + 1 : 7; }
    }
    return -1;
}

/* ── 时段词 → 钟点偏移 ──────────────────────────────────────────────────── */

#define PER_NONE  0
#define PER_AM    1
#define PER_NOON  2
#define PER_PM    3
#define PER_EVE   4

/* 2 字时段词优先，其次 1 字；返回时段类型，*blen 为命中字节数。 */
static int period_suffix(const char *s, int len, int *blen)
{
    static const struct { const char *w; int k; } tab[] = {
        {"凌晨", 1}, {"早上", 1}, {"早晨", 1}, {"上午", 1},
        {"中午", 2}, {"下午", 3}, {"傍晚", 3}, {"晚上", 4}, {"夜里", 4},
        {"晚", 4}, {"早", 1}, {"夜", 4}, {"午", 2},
    };
    for (int i = 0; i < (int)(sizeof(tab) / sizeof(tab[0])); i++) {
        int l = (int)strlen(tab[i].w);
        if (len >= l && memcmp(s + len - l, tab[i].w, l) == 0) { *blen = l; return tab[i].k; }
    }
    *blen = 0;
    return PER_NONE;
}

/* 时段词把 12 小时制换算成 24 小时制。 */
static int apply_period(int hour, int per)
{
    switch (per) {
    case PER_AM:   return hour;
    case PER_NOON: return (hour < 11) ? hour + 12 : hour;
    case PER_PM:   return (hour < 12) ? hour + 12 : hour;
    case PER_EVE:  return (hour == 12) ? 0 : ((hour < 12) ? hour + 12 : hour);
    default:       return hour;
    }
}

/* ── 模糊时间词（出现就放弃本地解析）─────────────────────────────────────── */

static bool has_fuzzy(const char *s)
{
    static const char *fz[] = {
        "月底", "月初", "年中", "年底", "明年", "后年", "下下",
        "过几天", "过两天", "过一会", "过会儿", "这周内", "本周内", "周末",
        "每", "待会", "一会儿", "回头", "尽快", "尽早", "改天", "哪天",
        "稍后", "晚些", "下周", "下星期", "下礼拜",
    };
    /* 「下周」单独出现（后面没跟星期字）才算模糊；带星期的在上面已解析。 */
    for (int i = 0; i < (int)(sizeof(fz) / sizeof(fz[0])); i++) {
        if (strstr(s, fz[i])) {
            if (strcmp(fz[i], "下周") == 0 || strcmp(fz[i], "下星期") == 0 ||
                strcmp(fz[i], "下礼拜") == 0)
                continue;
            return true;
        }
    }
    return false;
}

/* ── 主流程 ─────────────────────────────────────────────────────────────── */

bool todo_parse_local(const char *spoken,
                      int32_t *due_out,
                      char *when_out, int when_cap,
                      char *text_out, int text_cap)
{
    if (due_out) *due_out = 0;
    if (when_out && when_cap > 0) when_out[0] = '\0';
    if (!text_out || text_cap <= 0) return false;
    text_out[0] = '\0';
    if (!spoken || !spoken[0]) return false;

    struct tm now;
    memset(&now, 0, sizeof(now));
    if (!time_sync_local_tm(&now)) return false;          /* 没对时：交上层存原文 */

    /* 今天 0 点（本地时）。 */
    struct tm base = now;
    base.tm_hour = 0; base.tm_min = 0; base.tm_sec = 0; base.tm_isdst = -1;
    time_t today0 = mktime(&base);
    if (today0 <= 0) return false;
    int today_wd = (now.tm_wday == 0) ? 7 : now.tm_wday;

    int ds = -1, de = -1;          /* 日期词占的字节区间 */
    int have_date = 0;
    int day_off = 0;               /* 相对今天的天数 */
    int abs_y = 0, abs_m = 0, abs_d = 0;   /* 绝对日期（0 = 未用） */
    int per_hint = PER_NONE;

    const char *s = spoken;

    /* 先看整句：有「下下」「月底」「下个月」「过两天」这类本地算不准的说法，直接
       交 LLM。放在解析前面，「下下周三」才不会被当成「下周三」硬算成一天。 */
    if (has_fuzzy(s)) return false;

    /* ① 大后天 / 后天 / 明天 / 今天（含 今早/今晚/明早/明晚） */
    struct { const char *w; int off; int per; } rel[] = {
        {"大后天", 3, PER_NONE}, {"后天", 2, PER_NONE},
        {"明天", 1, PER_NONE},   {"明日", 1, PER_NONE},
        {"今早", 0, PER_AM},     {"明早", 1, PER_AM},
        {"今晚", 0, PER_EVE},    {"明晚", 1, PER_EVE},
        {"今天", 0, PER_NONE},   {"今日", 0, PER_NONE},
    };
    for (int i = 0; i < (int)(sizeof(rel) / sizeof(rel[0])) && !have_date; i++) {
        const char *p = strstr(s, rel[i].w);
        if (p) {
            ds = (int)(p - s);
            de = ds + (int)strlen(rel[i].w);
            day_off = rel[i].off;
            per_hint = rel[i].per;
            have_date = 1;
        }
    }

    /* ② 下周X / 这周X / 周X / 星期X（「下下周」已被 fuzzy 判掉） */
    if (!have_date) {
        static const struct { const char *w; int next; } wk[] = {
            {"下星期", 1}, {"下礼拜", 1}, {"下周", 1},
            {"这星期", 0}, {"这礼拜", 0}, {"这周", 0}, {"本周", 0},
            {"星期", 0}, {"礼拜", 0}, {"周", 0},
        };
        for (int i = 0; i < (int)(sizeof(wk) / sizeof(wk[0])) && !have_date; i++) {
            const char *p = strstr(s, wk[i].w);
            if (!p) continue;
            int adv = 0;
            int wd = weekday_at(p + strlen(wk[i].w), &adv);
            if (wd < 0) continue;
            /* 「下周X」：先到下一个周一，再数到目标星期。 */
            int off = wk[i].next ? ((8 - today_wd) % 7) + (wd - 1) : (wd - today_wd);
            if (off < 0) off += 7;
            ds = (int)(p - s);
            de = ds + (int)strlen(wk[i].w) + adv;
            day_off = off;
            have_date = 1;
        }
    }

    /* ③ 下个月D号 / 下月D号 / M月D号 / D号 */
    if (!have_date) {
        /* 「下个月5号」：先认月份词，再认后面的日。 */
        const char *nm = strstr(s, "下个月");
        int nmlen = 9;
        if (!nm) { nm = strstr(s, "下月"); nmlen = 6; }
        if (nm) {
            const char *q = nm + nmlen;
            int used2 = 0;
            const char *dp2 = q;
            while (*dp2 == ' ') dp2++;
            int day = parse_num(dp2, &used2);
            if (day >= 1 && day <= 31 && used2 > 0) {
                ds = (int)(nm - s);
                de = (int)(dp2 - s) + used2;
                if (strncmp(s + de, "号", 3) == 0 || strncmp(s + de, "日", 3) == 0) de += 3;
                abs_y = 0;                     /* 0 = 按年归一，mktime 自动进位 */
                abs_m = now.tm_mon + 2;        /* 1-based 的"下个月" */
                abs_d = day;
                have_date = 1;
            }
        }
    }
    if (!have_date) {
        const char *mp = strstr(s, "月");
        if (mp) {
            int ns = -1;
            int mo = num_before(s, (int)(mp - s), &ns);
            if (mo >= 1 && mo <= 12 && ns >= 0) {
                const char *q = mp + strlen("月");
                int used2 = 0;
                int day = parse_num(q, &used2);
                if (day >= 1 && day <= 31 && used2 > 0) {
                    ds = ns;
                    de = (int)(q - s) + used2;
                    /* 后面可能跟「号」或「日」 */
                    if (strncmp(s + de, "号", 3) == 0 || strncmp(s + de, "日", 3) == 0) de += 3;
                    abs_y = now.tm_year + 1900;
                    abs_m = mo;
                    abs_d = day;
                    have_date = 1;
                }
            }
        }
        if (!have_date) {
            const char *hp = strstr(s, "号");
            if (!hp) hp = strstr(s, "日");
            if (hp && (int)(hp - s) > 0) {
                int ns = -1;
                int day = num_before(s, (int)(hp - s), &ns);
                if (day >= 1 && day <= 31 && ns >= 0) {
                    ds = ns;
                    de = (int)(hp - s) + 3;
                    abs_y = 0;                 /* 0 = 本月，过了就滚下月 */
                    abs_m = now.tm_mon + 1;
                    abs_d = day;
                    have_date = 1;
                }
            }
        }
    }

    /* ④ 钟点：H:MM / H点[M分|半|一刻|三刻] */
    int ts = -1, te = -1;
    int have_time = 0;
    int hour = 0, minute = 0;
    int per_from_clock = PER_NONE;
    int ps = -1, pe = -1;            /* 远离钟点的时段词（要从事由里扣掉） */

    for (int i = 0; s[i] && !have_time; i++) {
        if (s[i] == ':') {
            int st = -1;
            int h = num_before(s, i, &st);
            if (h >= 0 && h <= 23 && s[i + 1] >= '0' && s[i + 1] <= '9') {
                int m = (s[i + 1] - '0');
                int n = 2;
                if (s[i + 2] >= '0' && s[i + 2] <= '9') { m = m * 10 + (s[i + 2] - '0'); n = 3; }
                if (m <= 59) { ts = st; te = i + n; hour = h; minute = m; have_time = 1; }
            }
        }
    }
    if (!have_time) {
        const char *dp = strstr(s, "点");
        if (dp) {
            int dpi = (int)(dp - s);
            int ns = -1;
            int h = num_before(s, dpi, &ns);
            if (h >= 0) {
                /* D275：口误兜底——「33 点」按个位理解成 3 点，24 点算 0 点。 */
                if (h > 24) h %= 10;
                if (h == 24) h = 0;
                hour = h;
                minute = 0;
                int after = dpi + 3;
                if (strncmp(s + after, "钟", 3) == 0) after += 3;
                if (strncmp(s + after, "整", 3) == 0) after += 3;   /* 十点整 */
                if (strncmp(s + after, "半", 3) == 0) { minute = 30; after += 3; }
                else if (strncmp(s + after, "一刻", 6) == 0) { minute = 15; after += 6; }
                else if (strncmp(s + after, "三刻", 6) == 0) { minute = 45; after += 6; }
                else {
                    int used = 0;
                    int m = parse_num(s + after, &used);
                    if (m >= 0 && m < 60 && used > 0) {
                        if (strncmp(s + after + used, "分", 3) == 0) {
                            minute = m;
                            after += used + 3;
                        } else if (strncmp(s + after + used, "刻", 3) != 0) {
                            /* 「四点二十」「4点20」口语里就是分钟，不必带「分」字。 */
                            minute = m;
                            after += used;
                        }
                    }
                }
                ts = ns;
                te = after;
                have_time = 1;
            }
        }
    }
    /* 时段词：贴在钟点数字前面（下午三点 / 今晚八点→今晚已被吃进日期，但「晚」还在
       时间词前一个字里），或整句只给时段不给钟点（明天上午开会）。 */
    if (have_time) {
        int win_st = back_chars(s, ts, 3);
        if (win_st < 0) win_st = 0;
        if (ts > win_st) {
            int blen = 0;
            int per = period_suffix(s + win_st, ts - win_st, &blen);
            if (per != PER_NONE && blen > 0) {
                per_from_clock = per;
                ts -= blen;
            }
        }
    }
    /* D270：时段词离钟点较远时也要生效。「提醒我下午去吃饭，明天3点钟」里那个
       「下午」管的就是后面的 3 点，不认它就会把 3 点当成凌晨 03:00。
       规则：紧贴钟点的时段词优先（上面已处理）；这里只在它没被认出来时，
       往前找「钟点之前、位置最靠后」的那个时段词，套用后把它从事由里扣掉。 */
    if (have_time && per_from_clock == PER_NONE) {
        static const struct { const char *w; int per; } pw[] = {
            {"凌晨", PER_AM}, {"早上", PER_AM}, {"早晨", PER_AM}, {"上午", PER_AM},
            {"中午", PER_NOON}, {"下午", PER_PM}, {"傍晚", PER_PM},
            {"晚上", PER_EVE}, {"夜里", PER_EVE}, {"晚间", PER_EVE},
        };
        int best = -1, best_len = 0, best_per = PER_NONE;
        for (int i = 0; i < (int)(sizeof(pw) / sizeof(pw[0])); i++) {
            const char *p = s;
            while ((p = strstr(p, pw[i].w)) != NULL) {
                int pos = (int)(p - s);
                int len = (int)strlen(pw[i].w);
                if (pos >= ts) break;                 /* 只看钟点之前的 */
                if (pos > best) { best = pos; best_len = len; best_per = pw[i].per; }
                p += len;
            }
        }
        if (best >= 0) {
            ps = best;
            pe = best + best_len;
            per_from_clock = best_per;
        }
    }
    if (!have_time) {
        static const struct { const char *w; int per; int def; } pt[] = {
            {"凌晨", PER_AM, 5}, {"早上", PER_AM, 8}, {"早晨", PER_AM, 8},
            {"上午", PER_AM, 9}, {"中午", PER_NOON, 12}, {"下午", PER_PM, 15},
            {"傍晚", PER_PM, 18}, {"晚上", PER_EVE, 20},
        };
        for (int i = 0; i < (int)(sizeof(pt) / sizeof(pt[0])) && !have_time; i++) {
            const char *p = strstr(s, pt[i].w);
            if (!p) continue;
            ts = (int)(p - s);
            te = ts + (int)strlen(pt[i].w);
            hour = pt[i].def;
            minute = 0;
            per_from_clock = PER_NONE;      /* 已是 24 小时制 */
            have_time = 1;
        }
    }

    /* ⑤ 模糊表达：交回 LLM（先剔除已识别的片段再判，避免「下周」被自己误伤） */
    {
        char rest[192];
        int o = 0;
        for (int i = 0; s[i] && o < (int)sizeof(rest) - 1; i++) {
            if (ds >= 0 && i >= ds && i < de) continue;
            if (ts >= 0 && i >= ts && i < te) continue;
            rest[o++] = s[i];
        }
        rest[o] = '\0';
        if (has_fuzzy(rest)) return false;
    }

    /* ⑥ 算 due：先定「哪一天 0 点」，再叠加钟点 */
    int32_t due = 0;
    if (have_date || have_time) {
        time_t day0 = today0;
        if (have_date && abs_d > 0) {
            struct tm t;
            memset(&t, 0, sizeof(t));
            t.tm_isdst = -1;
            t.tm_year = abs_y ? (abs_y - 1900) : now.tm_year;
            t.tm_mon  = abs_m - 1;
            t.tm_mday = abs_d;
            day0 = mktime(&t);
            if (day0 <= 0) return false;
            /* 「12月20号」已经过了 → 明年；只给「20号」且本月已过 → 下个月。 */
            if (day0 < today0) {
                if (abs_y) t.tm_year += 1;
                else       t.tm_mon  += 1;
                day0 = mktime(&t);
                if (day0 <= 0) return false;
            }
        } else if (have_date) {
            struct tm t = base;
            t.tm_mday += day_off;
            t.tm_isdst = -1;
            day0 = mktime(&t);
            if (day0 <= 0) return false;
        }

        int hh = 9, mm = 0;
        if (have_time) {
            hh = apply_period(hour, per_from_clock);
            mm = minute;
        } else if (per_hint == PER_EVE) {
            hh = 20;
        }

        struct tm td;
        localtime_r(&day0, &td);
        td.tm_hour = hh;
        td.tm_min  = mm;
        td.tm_sec  = 0;
        td.tm_isdst = -1;
        time_t cand = mktime(&td);
        if (cand <= 0) return false;
        due = (int32_t)cand;
        /* 只说钟点没说日期且这个点今天已经过了 → 明天。 */
        if (!have_date) {
            uint32_t nows = time_sync_now();
            if (nows && (uint32_t)due <= nows) {
                td.tm_mday += 1;
                td.tm_isdst = -1;
                cand = mktime(&td);
                if (cand > 0) due = (int32_t)cand;
            }
        }
    }

    if (due > 0) todo_format_when(due, when_out, when_cap);

    /* ⑦ 拼事由：扣掉日期词/时间词，去口语前缀与标点 */
    char tmp[192];
    int o = 0;
    for (int i = 0; s[i] && o < (int)sizeof(tmp) - 1; i++) {
        if (ds >= 0 && i >= ds && i < de) continue;
        if (ts >= 0 && i >= ts && i < te) continue;
        if (ps >= 0 && i >= ps && i < pe) continue;   /* D270：远处的时段词 */
        tmp[o++] = s[i];
    }
    tmp[o] = '\0';

    static const char *filler[] = {
        "帮我记一下", "帮我记着", "帮我记", "帮我", "提醒我", "提醒", "记得", "麻烦", "请",
        "别忘了", "别忘记", "记一下", "一下", "我要", "我想", "我得", "要", "给",
    };
    bool stripped = true;
    while (stripped) {
        stripped = false;
        while (tmp[0] == ' ' || tmp[0] == '\t') memmove(tmp, tmp + 1, strlen(tmp));
        for (int i = 0; i < (int)(sizeof(filler) / sizeof(filler[0])); i++) {
            int l = (int)strlen(filler[i]);
            if (strncmp(tmp, filler[i], l) == 0) {
                memmove(tmp, tmp + l, strlen(tmp + l) + 1);
                stripped = true;
                break;
            }
        }
        if (!stripped && strncmp(tmp, "我", 3) == 0 && strlen(tmp) > 6) {
            memmove(tmp, tmp + 3, strlen(tmp + 3) + 1);
            stripped = true;
        }
    }
    /* 去掉中文标点与多余空格 */
    static const char *punct[] = {"，", "。", "！", "？", "、", "；", "：", ",", ".", "!", "?", ";", ":"};
    char clean[192];
    int k = 0;
    for (int i = 0; tmp[i] && k < (int)sizeof(clean) - 4; ) {
        bool hit = false;
        for (int p = 0; p < (int)(sizeof(punct) / sizeof(punct[0])); p++) {
            int l = (int)strlen(punct[p]);
            if (strncmp(tmp + i, punct[p], l) == 0) { i += l; hit = true; break; }
        }
        if (hit) continue;
        clean[k++] = tmp[i++];
    }
    clean[k] = '\0';
    /* 收尾去空格 */
    while (k > 0 && (clean[k - 1] == ' ' || clean[k - 1] == '\t')) clean[--k] = '\0';
    int st = 0;
    while (clean[st] == ' ' || clean[st] == '\t') st++;
    if (st) memmove(clean, clean + st, strlen(clean + st) + 1);

    const char *body = clean[0] ? clean : (spoken[0] ? spoken : "待办");
    int cap = text_cap - 1;
    int n = 0;
    while (body[n] && n < cap) {
        int l = u8_len((uint8_t)body[n]);
        if (n + l > cap) break;
        n += l;
    }
    memcpy(text_out, body, n);
    text_out[n] = '\0';

    if (due_out) *due_out = due;
    return true;
}