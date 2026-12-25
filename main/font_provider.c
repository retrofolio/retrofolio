/**
 * @file font_provider.c
 * @brief 写作页字体/字号提供者实现：内置兜底 + SD 单档 bundle（见 font_provider.h）。
 */
#include "font_provider.h"
#include "settings_store.h"
#include "display.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <esp_log.h>
#include <esp_heap_caps.h>

static const char *TAG = "font_provider";

#define FNT_MAGIC     "FNTF"
#define FNT_VERSION   1
#define FNT_HEADER_LEN 24
#define FNT_DIR       "/sdcard/fonts"

/* 字号档规格：像素、字框宽、半角/全角字间距、行高、可视行数、每行半角上限。
 * 屏 792x272、边距 12，正文宽 768 固定。 */
typedef struct {
    int px;
    int cjk_w;
    int ascii_w;
    int pitch_ascii;
    int pitch_cjk;
    int pitch_y;
    int visible_lines;
    int line_max_cp;
} size_spec_t;

/* #419 24 档再放宽：正文改 7 行、行高 31→35（行间 4→11px），文字块整体垂直居中，
   上下各留 19px。块高 = 6×35+24 = 234 ≤ 272。20/28 档参数不动，但同样吃居中定位。 */
static const size_spec_t SPEC[FONT_SIZE_COUNT] = {
    /* 20 */ { 20, 20, 10, 12, 22, 27, 9, 64 },
    /* 24 */ { 24, 24, 12, 14, 28, 35, 7, 54 },
    /* 28 */ { 28, 28, 14, 16, 30, 35, 7, 48 },
};

/* 枚举序号 -> SD bundle 文件族号（f<id>p<px>.bin）。#374 移除雅黑粗后，
 * 现存 SD 文件沿用旧族号，不重命名：0→f0(思源)、1→f2(鸿蒙黑)、2→f3(粗柳坊新)、3→f4(缝合像素)、4→f5(柳宋)。 */
static const uint8_t FAM_SD_ID[FONT_FAMILY_COUNT] = { 0, 2, 3, 4, 5 };

/* 柳宋/粗柳坊新/缝合像素三族只有 24 档（原生点阵，不做缩放）；鸿蒙黑仍可 20/24/28。 */
static uint8_t clamp_size(uint8_t fam, uint8_t size)
{
    if (fam != FONT_FAMILY_HEI_HM) return FONT_SIZE_24;
    return (size < FONT_SIZE_COUNT) ? size : FONT_SIZE_24;
}

/* ── bundle 内存映像 ─────────────────────────────────────────────────────── */
static uint8_t       *g_bundle     = NULL;
static size_t         g_bundle_len = 0;
static bool           g_ready      = false;
static const uint16_t *g_cp        = NULL;
static const uint8_t  *g_cjk_g     = NULL;
static const uint8_t  *g_ascii_g   = NULL;
static int g_cjk_w = 24, g_cjk_h = 24, g_ascii_w = 12, g_ascii_h = 24;
static int g_bpc_cjk = 3, g_bpc_ascii = 2;
static int g_ascii_n = 0;

static uint8_t g_family = FONT_FAMILY_FZX;
static uint8_t g_size   = FONT_SIZE_24;
/* D454：诊断用——本次尝试加载的 bundle 路径，以及"文件在但校验不过"的标志。
   以前 bundle 缺失与损坏都只打一条 W 级日志，写完就过，/diag 捞不到；
   2 号机那次只能靠"下屏弹没弹提示"猜，这里补成可远程读的状态。 */
static char   g_bundle_path[64] = "";
static bool   g_bundle_bad      = false;

/* 标准 zlib CRC32（多项式 0xEDB88320），与 PC 端 zlib.crc32 同口径。 */
static uint32_t crc32_update(uint32_t crc, const uint8_t *data, size_t len)
{
    while (len--) {
        crc ^= *data++;
        for (int k = 0; k < 8; k++) {
            crc = (crc >> 1) ^ (0xEDB88320 & (uint32_t)(-(int32_t)(crc & 1)));
        }
    }
    return crc;
}

static inline int bpc(int w) { return (w + 7) / 8; }

