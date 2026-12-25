/**
 * @file app_dict.c
 * @brief 口袋词典实现（#426）。格式与生成脚本 tools/gen_pocket_dict.py 一一对应。
 */
#include "app_dict.h"
#include "settings_store.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdint.h>

#include "esp_log.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const char *TAG = "dict";

/* [D451] 词典全局态（s_hits / s_entry / s_df 里的 FILE*）是单例：主循环在词典页渲染时会
   反复 pdict_open() 翻它，HTTP 调试口 /pdict 又在 httpd 任务里搜同一批词——两个任务各拿着
   同一个 FILE* 做 fseek/fgetc，游标会互相搅乱（读出串行的错误词义），列表渲染还会把
   s_entry 覆写成最后一行。
   做法：一把递归互斥，公开入口自己取锁（嵌套安全：渲染期里再调 pdict_hit_count 不会自锁）；
   谁要把 pdict_entry() 的指针用上一段时间，自己 pdict_lock()/pdict_unlock() 包住。
   取锁粒度是一次查询/一次开词条（毫秒级），TCP 发送一律在锁外，不把慢网络传染给主循环。 */
static SemaphoreHandle_t s_dict_mux;

void pdict_lock(void)
{
    if (!s_dict_mux) return;          /* 极端异常：降级为无锁，行为回到 D450 */
    xSemaphoreTakeRecursive(s_dict_mux, portMAX_DELAY);
}

void pdict_unlock(void)
{
    if (!s_dict_mux) return;
    xSemaphoreGiveRecursive(s_dict_mux);
}

static void dict_mux_init(void)
{
    if (!s_dict_mux) s_dict_mux = xSemaphoreCreateRecursiveMutex();
}

#define KEYLEN   20
#define KREC     24
#define EN_PATH  "/sdcard/dict_en.bin"
#define CN_PATH  "/sdcard/dict_cn.bin"

typedef struct {
    const char *path;
    FILE    *fp;
    bool     ok;
    uint32_t count;
    uint32_t krec;
    uint32_t key_off;
    uint32_t data_off;
} dict_file_t;

static dict_file_t s_df[2] = {
    { EN_PATH, NULL, false, 0, KREC, 32, 0 },
    { CN_PATH, NULL, false, 0, KREC, 32, 0 },
};

typedef struct {
    char     key[24];
    uint32_t off;
} dict_hit_t;

static dict_hit_t s_hits[DICT_MAX_HITS];
static int        s_hit_n = 0;
static pdict_entry_t s_entry;
static char s_status[96] = "未初始化";

/* ── D357：查词历史（NVS "dhist"，每行一个词头） ──────────────────────── */

#define PDICT_HIST_MAX 12
#define PDICT_HIST_W   40

static char s_hist[PDICT_HIST_MAX][PDICT_HIST_W];
static int  s_hist_n;
static bool s_hist_loaded;
static bool s_hist_mode;          /* 命中表当前装的是历史词而非检索结果 */

static void hist_load(void)
{
    if (s_hist_loaded) return;
    s_hist_loaded = true;
    char buf[PDICT_HIST_MAX * (PDICT_HIST_W + 1) + 8];
    if (!settings_get_dict_hist(buf, sizeof(buf))) return;
    char *p = buf;
    while (*p && s_hist_n < PDICT_HIST_MAX) {
        char *nl = strchr(p, '\n');
        if (nl) *nl = '\0';
        if (*p) {
            snprintf(s_hist[s_hist_n], PDICT_HIST_W, "%.39s", p);
            s_hist_n++;
        }
        if (!nl) break;
        p = nl + 1;
    }
    ESP_LOGI(TAG, "hist: %d word(s)", s_hist_n);
}

static void hist_save(void)
{
    char buf[PDICT_HIST_MAX * (PDICT_HIST_W + 1) + 8];
    int o = 0;
    for (int i = 0; i < s_hist_n && o < (int)sizeof(buf) - PDICT_HIST_W - 2; i++)
        o += snprintf(buf + o, sizeof(buf) - (size_t)o, "%s\n", s_hist[i]);
    settings_set_dict_hist(buf);
}

/* 无锁实现（调用方已持锁）；对外只暴露下面带锁的包装。 */
static void hist_push_locked(const char *word);
static int  pdict_hist_count_locked(void);
static int  pdict_hist_fill_locked(void);

void pdict_hist_push(const char *word)
{
    pdict_lock();
    hist_push_locked(word);
    pdict_unlock();
}

int pdict_hist_count(void)
{
    pdict_lock();
    int n = pdict_hist_count_locked();
    pdict_unlock();
    return n;
}

