#include "oled_gfx12.h"

#include <stdlib.h>
#include <string.h>

#include "font_g12.h"

#define OG_W 256
#define OG_H 64

static oled1322_t *s_o;

static const uint8_t s_bayer[4][4] = {
    { 0,  8,  2, 10 },
    { 12, 4, 14,  6 },
    { 3, 11,  1,  9 },
    { 15, 7, 13,  5 }
};

static inline uint8_t og_get(int x, int y)
{
    const uint8_t b = s_o->fb[y * (OG_W / 2) + (x >> 1)];
    return (x & 1) ? (uint8_t)(b & 0x0FU) : (uint8_t)(b >> 4);
}

void og_begin(oled1322_t *o)
{
    s_o = o;
}

void og_pix(int x, int y, uint8_t lv)
{
    if (s_o == NULL || (unsigned)x >= OG_W || (unsigned)y >= OG_H) {
        return;
    }
    oled1322_pixel(s_o, x, y, (uint8_t)((lv & 3U) * 5U));
}

void og_pix_max(int x, int y, uint8_t lv)
{
    if (s_o == NULL || (unsigned)x >= OG_W || (unsigned)y >= OG_H) {
        return;
    }
    const uint8_t g = (uint8_t)((lv & 3U) * 5U);
    if (og_get(x, y) < g) {
        oled1322_pixel(s_o, x, y, g);
    }
}

void og_dither(int x, int y, float b, bool maxblend)
{
    if (s_o == NULL || (unsigned)x >= OG_W || (unsigned)y >= OG_H) {
        return;
    }
    if (b <= 0.02f) {
        if (!maxblend) {
            oled1322_pixel(s_o, x, y, 0x00U);
        }
        return;
    }
    if (b > 3.0f) {
        b = 3.0f;
    }
    const int   base = (int)b;
    const float frac = b - (float)base;
    const float th = ((float)s_bayer[y & 3][x & 3] + 0.5f) / 16.0f;
    int lv = base + ((frac > th) ? 1 : 0);
    if (lv > 3) {
        lv = 3;
    }
    if (maxblend) {
        og_pix_max(x, y, (uint8_t)lv);
    } else {
        oled1322_pixel(s_o, x, y, (uint8_t)(lv * 5));
    }
}

void og_line(int x0, int y0, int x1, int y1, uint8_t lv)
{
    if (s_o == NULL) {
        return;
    }
    int dx = abs(x1 - x0), dy = abs(y1 - y0);
    const int sx = (x0 < x1) ? 1 : -1;
    const int sy = (y0 < y1) ? 1 : -1;
    int err = dx - dy;
    for (;;) {
        og_pix(x0, y0, lv);
        if (x0 == x1 && y0 == y1) {
            break;
        }
        const int e2 = 2 * err;
        if (e2 > -dy) { err -= dy; x0 += sx; }
        if (e2 < dx)  { err += dx; y0 += sy; }
    }
}

void og_fill(int x, int y, int w, int h, uint8_t lv)
{
    for (int yy = y; yy < y + h; yy++) {
        for (int xx = x; xx < x + w; xx++) {
            og_pix(xx, yy, lv);
        }
    }
}

void og_rect(int x, int y, int w, int h, uint8_t lv)
{
    og_line(x, y, x + w - 1, y, lv);
    og_line(x, y + h - 1, x + w - 1, y + h - 1, lv);
    og_line(x, y, x, y + h - 1, lv);
    og_line(x + w - 1, y, x + w - 1, y + h - 1, lv);
}

void og_circle(int cx, int cy, int r, uint8_t lv)
{
    int x = r, y = 0, err = 1 - r;
    while (x >= y) {
        og_pix(cx + x, cy + y, lv);
        og_pix(cx + y, cy + x, lv);
        og_pix(cx - y, cy + x, lv);
        og_pix(cx - x, cy + y, lv);
        og_pix(cx - x, cy - y, lv);
        og_pix(cx - y, cy - x, lv);
        og_pix(cx + y, cy - x, lv);
        og_pix(cx + x, cy - y, lv);
        y++;
        if (err < 0) {
            err += 2 * y + 1;
        } else {
            x--;
            err += 2 * (y - x) + 1;
        }
    }
}

void og_sprite(const char *const *rows, int n, int cx, int cy)
{
    if (s_o == NULL || rows == NULL) {
        return;
    }
    const int ox = cx - (int)strlen(rows[0]) / 2;
    const int oy = cy - n / 2;
    for (int r = 0; r < n; r++) {
        const char *p = rows[r];
        for (int c = 0; p[c] != '\0'; c++) {
            const char ch = p[c];
            if (ch < '0' || ch > '3') {
                continue;
            }
            og_pix(ox + c, oy + r, (uint8_t)(ch - '0'));
        }
    }
}

void og_sprite_tl(const char *const *rows, int n, int ox, int oy)
{
    if (s_o == NULL || rows == NULL) {
        return;
    }
    for (int r = 0; r < n; r++) {
        const char *p = rows[r];
        for (int c = 0; p[c] != '\0'; c++) {
            const char ch = p[c];
            if (ch < '0' || ch > '3') {
                continue;
            }
            og_pix(ox + c, oy + r, (uint8_t)(ch - '0'));
        }
    }
}

/* 12 行点阵落屏：cjk 走 bit11..bit0，digit 走 bit7..bit0 */
static void og_blit12(const uint16_t *rows, int w, int x, int y, uint8_t lv)
{
    for (int r = 0; r < 12; r++) {
        const uint16_t v = rows[r];
        for (int c = 0; c < w; c++) {
            if ((v & (uint16_t)(1U << (11 - c))) != 0U) {
                og_pix(x + c, y + r, lv);
            }
        }
    }
}

static void og_blit_digit(const uint8_t *rows, int x, int y, uint8_t lv)
{
    for (int r = 0; r < 12; r++) {
        const uint8_t v = rows[r];
        for (int c = 0; c < 8; c++) {
            if ((v & (uint8_t)(1U << (7 - c))) != 0U) {
                og_pix(x + c, y + r, lv);
            }
        }
    }
}

int og_cjk(const char *s, int x, int y, uint8_t lv, int gap)
{
    int cx = x;
    if (s == NULL) {
        return x;
    }
    while (*s != '\0') {
        uint32_t cp = (uint8_t)*s;
        int len = 1;
        if (cp >= 0xF0U) {
            cp &= 0x07U; len = 4;
        } else if (cp >= 0xE0U) {
            cp &= 0x0FU; len = 3;
        } else if (cp >= 0xC0U) {
            cp &= 0x1FU; len = 2;
        }
        for (int k = 1; k < len; k++) {
            if (s[k] == '\0') {
                break;
            }
            cp = (cp << 6) | ((uint8_t)s[k] & 0x3FU);
        }
        s += len;

        uint8_t w = 0;
        const uint16_t *g = font_g12_cjk(cp, &w);
        if (g == NULL) {
            cx += 6;
            continue;
        }
        og_blit12(g, (int)w, cx, y, lv);
        cx += (int)w + gap;
    }
    return cx;
}

int og_digits(const char *s, int x, int y, uint8_t lv)
{
    if (s == NULL) {
        return x;
    }
    int cx = x;
    for (const char *p = s; *p != '\0'; p++) {
        const uint8_t *g = font_g12_digit(*p);
        if (g == NULL) {
            continue;
        }
        og_blit_digit(g, cx, y, lv);
        cx += 9;
    }
    return cx;
}