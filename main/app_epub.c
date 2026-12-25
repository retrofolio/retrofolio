/* EPUB → txt（见 app_epub.h 的设计说明）。 */

#include "app_epub.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <sys/stat.h>
#include <errno.h>

#include "esp_log.h"
#include "esp_heap_caps.h"

#include "gz_inflate.h"

#define TAG "app_epub"

#define EP_POOL  (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)

#define EP_CD_MAX    (128 * 1024)      /* ZIP 中央目录 */
#define EP_COMP_MAX  (512 * 1024)      /* 单个条目的压缩数据 */
#define EP_DOC_MAX   (1024 * 1024)     /* 单个 XHTML 解压后 */
#define EP_OPF_MAX   (512 * 1024)      /* OPF / container.xml */
#define EP_TXT_MAX   (3 * 1024 * 1024) /* 汇总正文上限 */
#define EP_TOC_MAX   (24 * 1024)       /* 目录侧车缓冲：约 400 章 × 60 字节 */
#define EP_NAME_MAX  512
#define EP_ITEMS_MAX 512

/* D363：缓存的正文排版版本。正文一旦按新规则重排（D358 避头尾 / 英文不拆词 /
   段首两字缩进），就把它 +1——老 .toc 首行对不上，下次打开或后台预转换时
   自动重转一次，用户不用手动删 .cache。 */
#define EP_LAYOUT_VER 3

/* ── 小工具 ───────────────────────────────────────────────────────────── */

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static bool read_at(FILE *f, long off, void *dst, size_t len)
{
    if (off < 0) return false;
    if (fseek(f, off, SEEK_SET) != 0) return false;
    return fread(dst, 1, len, f) == len;
}

/* 在 [s,s+n) 里找第一个不区分大小写的 needle。 */
static const char *find_ci(const char *s, int n, const char *needle)
{
    const int m = (int)strlen(needle);
    if (m == 0 || n < m) return NULL;
    for (int i = 0; i + m <= n; i++) {
        if (strncasecmp(s + i, needle, (size_t)m) == 0) return s + i;
    }
    return NULL;
}

/* 从标签文本里取属性值：attr="v" 或 attr='v'。返回长度，0 表示没有。 */
static int attr_val(const char *tag, int n, const char *name, const char **val)
{
    const int m = (int)strlen(name);
    for (int i = 0; i + m < n; i++) {
        if (strncasecmp(tag + i, name, (size_t)m) != 0) continue;
        /* 前面必须是空白或标签开头，后面必须是 '=' */
        if (i > 0 && tag[i - 1] != ' ' && tag[i - 1] != '\t' &&
            tag[i - 1] != '\n' && tag[i - 1] != '\r') continue;
        int j = i + m;
        while (j < n && (tag[j] == ' ' || tag[j] == '\t')) j++;
        if (j >= n || tag[j] != '=') continue;
        j++;
        while (j < n && (tag[j] == ' ' || tag[j] == '\t')) j++;
        if (j >= n || (tag[j] != '"' && tag[j] != '\'')) continue;
        const char q = tag[j++];
        const int start = j;
        while (j < n && tag[j] != q) j++;
        *val = tag + start;
        return j - start;
    }
    return 0;
}

/* ── D353：NCX 目录层级 ──────────────────────────────────────────────── */

#define EP_NCX_MAX 128

typedef struct {
    char    href[56];   /* 文件名（去目录、去 #fragment） */
    uint8_t lv;         /* 1..3，0 表示顶层 */
} ep_ncx_t;

/* 取 href 的文件名部分（去目录与 #fragment），截断到 cap。 */
static void ep_base_of(const char *href, char *out, size_t cap)
{
    const char *p = strrchr(href, '/');
    p = p ? p + 1 : href;
    size_t o = 0;
    while (*p && *p != '#' && o + 1 < cap) out[o++] = *p++;
    out[o] = '\0';
}

/* 在层级表里查该 href 的层级，未命中回 0。 */
static int ep_ncx_level(const ep_ncx_t *t, int n, const char *href)
{
    char b[56];
    ep_base_of(href, b, sizeof(b));
    for (int i = 0; i < n; i++) {
        if (strcasecmp(t[i].href, b) == 0) return t[i].lv;
    }
    return 0;
}

