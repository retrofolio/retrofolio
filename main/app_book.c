/**
 * @file app_book.c
 * @brief 书架（D343）：SD 纯文本读入 PSRAM、按屏宽折行、按行表分页。
 */
#include "app_book.h"

#include <dirent.h>
#include <sys/stat.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <errno.h>

#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "sd_card.h"
#include "settings_store.h"
#include "nvs_async.h"
#include "app_epub.h"
#include "oled_view.h"      /* D393：epub 首次转换时的下屏"稍等"提示 */
#include "ime.h"            /* D348：py_initial_cp() 取汉字拼音首字母 */

static void toc_free(void);
static void toc_load(const char *txt_path);




#define TAG      "app_book"
#define BOOK_DIR "/sdcard/books"

#define BOOK_POOL (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)

typedef struct {
    uint32_t off;      /* 在 s_txt 里的字节偏移 */
    uint16_t len;      /* 字节数（一行最多 ~200 字节） */
} bline_t;

/* 书目表放 PSRAM：320 本 × (272 路径 + 88 名 + 4 大小 + 4 页码) ≈ 118KB，
   内部 RAM 只剩个位 KB，塞不下。用指针 + 步长访问，等价于原来的二维数组。 */
static char     *s_paths;    /* BOOK_MAX × BOOK_PATH_MAX */
static char     *s_names;    /* BOOK_MAX × BOOK_NAME_MAX  */
static uint32_t *s_size;
static int32_t  *s_page_mem;
static int      s_count;

#define BPATH(i) (s_paths + (size_t)(i) * BOOK_PATH_MAX)
#define BNAME(i) (s_names + (size_t)(i) * BOOK_NAME_MAX)

/* 书目表只在第一次扫描时分配；失败返回 false（书架表现为空表，不影响写作）。 */
static bool book_alloc(void)
{
    if (s_paths) return true;
    s_paths    = heap_caps_calloc(BOOK_MAX, BOOK_PATH_MAX, BOOK_POOL);
    s_names    = heap_caps_calloc(BOOK_MAX, BOOK_NAME_MAX, BOOK_POOL);
    s_size     = heap_caps_calloc(BOOK_MAX, sizeof(uint32_t), BOOK_POOL);
    s_page_mem = heap_caps_calloc(BOOK_MAX, sizeof(int32_t), BOOK_POOL);
    if (!s_paths || !s_names || !s_size || !s_page_mem) {
        ESP_LOGE(TAG, "book table alloc failed (%u B)",
                 (unsigned)(BOOK_MAX * (BOOK_PATH_MAX + BOOK_NAME_MAX)));
        if (s_paths)    { free(s_paths);    s_paths = NULL; }
        if (s_names)    { free(s_names);    s_names = NULL; }
        if (s_size)     { free(s_size);     s_size = NULL; }
        if (s_page_mem) { free(s_page_mem); s_page_mem = NULL; }
        return false;
    }
    return true;
}

static char    *s_txt;
static uint32_t s_len;
static bline_t *s_lines;
static int      s_nlines;
static int      s_cur_idx = -1;
static int      s_page;

static char     s_status[96];

/* D358：正文起点（跳过 BOM 后的第一个字节），段首判定要用。 */
static uint32_t s_body_start;

/* ── 阅读进度（D344）：NVS 里一串 "文件名=页码;"，按文件名匹配 ───────────────── */
#define BM_BUF 512
static char    s_bm[BM_BUF];
static bool    s_bm_loaded;
static bool    s_bm_dirty;
static bool    s_bm_busy;      /* 已排队一次写，等 worker 写完再允许改 s_bm */
static int64_t s_bm_save_us;

/* UI 任务跑在 PSRAM 栈上，直接写 NVS 会踩 cache-disable 断言，所以真正落盘交给
   nvs_async 的内部栈小任务；同理读 NVS 也只能在主任务里做（开机时调 bm_load）。 */
/* 不在这条路径上开 512B 栈缓冲：这个 worker 的栈只有 4KB，NVS 自己还要吃一截。
   UI 侧在 s_bm_busy 期间不会改 s_bm，所以直接拿它写是安全的。 */
static void bm_save_now(void)
{
    if (s_bm[0]) settings_set_bookmarks(s_bm);
    s_bm_busy = false;
}

static void bm_load(void)
{
    if (s_bm_loaded) return;
    s_bm_loaded = true;
    if (!settings_get_bookmarks(s_bm, sizeof(s_bm))) s_bm[0] = '\0';
    ESP_LOGI(TAG, "bm: loaded %u bytes", (unsigned)strlen(s_bm));
}

/* 当前打开的书对应的文件名（带扩展名，兼作进度键）。 */
static const char *cur_file(void)
{
    if (s_cur_idx < 0 || s_cur_idx >= s_count) return "";
    const char *p = strrchr(BPATH(s_cur_idx), '/');
    return p ? p + 1 : BPATH(s_cur_idx);
}

static int bm_lookup(const char *name)
{
    bm_load();
    if (!name || !*name) return 0;
    const size_t nl = strlen(name);
    const char *p = s_bm;
    while (*p) {
        const char *eq = strchr(p, '=');
        const char *semi = eq ? strchr(eq, ';') : NULL;
        if (!eq || !semi) break;
        if ((size_t)(eq - p) == nl && memcmp(p, name, nl) == 0) return atoi(eq + 1);
        p = semi + 1;
    }
    return 0;
}

/* D359：读进度条目里 "/" 后的总页数；老格式（只有页码）返回 0。 */
static int bm_pages_lookup(const char *name)
{
    bm_load();
    if (!name || !*name) return 0;
    const size_t nl = strlen(name);
    const char *p = s_bm;
    while (*p) {
        const char *eq = strchr(p, '=');
        const char *semi = eq ? strchr(eq, ';') : NULL;
        if (!eq || !semi) break;
        if ((size_t)(eq - p) == nl && memcmp(p, name, nl) == 0) {
            const char *sl = strchr(eq + 1, '/');
            if (!sl || sl > semi) return 0;
            return atoi(sl + 1);
        }
        p = semi + 1;
    }
    return 0;
}

/* 把这本书的页码写进进度串（同名条目覆盖，排到最前），整串落 NVS。
   D359：条目格式扩成 "文件名=页码/总页;"——总页数只有书打开时才知道，
   存下来书架列表才能画进度条；旧固件 atoi 只读前面的页码，向后兼容。 */
