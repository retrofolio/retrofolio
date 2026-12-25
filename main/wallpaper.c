/**
 * @file wallpaper.c
 * @brief 锁屏壁纸：扫描 /sdcard/wallpapers + 极简 1bit PNG 解码，直接铺满整帧缓冲。
 *
 * 为什么要自己解 PNG：设备上没有 lodepng/zlib，但工程里已有 puff 风格的 inflate
 * （gz_inflate.c，为和风 gzip 写的）。PNG 的 IDAT 就是裸 zlib 流，喂给
 * gz_unzlib() 再按 PNG 规范反滤波即可，省掉一整个第三方解码器。
 *
 * 支持的 PNG 子集（够用且可判定失败）：
 *   - IHDR：位深 1、颜色类型 0（灰度）、无隔行、压缩/滤波方法 0；
 *   - 宽高必须与屏一致（792x272），不做缩放——缩放会把 1bit 图糊成噪点；
 *   - 灰度值 0=黑、1=白，和本工程帧缓冲的 bit 语义一致，直接按行拷。
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <dirent.h>
#include <sys/stat.h>

#include "esp_log.h"
#include "esp_heap_caps.h"

#include "wallpaper.h"
#include "display.h"
#include "gz_inflate.h"

static const char *TAG = "wallpaper";
#define WP_DIR "/sdcard/wallpapers"

static char s_name[WP_MAX][WP_NAME_LEN];
static int  s_n = -1;       /* -1 = 还没扫过 */

/* ── 目录扫描 ───────────────────────────────────────────────────────────── */

static bool has_png_suffix(const char *n)
{
    size_t l = strlen(n);
    if (l < 5) return false;
    const char *s = n + l - 4;
    return (s[0] == '.') &&
           (s[1] == 'p' || s[1] == 'P') &&
           (s[2] == 'n' || s[2] == 'N') &&
           (s[3] == 'g' || s[3] == 'G');
}

int wp_rescan(void)
{
    s_n = 0;
    DIR *d = opendir(WP_DIR);
    if (!d) {
        ESP_LOGW(TAG, "no %s", WP_DIR);
        return 0;
    }
    struct dirent *e;
    while ((e = readdir(d)) != NULL && s_n < WP_MAX) {
        if (e->d_name[0] == '.') continue;
        if (!has_png_suffix(e->d_name)) continue;
        strncpy(s_name[s_n], e->d_name, WP_NAME_LEN - 1);
        s_name[s_n][WP_NAME_LEN - 1] = '\0';
        s_n++;
    }
    closedir(d);
    /* 文件名升序：01.png … 08.png，和出图脚本的编号一致 */
    for (int i = 0; i < s_n; i++)
        for (int j = i + 1; j < s_n; j++)
            if (strcmp(s_name[j], s_name[i]) < 0) {
                char t[WP_NAME_LEN];
                memcpy(t, s_name[i], WP_NAME_LEN);
                memcpy(s_name[i], s_name[j], WP_NAME_LEN);
                memcpy(s_name[j], t, WP_NAME_LEN);
            }
    ESP_LOGI(TAG, "found %d wallpaper(s)", s_n);
    return s_n;
}

int wp_count(void)
{
    if (s_n < 0) return wp_rescan();
    return s_n;
}

bool wp_name(int idx, char *out, int cap)
{
    if (idx < 0 || idx >= wp_count() || !out || cap <= 0) return false;
    snprintf(out, cap, "%s", s_name[idx]);
    return true;
}

/* ── PNG 解码 ───────────────────────────────────────────────────────────── */

static uint32_t rd32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static int paeth(int a, int b, int c)
{
    int p = a + b - c;
    int pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);
    if (pa <= pb && pa <= pc) return a;
    if (pb <= pc) return b;
    return c;
}