/* 扫 NCX 正文，按 <navPoint> 嵌套深度记 <content src> 的层级。
   返回记录数。只认标签名、不建树，容错优先。 */
static int ep_ncx_scan(const char *buf, int n, ep_ncx_t *t, int cap)
{
    int cnt = 0, depth = 0;
    const char *p = buf, *end = buf + n;
    while (p < end) {
        const char *lt = memchr(p, '<', (size_t)(end - p));
        if (!lt) break;
        const char *gt = memchr(lt, '>', (size_t)(end - lt));
        if (!gt) break;
        const char *q = lt + 1;
        int closing = 0;
        if (q < gt && *q == '/') { closing = 1; q++; }
        char tn[16];
        int tl = 0;
        while (q < gt && tl < 15 && isalpha((unsigned char)*q)) {
            tn[tl++] = (char)tolower((unsigned char)*q);
            q++;
        }
        tn[tl] = '\0';
        if (tl > 0 && strcmp(tn, "navpoint") == 0) {
            if (closing) { if (depth > 0) depth--; }
            else depth++;
        } else if (tl > 0 && strcmp(tn, "content") == 0 && !closing &&
                   depth > 0 && cnt < cap) {
            const char *src = NULL;
            const int sl = attr_val(lt, (int)(gt - lt) + 1, "src", &src);
            if (sl > 0 && src) {
                ep_base_of(src, t[cnt].href, sizeof(t[cnt].href));
                if (t[cnt].href[0]) {
                    t[cnt].lv = (uint8_t)(depth > 3 ? 3 : depth);
                    cnt++;
                }
            }
        }
        p = gt + 1;
    }
    return cnt;
}

/* URL 百分号解码（epub 里中文文件名常被编码）。 */
static void url_decode(char *s)
{
    char *w = s;
    for (const char *r = s; *r; ) {
        if (*r == '%' && isxdigit((unsigned char)r[1]) && isxdigit((unsigned char)r[2])) {
            char hex[3] = { r[1], r[2], 0 };
            *w++ = (char)strtol(hex, NULL, 16);
            r += 3;
        } else {
            *w++ = *r++;
        }
    }
    *w = '\0';
}

/* 把 href 相对 OPF 所在目录解析成 zip 内的完整路径。 */
static void join_path(const char *base_dir, const char *href, char *out, int cap)
{
    char tmp[EP_NAME_MAX];
    if (href[0] == '/') {
        snprintf(tmp, sizeof(tmp), "%s", href + 1);
    } else if (base_dir && *base_dir) {
        snprintf(tmp, sizeof(tmp), "%s/%s", base_dir, href);
    } else {
        snprintf(tmp, sizeof(tmp), "%s", href);
    }
    url_decode(tmp);

    /* 归一 "./" 与 "../" */
    char *parts[64];
    int np = 0;
    char *p = tmp;
    while (*p) {
        char *slash = strchr(p, '/');
        if (slash) *slash = '\0';
        if (p[0] != '\0' && strcmp(p, ".") != 0) {
            if (strcmp(p, "..") == 0) {
                if (np > 0) np--;
            } else if (np < 64) {
                parts[np++] = p;
            }
        }
        if (!slash) break;
        p = slash + 1;
    }
    int o = 0;
    for (int i = 0; i < np && o < cap - 1; i++) {
        const int l = (int)strlen(parts[i]);
        if (i && o < cap - 1) out[o++] = '/';
        if (o + l >= cap - 1) break;
        memcpy(out + o, parts[i], (size_t)l);
        o += l;
    }
    out[o < cap ? o : cap - 1] = '\0';
}

/* ── ZIP ──────────────────────────────────────────────────────────────── */

typedef struct {
    char     name[EP_NAME_MAX];
    uint16_t method;
    uint32_t csize;
    uint32_t usize;
    uint32_t lho;
} zent_t;

typedef struct {
    FILE    *f;
    long     file_size;
    uint8_t *cd;          /* 中央目录原缓冲 */
    uint32_t cd_len;
    zent_t  *ent;
    int      n;
} zip_t;