static void bm_store(const char *name, int page, int pages)
{
    if (!name || !*name) return;
    if (strchr(name, '=') || strchr(name, ';')) return;   /* 文件名带分隔符就不记，免得串坏掉 */
    bm_load();
    if (s_bm_busy) return;              /* 上一次还没写完，等 1.5s 防抖下一轮再说 */
    char tmp[BM_BUF];
    int o = snprintf(tmp, sizeof(tmp), "%s=%d/%d;", name, page, pages > 0 ? pages : 0);
    if (o <= 0 || o >= (int)sizeof(tmp)) return;
    const size_t nl = strlen(name);
    const char *p = s_bm;
    while (*p) {
        const char *eq = strchr(p, '=');
        const char *semi = eq ? strchr(eq, ';') : NULL;
        if (!eq || !semi) break;
        const bool same = ((size_t)(eq - p) == nl) && memcmp(p, name, nl) == 0;
        if (!same) {
            const int len = (int)(semi + 1 - p);
            if (o + len < (int)sizeof(tmp) - 1) {
                memcpy(tmp + o, p, (size_t)len);
                o += len;
            }
        }
        p = semi + 1;
    }
    tmp[o] = '\0';
    if (strcmp(tmp, s_bm) == 0) return;
    memcpy(s_bm, tmp, (size_t)o + 1);
    s_bm_save_us = esp_timer_get_time();
    s_bm_busy = true;
    if (!nvs_async_post(bm_save_now)) s_bm_busy = false;
}

/* 翻页频繁时不每次都写 flash：1.5s 内的改动先攒着，退出阅读时补写。 */
static void bm_flush(void)
{
    if (!s_bm_dirty) return;
    if (s_cur_idx < 0 || s_cur_idx >= s_count) { s_bm_dirty = false; return; }
    bm_store(cur_file(), s_page, book_pages());
    s_bm_dirty = false;
}

static void bm_touch(void)
{
    s_bm_dirty = true;
    if (esp_timer_get_time() - s_bm_save_us > 1500000) bm_flush();
}

/* D355：删书时把它的进度条目从串里摘掉（book_delete 用）。 */
static void bm_forget(const char *name)
{
    if (!name || !*name) return;
    bm_load();
    if (s_bm_busy) return;
    char tmp[BM_BUF];
    int o = 0;
    const int nl = (int)strlen(name);
    const char *p = s_bm;
    while (*p) {
        const char *eq = strchr(p, '=');
        const char *semi = eq ? strchr(eq, ';') : NULL;
        if (!eq || !semi) break;
        const bool same = ((int)(eq - p) == nl) && memcmp(p, name, (size_t)nl) == 0;
        if (!same) {
            const int len = (int)(semi + 1 - p);
            if (o + len < (int)sizeof(tmp) - 1) {
                memcpy(tmp + o, p, (size_t)len);
                o += len;
            }
        }
        p = semi + 1;
    }
    tmp[o] = '\0';
    if (strcmp(tmp, s_bm) == 0) return;
    memcpy(s_bm, tmp, (size_t)o + 1);
    s_bm_save_us = esp_timer_get_time();
    s_bm_busy = true;
    if (!nvs_async_post(bm_save_now)) s_bm_busy = false;
}

/* ── UTF-8 ───────────────────────────────────────────────────────────── */

static int u8_next(const char *s, int i, uint32_t *cp)
{
    const unsigned char *p = (const unsigned char *)s + i;
    unsigned c = p[0];
    if (c < 0x80) { *cp = c; return i + 1; }
    int n;
    uint32_t v;
    if ((c & 0xE0) == 0xC0)      { n = 1; v = c & 0x1F; }
    else if ((c & 0xF0) == 0xE0) { n = 2; v = c & 0x0F; }
    else if ((c & 0xF8) == 0xF0) { n = 3; v = c & 0x07; }
    else                         { *cp = 0xFFFD; return i + 1; }
    for (int k = 1; k <= n; k++) {
        if ((p[k] & 0xC0) != 0x80) { *cp = 0xFFFD; return i + 1; }
        v = (v << 6) | (p[k] & 0x3F);
    }
    *cp = v;
    return i + n + 1;
}

/* 按字符边界拷贝（不切断多字节），超长直接截断。 */
static void copy_utf8(char *dst, int cap, const char *src)
{
    int o = 0;
    for (const char *p = src; *p; ) {
        uint32_t cp;
        int nb = u8_next(p, 0, &cp);
        if (o + nb >= cap) break;
        memcpy(dst + o, p, (size_t)nb);
        o += nb;
        p += nb;
    }
    dst[o] = '\0';
}

/* ── 折行 ───────────────────────────────────────────────────────────── */

static void emit_line(uint32_t off, uint32_t len)
{
    if (s_nlines >= (int)BOOK_MAX_LINES) return;
    s_lines[s_nlines].off = off;
    s_lines[s_nlines].len = (uint16_t)(len > 0xFFFFu ? 0xFFFFu : len);
    s_nlines++;
}

/* 不许出现在行首的标点。断行落在这些字符前时，把上一行末字一并推到下一行。 */
static bool no_start_cp(uint32_t cp)
{
    switch (cp) {
    case 0x3002: case 0xFF0C: case 0x3001: case 0xFF1B: case 0xFF1A:
    case 0xFF1F: case 0xFF01: case 0x300D: case 0x300F: case 0x3009:
    case 0x300B: case 0xFF09: case 0x201D: case 0x2019: case 0x2026:
    case 0xFF5E: case 0x00B7:
    case '.': case ',': case '!': case '?': case ':': case ';': case ')':
        return true;
    default:
        return false;
    }
}

static bool no_start_at(uint32_t at)
{
    if (at >= s_len) return false;
    uint32_t cp = 0;
    u8_next(s_txt, (int)at, &cp);
    return no_start_cp(cp);
}

/* D358：不许留在行尾的字符（开引号/开括号类）。断行正好落在它们后面时，
   把这一个字符单独推到下一行，免得行尾吊着一个空半边。 */
static bool no_end_cp(uint32_t cp)
{
    switch (cp) {
    case 0x201C: case 0x2018:            /* “ ‘ */
    case 0x300C: case 0x300E:            /* 「 『 */
    case 0x300A: case 0x3008:            /* 《 〈 */
    case 0x3010: case 0x3014:            /* 【 〔 */
    case 0xFF08: case '(':
        return true;
    default:
        return false;
    }
}

/* D358：ASCII 词字符（英文不拆词用；数字算同一类，避免 2026 被切断）。 */
static bool is_word_ch(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '\'' ;
}

/* D358：段首缩进两字宽。 */
#define BOOK_INDENT_W (2 * BOOK_CJK_W)

/* 行首是否已经自带空白（半角空格或全角空格 U+3000）。 */
static bool starts_with_ws(uint32_t off)
{
    if (off >= s_len) return false;
    const unsigned char c = (unsigned char)s_txt[off];
    if (c == ' ') return true;
    if (c == 0xE3 && off + 2 < s_len &&
        (unsigned char)s_txt[off + 1] == 0x80 &&
        (unsigned char)s_txt[off + 2] == 0x80) return true;
    return false;
}

/* 该偏移是否是一个段落的首行、且需要替它补缩进（原文自己缩过的就不补）。 */
static bool para_first_at(uint32_t off)
{
    const bool first = (off == s_body_start) || (off > 0 && s_txt[off - 1] == '\n');
    if (!first) return false;
    return !starts_with_ws(off);
}

/* 一遍扫完整个缓冲：按 BOOK_TEXT_W 像素宽断行，英文优先断在空格上（不切单词），
   中文断行避开行首标点（禁则）。 */
