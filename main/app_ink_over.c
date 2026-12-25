/**
 * @file app_ink_over.c
 * @brief 墨铁王朝「王朝覆灭」下屏：256x64 四级灰 120 帧无缝循环（1:1 移植用户原稿）。
 *
 * 层次（与原稿 renderFrame 同序）：
 *   1. 地面 y=52 起 4x4 Bayer 抖动过渡 + 两处裂纹
 *   2. 10 颗缓慢飘落的灰烬
 *   3. 左侧：断裂倾斜王冠（宝石微光）+ 石质烛台（摇曳烛火 + Bayer 光晕 + 12 缕上升烟）
 *   4. 右侧：裂痕石柱 + 斜插倾倒旗杆（矛头 + 20 段随风撕裂旗布）
 *   5. 死因专属边缘暗纹（军队长矛 / 金库飘落金币 / 民众两侧火把 / 教会十字圣徽）
 *   6. 居中牌匾：王朝覆灭 + 死因 + 在位/最长年数 + 破纪录徽章 + RIP
 */

#include "app_ink_over.h"

#include <math.h>
#include <stdio.h>

#include "oled_gfx12.h"

#define IO_W        256
#define IO_H        64
#define IO_NFR      120
#define IO_FRAME_MS 33

/* 断裂倾斜的王冠（22x11，画在 16,42） */
static const char *const s_broken_crown[] = {
    "......3...............",
    ".....232......2.......",
    "..2..232.....222......",
    ".232.222....2321......",
    ".22212221..12221......",
    ".122223221.1221.......",
    "..2222222222221.......",
    "..1222322222211.......",
    "...12222222211........",
    "...11122221111........",
    "....111111111........."
};

/* 高脚石质烛台与融化残蜡（11x21，画在 40,31） */
static const char *const s_candle[] = {
    ".....2.....",
    "....232....",
    "....222....",
    "....221....",
    "....232....",
    "....222....",
    "....121....",
    "....121....",
    "....121....",
    "...22222...",
    "...12221...",
    "....121....",
    "....121....",
    "....121....",
    "....121....",
    "....121....",
    "....121....",
    "...12221...",
    "..1122211..",
    ".111222111.",
    "11111111111"
};

/* 裂痕残破石柱（16x25，画在 232,28） */
static const char *const s_pillar[] = {
    "...222211.......",
    "..22222111......",
    "..22211111......",
    "...2211111......",
    "...2111111......",
    "...2110111......",
    "...2110011......",
    "...2111011......",
    "...2111111......",
    "...2111111......",
    "...2111111......",
    "...2101111......",
    "...2100111......",
    "...2111111......",
    "...2111111......",
    "...2111111......",
    "...2111111......",
    "...2111011......",
    "...2111011......",
    "...2111111......",
    "...2111111......",
    "...2111111......",
    "..221111111.....",
    ".22111111111....",
    ".21111111111...."
};

/* 10 颗缓慢飘落的灰烬（120 帧整数倍，无缝循环） */
typedef struct {
    int8_t  x0, y0, drift, speed, gray;
} io_ash_t;

static const io_ash_t s_ash[10] = {
    {  14,  4,  8, 1, 1 },
    {  36, 18, -6, 1, 2 },
    {  52, 34,  5, 1, 1 },
    { 204,  8, -7, 1, 1 },
    { 222, 22,  6, 1, 2 },
    { 244, 12, -8, 1, 1 },
    {  28, 44,  4, 1, 1 },
    { 232, 38, -5, 1, 1 },
    { 108,  2,  6, 1, 1 },
    { 164,  5, -6, 1, 1 }
};

/* 死因文案：墨铁 8 种死因按四维归并到稿子的四套文案/暗纹
   （0/1 教权 → 教会审判，2/3 民心 → 民众暴走，
     4/5 军备 → 军队叛乱，6/7 国库 → 财政破产） */