static bool zip_open(zip_t *z, const char *path)
{
    memset(z, 0, sizeof(*z));
    z->f = fopen(path, "rb");
    if (!z->f) { ESP_LOGE(TAG, "open epub failed errno=%d", errno); return false; }
    fseek(z->f, 0, SEEK_END);
    z->file_size = ftell(z->f);
    if (z->file_size < 22) { ESP_LOGE(TAG, "epub too small"); return false; }

    const long tail = z->file_size > 66000 ? 66000 : z->file_size;
    uint8_t *buf = (uint8_t *)heap_caps_malloc((size_t)tail, EP_POOL);
    if (!buf) { ESP_LOGE(TAG, "no psram for tail"); return false; }
    if (!read_at(z->f, z->file_size - tail, buf, (size_t)tail)) {
        free(buf);
        return false;
    }
    long eocd = -1;
    for (long i = tail - 22; i >= 0; i--) {
        if (rd32(buf + i) == 0x06054b50u) { eocd = i; break; }
    }
    if (eocd < 0) { ESP_LOGE(TAG, "no EOCD"); free(buf); return false; }

    const int n_total = rd16(buf + eocd + 10);
    const uint32_t cd_size = rd32(buf + eocd + 12);
    const uint32_t cd_off = rd32(buf + eocd + 16);
    free(buf);
    if (n_total <= 0 || cd_size == 0 || cd_size > EP_CD_MAX) {
        ESP_LOGE(TAG, "bad cd n=%d size=%u", n_total, (unsigned)cd_size);
        return false;
    }
    z->cd = (uint8_t *)heap_caps_malloc(cd_size, EP_POOL);
    z->ent = (zent_t *)calloc((size_t)n_total, sizeof(zent_t));
    if (!z->cd || !z->ent) { ESP_LOGE(TAG, "no psram for cd"); return false; }
    if (!read_at(z->f, (long)cd_off, z->cd, cd_size)) { ESP_LOGE(TAG, "cd read failed"); return false; }
    z->cd_len = cd_size;

    uint32_t o = 0;
    for (int i = 0; i < n_total && o + 46 <= cd_size; i++) {
        if (rd32(z->cd + o) != 0x02014b50u) break;
        const uint16_t nl = rd16(z->cd + o + 28);
        const uint16_t el = rd16(z->cd + o + 30);
        const uint16_t cl = rd16(z->cd + o + 32);
        zent_t *e = &z->ent[z->n];
        e->method = rd16(z->cd + o + 10);
        e->csize  = rd32(z->cd + o + 20);
        e->usize  = rd32(z->cd + o + 24);
        e->lho    = rd32(z->cd + o + 42);
        const int cp = nl < (EP_NAME_MAX - 1) ? nl : (EP_NAME_MAX - 1);
        memcpy(e->name, z->cd + o + 46, (size_t)cp);
        e->name[cp] = '\0';
        z->n++;
        o += 46u + nl + el + cl;
    }
    ESP_LOGI(TAG, "zip: %d entry(ies), cd %u B", z->n, (unsigned)cd_size);
    return true;
}

static void zip_close(zip_t *z)
{
    if (z->f) fclose(z->f);
    if (z->cd) free(z->cd);
    if (z->ent) free(z->ent);
    memset(z, 0, sizeof(*z));
}

static zent_t *zip_find(zip_t *z, const char *name)
{
    for (int i = 0; i < z->n; i++) {
        if (strcasecmp(z->ent[i].name, name) == 0) return &z->ent[i];
    }
    return NULL;
}

/* 取条目的数据区起点（本地头里有自己的 name/extra 长度）。 */
static bool entry_data_off(zip_t *z, zent_t *e, long *off)
{
    uint8_t h[30];
    if (!read_at(z->f, (long)e->lho, h, sizeof(h))) return false;
    if (rd32(h) != 0x04034b50u) return false;
    const uint16_t nl = rd16(h + 26);
    const uint16_t el = rd16(h + 28);
    *off = (long)e->lho + 30 + nl + el;
    return true;
}