static void layout(void)
{
    s_nlines = 0;
    uint32_t i = 0;
    if (s_len >= 3 && (unsigned char)s_txt[0] == 0xEF &&
        (unsigned char)s_txt[1] == 0xBB && (unsigned char)s_txt[2] == 0xBF) {
        i = 3;                                   /* 跳过 BOM */
    }
    s_body_start = i;
    while (i < s_len && s_nlines < (int)BOOK_MAX_LINES) {
        char c = s_txt[i];
        if (c == '\r') { i++; continue; }
        if (c == '\n') { emit_line(i, 0); i++; continue; }

        /* D358：段首行让出两字缩进，可用宽度相应变窄。 */
        const int maxw = BOOK_TEXT_W - (para_first_at(i) ? BOOK_INDENT_W : 0);

        uint32_t ls = i, j = i, sp = 0, sp_found = 0;
        int w = 0;
        while (j < s_len) {
            char ch = s_txt[j];
            if (ch == '\n' || ch == '\r') break;
            uint32_t cp;
            int nj = u8_next(s_txt, j, &cp);
            int cw = (cp < 0x80) ? BOOK_ASC_W : BOOK_CJK_W;
            if (w + cw > maxw) break;
            if (ch == ' ') { sp = j; sp_found = 1; }
            w += cw;
            j = nj;
        }

        /* 禁则①：断点落在标点上时，退一个字符，让标点跟着前一个字走。 */
        for (int guard = 0; guard < 3 && j < s_len; guard++) {
            char nch = s_txt[j];
            if (nch == '\n' || nch == '\r' || nch == ' ') break;
            if (!no_start_at(j)) break;
            uint32_t k = ls, prev = ls;
            while (k < j) { prev = k; k = (uint32_t)u8_next(s_txt, (int)k, &(uint32_t){0}); }
            if (prev <= ls) break;               /* 整行只剩一个字，算了 */
            j = prev;
        }
        uint32_t le = j;
        bool eat_sp = false;
        if (j < s_len && s_txt[j] != '\n' && s_txt[j] != '\r' && sp_found && sp > ls && sp < j) {
            le = sp;                             /* 断在最后一个空格，把整词留给下一行 */
            eat_sp = true;
        }
        /* 禁则②（D358）：英文不拆词——断点夹在词中间时退回词首；整行只有一个
           超长单词时不退（否则无限短行）。 */
        if (!eat_sp && le > ls && le < s_len &&
            is_word_ch(s_txt[le]) && is_word_ch(s_txt[le - 1])) {
            uint32_t k = le;
            while (k > ls && is_word_ch(s_txt[k - 1])) k--;
            if (k > ls) { le = k; eat_sp = false; }
        }
        /* 禁则③（D358）：行尾不许吊着开引号/开括号，把这一个字符推到下一行。 */
        if (le > ls + 1) {
            uint32_t k = ls, prev = ls;
            while (k < le) { prev = k; k = (uint32_t)u8_next(s_txt, (int)k, &(uint32_t){0}); }
            uint32_t cp = 0;
            u8_next(s_txt, (int)prev, &cp);
            if (no_end_cp(cp) && prev > ls) { le = prev; eat_sp = false; }
        }
        uint32_t te = le;
        while (te > ls && s_txt[te - 1] == ' ') te--;
        emit_line(ls, te - ls);

        if (eat_sp) {
            i = le + 1;                          /* 断行处的空格吃掉 */
        } else if (j < s_len && s_txt[j] == '\n') {
            i = j + 1;                           /* 这一行本来就以换行为界：吃掉它，别多算一个空行 */
        } else {
            i = le;                              /* 禁则退回/宽度断行：从断点原样续上，不丢字 */
        }
        if (i <= ls) i = ls + 1;                 /* 保险：绝不原地打转 */
    }
}

/* ── 书目 ───────────────────────────────────────────────────────────── */

static bool ext_ok(const char *n)
{
    const char *dot = strrchr(n, '.');
    if (!dot) return false;
    /* .epu = 8.3 短名把扩展名截成了三字符（老卡/非 Unicode 拷贝工具常见） */
    return !strcasecmp(dot, ".txt") || !strcasecmp(dot, ".md") ||
           !strcasecmp(dot, ".epub") || !strcasecmp(dot, ".epu");
}

static bool is_epub_path(const char *p)
{
    const char *dot = strrchr(p, '.');
    if (!dot) return false;
    if (dot > p) {                       /* 前面是 '/' 说明没扩展名 */
        const char *slash = strrchr(p, '/');
        if (slash && dot == slash + 1) return false;
    }
    return !strcasecmp(dot, ".epub") || !strcasecmp(dot, ".epu");
}

/* ── D362：epub 后台预转换 ──────────────────────────────────────────────
   以前第一次打开 epub 才现场解压 + 抽正文，几百章的书要在书架上干等十几秒
   （屏幕不动，像是死机）。改成：书架页停手 5 秒后起一个低优先级任务，把
   还没有缓存的 epub 一本本转好（.cache/<名>.txt + .toc），之后打开就是秒开。

   转换要吃 ~4.6MB PSRAM（正文 3MB + 单章 1MB + OPF/ZIP 各 512KB），所以：
   ① 只在一本书都没打开时跑；② 用户一按键就停；③ 和 book_open 共用一把锁，
      不会两路同时写同一个 .cache 文件。 */
static SemaphoreHandle_t s_ep_lock;
static volatile bool s_pc_run;      /* 后台任务在跑 */
static volatile bool s_pc_stop;     /* 外部请求停 */
static int s_pc_done;               /* 本次上电已转好本数 */
int  book_preconv_done(void) { return s_pc_done; }

static int epub_convert(const char *src, char *out, int cap)
{
    if (!s_ep_lock) s_ep_lock = xSemaphoreCreateMutex();
    if (s_ep_lock) xSemaphoreTake(s_ep_lock, portMAX_DELAY);
    const int rc = epub_prepare(src, out, cap);
    if (s_ep_lock) xSemaphoreGive(s_ep_lock);
    return rc;
}

/* epub 缓存是否已就绪：判定交给 app_epub（存在 + 侧车排版版本匹配），
   D363 起老版本的缓存在这里就算"没就绪"，预转换会把它重排一次。 */
static bool cache_ready(const char *epub_path, char *txt_out, int cap)
{
    const char *slash = strrchr(epub_path, '/');
    const char *base = slash ? slash + 1 : epub_path;
    char noext[120];
    snprintf(noext, sizeof(noext), "%.119s", base);
    char *dot = strrchr(noext, '.');
    if (dot) *dot = '\0';
    const int n = snprintf(txt_out, (size_t)cap, BOOK_DIR "/.cache/%s.txt", noext);
    if (n <= 0 || n >= cap) return false;
    return epub_cache_ok(txt_out);
}