static const char *const s_cause_text[4] = {
    "死因：军队叛乱",
    "死因：民众暴走",
    "死因：财政破产",
    "死因：教会审判"
};
enum { CAUSE_ARMY = 0, CAUSE_PEOPLE, CAUSE_TREASURY, CAUSE_CHURCH };

static int io_cause_from_death(uint8_t death)
{
    if (death > 7) {
        return CAUSE_ARMY;
    }
    const int stat = death >> 1;   /* 0=教 1=民 2=军 3=金 */
    switch (stat) {
    case 0:  return CAUSE_CHURCH;
    case 1:  return CAUSE_PEOPLE;
    case 2:  return CAUSE_ARMY;
    default: return CAUSE_TREASURY;
    }
}

/* 5x7 RIP：稿子里左上角的极简氛围标 */
static void io_ascii5x7_rip(int x, int y, uint8_t lv)
{
    static const char *const rows_r[] = {
        "#####", "#...#", "#...#", "#####", "#.#..", "#..#.", "#...#"
    };
    static const char *const rows_i[] = {
        "#####", "..#..", "..#..", "..#..", "..#..", "..#..", "#####"
    };
    static const char *const rows_p[] = {
        "####.", "#...#", "#...#", "####.", "#....", "#....", "#...."
    };
    static const char *const *const glyphs[3] = { rows_r, rows_i, rows_p };
    for (int g = 0; g < 3; g++) {
        const char *const *rows = glyphs[g];
        for (int r = 0; r < 7; r++) {
            for (int c = 0; c < 5; c++) {
                if (rows[r][c] == '#') {
                    og_pix(x + g * 6 + c, y + r, lv);
                }
            }
        }
    }
}

/* 死因专属边缘暗纹 */
static void io_cause_vignette(int cause, int frame, float phase)
{
    if (cause == CAUSE_ARMY) {
        /* 军队叛乱：左侧交叉长矛剪影与矛尖冷光 */
        og_line(6, 51, 20, 14, 1);
        og_line(20, 51, 6, 14, 1);
        const uint8_t glint = (sinf(phase * 2.0f) > 0.35f) ? 3 : 2;
        og_pix(20, 13, glint);
        og_pix(6, 13, glint);
        og_pix(19, 15, 2);
        og_pix(7, 15, 2);
    } else if (cause == CAUSE_TREASURY) {
        /* 财政破产：两侧缓慢飘落的暗淡金币 */
        for (int i = 0; i < 4; i++) {
            const int cx = (i < 2) ? (12 + i * 26) : (210 + (i - 2) * 28);
            const int cy = (i * 19 + frame) % 52;
            const uint8_t edge = (sinf(phase * 3.0f + (float)i) > 0.0f) ? 2 : 1;
            og_circle(cx, cy, 2, edge);
            og_pix(cx, cy, 1);
        }
    } else if (cause == CAUSE_PEOPLE) {
        /* 民众暴走：底部两侧隐约跃动的火把暗光 */
        const float flicker = 1.4f + sinf(phase * 4.0f) * 0.45f;
        for (int y = 38; y < 53; y++) {
            for (int x = 0; x < 18; x++) {
                const float d = sqrtf((float)((x - 4) * (x - 4)) + (float)((y - 50) * (y - 50)));
                if (d < 16.0f) {
                    og_dither(x, y, (1.0f - d / 16.0f) * flicker, true);
                }
            }
            for (int x = 238; x < 256; x++) {
                const float d = sqrtf((float)((x - 252) * (x - 252)) + (float)((y - 50) * (y - 50)));
                if (d < 16.0f) {
                    og_dither(x, y, (1.0f - d / 16.0f) * flicker, true);
                }
            }
        }
    } else {
        /* 教会审判：左上方极简十字圣徽 + 缓缓上升的熏香微烟 */
        const int cx = 14, cy = 16;
        const uint8_t glow = (sinf(phase * 2.0f) > 0.2f) ? 2 : 1;
        og_line(cx, cy - 6, cx, cy + 8, glow);
        og_line(cx - 5, cy - 1, cx + 5, cy - 1, glow);
        og_pix(cx, cy - 1, 3);
        for (int i = 0; i < 10; i++) {
            const int sy = 48 - i * 2;
            const int sx = 244 + (int)lroundf(sinf(phase * 2.0f + (float)i * 0.7f) * 2.0f);
            og_pix_max(sx, sy, (uint8_t)((i < 5) ? 2 : 1));
        }
    }
}

