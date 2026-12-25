/* Host 桩：dict.h / dict_sd.h 的内存实现。
   测试通过 feed_cn / feed_en 注入词条，行为与板上 dict_flash.c 契约一致：
   中文按拼音升序（lower_bound 返回第一条 py >= query 的下标），英文按字典序。 */
#include "dict.h"
#include "dict_sd.h"
#include <string.h>
#include <stdio.h>

#define MAX_WORDS 512

typedef struct {
    uint16_t cp[8];
    uint8_t  len;
    uint16_t rank;
    char     py[24];
} host_word_t;

host_word_t g_flash_cn[MAX_WORDS]; int g_flash_cn_n;
host_word_t g_sd_cn[MAX_WORDS];    int g_sd_cn_n;
const char *g_flash_en[MAX_WORDS]; uint8_t g_flash_en_tier[MAX_WORDS]; int g_flash_en_n;
const char *g_sd_en[MAX_WORDS];    uint8_t g_sd_en_tier[MAX_WORDS];    int g_sd_en_n;

static int g_sd_ready = 0;
int g_host_log_on = 0;

/* bigram 桩：tier 表 + 后继表，测试可注入 */
static struct { uint16_t prev, head; uint8_t tier; } g_bg[64]; static int g_bg_n;
static struct { uint16_t prev; uint16_t succ[8]; int n; } g_succ[16]; static int g_succ_n;

/* ── 注入接口（测试用） ─────────────────────────────────────────────── */
int  host_feed_cn(int sd, const char *py, uint16_t rank, const uint16_t *cp, uint8_t len)
{
    host_word_t *t = sd ? g_sd_cn : g_flash_cn;
    int *n = sd ? &g_sd_cn_n : &g_flash_cn_n;
    if (*n >= MAX_WORDS || len > 8) return -1;
    host_word_t *w = &t[*n];
    memset(w, 0, sizeof(*w));
    memcpy(w->cp, cp, len * sizeof(uint16_t));
    w->len = len; w->rank = rank;
    snprintf(w->py, sizeof(w->py), "%s", py);
    return (*n)++;
}

/* 词表整体按拼音升序重建（模拟板上生成时的排序） */
void host_feed_sort(int sd)
{
    host_word_t *t = sd ? g_sd_cn : g_flash_cn;
    int *np = sd ? &g_sd_cn_n : &g_flash_cn_n;
    int n = *np;
    for (int i = 1; i < n; i++) {
        host_word_t k = t[i]; int j = i - 1;
        while (j >= 0 && strcmp(t[j].py, k.py) > 0) { t[j + 1] = t[j]; j--; }
        t[j + 1] = k;
    }
}

int  host_feed_en(int sd, const char *w, uint8_t tier)
{
    if (sd) { if (g_sd_en_n >= MAX_WORDS) return -1; g_sd_en[g_sd_en_n] = w; g_sd_en_tier[g_sd_en_n] = tier; return g_sd_en_n++; }
    if (g_flash_en_n >= MAX_WORDS) return -1;
    g_flash_en[g_flash_en_n] = w; g_flash_en_tier[g_flash_en_n] = tier; return g_flash_en_n++;
}

void host_feed_sd_ready(int on) { g_sd_ready = on ? 1 : 0; }

void host_feed_bigram(uint16_t prev, uint16_t head, uint8_t tier)
{
    if (g_bg_n < 64) { g_bg[g_bg_n].prev = prev; g_bg[g_bg_n].head = head; g_bg[g_bg_n].tier = tier; g_bg_n++; }
}

void host_feed_succ(uint16_t prev, const uint16_t *s, int n)
{
    if (g_succ_n >= 16 || n > 8) return;
    g_succ[g_succ_n].prev = prev;
    memcpy(g_succ[g_succ_n].succ, s, n * sizeof(uint16_t));
    g_succ[g_succ_n].n = n;
    g_succ_n++;
}

void host_reset_dict(void)
{
    g_flash_cn_n = g_sd_cn_n = 0;
    g_flash_en_n = g_sd_en_n = 0;
    g_sd_ready = 0; g_bg_n = 0; g_succ_n = 0;
}

/* ── dict.h 实现 ───────────────────────────────────────────────────── */
static int lower_bound_cn(host_word_t *t, int n, const char *py)
{
    int lo = 0, hi = n;
    while (lo < hi) {
        int mid = (lo + hi) >> 1;
        if (strcmp(t[mid].py, py) < 0) lo = mid + 1; else hi = mid;
    }
    return lo;
}

void dict_init(void) {}
bool dict_sd_ready(void) { return g_sd_ready != 0; }
bool dict_sd_fallback(void) { return g_sd_ready == 0; }