/* 解出一个条目到 dst（容量 cap），返回字节数，失败 -1。 */
static int zip_extract(zip_t *z, zent_t *e, uint8_t *dst, int cap)
{
    long off = 0;
    if (!entry_data_off(z, e, &off)) { ESP_LOGW(TAG, "bad local header: %s", e->name); return -1; }
    const uint32_t csize = e->csize;
    if (csize == 0 || csize > EP_COMP_MAX) {
        ESP_LOGW(TAG, "entry %s too big (%u)", e->name, (unsigned)csize);
        return -1;
    }
    uint8_t *comp = (uint8_t *)heap_caps_malloc(csize, EP_POOL);
    if (!comp) { ESP_LOGW(TAG, "no psram for %s", e->name); return -1; }
    if (!read_at(z->f, off, comp, csize)) { free(comp); return -1; }
    int out = -1;
    if (e->method == 0) {
        out = (int)csize <= cap ? (int)csize : -1;
        if (out > 0) memcpy(dst, comp, (size_t)out);
    } else if (e->method == 8) {
        out = gz_undeflate(comp, (int)csize, dst, cap);
    }
    free(comp);
    if (out < 0) ESP_LOGW(TAG, "inflate failed: %s (method=%u csize=%u)", e->name,
                          (unsigned)e->method, (unsigned)csize);
    return out;
}

/* ── XHTML → 纯文本 ───────────────────────────────────────────────────── */

typedef struct {
    char    *buf;
    uint32_t len;
    uint32_t cap;
} txt_t;

static void txt_put(txt_t *t, char c)
{
    if (t->len + 1 < t->cap) t->buf[t->len++] = c;
}

static void txt_nl(txt_t *t)
{
    if (t->len == 0) return;   /* 开头不留空行 */
    /* 连续两个换行封顶，避免整页空白 */
    int trail = 0;
    for (uint32_t i = t->len; i > 0 && (t->buf[i - 1] == '\n' || t->buf[i - 1] == ' '); i--) {
        if (t->buf[i - 1] == '\n') trail++;
    }
    if (trail >= 2) return;
    if (t->len > 0 && t->buf[t->len - 1] == '\n') { txt_put(t, '\n'); return; }
    txt_put(t, '\n');
}

/* 正文层写字符：把 XHTML 缩进（换行后的成串空格）与连续空格压掉，
   否则源码里的 pretty-print 缩进会原样进正文，读起来一片空白。 */
static void txt_ch(txt_t *t, char c)
{
    if (c == ' ') {
        if (t->len == 0) return;
        const char p = t->buf[t->len - 1];
        if (p == '\n' || p == ' ' || p == '\t') return;
    }
    txt_put(t, c);
}

static bool is_block_tag(const char *name, int n)
{
    static const char *blk[] = {
        "p", "div", "br", "hr", "li", "ul", "ol", "tr", "td", "th", "table",
        "h1", "h2", "h3", "h4", "h5", "h6", "section", "article", "blockquote",
        "pre", "figure", "figcaption", "header", "footer", "title",
    };
    for (size_t i = 0; i < sizeof(blk) / sizeof(blk[0]); i++) {
        if ((int)strlen(blk[i]) == n && strncasecmp(name, blk[i], (size_t)n) == 0) return true;
    }
    return false;
}