static void book_preconv_task(void *arg)
{
    (void)arg;
    char *cache = (char *)heap_caps_malloc(BOOK_PATH_MAX + 16, BOOK_POOL);
    if (!cache) { s_pc_run = false; vTaskDelete(NULL); return; }
    int n = 0;
    bool stopped = false;
    for (int i = 0; i < s_count; i++) {
        if (s_pc_stop) { stopped = true; break; }
        if (!is_epub_path(BPATH(i))) continue;
        if (cache_ready(BPATH(i), cache, BOOK_PATH_MAX + 16)) continue;
        const int64_t t0 = esp_timer_get_time();
        const int rc = epub_convert(BPATH(i), cache, BOOK_PATH_MAX + 16);
        ESP_LOGI(TAG, "preconv %s: rc=%d %lldms", BNAME(i), rc,
                 (long long)((esp_timer_get_time() - t0) / 1000));
        if (rc == 0) { s_pc_done++; n++; }
        if (s_pc_done >= 8) break;      /* 一次上电最多 8 本，别把 SD 一直在读 */
        vTaskDelay(pdMS_TO_TICKS(400));
    }
    /* 整轮扫完（不是被占键打断）就封顶：否则 poll 每 5s 又会把任务拉起来空转。 */
    if (!stopped) s_pc_done = 8;
    ESP_LOGI(TAG, "preconv done: %d books this boot%s", n, stopped ? " (stopped)" : "");
    free(cache);
    s_pc_run = false;
    vTaskDelete(NULL);
}

/* 主循环调用：in_list = 正停在书架列表页；idle_ms = 距上次按键多久。
   条件满足就开始预转，页面离开或用户按键就让它收手。 */
void book_preconv_poll(bool in_list, uint32_t idle_ms)
{
    if (s_pc_run) {
        if (!in_list || idle_ms < 1500) s_pc_stop = true;
        return;
    }
    if (s_pc_stop) s_pc_stop = false;   /* 上一轮的停止请求已消费 */
    if (!in_list || idle_ms < 5000) return;
    if (book_opened()) return;
    if (s_pc_done >= 8) return;
    s_pc_run = true;
    s_pc_stop = false;
    /* 栈 6KB 放 PSRAM：转换链里只有 sprintf/stat 这类小栈函数。prio 1 = 和主循环平级，
       CPU1 上跑，按键渲染不会被它挤掉。 */
    if (xTaskCreatePinnedToCoreWithCaps(book_preconv_task, "book_preconv", 6144, NULL, 1, NULL, 1,
                                        BOOK_POOL) != pdPASS) {
        s_pc_run = false;
        ESP_LOGW(TAG, "preconv task create failed");
        return;
    }
    ESP_LOGI(TAG, "preconv start");
}

/* 书目排序：英文不分大小写、中文按 UTF-8 字节序。
   FAT 的 readdir 顺序是目录项顺序，270 本书混着中英文基本找不到，
   排一次（≤320 条，插入排序够用）比加一套搜索 UI 划算。 */
/* D355：书架排序模式（0 名称升序 · 1 大小降序 · 2 最近阅读）。
   最近阅读的次序直接取进度串 s_bm 的条目顺序，不另存历史。 */
static int s_sort_mode;

static int recent_rank_path(const char *path)
{
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    const int bl = (int)strlen(base);
    bm_load();
    const char *p = s_bm;
    int r = 0;
    while (*p) {
        const char *eq = strchr(p, '=');
        const char *semi = eq ? strchr(eq, ';') : NULL;
        if (!eq || !semi) break;
        if ((int)(eq - p) == bl && memcmp(p, base, (size_t)bl) == 0) return r;
        r++;
        p = semi + 1;
    }
    return 100000;                      /* 没读过的排最后 */
}

/* a 是否应排在 b 之前。同档再按名称，保证结果稳定可预期。 */
static bool entry_before(const char *pa, const char *na, uint32_t sa,
                         const char *pb, const char *nb, uint32_t sb)
{
    if (s_sort_mode == 1) {
        if (sa != sb) return sa > sb;
    } else if (s_sort_mode == 2) {
        const int ra = recent_rank_path(pa), rb = recent_rank_path(pb);
        if (ra != rb) return ra < rb;
    }
    return strcasecmp(na, nb) < 0;
}

static void sort_books(void)
{
    if (s_count < 2) return;
    char *tmp = heap_caps_malloc(BOOK_PATH_MAX + BOOK_NAME_MAX, BOOK_POOL);
    if (!tmp) return;                    /* 排不了就保持原顺序，不影响打开 */
    char *tp = tmp;
    char *tn = tmp + BOOK_PATH_MAX;
    for (int i = 1; i < s_count; i++) {
        memcpy(tp, BPATH(i), BOOK_PATH_MAX);
        memcpy(tn, BNAME(i), BOOK_NAME_MAX);
        const uint32_t sz = s_size[i];
        int j = i - 1;
        while (j >= 0 && !entry_before(BPATH(j), BNAME(j), s_size[j], tp, tn, sz)) {
            memcpy(BPATH(j + 1), BPATH(j), BOOK_PATH_MAX);
            memcpy(BNAME(j + 1), BNAME(j), BOOK_NAME_MAX);
            s_size[j + 1] = s_size[j];
            j--;
        }
        memcpy(BPATH(j + 1), tp, BOOK_PATH_MAX);
        memcpy(BNAME(j + 1), tn, BOOK_NAME_MAX);
        s_size[j + 1] = sz;
    }
    free(tmp);
}

/* 开机准备目录：先 opendir 探活；打不开说明 SD 上那条目录项不可用（半写/同名/簇链坏），
   先 remove 再重建，重建完再探一次，结果写日志。
   放在主任务里做：httpd 任务里 mkdir 这块板回过 EIO(5)，主任务一直正常。 */
void book_boot_init(void)
{
    bm_load();                  /* 读 NVS 只能在这里（主任务，内部栈）做一次 */
    if (!sd_card_mounted()) {
        ESP_LOGW(TAG, "boot: sd not mounted");
        return;
    }
    DIR *d = opendir(BOOK_DIR);
    if (d) {
        closedir(d);
        ESP_LOGI(TAG, "boot: %s ready", BOOK_DIR);
        return;
    }
    const int e1 = errno;
    /* 绝不 remove 这个目录：那是删目录项，挂在里面的书会当场“消失”（FAT 上只剩
       孤儿簇，得靠 PC 上 chkdsk 捡回来）。opendir 偶发失败多半是卡忙/挂载抖动，
       补建目录（已存在就忽略）再探一次就够了。 */
    const int m = mkdir(BOOK_DIR, 0777);
    const int e3 = errno;
    d = opendir(BOOK_DIR);
    ESP_LOGW(TAG, "boot: %s opendir failed (errno=%d); mkdir=%d errno=%d; recheck=%d",
             BOOK_DIR, e1, m, m == 0 ? 0 : e3, d ? 1 : 0);
    if (d) closedir(d);
}