int  dict_cn_count(void) { return g_flash_cn_n; }
int  dict_cn_lower_bound(const char *py) { return lower_bound_cn(g_flash_cn, g_flash_cn_n, py); }
void dict_cn_at(int idx, dict_word_t *out)
{
    if (idx < 0 || idx >= g_flash_cn_n) { out->cp = 0; out->len = 0; out->rank = 0xFFFF; return; }
    out->cp = g_flash_cn[idx].cp; out->len = g_flash_cn[idx].len; out->rank = g_flash_cn[idx].rank;
}
const char *dict_cn_py(int idx) { return (idx >= 0 && idx < g_flash_cn_n) ? g_flash_cn[idx].py : ""; }

int  dict_en_count(void) { return g_flash_en_n; }
int  dict_en_lower_bound(const char *pre)
{
    int lo = 0, hi = g_flash_en_n;
    while (lo < hi) { int m = (lo + hi) >> 1; if (strcmp(g_flash_en[m], pre) < 0) lo = m + 1; else hi = m; }
    return lo;
}
const char *dict_en_at(int idx) { return (idx >= 0 && idx < g_flash_en_n) ? g_flash_en[idx] : ""; }
uint8_t dict_en_tier(int idx) { return (idx >= 0 && idx < g_flash_en_n) ? g_flash_en_tier[idx] : 9; }

uint8_t dict_bigram_tier(uint16_t prev, uint16_t head)
{
    for (int i = 0; i < g_bg_n; i++) if (g_bg[i].prev == prev && g_bg[i].head == head) return g_bg[i].tier;
    return 2;
}

int dict_bigram_succ(uint16_t prev, uint16_t *out, int max)
{
    for (int i = 0; i < g_succ_n; i++) {
        if (g_succ[i].prev != prev) continue;
        int n = g_succ[i].n < max ? g_succ[i].n : max;
        memcpy(out, g_succ[i].succ, n * sizeof(uint16_t));
        return n;
    }
    return 0;
}

/* ── dict_sd.h 实现 ─────────────────────────────────────────────────── */
void sd_dict_load(void) {}
bool sd_dict_ready(void) { return g_sd_ready != 0; }
bool sd_dict_fallback(void) { return g_sd_ready == 0; }

int  sd_dict_cn_count(void) { return g_sd_cn_n; }
int  sd_dict_cn_lower_bound(const char *py) { return lower_bound_cn(g_sd_cn, g_sd_cn_n, py); }
void sd_dict_cn_at(int idx, dict_word_t *out)
{
    if (idx < 0 || idx >= g_sd_cn_n) { out->cp = 0; out->len = 0; out->rank = 0xFFFF; return; }
    out->cp = g_sd_cn[idx].cp; out->len = g_sd_cn[idx].len; out->rank = g_sd_cn[idx].rank;
}
const char *sd_dict_cn_py(int idx) { return (idx >= 0 && idx < g_sd_cn_n) ? g_sd_cn[idx].py : ""; }

int  sd_dict_en_count(void) { return g_sd_en_n; }
int  sd_dict_en_lower_bound(const char *pre)
{
    int lo = 0, hi = g_sd_en_n;
    while (lo < hi) { int m = (lo + hi) >> 1; if (strcmp(g_sd_en[m], pre) < 0) lo = m + 1; else hi = m; }
    return lo;
}
const char *sd_dict_en_at(int idx) { return (idx >= 0 && idx < g_sd_en_n) ? g_sd_en[idx] : ""; }
uint8_t sd_dict_en_tier(int idx) { return (idx >= 0 && idx < g_sd_en_n) ? g_sd_en_tier[idx] : 9; }

/* ── 简拼索引桩：host 用例不覆盖简拼链路，空表即关闭该梯队（与板上 v1 bundle 行为一致） ── */
int  dict_jp_count(void) { return 0; }
int  dict_jp_lower_bound(const char *jp) { (void)jp; return 0; }
void dict_jp_at(int idx, dict_word_t *out) { (void)idx; out->cp = 0; out->len = 0; out->rank = 0xFFFF; }
const char *dict_jp_py(int idx) { (void)idx; return ""; }
int  dict_jp_cn_idx(int idx) { (void)idx; return -1; }

int  sd_dict_jp_count(void) { return 0; }
int  sd_dict_jp_lower_bound(const char *jp) { (void)jp; return 0; }
void sd_dict_jp_at(int idx, dict_word_t *out) { (void)idx; out->cp = 0; out->len = 0; out->rank = 0xFFFF; }
const char *sd_dict_jp_py(int idx) { (void)idx; return ""; }
int  sd_dict_jp_cn_idx(int idx) { (void)idx; return -1; }