/* Host 桩：ime_history.h 的内存实现（无 NVS、无衰减，权重=原始计数）。
   真实衰减逻辑（30 天半衰期）在 ime_history.c 内部，host 侧不掺和；
   这里只保证「取到的 hcnt / 自造词检索 / 字链」与板上语义一致。 */
#include "ime_history.h"
#include <string.h>
#include <stdio.h>

#define HT_MAX 256

typedef struct { uint16_t cp[HIST_WORD_MAX]; uint8_t len; uint8_t cnt; } hent_t;

static hent_t g_hist[HT_MAX]; static int g_hist_n;
static struct { uint16_t cp[HIST_WORD_MAX]; uint8_t len; char py[HIST_PY_MAX]; uint8_t cnt; } g_user[64];
static int g_user_n;

static uint16_t g_chain[CHAIN_MAX]; static char g_chain_syl[CHAIN_MAX][HIST_PY_MAX]; static int g_chain_n;

/* 英文表 */
static struct { char w[EN_HIST_WORD_MAX + 1]; uint8_t cnt; } g_en[EN_HIST_MAX]; static int g_en_n;

/* ── 注入/观察接口 ─────────────────────────────────────────────────── */
void host_hist_reset(void) { g_hist_n = 0; g_user_n = 0; g_chain_n = 0; g_en_n = 0; }

void host_hist_set(const uint16_t *cp, uint8_t len, uint8_t cnt)
{
    for (int i = 0; i < g_hist_n; i++)
        if (g_hist[i].len == len && memcmp(g_hist[i].cp, cp, len * 2) == 0) { g_hist[i].cnt = cnt; return; }
    if (g_hist_n >= HT_MAX) return;
    memcpy(g_hist[g_hist_n].cp, cp, len * 2);
    g_hist[g_hist_n].len = len; g_hist[g_hist_n].cnt = cnt; g_hist_n++;
}

int host_hist_push_user(const uint16_t *cp, uint8_t len, const char *py, uint8_t cnt)
{
    if (g_user_n >= 64) return -1;
    memcpy(g_user[g_user_n].cp, cp, len * 2);
    g_user[g_user_n].len = len;
    snprintf(g_user[g_user_n].py, HIST_PY_MAX, "%s", py);
    g_user[g_user_n].cnt = cnt;
    return g_user_n++;
}

int host_hist_count_of(const uint16_t *cp, uint8_t len) { return hist_count(cp, len); }
int host_chain_len(void) { return g_chain_n; }
uint16_t host_chain_at(int i) { return (i >= 0 && i < g_chain_n) ? g_chain[i] : 0; }

/* ── ime_history.h 实现 ────────────────────────────────────────────── */
void hist_init(void) {}

void hist_record(const uint16_t *cp, uint8_t len)
{
    for (int i = 0; i < g_hist_n; i++)
        if (g_hist[i].len == len && memcmp(g_hist[i].cp, cp, len * 2) == 0) {
            if (g_hist[i].cnt < 255) g_hist[i].cnt++;
            return;
        }
    if (g_hist_n < HT_MAX) {
        memcpy(g_hist[g_hist_n].cp, cp, len * 2);
        g_hist[g_hist_n].len = len; g_hist[g_hist_n].cnt = 1; g_hist_n++;
    }
}

void hist_learn(const uint16_t *cp, uint8_t len, const char *py)
{
    (void)cp; (void)len; (void)py;   /* 自造词收录由 hist_push_char 链路在板上完成，host 侧仅用注入表 */
}

uint8_t hist_count(const uint16_t *cp, uint8_t len)
{
    for (int i = 0; i < g_hist_n; i++)
        if (g_hist[i].len == len && memcmp(g_hist[i].cp, cp, len * 2) == 0) return g_hist[i].cnt;
    return 0;
}

void hist_flush(void) {}

void hist_push_char(uint16_t cp, const char *syl)
{
    if (g_chain_n == CHAIN_MAX) {
        for (int i = 1; i < CHAIN_MAX; i++) { g_chain[i - 1] = g_chain[i]; strcpy(g_chain_syl[i - 1], g_chain_syl[i]); }
        g_chain_n--;
    }
    g_chain[g_chain_n] = cp;
    snprintf(g_chain_syl[g_chain_n], HIST_PY_MAX, "%s", syl ? syl : "");
    g_chain_n++;
}

void hist_reset_chain(void) { g_chain_n = 0; }

uint16_t hist_prev_cp(void) { return g_chain_n ? g_chain[g_chain_n - 1] : 0; }

int hist_user_count(void) { return g_user_n; }

const uint16_t *hist_user_cp(int i, uint8_t *len)
{
    if (i < 0 || i >= g_user_n) { if (len) *len = 0; return 0; }
    if (len) *len = g_user[i].len;
    return g_user[i].cp;
}

const char *hist_user_py(int i) { return (i >= 0 && i < g_user_n) ? g_user[i].py : ""; }
uint8_t hist_user_cnt(int i) { return (i >= 0 && i < g_user_n) ? g_user[i].cnt : 0; }

int hist_user_get(int i, const uint16_t **cp, uint8_t *len, const char **py, uint8_t *cnt)
{
    if (i < 0 || i >= g_user_n) {
        if (cp) *cp = 0;
        if (len) *len = 0;
        if (py) *py = "";
        if (cnt) *cnt = 0;
        return -1;
    }
    if (cp) *cp = g_user[i].cp;
    if (len) *len = g_user[i].len;
    if (py) *py = g_user[i].py;
    if (cnt) *cnt = g_user[i].cnt;
    return 0;
}

void hist_user_delete(int idx)
{
    if (idx < 0 || idx >= g_user_n) return;
    for (int i = idx; i + 1 < g_user_n; i++) g_user[i] = g_user[i + 1];
    g_user_n--;
}

void hist_record_en(const char *word)
{
    for (int i = 0; i < g_en_n; i++) if (strcmp(g_en[i].w, word) == 0) { if (g_en[i].cnt < 255) g_en[i].cnt++; return; }
    if (g_en_n >= EN_HIST_MAX) return;
    snprintf(g_en[g_en_n].w, sizeof(g_en[0].w), "%s", word);
    g_en[g_en_n].cnt = 1; g_en_n++;
}

uint8_t hist_count_en(const char *word)
{
    for (int i = 0; i < g_en_n; i++) if (strcmp(g_en[i].w, word) == 0) return g_en[i].cnt;
    return 0;
}