/* 把已经 inflate 出来的扫描线（每行 1 字节滤波类型 + rowbytes 像素）反滤波进 fb。 */
static bool unfilter_into_fb(const uint8_t *raw, int raw_len, uint8_t *fb, int w, int h)
{
    const int rowbytes = w / 8;
    if (raw_len < h * (rowbytes + 1)) {
        ESP_LOGW(TAG, "idat short: %d < %d", raw_len, h * (rowbytes + 1));
        return false;
    }

    uint8_t *prev = (uint8_t *)calloc(1, rowbytes);
    uint8_t *cur  = (uint8_t *)malloc(rowbytes);
    if (!prev || !cur) {
        free(prev);
        free(cur);
        return false;
    }

    for (int y = 0; y < h; y++) {
        const uint8_t *src = raw + y * (rowbytes + 1);
        int ft = src[0];
        src++;
        for (int x = 0; x < rowbytes; x++) {
            int a = (x > 0) ? cur[x - 1] : 0;      /* 左 */
            int b = prev[x];                        /* 上 */
            int c = (x > 0) ? prev[x - 1] : 0;      /* 左上 */
            int v = src[x];
            switch (ft) {
            case 0: break;
            case 1: v += a; break;
            case 2: v += b; break;
            case 3: v += (a + b) >> 1; break;
            case 4: v += paeth(a, b, c); break;
            default:
                ESP_LOGW(TAG, "bad filter %d at row %d", ft, y);
                free(prev);
                free(cur);
                return false;
            }
            cur[x] = (uint8_t)v;
        }
        /* D322：本工程帧缓冲与 PNG 灰度同极性——1=白（纸）、0=黑（墨），直接整字节拷。
           D317 曾按"PNG 1=白、fb 1=黑"取反，结果锁屏壁纸整体反相（白底黑线变黑底白线）。
           教训：验帧不要用 PBM 预览（PBM 规范 1=黑，会二次反相掩盖问题），
           以屏上实拍/像素极性为准。 */
        uint8_t *dst = fb + (size_t)y * rowbytes;
        memcpy(dst, cur, rowbytes);
        memcpy(prev, cur, rowbytes);
    }
    free(prev);
    free(cur);
    return true;
}

static bool decode_png_file(const char *path, uint8_t *fb, int w, int h)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        ESP_LOGW(TAG, "open fail %s", path);
        return false;
    }
    fseek(f, 0, SEEK_END);
    long fsz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (fsz < 64 || fsz > 512 * 1024) {
        fclose(f);
        ESP_LOGW(TAG, "size %ld out of range", fsz);
        return false;
    }
    uint8_t *buf = (uint8_t *)heap_caps_malloc((size_t)fsz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) buf = (uint8_t *)malloc((size_t)fsz);
    if (!buf) {
        fclose(f);
        return false;
    }
    size_t got = fread(buf, 1, (size_t)fsz, f);
    fclose(f);
    if (got != (size_t)fsz) {
        free(buf);
        return false;
    }

    static const uint8_t magic[8] = {0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a};
    if (memcmp(buf, magic, 8) != 0) {
        ESP_LOGW(TAG, "not png");
        free(buf);
        return false;
    }

    int iw = 0, ih = 0;
    bool ok_hdr = false;
    /* IDAT 可能被拆成多块，按顺序首尾相接放进 dst 侧的连续区间 */
    const int rowbytes = w / 8;
    const int raw_cap = h * (rowbytes + 1);
    uint8_t *raw = (uint8_t *)heap_caps_malloc((size_t)raw_cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!raw) raw = (uint8_t *)malloc((size_t)raw_cap);
    if (!raw) {
        free(buf);
        return false;
    }
    int raw_len = -1;
    int idat_off = 0;

    long p = 8;
    while (p + 8 <= (long)got) {
        uint32_t len = rd32(buf + p);
        const uint8_t *type = buf + p + 4;
        const uint8_t *data = buf + p + 8;
        if (p + 12 + (long)len > (long)got) break;

        if (memcmp(type, "IHDR", 4) == 0 && len >= 13) {
            iw = (int)rd32(data);
            ih = (int)rd32(data + 4);
            int depth = data[8], ctype = data[9];
            int inter = data[12];
            ok_hdr = (depth == 1 && ctype == 0 && data[10] == 0 && data[11] == 0 && inter == 0);
            if (!ok_hdr) {
                ESP_LOGW(TAG, "%s: unsupported png (depth=%d type=%d interlace=%d)",
                         path, depth, ctype, inter);
                break;
            }
            if (iw != w || ih != h) {
                ESP_LOGW(TAG, "%s: %dx%d != screen %dx%d", path, iw, ih, w, h);
                ok_hdr = false;
                break;
            }
        } else if (memcmp(type, "IDAT", 4) == 0) {
            if (idat_off + (int)len > raw_cap) {      /* 流比预期长：只留前 raw_cap 字节 */
                int take = raw_cap - idat_off;
                if (take > 0) memcpy(raw + idat_off, data, (size_t)take);
                idat_off = raw_cap;
            } else {
                memcpy(raw + idat_off, data, len);
                idat_off += (int)len;
            }
        } else if (memcmp(type, "IEND", 4) == 0) {
            break;
        }
        p += 12 + (long)len;
    }

    bool ok = false;
    if (ok_hdr && idat_off > 2) {
        /* 先原地当滑动窗口用不了（raw 是压缩后的 IDAT），另开一块放解压结果 */
        uint8_t *out = (uint8_t *)heap_caps_malloc((size_t)raw_cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!out) out = (uint8_t *)malloc((size_t)raw_cap);
        if (out) {
            raw_len = gz_unzlib(raw, idat_off, out, raw_cap);
            if (raw_len > 0) ok = unfilter_into_fb(out, raw_len, fb, w, h);
            else ESP_LOGW(TAG, "%s: inflate failed", path);
            free(out);
        }
    }
    free(raw);
    free(buf);
    return ok;
}