int book_scan(void)
{
    s_count = 0;
    if (!sd_card_mounted()) {
        ESP_LOGW(TAG, "scan: sd not mounted");
        return 0;
    }
    DIR *d = opendir(BOOK_DIR);
    if (!d) {
        /* 同样只补建、不删：卡忙时 opendir 会失败，删目录等于把书弄丢。 */
        mkdir(BOOK_DIR, 0777);
        ESP_LOGW(TAG, "scan: %s opendir failed (errno=%d), mkdir retried", BOOK_DIR, errno);
        return 0;
    }
    struct dirent *e;
    if (!book_alloc()) { closedir(d); return 0; }
    while ((e = readdir(d)) != NULL && s_count < BOOK_MAX) {
        if (e->d_name[0] == '.') continue;
        if (!ext_ok(e->d_name)) continue;
        /* 手拼路径（不用 snprintf 拼 %s，GCC 的 format-truncation 会把它当错误）；
           名字超长才跳过，不产生半截路径。 */
        const int dlen = (int)strlen(BOOK_DIR);
        const int nlen = (int)strlen(e->d_name);
        if (dlen + 1 + nlen + 1 > BOOK_PATH_MAX) {
            ESP_LOGW(TAG, "skip long name: %s", e->d_name);
            continue;
        }
        char *path = BPATH(s_count);
        memcpy(path, BOOK_DIR, (size_t)dlen);
        path[dlen] = '/';
        memcpy(path + dlen + 1, e->d_name, (size_t)nlen + 1);
        struct stat st;
        if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) continue;

        copy_utf8(BNAME(s_count), BOOK_NAME_MAX, e->d_name);
        char *dot = strrchr(BNAME(s_count), '.');
        if (dot) *dot = '\0';
        if (BNAME(s_count)[0] == '\0')
            copy_utf8(BNAME(s_count), BOOK_NAME_MAX, e->d_name);
        s_size[s_count] = (uint32_t)st.st_size;
        s_count++;
    }
    closedir(d);
    sort_books();
    ESP_LOGI(TAG, "scan: %d book(s) in %s", s_count, BOOK_DIR);
    for (int k = 0; k < s_count && k < 12; k++) {
        ESP_LOGI(TAG, "  [%d] %s (%u B)", k, BNAME(k), (unsigned)s_size[k]);
    }
    return s_count;
}

int book_count(void)            { return s_count; }
int book_size(int i)            { return (i >= 0 && i < s_count) ? (int)s_size[i] : 0; }

/* D355：循环切换排序模式并重排当前书目表，返回新模。 */
int book_sort_cycle(void)
{
    s_sort_mode = (s_sort_mode + 1) % 3;
    sort_books();
    ESP_LOGI(TAG, "sort -> %d", s_sort_mode);
    return s_sort_mode;
}

int book_sort_mode(void)        { return s_sort_mode; }

const char *book_name(int i)
{
    return (i >= 0 && i < s_count) ? BNAME(i) : "";
}

/* ── 打开 / 分页 ────────────────────────────────────────────────────── */

void book_close(void)
{
    bm_flush();                 /* 退出阅读前把攒着的页码落 NVS */
    if (s_lines) { free(s_lines); s_lines = NULL; }
    if (s_txt)   { free(s_txt);   s_txt = NULL; }
    toc_free();
    s_len = 0;
    s_nlines = 0;
    s_cur_idx = -1;
    s_page = 0;
}

bool book_open(int i)
{
    book_close();
    if (i < 0 || i >= s_count) return false;
    if (!book_alloc()) return false;

    /* .epub 先转成缓存 txt（/sdcard/books/.cache/<名>.txt，已存在就直接用） */
    const char *open_path = BPATH(i);
    if (is_epub_path(BPATH(i))) {
        /* D362：先叫停后台预转换，再走同一把锁——否则可能两路同时写同一个 .cache。 */
        s_pc_stop = true;
        /* 缓存路径 = ".cache/" + 最长 255 字节长名 + ".txt"，静态 288 字节够；
           放 PSRAM 里省内部 RAM（这个函数会被 UI 任务反复调）。 */
        static char *cache_path;
        if (!cache_path) {
            cache_path = heap_caps_malloc(BOOK_PATH_MAX + 16, BOOK_POOL);
            if (!cache_path) {
                ESP_LOGE(TAG, "cache path alloc failed");
                return false;
            }
        }
        /* D393：缓存没就绪时这次要现场解压，先在下屏把话说清楚。 */
        {
            char probe[BOOK_PATH_MAX + 16];
            if (!cache_ready(BPATH(i), probe, (int)sizeof(probe)))
                oled_view_notice2("首次打开，正在转换", "书较大时请等一会儿");
        }
        if (epub_convert(BPATH(i), cache_path, BOOK_PATH_MAX + 16) == 0) {
            open_path = cache_path;
        } else {
            ESP_LOGE(TAG, "epub convert failed: %s", BPATH(i));
            return false;
        }
    }

    FILE *f = fopen(open_path, "rb");
    if (!f) {
        ESP_LOGE(TAG, "open %s failed errno=%d", open_path, errno);
        return false;
    }
    const int frc = fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    const int ferr = errno;
    fseek(f, 0, SEEK_SET);
    if (sz <= 0) {
        struct stat ds;
        const int dst = stat(open_path, &ds);
        fclose(f);
        ESP_LOGW(TAG, "open %s: empty (fseek=%d ftell=%ld errno=%d stat=%d size=%ld)",
                 open_path, frc, sz, ferr, dst, dst == 0 ? (long)ds.st_size : -1L);
        return false;
    }
    if (sz > BOOK_MAX_BYTES) {
        ESP_LOGW(TAG, "open %s: %ld B > cap, truncated", BPATH(i), sz);
        sz = BOOK_MAX_BYTES;
    }
    s_txt = (char *)heap_caps_malloc((size_t)sz + 1, BOOK_POOL);
    if (!s_txt) {
        fclose(f);
        ESP_LOGE(TAG, "psram alloc %ld B failed", sz);
        return false;
    }
    size_t rd = fread(s_txt, 1, (size_t)sz, f);
    fclose(f);
    s_txt[rd] = '\0';
    s_len = (uint32_t)rd;

    /* CRLF 归一：把 '\r' 全部去掉。不归一的话 "\r\n" 会被读成"换行 + 空行"，
       每个段落后面都会多出一行空白。老 Mac 的孤立 '\r' 也一并按换行处理。 */
    {
        uint32_t w = 0;
        for (uint32_t r = 0; r < s_len; r++) {
            char c = s_txt[r];
            if (c == '\r') {
                if (r + 1 < s_len && s_txt[r + 1] == '\n') continue;  /* CRLF：丢掉 CR */
                c = '\n';                                             /* 孤立 CR：当换行 */
            }
            s_txt[w++] = c;
        }
        s_len = w;
        s_txt[w] = '\0';
    }

    s_lines = (bline_t *)heap_caps_malloc(sizeof(bline_t) * BOOK_MAX_LINES, BOOK_POOL);
    if (!s_lines) {
        ESP_LOGE(TAG, "psram alloc line table failed");
        book_close();
        return false;
    }
    layout();
    if (s_nlines == 0) emit_line(0, 0);
    toc_load(open_path);        /* epub 才有 <缓存>.toc；txt 书 toc 为 0 章 */

    s_cur_idx = i;
    int pages = book_pages();
    if (s_page_mem[i] <= 0) {
        const int pg = bm_lookup(cur_file());      /* 本次开机第一次翻这本，取 NVS 里的进度 */
        if (pg > 0) s_page_mem[i] = pg;
    }
    s_page = s_page_mem[i];
    if (s_page >= pages) s_page = pages - 1;
    if (s_page < 0) s_page = 0;

    ESP_LOGI(TAG, "open [%d] %s: %u B, %d lines, %d pages, resume p%d",
             i, BNAME(i), (unsigned)s_len, s_nlines, pages, s_page + 1);
    return true;
}