static bool read_file(const char *path, uint8_t **out, size_t *out_len)
{
    FILE *f = fopen(path, "rb");
    if (f == NULL) return false;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return false; }
    long sz = ftell(f);
    if (sz < FNT_HEADER_LEN) { fclose(f); return false; }
    fseek(f, 0, SEEK_SET);

    uint8_t *buf = heap_caps_malloc((size_t)sz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (buf == NULL) { fclose(f); return false; }
    if (fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
        heap_caps_free(buf);
        fclose(f);
        return false;
    }
    fclose(f);
    *out = buf;
    *out_len = (size_t)sz;
    return true;
}

static bool validate(uint8_t *buf, size_t len)
{
    if (len < FNT_HEADER_LEN) return false;
    if (memcmp(buf, FNT_MAGIC, 4) != 0) { ESP_LOGW(TAG, "magic 不符"); return false; }
    uint16_t v = (uint16_t)buf[4] | ((uint16_t)buf[5] << 8);
    if (v != FNT_VERSION) { ESP_LOGW(TAG, "version 不符: %u", v); return false; }
    uint8_t family  = buf[6];
    uint8_t size_px  = buf[7];
    g_cjk_w  = buf[8];  g_cjk_h = buf[9];
    g_ascii_w = buf[10]; g_ascii_h = buf[11];
    uint32_t cjk_n  = (uint32_t)buf[12] | (uint32_t)buf[13] << 8 |
                      (uint32_t)buf[14] << 16 | (uint32_t)buf[15] << 24;
    uint32_t ascii_n= (uint32_t)buf[16] | (uint32_t)buf[17] << 8 |
                      (uint32_t)buf[18] << 16 | (uint32_t)buf[19] << 24;
    uint32_t crc_stored = (uint32_t)buf[20] | (uint32_t)buf[21] << 8 |
                          (uint32_t)buf[22] << 16 | (uint32_t)buf[23] << 24;
    uint32_t crc_calc = ~crc32_update(0xFFFFFFFF, buf + FNT_HEADER_LEN, len - FNT_HEADER_LEN);
    if (crc_calc != crc_stored) { ESP_LOGW(TAG, "CRC32 校验失败"); return false; }

    g_bpc_cjk   = bpc(g_cjk_w);
    g_bpc_ascii = bpc(g_ascii_w);
    size_t cjk_cp_off   = FNT_HEADER_LEN;
    size_t cjk_g_off    = cjk_cp_off + (size_t)cjk_n * 2;
    size_t ascii_g_off  = cjk_g_off + (size_t)cjk_n * g_cjk_h * g_bpc_cjk;
    size_t total        = ascii_g_off + (size_t)ascii_n * g_ascii_h * g_bpc_ascii;
    if (total != len) { ESP_LOGW(TAG, "段偏移越界 total=%u len=%u", (unsigned)total, (unsigned)len); return false; }
    if (cjk_n == 0 && ascii_n == 0) { ESP_LOGW(TAG, "bundle 为空"); return false; }
    g_ascii_n = (int)ascii_n;

    (void)family; (void)size_px;
    g_cp     = (const uint16_t *)(buf + cjk_cp_off);
    g_cjk_g  = buf + cjk_g_off;
    g_ascii_g= buf + ascii_g_off;
    return true;
}

static void load_bundle(void)
{
    if (g_bundle) { heap_caps_free(g_bundle); g_bundle = NULL; }
    g_bundle_len = 0; g_ready = false;
    g_bundle_bad = false;                   /* D454：每次重载先归零，避免上一档的结论串过来 */
    g_cp = NULL; g_cjk_g = NULL; g_ascii_g = NULL; g_ascii_n = 0;

    const size_spec_t *s = &SPEC[g_size];
    char path[64];
    snprintf(path, sizeof(path), "%s/f%up%u.bin", FNT_DIR, FAM_SD_ID[g_family], s->px);
    /* D454：把本次尝试的路径留下来，/diag 要看的是"这台机器在找哪个文件"。 */
    strncpy(g_bundle_path, path, sizeof(g_bundle_path) - 1);
    g_bundle_path[sizeof(g_bundle_path) - 1] = '\0';

    uint8_t *buf = NULL; size_t len = 0;
    if (!read_file(path, &buf, &len)) {
        ESP_LOGW(TAG, "bundle 不可用，回退内置字库: %s", path);
        return;
    }
    if (validate(buf, len)) {
        g_bundle = buf; g_bundle_len = len; g_ready = true;
        ESP_LOGI(TAG, "字库 bundle 就绪: fam=%u px=%u (%u B)", g_family, s->px, (unsigned)len);
    } else {
        ESP_LOGW(TAG, "bundle 校验失败，回退内置字库");
        /* 校验不过时 g_ready 保持 false，但路径仍留在 g_bundle_path 里，
           /diag 会显示 "fallback(corrupt)"，跟"文件不存在"区分开。
           [D455] 这里必须把已读进 PSRAM 的整份缓冲还回去——D454 改这段注释时
           把 heap_caps_free(buf) 顶掉了，校验失败的 bundle 每切一次字体就漏一份。 */
        heap_caps_free(buf);
        buf = NULL;
        g_bundle_bad = true;
    }
}