/* ══ 通用 PNG → 1bit 屏：自动 cover 缩放 + 灰度 + Floyd–Steinberg 抖动 ══════
 *
 * 上面那条路径要求"792x272 / 位深 1 / 灰度 / 无隔行"，符合就直通拷贝，最快。
 * 但用户往 /wallpapers 里丢的图多是 8bit 彩色、尺寸也随意，于是这里补一条转码路径：
 *   IHDR 位深 1/2/4/8，颜色类型 0(灰度) / 2(RGB) / 3(调色板) / 4(灰度+alpha) / 6(RGBA)，
 *   仍只做非隔行、压缩/滤波方法 0、位深 16 不支持（罕见且吃内存）。
 *
 * 内存账先算清再分配，不赌 malloc：
 *   文件 buf + IDAT 拼接 buf + 解压结果 + 灰度图 四块同时在世，
 *   超过 WP_CONV_BUDGET 直接拒绝并打日志（调用方回退默认 logo）。
 *
 * 转码结果缓存到 /wallpapers/.cache/<名>.1b（27KB 左右），
 * 头 8 字节存 magic + 源文件字节数，源文件没变就直接读缓存——
 * 否则每次亮屏锁屏都要重解码一张几 MB 的图，又慢又费电。
 */

#define WP_CONV_MAXFILE (1536 * 1024)
#define WP_CONV_BUDGET  (4u * 1024 * 1024)
#define WP_CACHE_DIR    WP_DIR "/.cache"
#define WP_CACHE_MAGIC  0x57314231u   /* "W1B1" */

typedef struct {
    int w, h, depth, ctype, inter;
} png_info_t;

static void *wp_psram(size_t n)
{
    void *p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!p) p = malloc(n);
    return p;
}

/* 只读文件头 33 字节，判断走直通还是转码 */
static bool png_probe(const char *path, png_info_t *pi)
{
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    uint8_t hd[33];
    size_t n = fread(hd, 1, sizeof hd, f);
    fclose(f);
    if (n < 33) return false;
    static const uint8_t magic[8] = {0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a};
    if (memcmp(hd, magic, 8) != 0) return false;
    if (memcmp(hd + 12, "IHDR", 4) != 0) return false;
    pi->w     = (int)rd32(hd + 16);
    pi->h     = (int)rd32(hd + 20);
    pi->depth = hd[24];
    pi->ctype = hd[25];
    pi->inter = hd[28];
    return pi->w > 0 && pi->h > 0;
}

static int png_channels(int ctype)
{
    switch (ctype) {
    case 0: return 1;
    case 2: return 3;
    case 3: return 1;
    case 4: return 2;
    case 6: return 4;
    default: return 0;
    }
}

static inline uint8_t wp_luma(int r, int g, int b)
{
    return (uint8_t)((77 * r + 150 * g + 29 * b) >> 8);
}

static bool cache_read(const char *name, long src_sz, uint8_t *fb, int fb_bytes)
{
    char p[96];
    snprintf(p, sizeof p, WP_CACHE_DIR "/%s.1b", name);
    FILE *f = fopen(p, "rb");
    if (!f) return false;
    uint8_t hd[8];
    bool ok = false;
    if (fread(hd, 1, 8, f) == 8 && rd32(hd) == WP_CACHE_MAGIC &&
        rd32(hd + 4) == (uint32_t)src_sz) {
        ok = fread(fb, 1, (size_t)fb_bytes, f) == (size_t)fb_bytes;
    }
    fclose(f);
    return ok;
}