bool book_opened(void)          { return s_txt != NULL; }

const char *book_open_name(void)
{
    return (s_cur_idx >= 0 && s_cur_idx < s_count) ? BNAME(s_cur_idx) : "";
}

int book_pages(void)
{
    if (s_nlines <= 0) return 1;
    return (s_nlines + BOOK_ROWS - 1) / BOOK_ROWS;
}

int book_page(void)             { return s_page; }

void book_page_set(int p)
{
    int pages = book_pages();
    if (p < 0) p = 0;
    if (p >= pages) p = pages - 1;
    const bool moved = (p != s_page);
    s_page = p;
    if (s_cur_idx >= 0 && s_cur_idx < s_count) s_page_mem[s_cur_idx] = p;
    if (moved) bm_touch();
}

int book_line(int page, int row, char *out, int cap)
{
    if (!out || cap <= 0) return -1;
    out[0] = '\0';
    if (!s_txt || !s_lines) return -1;
    if (page < 0 || row < 0 || row >= BOOK_ROWS) return -1;
    int idx = page * BOOK_ROWS + row;
    if (idx < 0 || idx >= s_nlines) return -1;
    const bline_t *b = &s_lines[idx];
    int n = (int)b->len;
    if (n > cap - 1) n = cap - 1;
    memcpy(out, s_txt + b->off, (size_t)n);
    out[n] = '\0';
    return n;
}

/* D358：该行是否为段落首行且要补两字缩进（折行与渲染都按这一个口径）。 */
bool book_line_para(int page, int row)
{
    if (!s_txt || !s_lines) return false;
    if (page < 0 || row < 0 || row >= BOOK_ROWS) return false;
    const int idx = page * BOOK_ROWS + row;
    if (idx < 0 || idx >= s_nlines) return false;
    return para_first_at(s_lines[idx].off);
}

/* D359：第 i 本的阅读进度百分比：0 = 还没读（画空条），1..100 = 已读到第几页，
   -1 = 有页码但没有总页数（老格式条目，画不出比例就不画）。 */
int book_progress_pct(int i)
{
    if (i < 0 || i >= s_count) return -1;
    const char *p = strrchr(BPATH(i), '/');
    const char *base = p ? p + 1 : BPATH(i);
    const int pages = bm_pages_lookup(base);
    const int page  = bm_lookup(base);
    if (pages <= 0) return page > 0 ? -1 : 0;
    int pct = (page + 1) * 100 / pages;
    if (pct < 1) pct = 1;
    if (pct > 100) pct = 100;
    return pct;
}

/* D369：第 i 本读到第几页 → "12/86"；只有页码就 "12"；没读过写空串。 */
void book_progress_text(int i, char *buf, int cap)
{
    if (!buf || cap <= 0) return;
    buf[0] = '\0';
    if (i < 0 || i >= s_count) return;
    const char *p = strrchr(BPATH(i), '/');
    const char *base = p ? p + 1 : BPATH(i);
    const int pages = bm_pages_lookup(base);
    const int page  = bm_lookup(base);
    if (pages > 0 && page >= 0) {
        int cur = page + 1;
        if (cur > pages) cur = pages;
        snprintf(buf, (size_t)cap, "%d/%d", cur, pages);
    } else if (page > 0) {
        snprintf(buf, (size_t)cap, "%d", page + 1);
    }
}

const char *book_status(void)
{
    snprintf(s_status, sizeof(s_status), "books=%d open=%d lines=%d pages=%d page=%d",
             s_count, s_cur_idx, s_nlines, book_pages(), s_page + 1);
    return s_status;
}

/* ── D348：正在阅读 ───────────────────────────────────────────────────
   进度串 bkmk 的条目顺序就是"最近读过"的顺序（每次翻页 bm_store 会把该书
   移到最前），所以最近列表直接按进度串顺序回查书目表，不额外存一份历史。 */

static int find_by_file(const char *file, int flen)
{
    for (int i = 0; i < s_count; i++) {
        const char *p = strrchr(BPATH(i), '/');
        const char *base = p ? p + 1 : BPATH(i);
        if ((int)strlen(base) == flen && memcmp(base, file, (size_t)flen) == 0) return i;
    }
    return -1;
}

int book_recent_count(void)
{
    bm_load();
    int n = 0;
    const char *p = s_bm;
    while (*p) {
        const char *eq = strchr(p, '=');
        const char *semi = eq ? strchr(eq, ';') : NULL;
        if (!eq || !semi) break;
        if (find_by_file(p, (int)(eq - p)) >= 0) n++;
        p = semi + 1;
    }
    return n;
}

int book_recent_at(int k)
{
    if (k < 0) return -1;
    bm_load();
    int n = 0;
    const char *p = s_bm;
    while (*p) {
        const char *eq = strchr(p, '=');
        const char *semi = eq ? strchr(eq, ';') : NULL;
        if (!eq || !semi) break;
        const int idx = find_by_file(p, (int)(eq - p));
        if (idx >= 0 && n++ == k) return idx;
        p = semi + 1;
    }
    return -1;
}

/* ── D348：拼音检索 ───────────────────────────────────────────────────
   首字母来自内置 24x24 字库自带的 cjk16_pyid（字→音节），不额外背表。
   查询串只收小写字母和数字，逐字匹配「首字母序列包含」。 */

/* 书名 → 首字母串（小写）。返回写入长度。 */
static int initials_of(const char *name, char *out, int cap)
{
    int o = 0;
    for (int i = 0; name[i] && o < cap - 1; ) {
        uint32_t cp;
        const unsigned char *p = (const unsigned char *)name + i;
        const unsigned c = p[0];
        int nb;
        if (c < 0x80)                   { cp = c; nb = 1; }
        else if ((c & 0xE0) == 0xC0)    { cp = c & 0x1F; nb = 2; }
        else if ((c & 0xF0) == 0xE0)    { cp = c & 0x0F; nb = 3; }
        else if ((c & 0xF8) == 0xF0)    { cp = c & 0x07; nb = 4; }
        else                            { i++; continue; }
        for (int k = 1; k < nb; k++) cp = (cp << 6) | (p[k] & 0x3F);
        i += nb;
        if (cp < 0x80) {
            if ((cp >= '0' && cp <= '9') || (cp >= 'a' && cp <= 'z')) out[o++] = (char)cp;
            else if (cp >= 'A' && cp <= 'Z') out[o++] = (char)(cp - 'A' + 'a');
            continue;
        }
        const char ini = py_initial_cp(cp);
        if (ini) out[o++] = ini;
    }
    out[o] = '\0';
    return o;
}

