/**
 * @file app_adv_over.c
 * @brief 《巨洞冒险》结局结算画面（256x64 四级灰，1:1 移植用户给的 HTML 稿）。
 *
 * 原稿：https://aka.doubaocdn.com/s/Fhw3z2tlhP（本地 $env:TEMP\adv_over.js）
 * 坐标、抖动表、精灵、相位全部照抄，一像素不改：
 *   - 两侧岩壁（sin/cos 轮廓 + 底部外扩）+ 6 根顶部钟乳石；
 *   - 地面 y=53 亮线 + y54..63 Bayer 渐变（0.8 → 0.14）；
 *   - 2 组钟乳石水滴（自由落体 24 帧 + 落地 1px 涟漪 14 帧，周期 60）；
 *   - 左侧黄铜油灯：通关时灯火常明 + 呼吸光晕（26±3）、失败时闪烁 + 10 缕余烟；
 *   - 右侧宝箱：通关开盖（透出宝石星芒）、失败闭箱；
 *   - 6 只洞穴萤火/尘埃；
 *   - 前景 148x52 双层切角石刻铭牌：探险终了 / 迷失洞穴 + 得分/步数 + 宝物/最高
 *     + 破纪录闪烁徽章。
 *
 * 与王座「王朝覆灭」共用 oled_gfx12 四级灰原语与 font_g12 点阵字库。
 */

#include "app_adv_over.h"

#include <math.h>
#include <stdio.h>

#include "oled_gfx12.h"
#include "oled_view.h"

#define AO_W        256
#define AO_H        64
#define AO_NFR      120
#define AO_FRAME_MS 33      /* 30 FPS，与两份结算稿同节拍 */
#define AO_ON       0x0F    /* 4bpp 满亮；og_ 原语 lv3 落屏也是 0x0F */

/* ── 精灵（原稿 4 节，逐行照抄）──────────────────────────────────────── */
/* 黄铜油灯 15x16 */
static const char *const s_lantern[] = {
    ".....22222.....",
    "....2.....2....",
    "...2..333..2...",
    "....2222222....",
    "....2.111.2....",
    "....2.101.2....",
    "....2.101.2....",
    "....2.101.2....",
    "....2.111.2....",
    "....2222222....",
    "...233333332...",
    "..22222222222..",
    "..21111111112..",
    "..21112221112..",
    "...222222222...",
    "....1111111...."
};

/* 紧闭宝箱 20x12 */
static const char *const s_chest_closed[] = {
    "..2222222222222222..",
    ".233333333333333332.",
    "22222222222222222222",
    "21111111232111111112",
    "21111111232111111112",
    "22222222222222222222",
    "21111111121111111112",
    "21111111111111111112",
    "21111111111111111112",
    "21111111111111111112",
    "22222222222222222222",
    "11111111111111111111"
};

/* 开启宝箱 20x15 */
static const char *const s_chest_open[] = {
    ".222222222222222222.",
    "23333333333333333332",
    "21111111111111111112",
    "21111111111111111112",
    "22222222222222222222",
    "..3.23.332.3.232.3..",
    ".233333333333333332.",
    "22222222222222222222",
    "21111111232111111112",
    "21111111121111111112",
    "21111111111111111112",
    "21111111111111111112",
    "21111111111111111112",
    "22222222222222222222",
    "11111111111111111111"
};

/* 6 只萤火/尘埃：x0 y0 rx ry off */
static const struct { int x0, y0; float rx, ry, off; } s_fireflies[] = {
    {  14, 26, 4.0f, 3.0f, 0.0f },
    {  44, 18, 5.0f, 4.0f, 1.5f },
    { 214, 20, 4.0f, 3.0f, 2.8f },
    { 240, 28, 3.0f, 4.0f, 4.1f },
    {  28, 46, 5.0f, 2.0f, 5.2f },
    { 226, 42, 4.0f, 2.0f, 0.9f }
};

/* 钟乳石水滴：x startY endY period off */
static const struct { int x, start_y, end_y, period, off; } s_drips[] = {
    {  19, 16, 53, 60,  0 },
    { 235, 18, 53, 60, 30 }
};

