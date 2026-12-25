/**
 * @file dict_sd.c
 * @brief SD 扩容词库源实现（布局与 tools/gen_dict_sd.py 一致，小端）。
 *
 * bundle 整体读入 PSRAM（约 200KB，内部 RAM 不常驻）；开机校验一次，之后按偏移
 * 直接解析。SD 未挂载 / 文件缺失 / magic-version-CRC 任一不符 → 释放缓冲、ready=false。
 */
#include "dict_sd.h"
#include "board_config.h"
#include "sd_card.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <esp_log.h>
#include <esp_heap_caps.h>

#if SD_CARD_ENABLE

#define TAG "dict_sd"
#define DICT_VERSION_V1 1
#define DICT_VERSION_V2 2
#define DICT_VERSION_V3 3           /* D589：cp_off / cn_idx 升到 u32，词库可扩到 6 万条以上 */
#define DICT_VERSION    DICT_VERSION_V3   /* 当前生成器产出 v3；v1/v2 仍可读（卡上残留旧 bundle） */
#define HEADER_LEN_V1 24
#define HEADER_LEN_V2 32
#define HEADER_LEN_V3 32            /* 头字段与 v2 完全一致，只差 VERSION 与 rec 布局 */
#define HEADER_LEN    HEADER_LEN_V3
/* v1/v2：py_off u32(4), cp_off u16(2), rank u16(2), len u8(1) = 9B（struct <IHHB）
   v3    ：py_off u32(4), cp_off u32(4), rank u16(2), len u8(1) = 11B（struct <IIHB）
   2 万词时 cp 池 44867 字已占 u16 上限的三分之二，扩词必溢出，所以升 u32；
   简拼段第二字段 cn_idx 同理升 u32（词数也会越过 65535 的风险线）。 */
#define REC_LEN_V2 9
#define REC_LEN_V3 11
#define REC_LEN    REC_LEN_V3

static uint8_t       *g_bundle  = NULL;
static size_t         g_bundle_len = 0;
static bool           g_ready   = false;
static bool           g_fallback= false;   /* 主备均不可用/校验失败，已回退板上库 */
static int            g_reason  = 0;       /* D454：降级原因（SD_DICT_R_*），供提示与 /diag 区分 */
static int            g_cn_n    = 0;
static int            g_en_n    = 0;
static int            g_jp_n    = 0;       /* v2 简拼索引条数；v1 bundle 为 0 */

static const uint8_t *g_rec     = NULL;
static const uint16_t *g_cp     = NULL;
static const char    *g_py      = NULL;
static const char    *g_en      = NULL;
static const uint8_t *g_tier    = NULL;
static uint32_t      *g_en_off  = NULL;   /* 每英文词在 g_en 平铺串内的字节起点偏移（#383） */
static const uint8_t *g_jp_rec  = NULL;   /* v2+：简拼索引记录（第二字段=拼音表序号） */
static const char    *g_jp_pool = NULL;   /* v2+：简拼串池 */
static int            g_rec_len = REC_LEN_V2;  /* D589：9(v1/v2) 或 11(v3)，按 bundle 版本定 */
static bool           g_cp32    = false;       /* D589：v3 起 cp_off / cn_idx 是 u32 */

/* 段指针与条数一律回到「未就绪」形态。任何一次加载失败都要调它：
   否则旧 bundle 的 g_rec/g_cp 会指向已释放的缓冲，而 g_cn_n 还是旧值，
   访问器一读就是 use-after-free（#404）。 */
static void clear_segments(void)
{
    g_rec  = NULL;
    g_cp   = NULL;
    g_py   = NULL;
    g_en   = NULL;
    g_tier = NULL;
    g_jp_rec  = NULL;
    g_jp_pool = NULL;
    g_cn_n = 0;
    g_en_n = 0;
    g_jp_n = 0;
}

