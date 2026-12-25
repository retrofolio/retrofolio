/**
 * @file app_yz_over.c
 * @brief 快艇骰子结算下屏：256x64 四级灰弹跳骰子场景（1:1 移植用户原稿）。
 *
 * 层次（与原稿 renderFrame 顺序一致）：
 *   1. 桌面地平线 y=55 + 4x4 Bayer 抖动桌面阴影带（y 56..63）
 *   2. 5 颗快艇骰子的抛物线弹跳 + 动态地面阴影 + 落地微尘
 *   3. 居中得分面板（x 56..199 / y 9..53，双层边框 + 四角 L 高亮）
 *   4. 破纪录：右上角闪烁徽章 + 面板周围十字星芒
 *
 * 点阵与绘图原语走 oled_gfx12.c / font_g12.c（与王座结算共用一套）。
 */

#include "app_yz_over.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "oled_gfx12.h"

#define OV_W        256
#define OV_H        64
#define OV_NFR      120
#define OV_FRAME_MS 33

/* 45° 空中翻滚菱形像素（17x17，'.' 透明） */
static const char *const s_tumble_a[] = {
    "........2........", ".......232.......", "......23332......",
    ".....2330332.....", "....233333332....", "...23333333332...",
    "..2330333330332..", ".233333303333332.", "22233333333333221",
    ".122333333333221.", "..1223333333221..", "...12233033221...",
    "....122333221....", ".....1222221.....", "......12221......",
    ".......121.......", "........1........"
};
static const char *const s_tumble_b[] = {
    "........2........", ".......232.......", "......23332......",
    ".....2333332.....", "....233030332....", "...23333333332...",
    "..2333330333332..", ".233033333330332.", "22233333333333221",
    ".122333333333221.", "..1223303033221..", "...12233333221...",
    "....122333221....", ".....1222221.....", "......12221......",
    ".......121.......", "........1........"
};

/* 正面 3D 斜角骰子（15x15：正面亮白、右下暗部、纯黑点数） */
static void yz_die_upright(int cx, int cy, int face)
{
    const int x0 = cx - 7;
    const int y0 = cy - 7;

    og_fill(x0 + 1, y0, 13, 15, 2);
    og_fill(x0, y0 + 1, 15, 13, 2);

    og_line(x0 + 14, y0 + 2, x0 + 14, y0 + 12, 1);
    og_line(x0 + 2, y0 + 14, x0 + 12, y0 + 14, 1);
    og_pix(x0 + 13, y0 + 13, 1);

    og_fill(x0 + 2, y0 + 2, 11, 11, 3);
    og_line(x0 + 2, y0 + 1, x0 + 12, y0 + 1, 3);
    og_line(x0 + 1, y0 + 2, x0 + 1, y0 + 12, 3);

    const int L = 3, M = 6, R = 9;
    if (face == 1) {
        og_fill(x0 + 6, y0 + 6, 3, 3, 0);
        return;
    }
    if (face == 2) {
        og_fill(x0 + L, y0 + L, 2, 2, 0);
        og_fill(x0 + R, y0 + R, 2, 2, 0);
        return;
    }
    if (face == 3) {
        og_fill(x0 + L, y0 + L, 2, 2, 0);
        og_fill(x0 + M, y0 + M, 2, 2, 0);
        og_fill(x0 + R, y0 + R, 2, 2, 0);
        return;
    }
    if (face == 4 || face == 5) {
        og_fill(x0 + L, y0 + L, 2, 2, 0);
        og_fill(x0 + R, y0 + L, 2, 2, 0);
        og_fill(x0 + L, y0 + R, 2, 2, 0);
        og_fill(x0 + R, y0 + R, 2, 2, 0);
        if (face == 5) {
            og_fill(x0 + M, y0 + M, 2, 2, 0);
        }
        return;
    }
    /* 6：两列三点 */
    og_fill(x0 + L, y0 + L, 2, 2, 0);
    og_fill(x0 + R, y0 + L, 2, 2, 0);
    og_fill(x0 + L, y0 + M, 2, 2, 0);
    og_fill(x0 + R, y0 + M, 2, 2, 0);
    og_fill(x0 + L, y0 + R, 2, 2, 0);
    og_fill(x0 + R, y0 + R, 2, 2, 0);
}

