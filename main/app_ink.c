/**
 * @file app_ink.c
 * @brief 《墨铁王朝》规则实现：抽卡排序 / 数值缩放 / 死亡 / 传位 / 存档 / 图鉴。
 *
 * 与 PC 原型逐条对齐，改规则先改 墨铁王朝_双屏.html 再同步这里。
 */
#include "app_ink.h"
#include "ink_data.h"

#include <string.h>
#include <math.h>
#include "esp_log.h"
#include "nvs.h"
#include "rng.h"

static const char *TAG = "ink";

#define NVS_PROG  "ink"
#define NVS_CODEX "inkcx"

/* 末幕三档终局（与原型 endGame("sheng") 一致） */
static const char *const s_fin_t[3] = {
    "八幕终结 · 天光大亮",
    "八幕终结 · 独木难支",
    "八幕终结 · 长夜之后",
};
static const char *const s_fin_d[3] = {
    "四根柱子都没塌。你走完了整部《灰烬契约》，天亮的时候，城里有人在唱歌。",
    "你撑到了最后，可有一根柱子已经只剩皮。王朝还站着，但只站着一条腿。",
    "八幕走尽，天亮了。史官不知道该把这二十多年写成盛世，还是写成一场没散的雾。",
};

/* 图鉴：每王 1 字节年数（0=未登基 255=在位中），死因存另一段 */
static uint8_t s_cx_yr[INK_KING_COUNT];
static uint8_t s_cx_cause[INK_KING_COUNT];
static char    s_cause_buf[20];

/* ── 数值 ──────────────────────────────────────────────────────────────── */

/** 数值缩放：原 PC 版 0.62，D387 起放到 1.00 —— 每拍变动更实，不谨慎会崩。 */
static int round62(int raw)
{
    int v = raw * 72;
    if (v >= 0) return (v + 50) / 100;
    return -((-v + 50) / 100);
}

/** JS Math.round(v*0.5)（向 +∞ 取整口径） */
static int round_half(int v)
{
    return (int)floorf((float)v * 0.5f + 0.5f);
}

/* ── 存档 ──────────────────────────────────────────────────────────────── */