static uint32_t rd_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 |
           (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint16_t rd_u16(const uint8_t *p)
{
    return (uint16_t)p[0] | (uint16_t)p[1] << 8;
}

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

/* [D455] 返回码细分：0 = 成功；1 = 打不开/不存在；3 = 能打开但没读全（尺寸短于头 / PSRAM 不足 / IO 错）。
   以前这三类都并成 false，最终一律归到 MISSING（"文件缺失"），卡在但有别的毛病时会误导。 */
static int read_file(const char *path, uint8_t **out, size_t *out_len)
{
    FILE *f = fopen(path, "rb");   /* 只读，防误写 */
    if (f == NULL) return 1;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return 3; }
    long sz = ftell(f);
    if (sz < HEADER_LEN) { fclose(f); return 3; }
    fseek(f, 0, SEEK_SET);

    uint8_t *buf = heap_caps_malloc((size_t)sz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (buf == NULL) { fclose(f); return 3; }
    if (fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
        heap_caps_free(buf);
        fclose(f);
        return 3;
    }
    fclose(f);
    *out = buf;
    *out_len = (size_t)sz;
    return 0;
}

/* 校验并定位各段；成功填全局指针，失败返回 false。
   v1（24B 头，无简拼段）与 v2（32B 头，尾部多一段简拼索引）都认：v1 只为兼容
   卡上遗留的旧 bundle，简拼访问器在 v1 下返回空表，会话层自动只用全拼。 */
static bool validate(uint8_t *buf, size_t len)
{
    if (len < HEADER_LEN_V1) return false;
    heap_caps_free(g_en_off);
    g_en_off = NULL;
    clear_segments();            /* 进函数即置空：任何失败路径都不会留下上一轮的段指针 */
    if (memcmp(buf, "DICT", 4) != 0) {
        ESP_LOGW(TAG, "magic 不符");
        return false;
    }
    uint32_t ver = rd_u16(buf + 4);
    if (ver != DICT_VERSION_V1 && ver != DICT_VERSION_V2 && ver != DICT_VERSION_V3) {
        ESP_LOGW(TAG, "version 不符: %u", (unsigned)ver);
        return false;
    }
    g_rec_len = (ver == DICT_VERSION_V3) ? REC_LEN_V3 : REC_LEN_V2;
    g_cp32    = (ver == DICT_VERSION_V3);

    uint32_t cn_n = 0, en_n = 0, jp_n = 0, crc_stored = 0;
    size_t   hdr = HEADER_LEN_V1;
    const uint8_t *rec = NULL;

    if (ver == DICT_VERSION_V1) {
        cn_n = rd_u32(buf + 8);
        en_n = rd_u32(buf + 12);
        crc_stored = rd_u32(buf + 20);
        uint32_t crc_calc = ~crc32_update(0xFFFFFFFF, buf + hdr, len - hdr);
        if (crc_calc != crc_stored) {
            ESP_LOGW(TAG, "CRC32 校验失败(v1)");
            return false;
        }
        rec = buf + hdr;
    } else {
        if (len < HEADER_LEN_V2) return false;
        cn_n = rd_u32(buf + 8);
        en_n = rd_u32(buf + 12);
        jp_n = rd_u32(buf + 16);
        uint32_t hlen = rd_u32(buf + 20);
        crc_stored = rd_u32(buf + 24);
        if (hlen != HEADER_LEN_V2) {
            ESP_LOGW(TAG, "header_len 不符: %u", (unsigned)hlen);
            return false;
        }
        hdr = HEADER_LEN_V2;
        uint32_t crc_calc = ~crc32_update(0xFFFFFFFF, buf + hdr, len - hdr);
        if (crc_calc != crc_stored) {
            ESP_LOGW(TAG, "CRC32 校验失败(v%u)", (unsigned)ver);
            return false;
        }
        rec = buf + hdr;
    }

    if (cn_n == 0 && en_n == 0) {
        ESP_LOGW(TAG, "bundle 条数为 0");
        return false;
    }

    size_t cp_off = hdr + (size_t)cn_n * (size_t)g_rec_len;

    /* 累计 cp_total 与 py_total。len 字段在 rec 末字节（v2 第 8、v3 第 10）。 */
    const int len_pos = g_cp32 ? 10 : 8;
    size_t cp_total = 0;
    for (uint32_t i = 0; i < cn_n; i++) {
        cp_total += rec[(size_t)i * (size_t)g_rec_len + len_pos];
    }
    size_t py_off = cp_off + cp_total * 2;
    if (py_off > len) {
        ESP_LOGW(TAG, "中文段偏移越界");
        return false;
    }
    const char *py = (const char *)(buf + py_off);
    size_t py_total = 0;
    for (uint32_t i = 0; i < cn_n; i++) {
        if (py_off + py_total >= len) { ESP_LOGW(TAG, "拼音串池越界"); return false; }
        size_t l = strlen(py + py_total);
        py_total += l + 1;
    }

    size_t en_off = py_off + py_total;
    if (ver == DICT_VERSION_V2 || ver == DICT_VERSION_V3) {
        size_t jp_rec_off  = en_off;
        size_t jp_pool_off = jp_rec_off + (size_t)jp_n * (size_t)g_rec_len;
        if (jp_pool_off > len) {
            ESP_LOGW(TAG, "简拼段偏移越界");
            return false;
        }
        const char *jp_pool = (const char *)(buf + jp_pool_off);
        size_t jp_total = 0;
        for (uint32_t i = 0; i < jp_n; i++) {
            if (jp_pool_off + jp_total >= len) { ESP_LOGW(TAG, "简拼串池越界"); return false; }
            jp_total += strlen(jp_pool + jp_total) + 1;
        }
        en_off = jp_pool_off + jp_total;
        g_jp_rec  = buf + jp_rec_off;
        g_jp_pool = jp_pool;
        g_jp_n    = (int)jp_n;
    }

    size_t tier_off = len - en_n;
    if (en_off > tier_off) {
        ESP_LOGW(TAG, "段偏移越界");
        return false;
    }

    g_rec  = rec;
    g_cp   = (const uint16_t *)(buf + cp_off);
    g_py   = py;
    g_en   = (const char *)(buf + en_off);
    g_tier = buf + tier_off;
    g_cn_n = (int)cn_n;
    g_en_n = (int)en_n;

    /* 预建英文词起点偏移表：平铺串按词 0 线性跳指针在二分/前缀遍反复被调用，
       O(n·log n) 的 strlen 扫描是英文输入卡顿点；建表后 at() 直跳 O(1)（#383）。 */
    if (en_n > 0) {
        g_en_off = heap_caps_malloc((size_t)en_n * sizeof(uint32_t),
                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (g_en_off == NULL) {
            ESP_LOGW(TAG, "英文偏移表分配失败");
            return false;
        }
        const char *p = g_en;
        for (uint32_t i = 0; i < en_n; i++) {
            g_en_off[i] = (uint32_t)(p - g_en);
            p += strlen(p) + 1;
        }
    }
    return true;
}

/* 试读并校验指定路径：成功持有缓冲、填全局段指针。
 * D454：返回码细分原因，供下屏提示与 /diag 区分"卡没挂上"和"卡上的文件不对"——
 * 旧实现只有一个 bool，两种完全不同的故障都会打同一句「SD词库不可用」。
 *   0 = 成功；1 = 打不开/不存在；2 = 内容校验不过；3 = 能打开但没读全（PSRAM 不足/文件过短/IO 错）。 */
#define TRY_OK      0
#define TRY_READ    1
#define TRY_VALID   2
#define TRY_IO      3
/* 校验失败的那份文件名（只留叶名），给 /diag 的 "xxx corrupt" 用。 */
static char g_bad_file[24] = "";
static int try_load(const char *path)
{
    uint8_t *buf = NULL;
    size_t len = 0;
    int rc = read_file(path, &buf, &len);
    if (rc != 0) return (rc == 1) ? TRY_READ : TRY_IO;
    if (validate(buf, len)) {
        g_bundle     = buf;
        g_bundle_len = len;
        return TRY_OK;
    }
    heap_caps_free(buf);
    const char *leaf = strrchr(path, '/');
    strncpy(g_bad_file, leaf ? leaf + 1 : path, sizeof(g_bad_file) - 1);
    g_bad_file[sizeof(g_bad_file) - 1] = '\0';
    return TRY_VALID;
}

void sd_dict_load(void)
{
    /* 二次加载（网页上传后重载）时先释放旧 bundle，避免泄漏与野指针并存 */
    if (g_bundle) {
        heap_caps_free(g_bundle);
        g_bundle = NULL;
        g_bundle_len = 0;
    }
    heap_caps_free(g_en_off);
    g_en_off = NULL;
    clear_segments();
    g_ready    = false;
    g_fallback = false;
    g_reason   = SD_DICT_R_NONE;

    int r_main = try_load(DICT_MAIN);
    if (r_main == TRY_OK) {
        g_ready = true;
        ESP_LOGI(TAG, "SD 词库就绪: cn=%d en=%d (%d B)", g_cn_n, g_en_n, (int)g_bundle_len);
        return;
    }
    ESP_LOGW(TAG, "主 bundle 不可用(rc=%d)，尝试备份", r_main);
    int r_bak = try_load(DICT_BAK);
    if (r_bak == TRY_OK) {
        g_ready = true;
        ESP_LOGI(TAG, "SD 词库就绪(备份): cn=%d en=%d (%d B)", g_cn_n, g_en_n, (int)g_bundle_len);
        return;
    }
    ESP_LOGW(TAG, "主备均不可用(main=%d bak=%d)，回退板上词库", r_main, r_bak);
    g_fallback = true;
    /* 原因归口（优先级从高到低）：卡都没挂上 → 两份都打不开 → 有一份读出来但校验不过 →
       能打开却没读全（PSRAM 不足 / 文件短于头 / IO 错）。
       前三条各自指向完全不同的处置；第四条以前会被并进"文件缺失"，看着像文件没上传。 */
    if (!sd_card_mounted())                             g_reason = SD_DICT_R_NO_MOUNT;
    else if (r_main == TRY_READ && r_bak == TRY_READ)   g_reason = SD_DICT_R_MISSING;
    else if (r_main == TRY_VALID || r_bak == TRY_VALID) g_reason = SD_DICT_R_CORRUPT;
    else                                                g_reason = SD_DICT_R_IO;
    ESP_LOGW(TAG, "ime 词库降级原因: %s", sd_dict_fallback_reason());
}

const char *sd_dict_fallback_reason(void)
{
    static char bad[48];
    switch (g_reason) {
    case SD_DICT_R_NO_MOUNT: return "sd not mounted";
    case SD_DICT_R_MISSING:  return "ime/dict.bin missing";
    case SD_DICT_R_CORRUPT:
        /* [D455] 报出真正坏的那份（主/备文件处置不同），没记到名字时退回主文件名。 */
        if (g_bad_file[0]) {
            snprintf(bad, sizeof(bad), "%s corrupt", g_bad_file);
            return bad;
        }
        return "ime/dict.bin corrupt";
    case SD_DICT_R_IO:       return "ime dict not fully read (psram/io/short)";
    default:                 return "ok";
    }
}

sd_dict_reason_t sd_dict_fallback_code(void)
{
    return (sd_dict_reason_t)g_reason;
}

bool sd_dict_ready(void)            { return g_ready; }
bool sd_dict_fallback(void)         { return g_fallback; }

int sd_dict_cn_count(void)          { return g_ready ? g_cn_n : 0; }
int sd_dict_en_count(void)          { return g_ready ? g_en_n : 0; }

int sd_dict_cn_lower_bound(const char *s)
{
    if (!g_ready || g_rec == NULL) return 0;
    int lo = 0, hi = g_cn_n;
    while (lo < hi) {
        int m = (lo + hi) >> 1;
        if (strcmp(sd_dict_cn_py(m), s) < 0) lo = m + 1;
        else hi = m;
    }
    return lo;
}

void sd_dict_cn_at(int idx, dict_word_t *out)
{
    if (!g_ready || g_rec == NULL || idx < 0 || idx >= g_cn_n) {
        out->cp = 0; out->len = 0; out->rank = 0xFFFF;
        return;
    }
    const uint8_t *r = g_rec + (size_t)idx * (size_t)g_rec_len;
    uint32_t cp_off = g_cp32 ? rd_u32(r + 4) : (uint32_t)rd_u16(r + 4);
    out->cp   = g_cp + cp_off;
    out->len  = r[g_cp32 ? 10 : 8];
    out->rank = rd_u16(r + (g_cp32 ? 8 : 6));
}

const char *sd_dict_cn_py(int idx)
{
    if (!g_ready || g_rec == NULL || g_py == NULL || idx < 0 || idx >= g_cn_n) return "";
    return g_py + rd_u32(g_rec + (size_t)idx * (size_t)g_rec_len);
}

int sd_dict_en_lower_bound(const char *pre)
{
    if (!g_ready || g_en_n <= 0) return 0;
    int lo = 0, hi = g_en_n;
    while (lo < hi) {
        int m = (lo + hi) >> 1;
        if (strcmp(sd_dict_en_at(m), pre) < 0) lo = m + 1;
        else hi = m;
    }
    return lo;
}

const char *sd_dict_en_at(int idx)
{
    if (!g_ready || idx < 0 || idx >= g_en_n || g_en_off == NULL) return "";
    return g_en + g_en_off[idx];
}

uint8_t sd_dict_en_tier(int idx)
{
    if (!g_ready || g_tier == NULL || idx < 0 || idx >= g_en_n) return 9;   /* 9=最差档，排最后 */
    return g_tier[idx];
}

/* ── 简拼索引（v2 bundle）。v1 或未就绪时 count=0，会话层自动跳过。 ──
   rec 的第二字段存「该词在中文表里的序号」，所以 at()/cn_idx() 都回到 sd_dict_cn_*，
   两套索引共用同一个 word_id 空间，fill_static_word 不必区分来源。 */

int sd_dict_jp_count(void)
{
    return g_ready ? g_jp_n : 0;
}

const char *sd_dict_jp_py(int idx)
{
    if (!g_ready || g_jp_rec == NULL || g_jp_pool == NULL || idx < 0 || idx >= g_jp_n) return "";
    return g_jp_pool + rd_u32(g_jp_rec + (size_t)idx * (size_t)g_rec_len);
}

int sd_dict_jp_cn_idx(int idx)
{
    if (!g_ready || g_jp_rec == NULL || idx < 0 || idx >= g_jp_n) return -1;
    const uint8_t *r = g_jp_rec + (size_t)idx * (size_t)g_rec_len;
    return (int)(g_cp32 ? rd_u32(r + 4) : (uint32_t)rd_u16(r + 4));
}

int sd_dict_jp_lower_bound(const char *jp)
{
    int n = sd_dict_jp_count();
    if (n <= 0) return 0;
    int lo = 0, hi = n;
    while (lo < hi) {
        int m = (lo + hi) >> 1;
        if (strcmp(sd_dict_jp_py(m), jp) < 0) lo = m + 1;
        else hi = m;
    }
    return lo;
}

void sd_dict_jp_at(int idx, dict_word_t *out)
{
    int cn = sd_dict_jp_cn_idx(idx);
    if (cn < 0) {
        out->cp = 0; out->len = 0; out->rank = 0xFFFF;
        return;
    }
    sd_dict_cn_at(cn, out);
}

#else

void        sd_dict_load(void)        {}
bool        sd_dict_ready(void)       { return false; }
bool        sd_dict_fallback(void)    { return false; }
sd_dict_reason_t sd_dict_fallback_code(void) { return SD_DICT_R_NONE; }
const char *sd_dict_fallback_reason(void)    { return "sd disabled"; }
int         sd_dict_cn_count(void)    { return 0; }
int         sd_dict_cn_lower_bound(const char *s) { (void)s; return 0; }
void        sd_dict_cn_at(int i, dict_word_t *o)  { (void)i; (void)o; }
const char *sd_dict_cn_py(int i)      { (void)i; return ""; }
int         sd_dict_en_count(void)    { return 0; }
int         sd_dict_en_lower_bound(const char *s) { (void)s; return 0; }
const char *sd_dict_en_at(int i)      { (void)i; return ""; }
uint8_t     sd_dict_en_tier(int i)    { (void)i; return 0; }
int         sd_dict_jp_count(void)    { return 0; }
int         sd_dict_jp_lower_bound(const char *s) { (void)s; return 0; }
void        sd_dict_jp_at(int i, dict_word_t *o)  { (void)i; o->cp = 0; o->len = 0; o->rank = 0xFFFF; }
const char *sd_dict_jp_py(int i)      { (void)i; return ""; }
int         sd_dict_jp_cn_idx(int i)  { (void)i; return -1; }

#endif /* SD_CARD_ENABLE */