typedef struct {
    int16_t base_x;   /* 212/236 超出 int8_t，写 int8 会溢出成负数、骰子飞到屏外 */
    int8_t drift, period, offset, max_h;
    int8_t faces[3];
} ov_die_t;

/* 五颗骰子的弹跳配置（周期均整除 120，循环首尾零跳变） */
static const ov_die_t s_dice[5] = {
    {  20,   7, 40,  0, 30, { 6, 5, 3 } },
    {  44,  -6, 60, 22, 24, { 4, 2, 0 } },
    { 128,  26, 40, 14, 34, { 5, 1, 6 } },
    { 212,   6, 60,  8, 26, { 3, 6, 0 } },
    { 236,  -7, 40, 28, 31, { 2, 4, 5 } }
};

/* ── 场景 ─────────────────────────────────────────────────────────────── */

static void ov_scene(int frame, float phase, int32_t score, int32_t hi, bool record)
{
    char num[12];

    /* 1. 桌面地平线 + 抖动桌面阴影带 */
    og_line(0, 55, OV_W - 1, 55, 1);
    for (int y = 56; y < OV_H; y++) {
        const float depth = (float)(y - 56) / 8.0f;
        const float val = 0.65f - depth * 0.45f;
        for (int x = 0; x < OV_W; x++) {
            og_dither(x, y, val, false);
        }
    }

    /* 2. 背景层：弹跳骰子 + 地面阴影 + 落地微尘 */
    const int groundY = 55;
    for (int i = 0; i < 5; i++) {
        const ov_die_t *d = &s_dice[i];
        const int totalStep = (frame + d->offset) % OV_NFR;
        const int bounceIdx = totalStep / d->period;
        const float u = (float)(totalStep % d->period) / (float)d->period;

        const float height = 4.0f * u * (1.0f - u) * (float)d->max_h;
        const int dx = d->base_x + (int)lroundf(sinf(phase + (float)i * 1.3f) * (float)d->drift);
        const int dy = (groundY - 7) - (int)lroundf(height);

        const int shadowHalfW = (int)lroundf(8.0f - (height / (float)d->max_h) * 4.5f);
        const int shw = (shadowHalfW < 3) ? 3 : shadowHalfW;
        const uint8_t shadowGray = (height < 6.0f) ? 0 : 1;
        og_line(dx - shw, 56, dx + shw, 56, shadowGray);
        if (height < 10.0f) {
            og_line(dx - shw + 2, 57, dx + shw - 2, 57, 0);
        }

        if (u < 0.16f) {
            const float dt = u / 0.16f;
            const int spread = 6 + (int)(dt * 8.0f);
            const int lift = (int)(dt * 4.0f);
            const uint8_t lv = (dt < 0.5f) ? 3 : 2;
            og_pix_max(dx - spread, groundY - lift, lv);
            og_pix_max(dx + spread, groundY - lift, lv);
            og_pix_max(dx - (int)(spread * 0.6f), groundY - (int)(lift * 1.4f), 2);
            og_pix_max(dx + (int)(spread * 0.6f), groundY - (int)(lift * 1.4f), 2);
        }

        if (u > 0.24f && u < 0.76f) {
            const char *const *sp = (((int)(u * 12.0f) % 2) == 0) ? s_tumble_a : s_tumble_b;
            og_sprite(sp, 17, dx, dy);
        } else {
            int fi = bounceIdx % 3;
            while (fi > 0 && d->faces[fi] == 0) {
                fi--;
            }
            yz_die_upright(dx, dy, d->faces[fi]);
        }
    }

    /* 3. 居中悬浮得分面板 */
    const int px = 56, py = 9, pw = 144, ph = 45;

    for (int y = py + 3; y < py + ph + 3; y++) {
        for (int x = px + pw; x < px + pw + 3; x++) {
            og_dither(x, y, 0.35f, false);
        }
    }
    for (int y = py + ph; y < py + ph + 3; y++) {
        for (int x = px + 3; x < px + pw + 3; x++) {
            og_dither(x, y, 0.35f, false);
        }
    }

    og_fill(px, py, pw, ph, 0);
    og_rect(px, py, pw, ph, 2);
    og_rect(px + 2, py + 2, pw - 4, ph - 4, 1);

    og_line(px, py, px + 4, py, 3);
    og_line(px, py, px, py + 4, 3);
    og_line(px + pw - 5, py, px + pw - 1, py, 3);
    og_line(px + pw - 1, py, px + pw - 1, py + 4, 3);
    og_line(px, py + ph - 1, px + 4, py + ph - 1, 3);
    og_line(px, py + ph - 5, px, py + ph - 1, 3);
    og_line(px + pw - 5, py + ph - 1, px + pw - 1, py + ph - 1, 3);
    og_line(px + pw - 1, py + ph - 5, px + pw - 1, py + ph - 1, 3);

    (void)og_cjk("本次得分：", px + 8, py + 6, 2, 1);
    (void)snprintf(num, sizeof(num), "%ld", (long)score);
    (void)og_digits(num, px + 73, py + 6, 3);

    for (int x = px + 8; x < px + pw - 8; x += 3) {
        og_pix(x, py + 22, 1);
    }

    /* D536：「最高分：」原来 gap=1 一坨排完只有 45px（77..121），左边缘比
       上面「本次得分：」缩进 13px，两行看着不齐。改成逐字定位、字间距 5/5/6
       摊到和「本次得分：」完全同宽——左起 64、冒号起 116、右端 121 三处对齐。
       数字仍从 px+73 起左对齐：4 位数（35px）若改成右对齐会压到冒号。
       D537：用户要「分」字右缘也对上——第一行「分」在 103..114，第二行原来
       98..109 差 5px。改成 最 64 / 高 84 / 分 103 / ：116，「分」与冒号的
       间距也和第一行一样（114→116 空 1px）。 */
    (void)og_cjk("最", px + 8,  py + 27, 2, 0);
    (void)og_cjk("高", px + 28, py + 27, 2, 0);
    (void)og_cjk("分", px + 47, py + 27, 2, 0);
    (void)og_cjk("：", px + 60, py + 27, 2, 0);
    (void)snprintf(num, sizeof(num), "%ld", (long)hi);
    (void)og_digits(num, px + 73, py + 27, record ? 3 : 2);

    /* 4. 破纪录：闪烁徽章 + 星芒 */
    if (record) {
        const bool blinkOn = ((frame / 12) % 2) == 0;
        const int bx = px + pw - 43;
        const int by = py - 7;
        const int bw = 42, bh = 14;

        og_fill(bx, by, bw, bh, blinkOn ? 3 : 0);
        og_rect(bx, by, bw, bh, 3);
        (void)og_cjk("新纪录", bx + 2, by + 1, blinkOn ? 0 : 3, 1);

        static const int8_t stars[4][3] = {
            { -5,  8, 0 }, { 149, 32, 20 }, { -4, 38, 40 }, { 24, -5, 60 }
        };
        for (int i = 0; i < 4; i++) {
            const int sx = px + stars[i][0];
            const int sy = py + stars[i][1];
            const float pulse = sinf(phase * 3.0f + (float)stars[i][2]);
            if (pulse > 0.2f) {
                og_pix(sx, sy, 3);
                if (pulse > 0.65f) {
                    og_pix(sx - 1, sy, 2);
                    og_pix(sx + 1, sy, 2);
                    og_pix(sx, sy - 1, 2);
                    og_pix(sx, sy + 1, 2);
                }
            }
        }
    }
}

/* ── 对外 ─────────────────────────────────────────────────────────────── */

int yz_over_frame_from_ms(uint32_t now_ms)
{
    return (int)((now_ms / OV_FRAME_MS) % (uint32_t)OV_NFR);
}

void yz_over_scene(oled1322_t *o, int frame, int32_t score, int32_t hi, bool record)
{
    if (o == NULL) {
        return;
    }
    og_begin(o);
    if (frame < 0 || frame >= OV_NFR) {
        frame = 0;
    }
    og_fill(0, 0, OV_W, OV_H, 0);   /* 原稿 renderFrame 开头 clearFB(0) */
    if (score > 9999) {
        score = 9999;
    }
    if (hi > 9999) {
        hi = 9999;
    }
    const float phase = (float)frame * (6.28318531f / (float)OV_NFR);
    ov_scene(frame, phase, score, hi, record);
}