/* D355：书名 → 全拼串（小写，音节直连，如 "三国演义"→"sanguoyanyi"）。 */
static int pinyin_of(const char *name, char *out, int cap)
{
    int o = 0;
    for (int i = 0; name[i] && o < cap - 1; ) {
        uint32_t cp;
        const unsigned char *p = (const unsigned char *)name + i;
        const unsigned c = p[0];
        int nb;
        if (c < 0x80)                   { cp = c; nb = 1; }
        else if ((c & 0xE0) == 0xC0)    { cp = c & 0x1F; nb = 2; }
        else if ((c & 0xF0) == 0xE0)    { cp = c & 0x0F; nb = 3; }
        else if ((c & 0xF8) == 0xF0)    { cp = c & 0x07; nb = 4; }
        else                            { i++; continue; }
        for (int k = 1; k < nb; k++) cp = (cp << 6) | (p[k] & 0x3F);
        i += nb;
        char syl[12];
        const int l = py_syl_cp(cp, syl, (int)sizeof(syl));
        for (int k = 0; k < l && o < cap - 1; k++) out[o++] = syl[k];
    }
    out[o] = '\0';
    return o;
}

int book_search(const char *q, int *out, int cap)
{
    if (!q || !*q || !out || cap <= 0) return 0;
    int n = 0;
    /* ① 首字母串包含（旧口径，排在前面） */
    for (int i = 0; i < s_count && n < cap; i++) {
        char ini[BOOK_NAME_MAX];
        if (initials_of(BNAME(i), ini, (int)sizeof(ini)) <= 0) continue;
        if (strstr(ini, q)) out[n++] = i;
    }
    /* ② 全拼串包含（D355）：只有首字母没命中过才算，避免重复挤掉名额 */
    if (strlen(q) >= 2) {
        for (int i = 0; i < s_count && n < cap; i++) {
            char full[256];
            if (pinyin_of(BNAME(i), full, (int)sizeof(full)) <= 0) continue;
            if (!strstr(full, q)) continue;
            bool dup = false;
            for (int k = 0; k < n; k++) if (out[k] == i) { dup = true; break; }
            if (!dup) out[n++] = i;
        }
    }
    return n;
}

/* ── D348：目录 ───────────────────────────────────────────────────────
   转 epub 时顺手写了一份 <缓存>.toc（首行字 = 章节标题、字节偏移 = 该章起点），
   这里只负责读回并把字节偏移映射成行号/页号。txt 书没有目录，返回 0。 */

typedef struct {
    uint32_t off;
    int32_t  line;          /* 由 off 反查，open 时一次算好 */
    uint8_t  level;         /* D353：层级（0=顶层）。旧两列 .toc 全 0 */
    char     title[44];
} btoc_t;

static btoc_t *s_toc;
static int     s_toc_n;

static void toc_free(void)
{
    if (s_toc) { free(s_toc); s_toc = NULL; }
    s_toc_n = 0;
}

/* 打开书的目录：<缓存 txt> 同目录同名 + ".toc"。 */
static void toc_load(const char *txt_path)
{
    toc_free();
    if (!txt_path) return;
    char tp[BOOK_PATH_MAX + 8];
    const int n = snprintf(tp, sizeof(tp), "%s.toc", txt_path);
    if (n <= 0 || n >= (int)sizeof(tp)) return;

    FILE *f = fopen(tp, "rb");
    if (!f) return;
    if (!s_toc) s_toc = (btoc_t *)heap_caps_calloc(BOOK_TOC_MAX, sizeof(btoc_t), BOOK_POOL);
    if (!s_toc) { fclose(f); return; }

    char line[96];
    while (s_toc_n < BOOK_TOC_MAX && fgets(line, sizeof(line), f)) {
        char *tab = strchr(line, '\t');
        if (!tab) continue;
        *tab = '\0';
        btoc_t *t = &s_toc[s_toc_n];
        t->off = (uint32_t)strtoul(line, NULL, 10);
        /* D353：三列格式 "off\tlevel\ttitle"；两列（旧缓存）把 level 当 0。
           判据：Tab 之后紧跟数字且数字后面还有 Tab，才认层级列。 */
        const char *body = tab + 1;
        t->level = 0;
        {
            const char *p = body;
            int lv = 0, nd = 0;
            while (*p >= '0' && *p <= '9' && nd < 3) { lv = lv * 10 + (*p - '0'); p++; nd++; }
            if (nd > 0 && *p == '\t') {
                t->level = (uint8_t)(lv > 3 ? 3 : lv);
                body = p + 1;
            }
        }
        int o = 0;
        for (const char *p = body; *p && *p != '\n' && *p != '\r' && o < (int)sizeof(t->title) - 1; p++)
            t->title[o++] = *p;
        t->title[o] = '\0';
        if (o == 0) snprintf(t->title, sizeof(t->title), "第 %d 章", s_toc_n + 1);
        t->line = -1;
        s_toc_n++;
    }
    fclose(f);
    if (s_toc_n == 0) { toc_free(); return; }
    ESP_LOGI(TAG, "toc: %d chapter(s)", s_toc_n);
}

/* 字节偏移 → 行号：行表按 off 升序，二分找最后一个 off<=目标 的行。 */
static int line_of_off(uint32_t off)
{
    if (!s_lines || s_nlines <= 0) return 0;
    int lo = 0, hi = s_nlines - 1, ans = 0;
    while (lo <= hi) {
        const int mid = (lo + hi) / 2;
        if (s_lines[mid].off <= off) { ans = mid; lo = mid + 1; }
        else hi = mid - 1;
    }
    return ans;
}

int book_toc_count(void) { return s_toc_n; }

const char *book_toc_title(int i)
{
    return (s_toc && i >= 0 && i < s_toc_n) ? s_toc[i].title : "";
}

int book_toc_page(int i)
{
    if (!s_toc || i < 0 || i >= s_toc_n) return 0;
    if (s_toc[i].line < 0) s_toc[i].line = line_of_off(s_toc[i].off);
    const int pg = s_toc[i].line / BOOK_ROWS;
    const int pages = book_pages();
    return pg < pages ? pg : pages - 1;
}

int book_toc_current(void)
{
    if (!s_toc || s_toc_n <= 0) return -1;
    const int cur_line = s_page * BOOK_ROWS;
    for (int i = s_toc_n - 1; i >= 0; i--) {
        if (s_toc[i].line < 0) s_toc[i].line = line_of_off(s_toc[i].off);
        if (s_toc[i].line <= cur_line) return i;
    }
    return 0;
}

int book_toc_level(int i)
{
    return (s_toc && i >= 0 && i < s_toc_n) ? (int)s_toc[i].level : 0;
}

/* ── D353：书签 ─────────────────────────────────────────────────────────────
   存储：NVS "bkmark" 一串，每本一行 "文件名\t页;页;页\n"。
   页号而非字节偏移：分页在 book_open 时按屏宽重算，同一本书页号稳定；
   换字号/换屏才可能漂移，阅读页字号是固定的，可以接受。 */