static int clampi(int v, int lo, int hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

/* 稿子的 renderFrame(frame)：一次画满整块 256x64。 */
static void ao_scene(int frame, bool win, int score, int steps, int loot, int best)
{
    const float phase = (2.0f * (float)M_PI * (float)frame) / (float)AO_NFR;
    const bool is_new_record = (score >= best && score > 0);

    og_fill(0, 0, AO_W, AO_H, 0);

    /* --- 1. 岩壁（Bayer 抖动）+ 顶部钟乳石 --- */
    for (int y = 0; y < AO_H; y++) {
        const int left_wall = (int)lroundf(14.0f + sinf((float)y * 0.14f) * 5.0f +
                                          (y > 42 ? (float)(y - 42) * 0.5f : 0.0f));
        for (int x = 0; x <= left_wall; x++) {
            const float edge = (float)(left_wall - x) / (float)(left_wall > 0 ? left_wall : 1);
            og_dither(x, y, 0.35f + edge * 0.95f, false);
        }
        og_pix(left_wall, y, 2);

        const int right_wall = (int)lroundf((float)AO_W - 15.0f - cosf((float)y * 0.15f) * 5.0f -
                                            (y > 42 ? (float)(y - 42) * 0.5f : 0.0f));
        for (int x = right_wall; x < AO_W; x++) {
            const int span = AO_W - right_wall;
            const float edge = (float)(x - right_wall) / (float)(span > 0 ? span : 1);
            og_dither(x, y, 0.35f + edge * 0.95f, false);
        }
        og_pix(right_wall, y, 2);
    }

    {
        static const struct { int x, h, w; } st[] = {
            {  19, 16, 3 }, {  31, 11, 2 }, {  43, 8, 2 },
            { 213,  9, 2 }, { 224, 12, 2 }, { 235, 18, 3 }
        };
        for (unsigned i = 0; i < sizeof(st) / sizeof(st[0]); i++) {
            for (int dy = 0; dy < st[i].h; dy++) {
                int half = (int)lroundf((float)st[i].w * (1.0f - (float)dy / (float)st[i].h));
                if (half < 0) half = 0;
                for (int dx = -half; dx <= half; dx++) {
                    og_pix(st[i].x + dx, dy, dx == 0 ? 2 : 1);
                }
            }
        }
    }

    /* --- 2. 地面 y=53 + Bayer 过渡 --- */
    og_line(0, 53, AO_W - 1, 53, 2);
    for (int y = 54; y < AO_H; y++) {
        const float val = 0.8f - (float)(y - 53) * 0.06f;
        for (int x = 0; x < AO_W; x++) {
            og_dither(x, y, val, false);
        }
    }

    /* --- 3. 钟乳石水滴与落地涟漪 --- */
    for (unsigned i = 0; i < sizeof(s_drips) / sizeof(s_drips[0]); i++) {
        const int step = (frame + s_drips[i].off) % s_drips[i].period;
        if (step < 24) {
            const float u = (float)step / 24.0f;
            const float dy = (float)s_drips[i].start_y +
                             (u * u) * (float)(s_drips[i].end_y - s_drips[i].start_y);
            og_pix(s_drips[i].x, (int)lroundf(dy), 3);
            if (u > 0.25f) og_pix(s_drips[i].x, (int)lroundf(dy) - 1, 2);
        } else if (step < 38) {
            const float rt = (float)(step - 24) / 14.0f;
            const int rx = (int)lroundf(1.0f + rt * 7.0f);
            const int lv = rt < 0.4f ? 3 : (rt < 0.75f ? 2 : 1);
            og_pix_max(s_drips[i].x - rx, 53, (uint8_t)lv);
            og_pix_max(s_drips[i].x + rx, 53, (uint8_t)lv);
            if (rt < 0.35f) og_pix_max(s_drips[i].x, 51, 2);
        }
    }

    /* --- 4. 左侧黄铜油灯（x=24 y=37，火心 31,43）--- */
    {
        const int lamp_x = 24, lamp_y = 37;
        const int flame_cx = lamp_x + 7, flame_cy = lamp_y + 6;

        if (win) {
            const float pulse = sinf(phase * 2.0f) * 3.0f;
            const float halo_r = 26.0f + pulse;
            for (int y = 14; y < 58; y++) {
                for (int x = 4; x < 62; x++) {
                    const float dx = (float)x - (float)flame_cx;
                    const float dy = ((float)y - (float)flame_cy) * 1.15f;
                    const float dist = sqrtf(dx * dx + dy * dy);
                    if (dist < halo_r) {
                        og_dither(x, y, powf(1.0f - dist / halo_r, 1.55f) * 2.4f, true);
                    }
                }
            }
            og_sprite_tl(s_lantern, (int)(sizeof(s_lantern) / sizeof(s_lantern[0])),
                         lamp_x, lamp_y);
            og_fill(flame_cx - 1, flame_cy, 2, 2, 3);
            og_pix(flame_cx, flame_cy - 1, sinf(phase * 4.0f) > 0.0f ? 3 : 2);
        } else {
            const bool flicker = sinf(phase * 6.0f) > -0.25f;
            if (flicker) {
                for (int y = 26; y < 54; y++) {
                    for (int x = 16; x < 46; x++) {
                        const float dx = (float)x - (float)flame_cx;
                        const float dy = (float)y - (float)flame_cy;
                        const float dist = sqrtf(dx * dx + dy * dy);
                        if (dist < 14.0f) {
                            og_dither(x, y, (1.0f - dist / 14.0f) * 1.35f, true);
                        }
                    }
                }
            }
            og_sprite_tl(s_lantern, (int)(sizeof(s_lantern) / sizeof(s_lantern[0])),
                         lamp_x, lamp_y);
            og_pix(flame_cx, flame_cy, flicker ? 3 : 1);

            /* 细缕余烟上升 */
            for (int i = 0; i < 10; i++) {
                const int age = (frame + i * 12) % AO_NFR;
                const float u = (float)age / (float)AO_NFR;
                const float sy = (float)(lamp_y - 1) - u * 24.0f;
                const float sx = (float)flame_cx +
                                 sinf(u * (float)M_PI * 4.0f + (float)i * 0.4f) *
                                 (1.2f + u * 2.5f);
                if (u < 0.85f) {
                    og_pix_max((int)lroundf(sx), (int)lroundf(sy), u < 0.3f ? 2 : 1);
                }
            }
        }
    }

    /* --- 5. 右侧宝箱（x=211）--- */
    if (win) {
        og_sprite_tl(s_chest_open, (int)(sizeof(s_chest_open) / sizeof(s_chest_open[0])), 211, 38);
        const float sp = sinf(phase * 3.0f);
        if (sp > -0.1f) {
            const int gx = 221, gy = 34;
            og_pix_max(gx, gy, 3);
            if (sp > 0.45f) {
                og_pix_max(gx - 1, gy, 2);
                og_pix_max(gx + 1, gy, 2);
                og_pix_max(gx, gy - 1, 2);
                og_pix_max(gx, gy + 1, 2);
            }
        }
        if (cosf(phase * 2.0f) > 0.3f) {
            og_pix_max(215, 36, 3);
            og_pix_max(227, 37, 2);
        }
    } else {
        og_sprite_tl(s_chest_closed, (int)(sizeof(s_chest_closed) / sizeof(s_chest_closed[0])),
                     211, 41);
    }

    /* --- 6. 洞穴萤火 / 尘埃 --- */
    for (unsigned i = 0; i < sizeof(s_fireflies) / sizeof(s_fireflies[0]); i++) {
        const float fx = (float)s_fireflies[i].x0 + sinf(phase + s_fireflies[i].off) * s_fireflies[i].rx;
        const float fy = (float)s_fireflies[i].y0 + cosf(phase * 2.0f + s_fireflies[i].off) * s_fireflies[i].ry;
        const float bright = sinf(phase * 2.0f + s_fireflies[i].off * 1.7f);
        const int lv = win ? (bright > 0.2f ? 3 : 2) : (bright > 0.5f ? 2 : 1);
        og_pix_max((int)lroundf(fx), (int)lroundf(fy), (uint8_t)lv);
    }

    /* --- 7. 前景 148x58 石刻铭牌（D533：文字全换 16px 字库，原 12px 点阵在
       密笔画上糊成一团）--- */
    {
        const int px = 54, py = 3, pw = 148, ph = 58;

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
        og_pix(px, py, 0);                 og_pix(px + pw - 1, py, 0);
        og_pix(px, py + ph - 1, 0);        og_pix(px + pw - 1, py + ph - 1, 0);
        og_pix(px + 1, py + 1, 3);         og_pix(px + pw - 2, py + 1, 3);
        og_pix(px + 1, py + ph - 2, 3);    og_pix(px + pw - 2, py + ph - 2, 3);

        /* 标题 16px：4 字实际占 3*18+16 = 70px。无徽章时居中（px+39），
           有新纪录徽章时左移到 px+6 让出右上角。 */
        (void)oled_view_text(is_new_record ? px + 6 : px + 39, py + 3,
                             win ? "探险终了" : "迷失洞穴", AO_ON);

        og_line(px + 10, py + 20, px + pw - 11, py + 20, 1);
        og_pix(px + pw / 2, py + 20, 3);

        char s_score[4], s_steps[4], s_loot[3], s_best[4];
        (void)snprintf(s_score, sizeof(s_score), "%03d", clampi(score, 0, 999));
        (void)snprintf(s_steps, sizeof(s_steps), "%03d", clampi(steps, 0, 999));
        (void)snprintf(s_loot,  sizeof(s_loot),  "%02d", clampi(loot, 0, 99));
        (void)snprintf(s_best,  sizeof(s_best),  "%03d", clampi(best, 0, 999));

        /* 两行四列：标签 2 字 = 36px（2×18），数字 3 位 = 28px（8+10+10）。
           列1 标签 px+8 / 数字 px+44，列2 标签 px+80 / 数字 px+114；
           最右排到 px+142 = 196，内框右边 199 留 3px。 */
        (void)oled_view_text(px + 8,   py + 22, "得分", AO_ON);
        (void)oled_view_text(px + 44,  py + 22, s_score, AO_ON);

        (void)oled_view_text(px + 80,  py + 22, "步数", AO_ON);
        (void)oled_view_text(px + 114, py + 22, s_steps, AO_ON);

        (void)oled_view_text(px + 8,   py + 39, "宝物", AO_ON);
        (void)oled_view_text(px + 44,  py + 39, s_loot, AO_ON);

        (void)oled_view_text(px + 80,  py + 39, "最高", AO_ON);
        (void)oled_view_text(px + 114, py + 39, s_best, AO_ON);

        if (is_new_record) {
            /* 徽章嵌在牌匾内右上角（牌匾已顶到 y=3，外面没位置了）：
               38x14，左边给标题让位。 */
            const bool blink_on = ((frame / 12) % 2) == 0;
            const int bx = px + pw - 42, by = py + 2;
            og_fill(bx, by, 38, 14, blink_on ? 3 : 0);
            og_rect(bx, by, 38, 14, 3);
            (void)og_cjk("新纪录", bx + 1, by + 1, blink_on ? 0 : 3, 0);
        }
    }
}

void adv_over_scene(oled1322_t *o, int frame, bool win, int score, int steps, int loot, int best)
{
    if (o == 0) {
        return;
    }
    int f = frame % AO_NFR;
    if (f < 0) {
        f += AO_NFR;
    }
    og_begin(o);
    ao_scene(f, win, score, steps, loot, best);
}

int adv_over_frames(void)
{
    return AO_NFR;
}

int adv_over_frame_from_ms(uint32_t now_ms)
{
    return (int)((now_ms / AO_FRAME_MS) % (uint32_t)AO_NFR);
}