static void strip_html(const char *s, int n, txt_t *t)
{
    int i = 0;
    /* 跳过 BOM */
    if (n >= 3 && (uint8_t)s[0] == 0xEF && (uint8_t)s[1] == 0xBB && (uint8_t)s[2] == 0xBF) i = 3;

    while (i < n) {
        const char c = s[i];
        if (c == '<') {
            if (i + 1 < n && s[i + 1] == '!') {          /* 注释 / DOCTYPE */
                const char *e = s + i;
                const char *end = NULL;
                if (i + 3 < n && s[i + 2] == '-' && s[i + 3] == '-') {
                    end = strstr(s + i + 4, "-->");
                } else {
                    end = strchr(s + i, '>');
                }
                if (!end || end >= s + n) { (void)e; i = n; break; }
                i = (int)(end - s) + ((end == strstr(s + i + 4, "-->") && s[i + 2] == '-') ? 3 : 1);
                continue;
            }
            int j = i + 1;
            int closing = 0;
            if (j < n && s[j] == '/') { closing = 1; j++; }
            const int ns = j;
            while (j < n && (isalnum((unsigned char)s[j]) || s[j] == ':' || s[j] == '-')) j++;
            const int ne = j;
            /* 找到标签结束的 '>'（跳过引号里的内容） */
            char q = 0;
            while (j < n) {
                if (q) { if (s[j] == q) q = 0; }
                else if (s[j] == '"' || s[j] == '\'') q = s[j];
                else if (s[j] == '>') break;
                j++;
            }
            const int tag_len = ne - ns;
            if (tag_len > 0) {
                if (!closing && (strncasecmp(s + ns, "script", 6) == 0 || strncasecmp(s + ns, "style", 4) == 0 || strncasecmp(s + ns, "head", 4) == 0)) {
                    const char *end = find_ci(s + j, n - j, strncasecmp(s + ns, "script", 6) == 0 ? "</script" :
                                                       strncasecmp(s + ns, "style", 4) == 0 ? "</style" : "</head");
                    if (end) {
                        const char *gt = strchr(end, '>');
                        i = gt ? (int)(gt - s) + 1 : n;
                        continue;
                    }
                }
                if (is_block_tag(s + ns, tag_len)) txt_nl(t);
            }
            i = j < n ? j + 1 : n;
            continue;
        }
        if (c == '&') {
            /* 实体 */
            int j = i + 1;
            while (j < n && j - i < 10 && s[j] != ';') j++;
            if (j < n && s[j] == ';') {
                const int el = j - i - 1;
                char e[10];
                memcpy(e, s + i + 1, (size_t)el);
                e[el] = '\0';
                char dec = 0;
                if (strcmp(e, "amp") == 0) dec = '&';
                else if (strcmp(e, "lt") == 0) dec = '<';
                else if (strcmp(e, "gt") == 0) dec = '>';
                else if (strcmp(e, "quot") == 0) dec = '"';
                else if (strcmp(e, "apos") == 0) dec = '\'';
                else if (strcmp(e, "nbsp") == 0) dec = ' ';
                else if (e[0] == '#') {
                    /* 数字实体：只补 ASCII 常用区，其余按 '?'；中文一般走原字节 */
                    long v = 0;
                    if (e[1] == 'x' || e[1] == 'X') v = strtol(e + 2, NULL, 16);
                    else v = strtol(e + 1, NULL, 10);
                    if (v == 0xA0) dec = ' ';
                    else if (v > 0x20 && v < 0x7F) dec = (char)v;
                    else if (v == 0x2018 || v == 0x2019 || v == 0x201C || v == 0x201D) {
                        const char *m = (v == 0x2018) ? "‘" : (v == 0x2019) ? "’" :
                                        (v == 0x201C) ? "“" : "”";
                        for (const char *q = m; *q; q++) txt_ch(t, *q);
                        i = j + 1;
                        continue;
                    } else {
                        dec = ' ';
                    }
                }
                if (dec) { txt_ch(t, dec); i = j + 1; continue; }
            }
            txt_ch(t, c);
            i++;
            continue;
        }
        if (c == '\r') { i++; continue; }
        /* 源码里的换行/缩进只当空白：段落分隔交给块级标签，否则 pretty-print 的
           每行一个换行会把正文切得七零八落 */
        if (c == '\n' || c == '\t') { txt_ch(t, ' '); i++; continue; }
        txt_ch(t, c);
        i++;
    }
}

/* ── 主流程 ───────────────────────────────────────────────────────────── */

typedef struct {
    char id[48];
    char href[EP_NAME_MAX];
    char mt[48];
} item_t;

/* 侧车首行是不是当前排版版本（"#V3"）。老缓存没有这行 → false → 重转。 */
static bool toc_ver_ok(const char *toc_path)
{
    FILE *f = fopen(toc_path, "rb");
    if (!f) return false;
    char h[8] = {0};
    const size_t n = fread(h, 1, 7, f);
    fclose(f);
    char want[8];
    const int wn = snprintf(want, sizeof(want), "#V%d", EP_LAYOUT_VER);
    return wn > 0 && n >= (size_t)wn && memcmp(h, want, (size_t)wn) == 0;
}