const char *pdict_hist_at(int i)
{
    hist_load();
    return (i >= 0 && i < s_hist_n) ? s_hist[i] : "";
}

int pdict_hist_fill(void)
{
    pdict_lock();
    int n = pdict_hist_fill_locked();
    pdict_unlock();
    return n;
}

bool pdict_hist_mode(void)
{
    pdict_lock();
    bool m = s_hist_mode;
    pdict_unlock();
    return m;
}

static void hist_push_locked(const char *word)
{
    if (!word || !*word) return;
    hist_load();
    int found = -1;
    for (int i = 0; i < s_hist_n; i++)
        if (strcmp(s_hist[i], word) == 0) { found = i; break; }

    int n = s_hist_n;
    if (found < 0) n = (s_hist_n < PDICT_HIST_MAX) ? s_hist_n + 1 : PDICT_HIST_MAX;
    const int last = (found < 0) ? n - 1 : found;
    for (int i = last; i > 0; i--) memcpy(s_hist[i], s_hist[i - 1], PDICT_HIST_W);
    snprintf(s_hist[0], PDICT_HIST_W, "%s", word);
    s_hist_n = n;
    hist_save();
}

static int pdict_hist_count_locked(void)
{
    hist_load();
    return s_hist_n;
}

static int pdict_hist_fill_locked(void)
{
    hist_load();
    s_hit_n = 0;
    s_hist_mode = true;
    for (int i = 0; i < s_hist_n && s_hit_n < DICT_MAX_HITS; i++) {
        snprintf(s_hits[s_hit_n].key, sizeof(s_hits[s_hit_n].key), "%.23s", s_hist[i]);
        s_hits[s_hit_n].off = 0;
        s_hit_n++;
    }
    return s_hit_n;
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static bool df_open(dict_file_t *df)
{
    if (df->fp) return true;
    FILE *f = fopen(df->path, "rb");
    if (!f) return false;
    setvbuf(f, NULL, _IONBF, 0);
    uint8_t h[32];
    if (fread(h, 1, 32, f) != 32 || memcmp(h, "RFD1", 4) != 0) {
        ESP_LOGW(TAG, "%s: bad header", df->path);
        fclose(f);
        return false;
    }
    df->count    = rd32(h + 8);
    df->krec     = rd32(h + 12);
    df->key_off  = rd32(h + 16);
    df->data_off = rd32(h + 20);
    if (df->krec != KREC || df->key_off != 32 || df->count == 0) {
        ESP_LOGW(TAG, "%s: unexpected layout", df->path);
        fclose(f);
        return false;
    }
    df->fp = f;
    df->ok = true;
    ESP_LOGI(TAG, "%s: %u entries", df->path, (unsigned)df->count);
    return true;
}

bool pdict_init(void)
{
    dict_mux_init();
    pdict_lock();
    bool a = df_open(&s_df[DICT_DIR_EN]);
    bool b = df_open(&s_df[DICT_DIR_CN]);
    snprintf(s_status, sizeof(s_status), "en=%u cn=%u",
             (unsigned)(a ? s_df[DICT_DIR_EN].count : 0),
             (unsigned)(b ? s_df[DICT_DIR_CN].count : 0));
    ESP_LOGI(TAG, "init: %s", s_status);
    pdict_unlock();
    return a || b;
}

bool pdict_available(int dir)
{
    if (dir < 0 || dir > 1) return false;
    pdict_lock();
    bool ok = df_open(&s_df[dir]);
    pdict_unlock();
    return ok;
}

const char *dict_status(void)
{
    return s_status;
}

static void pdict_close_locked(int dir);

void pdict_close(int dir)
{
    pdict_lock();
    pdict_close_locked(dir);
    pdict_unlock();
}

static void pdict_close_locked(int dir)
{
    if (dir < 0 || dir > 1) return;
    if (s_df[dir].fp) {
        fclose(s_df[dir].fp);
        s_df[dir].fp = NULL;
    }
    s_df[dir].ok = false;
    s_df[dir].count = 0;
}

static bool pdict_hit_key_locked(int i, char *out, int len);

int pdict_hit_count(void)
{
    pdict_lock();
    int n = s_hit_n;
    pdict_unlock();
    return n;
}

bool pdict_hit_key(int i, char *out, int len)
{
    pdict_lock();
    bool ok = pdict_hit_key_locked(i, out, len);
    pdict_unlock();
    return ok;
}

static bool pdict_hit_key_locked(int i, char *out, int len)
{
    if (i < 0 || i >= s_hit_n || !out || len <= 0) return false;
    snprintf(out, len, "%s", s_hits[i].key);
    return true;
}

/* 读第 i 条的键（20B）与数据偏移。 */
static bool read_krec(dict_file_t *df, uint32_t i, char key[KEYLEN + 1], uint32_t *off)
{
    uint8_t buf[KREC];
    if (fseek(df->fp, (long)(df->key_off + i * df->krec), SEEK_SET) != 0) return false;
    if (fread(buf, 1, KREC, df->fp) != KREC) return false;
    int n = 0;
    while (n < KEYLEN && buf[n]) { key[n] = (char)buf[n]; n++; }
    key[n] = '\0';
    if (off) *off = rd32(buf + KEYLEN);
    return true;
}

static int pdict_search_locked(int dir, const char *q);

int pdict_search(int dir, const char *q)
{
    pdict_lock();
    int n = pdict_search_locked(dir, q);
    pdict_unlock();
    return n;
}

static int pdict_search_locked(int dir, const char *q)
{
    s_hit_n = 0;
    s_hist_mode = false;
    if (dir < 0 || dir > 1) return 0;
    dict_file_t *df = &s_df[dir];
    if (!df_open(df) || !q || !*q) return 0;

    size_t ql = strlen(q);
    if (ql > KEYLEN) ql = KEYLEN;

    /* 二分：找第一个 >= q 的位置（键区已按字节升序）。 */
    uint32_t lo = 0, hi = df->count;
    char key[KEYLEN + 1];
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (!read_krec(df, mid, key, NULL)) return 0;
        if (strcmp(key, q) < 0) lo = mid + 1;
        else                    hi = mid;
    }
    /* 顺扫前缀命中。 */
    for (uint32_t i = lo; i < df->count && s_hit_n < DICT_MAX_HITS; i++) {
        uint32_t off = 0;
        if (!read_krec(df, i, key, &off)) break;
        if (strncmp(key, q, ql) != 0) break;
        snprintf(s_hits[s_hit_n].key, sizeof(s_hits[s_hit_n].key), "%s", key);
        s_hits[s_hit_n].off = off;
        s_hit_n++;
    }
    return s_hit_n;
}