static void io_scene(int frame, float phase, int cause, int reign, int best)
{
    /* ── 1. 地面 (y = 52..63)：4x4 Bayer 抖动过渡 + 裂纹 ── */
    og_line(0, 52, IO_W - 1, 52, 2);
    for (int y = 53; y < IO_H; y++) {
        const float depth = (float)(y - 52) / 12.0f;
        const float base_light = 0.85f - depth * 0.55f;
        for (int x = 0; x < IO_W; x++) {
            og_dither(x, y, base_light, false);
        }
    }
    og_line(18, 55, 29, 59, 0);
    og_line(29, 59, 36, 57, 0);
    og_line(214, 54, 224, 60, 0);
    og_line(224, 60, 231, 61, 0);

    /* ── 2. 背景飘落灰烬 ── */
    for (int i = 0; i < 10; i++) {
        const io_ash_t *a = &s_ash[i];
        const float t = (float)frame / (float)IO_NFR * (float)a->speed;
        const float ax = (float)a->x0 + sinf(phase * 2.0f + (float)a->y0) * 3.5f
                         + fmodf(t * (float)a->drift, 16.0f);
        const float ay = fmodf((float)a->y0 + t * 52.0f, 52.0f);
        og_pix_max((int)ax, (int)ay, (uint8_t)a->gray);
    }

    /* ── 3. 左侧：断裂王冠 + 石质烛台 ── */
    og_sprite_tl(s_broken_crown, 11, 16, 42);
    if (sinf(phase * 2.0f) > 0.35f) {
        og_pix(22, 43, 3);
        og_pix(21, 43, 2);
        og_pix(23, 43, 2);
    }

    og_sprite_tl(s_candle, 21, 40, 31);
    const int flame_x = 45 + (int)lroundf(sinf(phase * 4.0f) * 0.6f);
    const int flame_y = 29;
    for (int y = 18; y < 40; y++) {
        for (int x = 34; x < 56; x++) {
            const float d = sqrtf((float)((x - flame_x) * (x - flame_x)) +
                                  (float)((y - flame_y) * (y - flame_y)));
            if (d < 11.0f) {
                og_dither(x, y, (1.0f - d / 11.0f) * (1.2f + sinf(phase * 6.0f) * 0.25f), true);
            }
        }
    }
    og_pix(flame_x, flame_y, 3);
    og_pix(flame_x, flame_y - 1, (sinf(phase * 6.0f) > 0.0f) ? 3 : 2);

    for (int i = 0; i < 12; i++) {
        const int age = (frame + i * 10) % IO_NFR;
        const float u = (float)age / (float)IO_NFR;
        const float sy = 27.0f - u * 23.0f;
        const float sx = 45.0f + sinf(u * 3.14159265f * 4.0f + (float)i * 0.3f) *
                         (1.5f + u * 3.0f);
        if (u < 0.85f) {
            og_pix_max((int)sx, (int)sy, (uint8_t)((u < 0.35f) ? 2 : 1));
        }
    }

    /* ── 4. 右侧：残破石柱 + 斜插倾倒战旗 ── */
    og_sprite_tl(s_pillar, 25, 232, 28);

    og_line(204, 52, 224, 14, 2);
    og_pix(224, 13, 3);   /* 旗杆顶端金属矛头 */

    for (int dx = 1; dx <= 20; dx++) {
        const float t = (float)dx / 20.0f;
        const float wave = sinf((float)dx * 0.32f - phase * 2.0f) * (t * 2.4f);
        const int top_y = (int)lroundf(16.0f + t * 5.0f + wave);
        int height = (int)lroundf(11.0f - t * 6.0f - (((dx % 5) == 0) ? 2.0f : 0.0f));
        if (height < 2) {
            height = 2;
        }
        const uint8_t cloth_gray =
            (cosf((float)dx * 0.32f - phase * 2.0f) > 0.25f) ? 2 : 1;
        for (int y = top_y; y < top_y + height; y++) {
            og_pix(223 - dx, y, (y == top_y) ? (uint8_t)2 : cloth_gray);
        }
    }

    io_cause_vignette(cause, frame, phase);

    /* ── 5. 前景居中牌匾 (x 58..198, y 6..58, 141x53) ── */
    const int px = 58, py = 6, pw = 141, ph = 53;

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

    /* 标题：王朝覆灭（4*12 + 3*3 = 57px，居中） */
    (void)og_cjk("王朝覆灭", px + (int)lroundf((float)(pw - 57) / 2.0f), py + 6, 3, 3);

    og_line(px + 10, py + 20, px + pw - 11, py + 20, 1);
    og_pix(px + pw / 2, py + 20, 3);

    /* 死因行：四套文案都是「死因：+4 字」共 7 个字形，
       宽 = 6 个汉字 72 + 全角冒号 6 + 6 个 gap 2 = 90px，居中落 x = px + 25。
       原来 lv2 + gap1：12px 的密笔画（教会审判）在 OLED 上糊成一团，
       看着像「孝會審判」，升到 lv3 并把字距放到 2 才分得开。 */
    (void)og_cjk(s_cause_text[cause], px + 25, py + 23, 3, 2);

    for (int x = px + 10; x < px + pw - 10; x += 3) {
        og_pix(x, py + 36, 1);
    }

    /* 底部：在位 XX 年 · 最长 XX 年 */
    int ry = reign;
    int by = best;
    if (ry < 0) ry = 0;
    if (ry > 99) ry = 99;
    if (by < 0) by = 0;
    if (by > 99) by = 99;
    const bool record = (reign >= best && reign > 0);

    char ry_str[8], by_str[8];
    (void)snprintf(ry_str, sizeof(ry_str), "%02d", ry);
    (void)snprintf(by_str, sizeof(by_str), "%02d", by);

    int cx = px + 6;
    (void)og_cjk("在位", cx, py + 37, 2, 0);
    cx = og_digits(ry_str, cx + 25, py + 37, 3);
    (void)og_cjk("年", cx + 1, py + 37, 2, 0);

    int rx = px + 73;
    (void)og_cjk("最长", rx, py + 37, 2, 0);
    rx = og_digits(by_str, rx + 25, py + 37, record ? 3 : 2);
    (void)og_cjk("年", rx + 1, py + 37, 2, 0);

    /* 破纪录闪烁徽章 */
    if (record) {
        const bool blink_on = ((frame / 12) % 2) == 0;
        const int bx = px + pw - 42;
        const int byy = py - 7;
        const int bw = 40, bh = 14;
        og_fill(bx, byy, bw, bh, blink_on ? 3 : 0);
        og_rect(bx, byy, bw, bh, 3);
        (void)og_cjk("新纪录", bx + 2, byy + 1, blink_on ? 0 : 3, 0);
    }

    io_ascii5x7_rip(px + 7, py + 8, 1);
}

int ink_over_frames(void)
{
    return IO_NFR;
}

int ink_over_frame_from_ms(uint32_t now_ms)
{
    return (int)((now_ms / IO_FRAME_MS) % (uint32_t)IO_NFR);
}

void ink_over_scene(oled1322_t *o, int frame, uint8_t death, int reign, int best)
{
    if (o == NULL) {
        return;
    }
    og_begin(o);
    if (frame < 0 || frame >= IO_NFR) {
        frame = 0;
    }
    og_fill(0, 0, IO_W, IO_H, 0);   /* 原稿 renderFrame 开头 clearFB(0) */
    const float phase = (float)frame * (6.28318531f / (float)IO_NFR);
    io_scene(frame, phase, io_cause_from_death(death), reign, best);
}