bool epub_cache_ok(const char *txt_path)
{
    struct stat st;
    if (!txt_path || stat(txt_path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0)
        return false;
    char tp[EP_NAME_MAX + 8];
    const int tn = snprintf(tp, sizeof(tp), "%s.toc", txt_path);
    if (tn <= 0 || tn >= (int)sizeof(tp)) return false;
    return toc_ver_ok(tp);
}

int epub_prepare(const char *epub_path, char *out, int cap)
{
    /* 缓存路径：/sdcard/books/.cache/<basename>.txt */
    const char *slash = strrchr(epub_path, '/');
    const char *base = slash ? slash + 1 : epub_path;
    char base_noext[120];
    snprintf(base_noext, sizeof(base_noext), "%s", base);
    char *dot = strrchr(base_noext, '.');
    if (dot) *dot = '\0';

    mkdir("/sdcard/books/.cache", 0777);
    snprintf(out, (size_t)cap, "/sdcard/books/.cache/%s.txt", base_noext);

    struct stat st;
    if (stat(out, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0) {
        /* D348：目录侧车也要在，否则老缓存没目录——重转一次顺手补上。
           D363：侧车首行还带排版版本号，版本不符同样重转（否则新排版规则
           对已缓存的 epub 完全不生效）。 */
        char tp[EP_NAME_MAX + 8];
        const int tn = snprintf(tp, sizeof(tp), "%s.toc", out);
        if (tn > 0 && tn < (int)sizeof(tp)) {
            if (toc_ver_ok(tp)) {
                ESP_LOGI(TAG, "cache hit: %s (%ld B)", out, (long)st.st_size);
                return 0;
            }
            ESP_LOGI(TAG, "cache ver mismatch, re-convert: %s", out);
        }
    }

    zip_t z;
    if (!zip_open(&z, epub_path)) { zip_close(&z); return -1; }

    uint8_t *doc = (uint8_t *)heap_caps_malloc(EP_DOC_MAX, EP_POOL);
    uint8_t *meta = (uint8_t *)heap_caps_malloc(EP_OPF_MAX, EP_POOL);
    txt_t txt = { 0 };
    txt.buf = (char *)heap_caps_malloc(EP_TXT_MAX, EP_POOL);
    txt.cap = EP_TXT_MAX;
    item_t *items = (item_t *)calloc(EP_ITEMS_MAX, sizeof(item_t));
    char *spine = (char *)calloc(EP_ITEMS_MAX, 48);
    char *toc = (char *)heap_caps_malloc(EP_TOC_MAX, EP_POOL);   /* D348 目录侧车 */
    ep_ncx_t *ncx = NULL;                                        /* D353 NCX 层级表 */
    int ncx_n = 0;
    int n_items = 0, n_spine = 0;
    int rc = -1;

    if (!doc || !meta || !txt.buf || !items || !spine) {
        ESP_LOGE(TAG, "no psram for work buffers");
        goto done;
    }

    /* container.xml → OPF 路径 */
    char opf_path[EP_NAME_MAX] = "content.opf";
    {
        zent_t *e = zip_find(&z, "META-INF/container.xml");
        if (e) {
            const int n = zip_extract(&z, e, meta, EP_OPF_MAX);
            if (n > 0) {
                const char *v = NULL;
                const char *p = find_ci((const char *)meta, n, "full-path");
                if (p) {
                    const int len = attr_val(p - 11 > (const char *)meta ? p - 11 : (const char *)meta,
                                             (int)((const char *)meta + n - (p - 11)), "full-path", &v);
                    if (len > 0 && len < EP_NAME_MAX) {
                        memcpy(opf_path, v, (size_t)len);
                        opf_path[len] = '\0';
                    }
                }
            }
        }
    }
    ESP_LOGI(TAG, "opf: %s", opf_path);
    /* OPF 目录前缀（href 相对它解析） */
    char opf_dir[EP_NAME_MAX];
    snprintf(opf_dir, sizeof(opf_dir), "%s", opf_path);
    {
        char *s = strrchr(opf_dir, '/');
        if (s) *s = '\0'; else opf_dir[0] = '\0';
    }

    zent_t *oe = zip_find(&z, opf_path);
    if (!oe) {
        ESP_LOGE(TAG, "opf not found: %s", opf_path);
        goto done;
    }
    const int on = zip_extract(&z, oe, meta, EP_OPF_MAX);
    if (on <= 0) { ESP_LOGE(TAG, "opf extract failed"); goto done; }

    /* manifest */
    {
        const char *p = (const char *)meta;
        const char *end = p + on;
        while (p < end) {
            const char *it = find_ci(p, (int)(end - p), "<item");
            if (!it) break;
            const char *gt = strchr(it, '>');
            if (!gt || gt >= end) break;
            const int tag_len = (int)(gt - it) + 1;
            const char *id = NULL, *href = NULL, *mt = NULL;
            const int il = attr_val(it, tag_len, "id", &id);
            const int hl = attr_val(it, tag_len, "href", &href);
            const int ml = attr_val(it, tag_len, "media-type", &mt);
            if (il > 0 && hl > 0 && n_items < EP_ITEMS_MAX) {
                item_t *x = &items[n_items++];
                const int ic = il < (int)sizeof(x->id) - 1 ? il : (int)sizeof(x->id) - 1;
                memcpy(x->id, id, (size_t)ic); x->id[ic] = '\0';
                const int hc = hl < (int)sizeof(x->href) - 1 ? hl : (int)sizeof(x->href) - 1;
                memcpy(x->href, href, (size_t)hc); x->href[hc] = '\0';
                if (ml > 0) {
                    const int mc = ml < (int)sizeof(x->mt) - 1 ? ml : (int)sizeof(x->mt) - 1;
                    memcpy(x->mt, mt, (size_t)mc); x->mt[mc] = '\0';
                }
            }
            p = gt + 1;
        }
    }

    /* spine 顺序 */
    {
        const char *p = (const char *)meta;
        const char *end = p + on;
        while (p < end && n_spine < EP_ITEMS_MAX) {
            const char *it = find_ci(p, (int)(end - p), "<itemref");
            if (!it) break;
            const char *gt = strchr(it, '>');
            if (!gt || gt >= end) break;
            const char *idr = NULL;
            const int l = attr_val(it, (int)(gt - it) + 1, "idref", &idr);
            if (l > 0) {
                const int c = l < 47 ? l : 47;
                memcpy(spine + n_spine * 48, idr, (size_t)c);
                spine[n_spine * 48 + c] = '\0';
                n_spine++;
            }
            p = gt + 1;
        }
    }
    ESP_LOGI(TAG, "manifest %d, spine %d", n_items, n_spine);

    /* 按 spine 逐章抽取；没有 spine 就退回 manifest 里的 xhtml 顺序 */
    int chapters = 0;
    /* D348：顺手记目录——每章起点字节偏移 + 首行文字当章节名。 */
    int toc_len = 0;
    if (toc) toc[0] = '\0';

    /* D353：加载 NCX 层级表。没有 NCX（或解析出 0 项）时全部按 0 处理。 */
    ncx = heap_caps_calloc(EP_NCX_MAX, sizeof(ep_ncx_t), EP_POOL);
    if (ncx) {
        char npath[EP_NAME_MAX];
        npath[0] = '\0';
        for (int m = 0; m < n_items; m++) {
            if (items[m].mt[0] && find_ci(items[m].mt, (int)strlen(items[m].mt), "dtbncx")) {
                join_path(opf_dir, items[m].href, npath, sizeof(npath));
                break;
            }
        }
        if (!npath[0]) join_path(opf_dir, "toc.ncx", npath, sizeof(npath));
        zent_t *ne = zip_find(&z, npath);
        if (ne) {
            char *nbuf = heap_caps_malloc(EP_OPF_MAX, EP_POOL);
            if (nbuf) {
                const int nn = zip_extract(&z, ne, (uint8_t *)nbuf, EP_OPF_MAX);
                if (nn > 0) ncx_n = ep_ncx_scan(nbuf, nn, ncx, EP_NCX_MAX);
                free(nbuf);
            }
        }
        ESP_LOGI(TAG, "ncx %s: %d navpoint(s)", npath, ncx_n);
    }

    for (int pass = 0; pass < 2 && chapters == 0; pass++) {
        const int count = pass == 0 ? n_spine : n_items;
        for (int k = 0; k < count; k++) {
            const char *href = NULL;
            if (pass == 0) {
                const char *idr = spine + k * 48;
                for (int m = 0; m < n_items; m++) {
                    if (strcmp(items[m].id, idr) == 0) { href = items[m].href; break; }
                }
            } else {
                if (items[k].mt[0] && strstr(items[k].mt, "xhtml") == NULL &&
                    strstr(items[k].mt, "html") == NULL) continue;
                href = items[k].href;
            }
            if (!href || !*href) continue;
            char full[EP_NAME_MAX];
            join_path(opf_dir, href, full, sizeof(full));
            zent_t *e = zip_find(&z, full);
            if (!e) { ESP_LOGW(TAG, "miss %s", full); continue; }
            const int n = zip_extract(&z, e, doc, EP_DOC_MAX);
            if (n <= 0) continue;
            const uint32_t before = txt.len;
            strip_html((const char *)doc, n, &txt);
            if (txt.len > before) {
                txt_nl(&txt);
                if (toc && toc_len < EP_TOC_MAX - 80) {
                    /* 目录项：偏移 \t 首行（去掉行首空白，取到行尾或 40 字节） */
                    char title[44];
                    int o = 0;
                    for (uint32_t i = before; i < txt.len && o < (int)sizeof(title) - 1; i++) {
                        const char c = txt.buf[i];
                        if (c == '\n') break;
                        if (o == 0 && (c == ' ' || c == '\t')) continue;
                        title[o++] = c;
                    }
                    title[o] = '\0';
                    if (o == 0) snprintf(title, sizeof(title), "第%d章", chapters + 1);
                    const int lv = ncx ? ep_ncx_level(ncx, ncx_n, href) : 0;
                    toc_len += snprintf(toc + toc_len, (size_t)(EP_TOC_MAX - toc_len),
                                        "%u\t%d\t%s\n", (unsigned)before, lv, title);
                }
                chapters++;
            }
        }
    }
    if (chapters == 0) { ESP_LOGE(TAG, "no readable chapter"); goto done; }

    /* 落盘 */
    txt_put(&txt, '\n');
    FILE *o = fopen(out, "wb");
    if (!o) { ESP_LOGE(TAG, "create %s errno=%d", out, errno); goto done; }
    const size_t wr = fwrite(txt.buf, 1, txt.len, o);
    fclose(o);
    if (wr != txt.len) { ESP_LOGE(TAG, "write short %u/%u", (unsigned)wr, (unsigned)txt.len); goto done; }
    ESP_LOGI(TAG, "converted %s -> %s: %d chapter(s), %u B", base, out, chapters, (unsigned)txt.len);
    /* D348：目录侧车 <out>.toc，一行一项 "字节偏移\t章节名"。写失败不影响阅读。 */
    if (toc && toc_len > 0) {
        char tp[EP_NAME_MAX + 8];
        const int tn = snprintf(tp, sizeof(tp), "%s.toc", out);
        if (tn > 0 && tn < (int)sizeof(tp)) {
            FILE *tf = fopen(tp, "wb");
            if (tf) {
                /* D363：首行写排版版本，读侧靠它判断缓存是否还能用；
                   toc_load 会跳过没有 Tab 的行，旧固件读到这行也不会认成章节。 */
                fprintf(tf, "#V%d\n", EP_LAYOUT_VER);
                fwrite(toc, 1, (size_t)toc_len, tf);
                fclose(tf);
                ESP_LOGI(TAG, "toc: %d item(s) -> %s", toc_len, tp);
            }
        }
    }
    rc = 0;

done:
    if (ncx) free(ncx);
    if (toc) free(toc);
    if (doc) free(doc);
    if (meta) free(meta);
    if (txt.buf) free(txt.buf);
    if (items) free(items);
    if (spine) free(spine);
    zip_close(&z);
    return rc;
}