void ink_save(const ink_state_t *g)
{
    nvs_handle_t h;
    if (nvs_open(NVS_PROG, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_blob(h, "st", g, sizeof(*g));
    nvs_commit(h);
    nvs_close(h);
}

static bool load_prog(ink_state_t *g)
{
    nvs_handle_t h;
    if (nvs_open(NVS_PROG, NVS_READONLY, &h) != ESP_OK) return false;
    size_t len = sizeof(*g);
    esp_err_t e = nvs_get_blob(h, "st", g, &len);
    nvs_close(h);
    if (e != ESP_OK || len != sizeof(*g)) return false;
    if (g->ki >= INK_KING_COUNT || g->act < 1 || g->act > INK_ACTS) return false;
    if (g->cur < 0 || g->cur >= INK_CUR_ECHO0 + INK_ECHO_COUNT) return false;
    return true;
}

/* ── 图鉴 ──────────────────────────────────────────────────────────────── */

static void codex_save(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_CODEX, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_blob(h, "yr", s_cx_yr, sizeof(s_cx_yr));
    nvs_set_blob(h, "ca", s_cx_cause, sizeof(s_cx_cause));
    nvs_commit(h);
    nvs_close(h);
}

void ink_codex_load(void)
{
    memset(s_cx_yr, 0, sizeof(s_cx_yr));
    memset(s_cx_cause, 0, sizeof(s_cx_cause));
    nvs_handle_t h;
    if (nvs_open(NVS_CODEX, NVS_READONLY, &h) != ESP_OK) return;
    size_t len = sizeof(s_cx_yr);
    nvs_get_blob(h, "yr", s_cx_yr, &len);
    len = sizeof(s_cx_cause);
    nvs_get_blob(h, "ca", s_cx_cause, &len);
    nvs_close(h);
}

uint8_t ink_codex_yr(int ki)
{
    if (ki < 0 || ki >= INK_KING_COUNT) return 0;
    return s_cx_yr[ki];
}

const char *ink_codex_cause(int ki)
{
    if (ki < 0 || ki >= INK_KING_COUNT || s_cx_cause[ki] == 0) return "—";
    const ink_death_t *d = ink_death(s_cx_cause[ki] - 1);
    const char *t = d->title;
    const char *dot = strstr(t, "·");
    if (dot) {
        int n = (int)(dot - t);
        while (n > 0 && t[n - 1] == ' ') n--;
        if (n >= (int)sizeof(s_cause_buf)) n = (int)sizeof(s_cause_buf) - 1;
        memcpy(s_cause_buf, t, (size_t)n);
        s_cause_buf[n] = '\0';
        return s_cause_buf;
    }
    return t;
}

void ink_codex_touch(int ki)
{
    if (ki < 0 || ki >= INK_KING_COUNT) return;
    if (s_cx_yr[ki] == 0) {
        s_cx_yr[ki] = 255;   /* 在位中 */
        s_cx_cause[ki] = 0;
        codex_save();
    }
}

int ink_codex_count(void)
{
    int n = 0;
    for (int i = 0; i < INK_KING_COUNT; i++) if (s_cx_yr[i]) n++;
    return n;
}

/* ── 查询 ──────────────────────────────────────────────────────────────── */

const ink_king_t *ink_king(int ki)
{
    if (ki < 0 || ki >= INK_KING_COUNT) ki = 0;
    return &ink_kings[ki];
}

const char *ink_act_name(int act)
{
    if (act < 1 || act > INK_ACT_COUNT) act = 1;
    return ink_act_names[act - 1];
}

const ink_death_t *ink_death(int idx)
{
    static const ink_death_t none = { "", "—", "", 0, 0 };
    if (idx < 0 || idx >= INK_DEATH_COUNT) return &none;
    return &ink_deaths[idx];
}

const char *ink_finale_title(int which)
{
    if (which < 0 || which > 2) which = 2;
    return s_fin_t[which];
}

const char *ink_finale_desc(int which)
{
    if (which < 0 || which > 2) which = 2;
    return s_fin_d[which];
}

int ink_year(const ink_state_t *g)
{
    return (g->yr2 + 1) / 2;
}

static ink_view_t s_view;

const ink_view_t *ink_view(const ink_state_t *g)
{
    int c = g->cur;
    if (c < 0) c = 0;
    if (c < INK_CUR_OWN0) {
        const ink_card_t *k = &ink_main[c];
        s_view.speaker = k->speaker; s_view.text = k->text;
        s_view.ltext = k->ltext;     s_view.rtext = k->rtext;
        memcpy(s_view.d, k->d, 8);
        s_view.portrait = k->portrait; s_view.act = k->act; s_view.type = 0;
    } else if (c < INK_CUR_ECHO0) {
        const ink_card_t *k = &ink_own[c - INK_CUR_OWN0];
        s_view.speaker = k->speaker; s_view.text = k->text;
        s_view.ltext = k->ltext;     s_view.rtext = k->rtext;
        memcpy(s_view.d, k->d, 8);
        s_view.portrait = k->portrait; s_view.act = k->act; s_view.type = 1;
    } else if (c < INK_CUR_CRISIS0) {
        int i = c - INK_CUR_ECHO0;
        if (i < 0 || i >= INK_ECHO_COUNT) i = 0;
        const ink_echo_t *e = &ink_echo[i];
        s_view.speaker = e->speaker; s_view.text = e->text;
        s_view.ltext = e->ltext;     s_view.rtext = e->rtext;
        memcpy(s_view.d, e->d, 8);
        s_view.portrait = e->portrait; s_view.act = e->act; s_view.type = 2;
    } else if (c < INK_CUR_BRANCH0) {
        int i = c - INK_CUR_CRISIS0;
        if (i < 0 || i >= INK_CRISIS_COUNT) i = 0;
        const ink_card_t *k = &ink_crisis[i];
        s_view.speaker = k->speaker; s_view.text = k->text;
        s_view.ltext = k->ltext;     s_view.rtext = k->rtext;
        memcpy(s_view.d, k->d, 8);
        s_view.portrait = k->portrait; s_view.act = k->act; s_view.type = 3;
    } else {
        int i = c - INK_CUR_BRANCH0;
        if (i < 0 || i >= INK_BRANCH_COUNT) i = 0;
        const ink_card_t *k = &ink_branch[i];
        s_view.speaker = k->speaker; s_view.text = k->text;
        s_view.ltext = k->ltext;     s_view.rtext = k->rtext;
        memcpy(s_view.d, k->d, 8);
        s_view.portrait = k->portrait; s_view.act = k->act; s_view.type = 4;
    }
    return &s_view;
}

/* ── 抽卡 ──────────────────────────────────────────────────────────────── */

/** 本幕该响的回声；命中返回 cur 编码并打上 mask，否则 -1 */
static int echo_hit(ink_state_t *g)
{
    for (int i = 0; i < INK_ECHO_COUNT; i++) {
        const ink_echo_t *e = &ink_echo[i];
        if (e->act != g->act) continue;
        if (g->echo_mask & (1u << i)) continue;
        if (e->need_slot >= 5) continue;
        if (g->flag[e->need_slot] != e->need_val) continue;
        g->echo_mask |= (uint16_t)(1u << i);
        g->seen_echo++;
        return INK_CUR_ECHO0 + i;
    }
    return -1;
}

/**
 * 出一张牌。beat 0..5 依次为：开场 / 本纪 / 随机 ×4。
 * 幕内主线用完了就进下一幕重来；八幕走完返回 -1。
 */

/* 本幕突发事件：幕首掷 45% 决定有没有，落点在 1..5 拍，插播不占拍。
   第一幕不掷——开局四维刚起步，一张 ±40 的危机就能把人直接打死，
   玩家还没摸到手感就结束，体验太差。 */
static int crisis_take(ink_state_t *g)
{
    if (g->act < 1 || g->act > INK_ACTS) return -1;
    if (g->act == 1) return -1;
    if (g->beat == 0 && g->crisis_at == 0) {
        if (rng_below(100) < 45)
            g->crisis_at = (uint8_t)(1 + rng_below(5));
    }
    if (g->crisis_at && (uint8_t)(g->beat + 1) == g->crisis_at) {
        g->crisis_at = 0;
        return INK_CUR_CRISIS0 + (g->act - 1) * 2 + (int)rng_below(2);
    }
    return -1;
}

static int draw_next(ink_state_t *g)
{
    for (int guard = 0; guard < INK_ACTS * 2; guard++) {
        int e = echo_hit(g);
        if (e >= 0) return e;                       /* 插播，不占拍 */

        int cr = crisis_take(g);
        if (cr >= 0) return cr;                     /* 突发事件，同样不占拍 */

        int a = g->act - 1;
        if (a < 0) a = 0;
        int base = a * INK_CARDS_PER_ACT;

        if (g->beat == 0) {
            g->beat = 1;
            g->used[a] |= 1u;
            return base;
        }
        if (g->beat == 1) {
            g->beat = 2;
            /* 每王 6 张本纪卡，一一对应第 1..6 幕。第 7/8 幕没有本纪卡，
               改补一张主线（错开随机起点，避免与后续 4 张撞号），
               否则按 ki*6 恒定取值会让八幕都放同一句台词。 */
            if (g->act >= 1 && g->act <= INK_BEATS)
                return INK_CUR_OWN0 + g->ki * INK_BEATS + (g->act - 1);
            int bit = (g->s0[a] + 1) % INK_CARDS_PER_ACT;
            for (int t = 0; t < INK_CARDS_PER_ACT; t++) {
                int b = bit + t;
                if (b >= INK_CARDS_PER_ACT) b -= INK_CARDS_PER_ACT;
                if (!(g->used[a] & (1u << b))) {
                    g->used[a] |= (1u << b);
                    return base + b;
                }
            }
            return base;
        }
        if (g->beat < INK_BEATS) {
            int i = g->beat - 2;                       /* 0..3 */
            int bit = g->s0[a] + i * 3;
            g->beat++;
            if (bit >= 0 && bit < INK_CARDS_PER_ACT) {
                g->used[a] |= (1u << bit);
                return base + bit;
            }
        }
        /* 本幕拍数走完 */
        if (g->act < INK_ACTS) {
            g->act++;
            g->beat = 0;
            continue;
        }
        return -1;
    }
    return -1;
}

/* ── 死亡与传位 ────────────────────────────────────────────────────────── */

static int judge_bad(const int8_t *s)
{
    for (int i = 0; i < 4; i++) {
        if (s[i] <= 0) return i * 2;
        if (s[i] >= 100) return i * 2 + 1;
    }
    return -1;
}

/** 末幕走完后按四维分布定三档终局 */
static int finale_pick(const int8_t *s)
{
    int sum = 0, mn = 100, var = 0;
    for (int i = 0; i < 4; i++) { sum += s[i]; if (s[i] < mn) mn = s[i]; }
    int avg = sum / 4;
    for (int i = 0; i < 4; i++) var += (s[i] - avg) * (s[i] - avg);
    var /= 4;
    if (var < 120 && mn >= 35) return 0;
    if (mn < 22) return 1;
    return 2;
}

static void codex_record_death(ink_state_t *g, int death_idx)
{
    int yr = ink_year(g);
    if (s_cx_yr[g->ki] == 0 || s_cx_yr[g->ki] == 255 || yr > s_cx_yr[g->ki]) {
        s_cx_yr[g->ki] = (uint8_t)(yr > 254 ? 254 : yr);
        s_cx_cause[g->ki] = (uint8_t)(death_idx + 1);
        codex_save();
    }
}

static void codex_record_finale(ink_state_t *g)
{
    int yr = ink_year(g);
    if (s_cx_yr[g->ki] == 0 || s_cx_yr[g->ki] == 255 || yr > s_cx_yr[g->ki]) {
        s_cx_yr[g->ki] = (uint8_t)(yr > 254 ? 254 : yr);
        s_cx_cause[g->ki] = 9;   /* 9 = 走完全部八幕（ink_death(8) 无匹配，另判） */
        codex_save();
    }
}

/** 抽下一张；抽不到说明八幕走完，进终局。 */
static void advance(ink_state_t *g)
{
    int c = draw_next(g);
    if (c < 0) {
        g->state = 3;
        g->death = (uint8_t)finale_pick(g->s);
        codex_record_finale(g);
        ink_save(g);
        return;
    }
    g->cur = (int16_t)c;
    g->state = 0;
    g->focus = 0;
    ink_save(g);
}

static void start_king(ink_state_t *g, int ki)
{
    memset(g, 0, sizeof(*g));
    g->ki = (uint8_t)ki;
    g->act = 1;
    g->beat = 0;
    g->yr2 = 2;                 /* 第 1 年 */
    g->state = 0;
    g->death = 255;
    const ink_king_t *k = ink_king(ki);
    memcpy(g->s, k->s, 4);
    for (int i = 0; i < INK_ACTS; i++) g->s0[i] = (uint8_t)(1 + rng_below(3));
    ink_codex_touch(ki);
    advance(g);
}

void ink_enter(ink_state_t *g)
{
    ink_codex_load();
    if (!load_prog(g)) {
        start_king(g, 0);
        return;
    }
    if (g->state == 0 && g->cur < 0) advance(g);
    ink_codex_touch(g->ki);
    ESP_LOGI(TAG, "enter ki=%d act=%d beat=%d yr=%d state=%d",
             g->ki, g->act, g->beat, ink_year(g), g->state);
}

void ink_restart(ink_state_t *g)
{
    start_king(g, g->ki);
    ESP_LOGI(TAG, "restart ki=%d", g->ki);
}

void ink_next_king(ink_state_t *g)
{
    int nk = (g->ki + 1) % INK_KING_COUNT;
    const ink_king_t *old = ink_king(g->ki);
    const ink_king_t *nw  = ink_king(nk);
    int8_t s[4];
    for (int i = 0; i < 4; i++) {
        int v = nw->s[i] + old->inh[i];
        if (v < 20) v = 20;
        if (v > 80) v = 80;
        s[i] = (int8_t)v;
    }
    start_king(g, nk);
    memcpy(g->s, s, 4);
    ink_save(g);
    ESP_LOGI(TAG, "next king %d -> %d (%d/%d/%d/%d)", g->ki, nk, s[0], s[1], s[2], s[3]);
}

/* ── 选择 ──────────────────────────────────────────────────────────────── */

void ink_pick(ink_state_t *g, int side)
{
    if (g->state != 0) return;
    const ink_view_t *v = ink_view(g);
    const int8_t *d = &v->d[side ? 4 : 0];

    /* 记因果：只有 5 张幕首卡带 flag，用 cur 反查 */
    for (int i = 0; i < INK_FLAG_COUNT; i++) {
        if ((int)ink_flags[i].card != g->cur) continue;
        if (ink_flags[i].slot < 5) g->flag[ink_flags[i].slot] = (uint8_t)(side ? 2 : 1);
        break;
    }

    for (int i = 0; i < 4; i++) {
        int raw = d[i];
        if (!raw) continue;
        int sc = round62(raw);
        if (sc == 0) sc = (raw > 0) ? 1 : -1;
        if (sc <= -2 && g->s[i] < 28) sc = round_half(sc);
        if (sc >= 2  && g->s[i] > 72) sc = round_half(sc);
        int v2 = g->s[i] + sc;
        if (v2 < 0) v2 = 0;
        if (v2 > 100) v2 = 100;
        g->s[i] = (int8_t)v2;
    }

    g->yr2++;

    int bad = judge_bad(g->s);
    if (bad >= 0) {
        g->state = 1;
        g->death = (uint8_t)bad;
        codex_record_death(g, bad);
        ink_save(g);
        ESP_LOGI(TAG, "dead %d at yr=%d s=%d/%d/%d/%d",
                 bad, ink_year(g), g->s[0], g->s[1], g->s[2], g->s[3]);
        return;
    }

    /* 局部支线：这一步选完若命中映射，直接接上后续卡，不落随机池 */
    for (int i = 0; i < INK_LINK_COUNT; i++) {
        if (ink_links[i].from != (uint16_t)g->cur) continue;
        if (ink_links[i].side != (uint8_t)side) continue;
        ESP_LOGI(TAG, "branch %d -> %d", g->cur, ink_links[i].to);
        g->cur = (int16_t)ink_links[i].to;
        g->state = 0;
        g->focus = 0;
        ink_save(g);
        return;
    }

    advance(g);
}

#if INK_AUTOTEST
/* 上机自检：连续跑 3 局，断言四维与 cur 不越界，统计死亡/终局。 */
void ink_autotest(void)
{
    static ink_state_t t;
    int plays = 0, dea = 0, fin = 0, bad = 0;
    for (int round = 0; round < 3; round++) {
        ink_restart(&t);
        int guard = 0;
        while (t.state == 0 && guard < 120) {
            for (int i = 0; i < 4; i++)
                if (t.s[i] < 0 || t.s[i] > 100) bad++;
            if (t.cur < 0 || t.cur >= INK_CUR_BRANCH0 + INK_BRANCH_COUNT) bad++;
            if (t.act < 1 || t.act > INK_ACTS) bad++;
            ink_pick(&t, (guard + round) & 1);
            guard++; plays++;
        }
        if (t.state == 1) dea++;
        if (t.state == 3) fin++;
        ESP_LOGI("inkat", "round %d: state=%d yr=%d s=%d/%d/%d/%d codex=%d",
                 round, t.state, ink_year(&t), t.s[0], t.s[1], t.s[2], t.s[3],
                 ink_codex_count());
    }
    ESP_LOGI("inkat", "DONE plays=%d death=%d finale=%d bad=%d codex=%d",
             plays, dea, fin, bad, ink_codex_count());

    /* 支线链断言：E-03 左 → 井底 → 最深处 → 再选一次应回到随机池 */
    {
        ink_state_t b;
        memset(&b, 0, sizeof(b));
        b.ki = 0; b.act = 4; b.beat = 1; b.yr2 = 8;
        b.s[0] = b.s[1] = b.s[2] = b.s[3] = 50;
        b.cur = (int16_t)(INK_CUR_ECHO0 + 2);
        int ok = 0;
        ink_pick(&b, 0);
        ok += (b.cur == INK_CUR_BRANCH0 + 0);
        ink_pick(&b, 0);
        ok += (b.cur == INK_CUR_BRANCH0 + 1);
        ink_pick(&b, 1);
        ok += (b.cur != INK_CUR_BRANCH0 + 1);
        ESP_LOGI("inkat", "link chain %d/3 %s", ok, ok == 3 ? "OK" : "FAIL");
    }

    /* 支线表全量：字段完整、编码不越界、每条映射真能跳过去 */
    {
        int lbad = 0;
        for (int i = 0; i < INK_BRANCH_COUNT; i++) {
            const ink_card_t *k = &ink_branch[i];
            if (!k->text || !k->speaker || !k->ltext || !k->rtext) lbad++;
            if (k->portrait >= INK_FACE_COUNT) lbad++;
        }
        for (int i = 0; i < INK_LINK_COUNT; i++) {
            if (ink_links[i].side > 1) lbad++;
            if (ink_links[i].from >= INK_CUR_BRANCH0 + INK_BRANCH_COUNT) lbad++;
            if (ink_links[i].to < INK_CUR_BRANCH0 ||
                ink_links[i].to >= INK_CUR_BRANCH0 + INK_BRANCH_COUNT) lbad++;
        }
        ESP_LOGI("inkat", "link table %s bad=%d (%d links / %d branch)",
                 lbad ? "FAIL" : "OK", lbad, INK_LINK_COUNT, INK_BRANCH_COUNT);

        int reach = 0;
        for (int i = 0; i < INK_LINK_COUNT; i++) {
            ink_state_t b;
            memset(&b, 0, sizeof(b));
            b.ki = 0; b.act = 3; b.beat = 1; b.yr2 = 8;
            b.s[0] = b.s[1] = b.s[2] = b.s[3] = 50;
            b.cur = (int16_t)ink_links[i].from;
            ink_pick(&b, ink_links[i].side);
            if (b.cur == (int16_t)ink_links[i].to) reach++;
            else ESP_LOGI("inkat", "link %d MISS from=%d side=%d got=%d want=%d",
                          i, ink_links[i].from, ink_links[i].side,
                          b.cur, ink_links[i].to);
        }
        ESP_LOGI("inkat", "link reach %d/%d %s", reach, INK_LINK_COUNT,
                 reach == INK_LINK_COUNT ? "OK" : "FAIL");
    }
    /* 自检不许把假存档留给用户：清掉 ink / inkcx 两个命名空间的键 */
    nvs_handle_t h;
    if (nvs_open(NVS_PROG, NVS_READWRITE, &h) == ESP_OK) {
        nvs_erase_key(h, "st"); nvs_commit(h); nvs_close(h);
    }
    if (nvs_open(NVS_CODEX, NVS_READWRITE, &h) == ESP_OK) {
        nvs_erase_key(h, "yr"); nvs_erase_key(h, "ca");
        nvs_commit(h); nvs_close(h);
    }
    ESP_LOGI("inkat", "NVS cleaned");
}
#endif