typedef struct {
    char    name[BOOK_NAME_MAX];
    int32_t pg[BOOK_BM_MAX];
    uint8_t n;
} bmk_t;

#define BMK_SER 6144

static bmk_t *s_bmk;
static int    s_bmk_n;
static char  *s_bmk_ser;
static bool   s_bmk_loaded;
static volatile bool s_bmk_busy;

static void bmk_save_now(void)
{
    if (s_bmk_ser) settings_set_book_marks(s_bmk_ser);
    s_bmk_busy = false;
}

static void bmk_load(void)
{
    if (s_bmk_loaded) return;
    s_bmk_loaded = true;
    if (!s_bmk)      s_bmk     = heap_caps_calloc(BOOK_BM_BOOKS, sizeof(bmk_t), BOOK_POOL);
    if (!s_bmk_ser)  s_bmk_ser = heap_caps_malloc(BMK_SER, BOOK_POOL);
    if (!s_bmk || !s_bmk_ser) { ESP_LOGW(TAG, "bmk alloc failed"); return; }
    s_bmk_ser[0] = '\0';
    if (!settings_get_book_marks(s_bmk_ser, BMK_SER)) { s_bmk_ser[0] = '\0'; return; }

    char *p = s_bmk_ser;
    while (*p && s_bmk_n < BOOK_BM_BOOKS) {
        char *nl = strchr(p, '\n');
        if (nl) *nl = '\0';
        char *tab = strchr(p, '\t');
        if (tab) {
            *tab = '\0';
            bmk_t *b = &s_bmk[s_bmk_n];
            copy_utf8(b->name, sizeof(b->name), p);
            b->n = 0;
            char *q = tab + 1;
            while (*q && b->n < BOOK_BM_MAX) {
                char *semi = strchr(q, ';');
                int v = atoi(q);
                if (v >= 0) b->pg[b->n++] = v;
                if (!semi) break;
                q = semi + 1;
            }
            if (b->n) s_bmk_n++;
        }
        if (!nl) break;
        p = nl + 1;
    }
    ESP_LOGI(TAG, "bmk: %d book(s)", s_bmk_n);
}

/* 序列化整表到 s_bmk_ser，返回长度（0 = 全空）。 */
static int bmk_ser_all(void)
{
    if (!s_bmk_ser) return 0;
    int o = 0;
    for (int i = 0; i < s_bmk_n; i++) {
        const bmk_t *b = &s_bmk[i];
        if (b->n == 0) continue;
        const size_t nl = strlen(b->name);
        if (o + (int)nl + 2 >= BMK_SER) break;
        memcpy(s_bmk_ser + o, b->name, nl); o += (int)nl;
        s_bmk_ser[o++] = '\t';
        for (int k = 0; k < b->n; k++) {
            char t[12];
            const int n = snprintf(t, sizeof(t), "%d;", (int)b->pg[k]);
            if (n <= 0 || o + n >= BMK_SER) break;
            memcpy(s_bmk_ser + o, t, (size_t)n); o += n;
        }
        if (o < BMK_SER - 1) s_bmk_ser[o++] = '\n';
    }
    s_bmk_ser[o] = '\0';
    return o;
}

static void bmk_kick(void)
{
    if (s_bmk_busy || !s_bmk_ser) return;
    bmk_ser_all();
    s_bmk_busy = true;
    if (!nvs_async_post(bmk_save_now)) s_bmk_busy = false;
}

/* 当前书的书签条目；create=true 时没有就建一条。 */
static bmk_t *bmk_cur(bool create)
{
    bmk_load();
    if (!s_bmk) return NULL;
    const char *nm = cur_file();
    if (!nm || !*nm) return NULL;
    for (int i = 0; i < s_bmk_n; i++)
        if (strcmp(s_bmk[i].name, nm) == 0) return &s_bmk[i];
    if (!create || s_bmk_n >= BOOK_BM_BOOKS) return NULL;
    bmk_t *b = &s_bmk[s_bmk_n];
    memset(b, 0, sizeof(*b));
    copy_utf8(b->name, sizeof(b->name), nm);
    s_bmk_n++;
    return b;
}

int book_bm_count(void)
{
    const bmk_t *b = bmk_cur(false);
    return b ? (int)b->n : 0;
}

int book_bm_page(int i)
{
    const bmk_t *b = bmk_cur(false);
    if (!b || i < 0 || i >= b->n) return -1;
    return (int)b->pg[i];
}

bool book_bm_has(int page)
{
    const bmk_t *b = bmk_cur(false);
    if (!b || page < 0) return false;
    for (int i = 0; i < b->n; i++) if (b->pg[i] == page) return true;
    return false;
}

bool book_bm_toggle(int page)
{
    bmk_t *b = bmk_cur(true);
    if (!b || page < 0) return false;
    int i = 0;
    while (i < b->n && b->pg[i] != page) i++;
    bool now;
    if (i < b->n) {                                  /* 删 */
        for (int k = i; k + 1 < b->n; k++) b->pg[k] = b->pg[k + 1];
        b->n--;
        now = false;
    } else {                                         /* 增，保持升序 */
        if (b->n >= BOOK_BM_MAX) {
            ESP_LOGW(TAG, "bmk: 本书已满 %d 个", BOOK_BM_MAX);
            return false;
        }
        int k = b->n;
        while (k > 0 && b->pg[k - 1] > page) { b->pg[k] = b->pg[k - 1]; k--; }
        b->pg[k] = page;
        b->n++;
        now = true;
    }
    bmk_kick();
    ESP_LOGI(TAG, "bmk: %s p%d (%d total)", now ? "add" : "del", page, b->n);
    return now;
}

/* D355：删书时连带清掉它的书签条目。 */
static void bmk_forget(const char *name)
{
    if (!name || !*name) return;
    bmk_load();
    if (!s_bmk) return;
    for (int i = 0; i < s_bmk_n; i++) {
        if (strcmp(s_bmk[i].name, name) != 0) continue;
        for (int k = i; k + 1 < s_bmk_n; k++) s_bmk[k] = s_bmk[k + 1];
        s_bmk_n--;
        bmk_kick();
        ESP_LOGI(TAG, "bmk: forgot %s", name);
        return;
    }
}

/* D355：删除书架里的一本书——删 SD 文件 + 清进度与书签 + 重扫。
   文件名带扩展名（进度串与书签都以它为键）。 */
bool book_delete(int i)
{
    if (i < 0 || i >= s_count) return false;
    char file[BOOK_NAME_MAX];
    const char *base = strrchr(BPATH(i), '/');
    base = base ? base + 1 : BPATH(i);
    copy_utf8(file, sizeof(file), base);

    if (i == s_cur_idx) book_close();
    if (remove(BPATH(i)) != 0) {
        ESP_LOGW(TAG, "delete %s failed (errno=%d)", BPATH(i), errno);
        return false;
    }
    bm_forget(file);
    bmk_forget(file);
    ESP_LOGI(TAG, "deleted %s", file);
    book_scan();
    return true;
}