static void cache_write(const char *name, long src_sz, const uint8_t *fb, int fb_bytes)
{
    mkdir(WP_CACHE_DIR, 0777);
    char p[96];
    snprintf(p, sizeof p, WP_CACHE_DIR "/%s.1b", name);
    FILE *f = fopen(p, "wb");
    if (!f) return;
    uint8_t hd[8];
    hd[0] = 'W'; hd[1] = '1'; hd[2] = 'B'; hd[3] = '1';
    hd[4] = (uint8_t)((uint32_t)src_sz >> 24);
    hd[5] = (uint8_t)((uint32_t)src_sz >> 16);
    hd[6] = (uint8_t)((uint32_t)src_sz >> 8);
    hd[7] = (uint8_t)((uint32_t)src_sz);
    fwrite(hd, 1, 8, f);
    fwrite(fb, 1, (size_t)fb_bytes, f);
    fclose(f);
}

/* 把一行反滤波后的原始样本转成 8bit 灰度，写进 gray[y*w..] */
static void row_to_gray(const uint8_t *cur, uint8_t *dst, int w,
                        int depth, int ctype, const uint8_t *plte, int plte_n)
{
    int ch = png_channels(ctype);
    if (depth == 8) {
        for (int x = 0; x < w; x++) {
            const uint8_t *s = cur + (size_t)x * ch;
            uint8_t v;
            switch (ctype) {
            case 0: v = s[0]; break;
            case 2: v = wp_luma(s[0], s[1], s[2]); break;
            case 3: {
                int i = s[0];
                v = (i < plte_n) ? wp_luma(plte[i * 3], plte[i * 3 + 1], plte[i * 3 + 2]) : 255;
                break;
            }
            case 4: v = (uint8_t)((s[0] * s[1] + 255 * (255 - s[1])) / 255); break;
            default: {
                int a = s[3];
                int r = (s[0] * a + 255 * (255 - a)) / 255;
                int g = (s[1] * a + 255 * (255 - a)) / 255;
                int b = (s[2] * a + 255 * (255 - a)) / 255;
                v = wp_luma(r, g, b);
                break;
            }
            }
            dst[x] = v;
        }
        return;
    }

    /* 位深 1/2/4：只有灰度(0)和调色板(3)，每像素按 MSB 先打包 */
    const int per_byte = 8 / depth;
    const int mask = (1 << depth) - 1;
    const int scale = 255 / mask;   /* 1→255, 3→85, 15→17 */
    for (int x = 0; x < w; x++) {
        int byte = cur[x / per_byte];
        int shift = 8 - depth * (x % per_byte + 1);
        int v = (byte >> shift) & mask;
        if (ctype == 3) {
            dst[x] = (v < plte_n) ? wp_luma(plte[v * 3], plte[v * 3 + 1], plte[v * 3 + 2]) : 255;
        } else {
            dst[x] = (uint8_t)(v * scale);
        }
    }
}