static void apply_metrics(void)
{
    const size_spec_t *s = &SPEC[g_size];
    g_display.m.pitch_x       = s->pitch_ascii;
    g_display.m.pitch_y      = s->pitch_y;
    g_display.m.visible_lines = s->visible_lines;
    g_display.m.line_w       = 768;
    g_display.m.line_max_cp   = s->line_max_cp;
}

void font_provider_init(void)
{
    uint8_t fam = settings_get_font_family();
    uint8_t sz  = settings_get_font_size();
    g_family = (fam < FONT_FAMILY_COUNT) ? fam : FONT_FAMILY_FZX;
    g_size   = clamp_size(g_family, sz);
    apply_metrics();
    load_bundle();
}

uint8_t font_provider_family(void) { return g_family; }
uint8_t font_provider_size(void)   { return g_size; }

/* D454：bundle 状态给 /diag 用。三种态要分清：
   ok=SD bundle 在用；missing=文件不存在（卡没挂/没拷进去）；corrupt=文件在但校验不过。 */
const char *font_provider_bundle_state(void)
{
    if (g_ready)        return "ok";
    if (g_bundle_bad)   return "corrupt";
    return "missing";
}

const char *font_provider_bundle_path(void) { return g_bundle_path; }

const display_metrics_t *font_provider_metrics(void) { return &g_display.m; }

void font_provider_set(uint8_t family, uint8_t size)
{
    if (family >= FONT_FAMILY_COUNT) family = FONT_FAMILY_FZX;
    size = clamp_size(family, size);
    settings_set_font_family(family);
    settings_set_font_size(size);
    g_family = family;
    g_size   = size;
    apply_metrics();
    load_bundle();
}

const uint8_t *font_provider_cjk(uint32_t cp, int *w, int *h)
{
    if (!g_ready) return NULL;
    /* cp 段到 cjk_g 段之间的条目数 */
    int hi = (int)((const uint8_t *)g_cjk_g - (const uint8_t *)g_cp) / 2;
    int lo = 0;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (g_cp[mid] == cp) {
            if (w) *w = g_cjk_w;
            if (h) *h = g_cjk_h;
            return g_cjk_g + (size_t)mid * g_cjk_h * g_bpc_cjk;
        }
        if (g_cp[mid] < cp) lo = mid + 1; else hi = mid - 1;
    }
    return NULL;
}

const uint8_t *font_provider_ascii(uint32_t cp, int *w, int *h)
{
    if (!g_ready || cp < 0x20 || cp > 0x7E) return NULL;
    int idx = (int)cp - 0x20;
    if (idx >= g_ascii_n) return NULL;
    if (w) *w = g_ascii_w;
    if (h) *h = g_ascii_h;
    return g_ascii_g + (size_t)idx * g_ascii_h * g_bpc_ascii;
}

int font_provider_cjk_w(void)   { return g_ready ? g_cjk_w   : SPEC[g_size].cjk_w; }
int font_provider_cjk_h(void)   { return g_ready ? g_cjk_h   : SPEC[g_size].px; }
int font_provider_ascii_w(void) { return g_ready ? g_ascii_w : SPEC[g_size].ascii_w; }
int font_provider_ascii_h(void) { return g_ready ? g_ascii_h : SPEC[g_size].px; }

int font_provider_pitch_ascii(void) { return SPEC[g_size].pitch_ascii; }
int font_provider_pitch_cjk(void)    { return SPEC[g_size].pitch_cjk; }