/* 从 off 起逐字节读一段到 dst，遇到 '\0' 结束；返回读到的字段数。 */
static int read_fields(dict_file_t *df, uint32_t off, char *dst, int cap, int max_fields)
{
    if (fseek(df->fp, (long)off, SEEK_SET) != 0) return 0;
    int n = 0, used = 0;
    while (used < cap - 1) {
        int c = fgetc(df->fp);
        if (c == EOF) break;
        if (c == 0) {
            dst[used++] = '\0';
            if (++n >= max_fields) break;
            continue;
        }
        /* ECDICT 释义里用两个字符 "\n" 表示换行，这里就地还原成真换行 */
        dst[used++] = (char)c;
    }
    dst[used < cap ? used : cap - 1] = '\0';
    return n;
}

static bool pdict_open_locked(int dir, int i);

bool pdict_open(int dir, int i)
{
    pdict_lock();
    bool ok = pdict_open_locked(dir, i);
    pdict_unlock();
    return ok;
}

static bool pdict_open_locked(int dir, int i)
{
    if (dir < 0 || dir > 1) return false;
    dict_file_t *df = &s_df[dir];
    if (!df_open(df) || i < 0 || i >= s_hit_n) return false;

    memset(&s_entry, 0, sizeof(s_entry));
    int fields = (dir == DICT_DIR_EN) ? 4 : 3;
    char *dst[4] = { s_entry.word, s_entry.phon, s_entry.body, s_entry.flag };
    int   caps[4] = { (int)sizeof(s_entry.word), (int)sizeof(s_entry.phon),
                      (int)sizeof(s_entry.body), (int)sizeof(s_entry.flag) };

    if (fseek(df->fp, (long)s_hits[i].off, SEEK_SET) != 0) return false;
    for (int f = 0; f < fields; f++) {
        int used = 0;
        int c = 0;
        while (used < caps[f] - 1) {
            c = fgetc(df->fp);
            if (c == EOF || c == 0) break;
            dst[f][used++] = (char)c;
        }
        dst[f][used] = '\0';
        if (c == EOF) break;
    }
    /* "\n" → 真换行（只处理英中释义里最常见的这一种转义）。 */
    for (char *p = s_entry.body; *p; p++) {
        if (p[0] == '\\' && p[1] == 'n') {
            p[0] = '\n';
            memmove(p + 1, p + 2, strlen(p + 2) + 1);
        }
    }
    ESP_LOGI(TAG, "open dir=%d #%d %s", dir, i, s_entry.word);
    pdict_hist_push(s_entry.word);   /* D357：查过的词进历史 */
    return true;
}

const pdict_entry_t *pdict_entry(void)
{
    return &s_entry;
}