/* 灰度图 → 目标帧：cover 缩放（双线性）+ FS 抖动，1=白与帧缓冲同极性 */
static bool gray_to_fb(const uint8_t *gray, int iw, int ih, uint8_t *fb, int W, int H)
{
    const int rowbytes = W / 8;
    memset(fb, 0, (size_t)rowbytes * H);

    double kx = (double)W / (double)iw;
    double ky = (double)H / (double)ih;
    double k  = (kx > ky) ? kx : ky;              /* 铺满：取大的放大倍数，多出来的裁掉 */
    double ox = (iw - (double)W / k) * 0.5;       /* 居中裁剪起点 */
    double oy = (ih - (double)H / k) * 0.5;

    int16_t *e0 = (int16_t *)wp_psram(sizeof(int16_t) * (W + 2));
    int16_t *e1 = (int16_t *)wp_psram(sizeof(int16_t) * (W + 2));
    if (!e0 || !e1) { free(e0); free(e1); return false; }
    memset(e0, 0, sizeof(int16_t) * (W + 2));
    memset(e1, 0, sizeof(int16_t) * (W + 2));

    for (int y = 0; y < H; y++) {
        double sy = oy + (y + 0.5) / k - 0.5;
        if (sy < 0) sy = 0;
        if (sy > ih - 1) sy = ih - 1;
        int y0 = (int)sy;
        int y1 = (y0 + 1 < ih) ? y0 + 1 : y0;
        double fy = sy - y0;
        const uint8_t *r0 = gray + (size_t)y0 * iw;
        const uint8_t *r1 = gray + (size_t)y1 * iw;
        uint8_t *orow = fb + (size_t)y * rowbytes;

        for (int x = 0; x < W; x++) {
            double sx = ox + (x + 0.5) / k - 0.5;
            if (sx < 0) sx = 0;
            if (sx > iw - 1) sx = iw - 1;
            int x0 = (int)sx;
            int x1 = (x0 + 1 < iw) ? x0 + 1 : x0;
            double fx = sx - x0;
            double top = r0[x0] + (r0[x1] - r0[x0]) * fx;
            double bot = r1[x0] + (r1[x1] - r1[x0]) * fx;
            int v = (int)(top + (bot - top) * fy + 0.5) + e0[x + 1];
            if (v < 0) v = 0;
            if (v > 255) v = 255;
            int o = (v > 127) ? 255 : 0;
            if (o) orow[x >> 3] |= (uint8_t)(0x80 >> (x & 7));
            int err = v - o;
            e0[x + 2] += (int16_t)((err * 7) >> 4);
            e1[x]     += (int16_t)((err * 3) >> 4);
            e1[x + 1] += (int16_t)((err * 5) >> 4);
            e1[x + 2] += (int16_t)((err * 1) >> 4);
        }
        int16_t *t = e0; e0 = e1; e1 = t;
        memset(e1, 0, sizeof(int16_t) * (W + 2));
    }
    free(e0);
    free(e1);
    return true;
}

static bool decode_png_any(const char *path, const char *name, uint8_t *fb, int W, int H)
{
    struct stat st;
    if (stat(path, &st) != 0) return false;
    long fsz = (long)st.st_size;
    if (fsz <= 64 || fsz > WP_CONV_MAXFILE) {
        ESP_LOGW(TAG, "%s: file %ld B out of range", name, fsz);
        return false;
    }

    png_info_t pi;
    if (!png_probe(path, &pi)) return false;
    int ch = png_channels(pi.ctype);
    if (ch == 0 || pi.inter != 0 ||
        (pi.depth != 1 && pi.depth != 2 && pi.depth != 4 && pi.depth != 8)) {
        ESP_LOGW(TAG, "%s: unsupported (depth=%d type=%d interlace=%d)",
                 name, pi.depth, pi.ctype, pi.inter);
        return false;
    }

    size_t rowbytes = ((size_t)pi.w * ch * pi.depth + 7) / 8;
    size_t raw_cap  = (size_t)pi.h * (rowbytes + 1);
    size_t gray_cap = (size_t)pi.w * pi.h;
    size_t need = (size_t)fsz + raw_cap * 2 + gray_cap;
    if (need > WP_CONV_BUDGET) {
        ESP_LOGW(TAG, "%s: %dx%d needs %u B (limit %u), skip",
                 name, pi.w, pi.h, (unsigned)need, (unsigned)WP_CONV_BUDGET);
        return false;
    }

    bool ok = false;
    uint8_t *file = (uint8_t *)wp_psram((size_t)fsz);
    uint8_t *idat = (uint8_t *)wp_psram((size_t)fsz);
    uint8_t *raw  = (uint8_t *)wp_psram(raw_cap);
    uint8_t *gray = (uint8_t *)wp_psram(gray_cap);
    uint8_t *prev = (uint8_t *)wp_psram(rowbytes);
    uint8_t *cur  = (uint8_t *)wp_psram(rowbytes);
    uint8_t plte[256 * 3];
    int plte_n = 0;
    if (!file || !idat || !raw || !gray || !prev || !cur) goto done;

    {
        FILE *f = fopen(path, "rb");
        if (!f) goto done;
        size_t got = fread(file, 1, (size_t)fsz, f);
        fclose(f);
        if (got != (size_t)fsz) goto done;
    }

    memset(prev, 0, rowbytes);
    size_t idat_len = 0;
    {
        long p = 8;
        while (p + 12 <= fsz) {
            uint32_t len = rd32(file + p);
            const uint8_t *type = file + p + 4;
            const uint8_t *data = file + p + 8;
            if (len > (uint32_t)(fsz - p - 12)) break;
            if (memcmp(type, "PLTE", 4) == 0 && len >= 3) {
                plte_n = (int)(len / 3);
                if (plte_n > 256) plte_n = 256;
                memcpy(plte, data, (size_t)plte_n * 3);
            } else if (memcmp(type, "IDAT", 4) == 0) {
                if (idat_len + len > (size_t)fsz) len = (uint32_t)((size_t)fsz - idat_len);
                memcpy(idat + idat_len, data, len);
                idat_len += len;
            } else if (memcmp(type, "IEND", 4) == 0) {
                break;
            }
            p += 12 + (long)len;
        }
    }
    if (idat_len == 0) {
        ESP_LOGW(TAG, "%s: no IDAT", name);
        goto done;
    }
    if (pi.ctype == 3 && plte_n == 0) {
        ESP_LOGW(TAG, "%s: palette png without PLTE", name);
        goto done;
    }

    int raw_len = gz_unzlib(idat, (int)idat_len, raw, (int)raw_cap);
    if (raw_len < (int)raw_cap) {
        ESP_LOGW(TAG, "%s: inflate %d/%u", name, raw_len, (unsigned)raw_cap);
        goto done;
    }

    for (int y = 0; y < pi.h; y++) {
        const uint8_t *s = raw + (size_t)y * (rowbytes + 1);
        int ft = s[0];
        s++;
        for (size_t x = 0; x < rowbytes; x++) {
            int a = (x > 0) ? cur[x - 1] : 0;
            int b = prev[x];
            int c = (x > 0) ? prev[x - 1] : 0;
            int v = s[x];
            switch (ft) {
            case 0: break;
            case 1: v += a; break;
            case 2: v += b; break;
            case 3: v += (a + b) >> 1; break;
            case 4: v += paeth(a, b, c); break;
            default:
                ESP_LOGW(TAG, "%s: bad filter %d at row %d", name, ft, y);
                goto done;
            }
            cur[x] = (uint8_t)v;
        }
        row_to_gray(cur, gray + (size_t)y * pi.w, pi.w, pi.depth, pi.ctype, plte, plte_n);
        memcpy(prev, cur, rowbytes);
    }

    /* 解压结果和灰度图都在手了，raw/idat/file 先放掉再抖动，省峰值 */
    free(raw);  raw = NULL;
    free(idat); idat = NULL;
    free(file); file = NULL;
    free(prev); prev = NULL;
    free(cur);  cur = NULL;

    ok = gray_to_fb(gray, pi.w, pi.h, fb, W, H);

done:
    free(file); free(idat); free(raw); free(gray); free(prev); free(cur);
    if (ok) ESP_LOGI(TAG, "%s: %dx%d depth=%d type=%d -> %dx%d 1bit",
                     name, pi.w, pi.h, pi.depth, pi.ctype, W, H);
    return ok;
}

bool wp_render(uint8_t *fb, int idx)
{
    if (!fb) return false;
    if (idx < 0 || idx >= wp_count()) return false;
    char path[64];
    snprintf(path, sizeof(path), WP_DIR "/%s", s_name[idx]);
    int w = g_display.m.width, h = g_display.m.height;
    if (w % 8 != 0) return false;
    int fb_bytes = (w / 8) * h;

    struct stat st;
    long src_sz = (stat(path, &st) == 0) ? (long)st.st_size : 0;

    /* 1) 转码缓存命中：直接铺帧，最省 */
    if (src_sz > 0 && cache_read(s_name[idx], src_sz, fb, fb_bytes)) {
        ESP_LOGI(TAG, "render %s -> cache", s_name[idx]);
        return true;
    }

    /* 2) 原生 792x272/1bit/灰度 直通 */
    png_info_t pi;
    bool native = png_probe(path, &pi) && pi.depth == 1 && pi.ctype == 0 &&
                  pi.inter == 0 && pi.w == w && pi.h == h;
    bool ok = native ? decode_png_file(path, fb, w, h) : false;

    /* 3) 兜底转码：任意尺寸/位深/颜色自动缩放 + 灰度 + 抖动 */
    if (!ok) ok = decode_png_any(path, s_name[idx], fb, w, h);
    if (ok && !native && src_sz > 0) cache_write(s_name[idx], src_sz, fb, fb_bytes);

    ESP_LOGI(TAG, "render %s -> %s", s_name[idx], ok ? "ok" : "fail");
    return ok;
}