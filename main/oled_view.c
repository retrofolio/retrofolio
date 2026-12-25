/**
 * @file oled_view.c
 * @brief #81-A 副屏视图实现：把 ime 拼音串与候选词画进 OLED 4bpp fb。
 *
 * 字模为 OLED 专用 16 点阵（font_ascii16.h 8x16 / font_cjk16x16.h 16x16），
 * 由 tools/gen_font16.py 用 FZXS16 直出、生僻字雅黑兜底；1bpp 点亮位映射 4bpp 灰度 0xF。
 * 墨水屏正文仍用 24 字库，本模块不引用。
 *
 * #140 三排布局：256x64 分三排，字高 16、行距 20；
 * 上排拼音/模式标签，下两排候选流式折行（排满一排折第二排）。
 */
#include "oled_view.h"
#include "app_ms.h"
#include "app_yz.h"
#include "app_ink_over.h"
#include "app_adv_over.h"
#include "settings_store.h"
#include "oled_game.h"
#include "oled_fx.h"
#include "editor.h"
#include "mic_capture.h"
#include "font_ascii16.h"
#include "font_cjk16x16.h"
#include "i18n.h"
#include "hid_kb.h"
#include "upload_progress.h"
#include "feedback.h"
#include "app_todo.h"
#include "app_book.h"
#include "render.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include <string.h>
#include "esp_attr.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <math.h>

static const char *OV_TAG = "oled_view";

/* 三排布局：字高 16，行距 20；上排拼音，下两排候选。 */
#define OV_MARGIN_X   4
#define OV_H          16
#define OV_CJK_W      16
#define OV_ASC_W      8
#define OV_PITCH_CJK  (OV_CJK_W + 2)
#define OV_PITCH_ASC  (OV_ASC_W + 2)
#define OV_GAP        6
#define OV_Y_PY       2
#define OV_Y_C1       22
#define OV_Y_C2       42
#define OV_GRAY_ON    0x0F
#define OV_GRAY_OFF   0x00
#define OV_GRAY_DIM   0x04

/* #262 录音声纹参数：一排竖条居中，高度=钟形包络×平滑电平×抖动。 */
#define WAVE_BARS     28
#define WAVE_BAR_W    3
#define WAVE_BAR_GAP  2
#define WAVE_MAX_H    40
#define WAVE_MIN_H    3
#define WAVE_RMS_NORM 800.0f     /* rms 归一化基准（正常说话 rms≈500+） */
static float s_wave_level = 0.0f;   /* 平滑后电平 0..1 */

static oled1322_t *s_oled = NULL;

/* ── D506 快艇骰子：下屏整体交给模块自绘 ──────────────────────────────────
   必须"清成黑底 + 全量重画"：模块的 render 不假设上一帧还在。 */
static void render_yz_oled(const ui_t *ui)
{
    (void)ui;
    if (!s_oled) return;
    oled1322_fb_clear(s_oled, 0x00);
    yz_render_oled(s_oled);
}

/* ── D508 扫雷：同上，模块自绘下屏 ─────────────────────────────────────── */
static void render_ms_oled(const ui_t *ui)
{
    (void)ui;
    if (!s_oled) return;
    oled1322_fb_clear(s_oled, 0x00);
    ms_render_oled(s_oled);
}

/* ── D522 游戏二级页下屏：暗夜篝火营地 ─────────────────────────────────────
   来源：用户提供的 256x64 四级灰 OLED 场景模拟器（场景 01「暗夜篝火营地」）。
   坐标一像素不改（原稿就是 256x64），只做两件事：
     1) 四级灰 0..3 映射成 0x00/0x05/0x0A/0x0F（×5），与本机 16 级灰度对齐；
     2) 帧率按时间基准取 30fps / 120 帧（4.0s）无缝循环，与装饰节拍解耦——
        装饰任务只问"帧号变了没"，变了才重绘推屏。
   下屏原「左右切换 / 回车进入」两行静态提示由这里整体替换。 */
#define CF_W        256
#define CF_H        64
#define CF_NFRAMES  120
#define CF_FRAME_US 33333      /* 30fps */

typedef struct { int8_t off, dx, drift, h; } cf_ember_t;
typedef struct { uint8_t x, y; uint16_t p10; } cf_star_t;   /* 相位 p 存 ×10 定点 */

/* 坐姿披风骑士两帧（20x24，面向右侧篝火） */
static const char *const s_cf_knight_a[] = {
    "........1112........",
    ".......111223.......",
    "......1112223.......",
    "......1100233.......",
    ".......11122........",
    ".....11112233.......",
    "....111212233.......",
    "...11121122233......",
    "..111211122233......",
    "..1111111222333.....",
    ".11111111222233.....",
    ".1111111122223......",
    ".1111111222233......",
    "11111111222333......",
    "11111111222322......",
    "111111112222233.....",
    "111111111222223.....",
    ".11111111112222.....",
    "..11111111111222....",
    "...1111111111122....",
};

static const char *const s_cf_knight_b[] = {
    "....................",
    "........1112........",
    ".......111223.......",
    "......1112223.......",
    "......1100233.......",
    ".......11122........",
    ".....11112233.......",
    "....111212233.......",
    "...11121122233......",
    "..111211122233......",
    ".11111111222333.....",
    "111111111222233.....",
    "11111111122223......",
    "11111111222233......",
    "11111111222333......",
    "11111111222322......",
    "111111112222233.....",
    ".11111111222223.....",
    "..11111111122222....",
    "...1111111111122....",
};

/* 坐姿圆木（16x4） */
static const char *const s_cf_log_seat[] = {
    "..11222222211...",
    ".1112222222111..",
    "111112222211111.",
    "111111111111111.",
};

/* 4 帧像素篝火（15x12，含交叉柴火） */
static const char *const s_cf_fire[4][12] = {
    {
        ".......2.......",
        "......23.......",
        "......332......",
        ".....2332......",
        "....233332.....",
        "....333332.....",
        "...23333332....",
        "...23333332....",
        "....233332.....",
        "..1222332221...",
        ".122112211221..",
        "121..1221..121.",
    },
    {
        "........2......",
        ".......23......",
        "......233......",
        ".....23332.....",
        ".....33332.....",
        "....2333332....",
        "...23333332....",
        "....3333332....",
        "....233332.....",
        "..1222332221...",
        ".122112211221..",
        "121..1221..121.",
    },
    {
        "......2........",
        "......32.......",
        ".....2332......",
        ".....3332......",
        "....233332.....",
        "...2333332.....",
        "...23333332....",
        "...2333332.....",
        "....233332.....",
        "..1222332221...",
        ".122112211221..",
        "121..1221..121.",
    },
    {
        ".......3.......",
        "......232......",
        ".....23332.....",
        "....233332.....",
        "....3333332....",
        "...23333332....",
        "...23333332....",
        "....233332.....",
        "....233332.....",
        "..1222332221...",
        ".122112211221..",
        "121..1221..121.",
    },
};

/* 插地宽剑（9x21） */
static const char *const s_cf_sword[] = {
    "....3....",
    "...232...",
    "....2....",
    "....2....",
    "....2....",
    ".2223222.",
    "233333332",
    "...232...",
    "...232...",
    "...232...",
    "...232...",
    "...232...",
    "...232...",
    "...232...",
    "...232...",
    "...232...",
    "...232...",
    "...231...",
    "...221...",
    "...121...",
    "...111...",
};

/* 破败石拱废墟（36x25） */
static const char *const s_cf_ruin[] = {
    "........111111111111................",
    "......2111111111111111..............",
    ".....2111111111111111111............",
    "....211111111111111111111...........",
    "...2111111........11111111..........",
    "...211111..........11111111.........",
    "..211111............1111111.........",
    "..21111..............1111111........",
    "..21111...............111111........",
    "..21111...............111111........",
    "..21111...............111111........",
    "..21111...............111111........",
    "..21111...............111111........",
    "..21111...............111111........",
    "..21111...............111111........",
    "..21111...............111111........",
    "..21111...............111111........",
    "..21111...............111111........",
    "..21111...............111111........",
    "..21111...............111111........",
    "..21111...............111111........",
    "..21111...............111111........",
    ".2211111.............11111111.......",
    ".2111111.............11111111.......",
    "211111111...........1111111111......",
};

/* 像素弯月（11x11） */
static const char *const s_cf_moon[] = {
    "....233....",
    "..2333.....",
    ".2332......",
    ".332.......",
    "332........",
    "332........",
    "332........",
    ".332.......",
    ".2332......",
    "..2333.....",
    "....233....",
};

/* 12 颗确定性无缝循环火星 / 9 颗闪烁星辰 */
static const cf_ember_t s_cf_embers[12] = {
    { 0, -2, 14, 36 },
    { 10, 1, 18, 42 },
    { 20, -1, 12, 32 },
    { 30, 3, 22, 40 },
    { 40, 0, 16, 38 },
    { 50, -3, 15, 34 },
    { 60, 2, 20, 44 },
    { 70, -1, 13, 35 },
    { 80, 1, 19, 41 },
    { 90, -2, 17, 37 },
    { 100, 2, 21, 43 },
    { 110, 0, 14, 33 },
};
static const cf_star_t s_cf_stars[9] = {
    { 18, 8, 0 },
    { 46, 14, 12 },
    { 84, 6, 25 },
    { 118, 10, 38 },
    { 154, 7, 7 },
    { 190, 12, 42 },
    { 244, 16, 19 },
    { 64, 20, 51 },
    { 172, 18, 29 },
};

/* 4x4 Bayer 有序抖动矩阵（原稿同款） */
static const uint8_t CF_BAYER[4][4] = {
    { 0,  8,  2, 10 },
    {12,  4, 14,  6 },
    { 3, 11,  1,  9 },
    {15,  7, 13,  5 },
};

static int64_t s_cf_t0 = 0;

static int cf_frame_now(void)
{
    int64_t us = esp_timer_get_time();
    if (s_cf_t0 == 0) s_cf_t0 = us;
    int64_t d = us - s_cf_t0;
    if (d < 0) { s_cf_t0 = us; d = 0; }
    return (int)((d / CF_FRAME_US) % CF_NFRAMES);
}

static inline void cf_pix(int x, int y, uint8_t g)
{
    if ((unsigned)x >= CF_W || (unsigned)y >= CF_H) return;
    oled1322_pixel(s_oled, x, y, g);
}

static inline uint8_t cf_get(int x, int y)
{
    if ((unsigned)x >= CF_W || (unsigned)y >= CF_H) return 0;
    uint8_t b = s_oled->fb[y * (CF_W / 2) + (x >> 1)];
    return (x & 1) ? (uint8_t)(b & 0x0F) : (uint8_t)(b >> 4);
}

static inline void cf_pix_max(int x, int y, uint8_t g)
{
    if ((unsigned)x >= CF_W || (unsigned)y >= CF_H) return;
    if (cf_get(x, y) < g) oled1322_pixel(s_oled, x, y, g);
}

/* 4x4 Bayer 有序抖动画点；b 取 0.0~3.0 级灰，内部再 ×5 落 4bpp */
static void cf_dither(int x, int y, float b, bool maxblend)
{
    if ((unsigned)x >= CF_W || (unsigned)y >= CF_H) return;
    if (b <= 0.02f) {
        if (!maxblend) oled1322_pixel(s_oled, x, y, 0x00);
        return;
    }
    if (b > 3.0f) b = 3.0f;
    int base = (int)b;
    float frac = b - (float)base;
    float th = ((float)CF_BAYER[y & 3][x & 3] + 0.5f) / 16.0f;
    int lv = base + ((frac > th) ? 1 : 0);
    if (lv > 3) lv = 3;
    uint8_t g = (uint8_t)(lv * 5);
    if (maxblend) cf_pix_max(x, y, g);
    else          oled1322_pixel(s_oled, x, y, g);
}

/* Bresenham 直线（原稿 drawLine 同款，含端点） */
static void cf_line(int x0, int y0, int x1, int y1, int lv)
{
    uint8_t g = (uint8_t)(lv * 5);
    int dx = abs(x1 - x0), dy = abs(y1 - y0);
    int sx = (x0 < x1) ? 1 : -1, sy = (y0 < y1) ? 1 : -1;
    int err = dx - dy;
    for (;;) {
        cf_pix(x0, y0, g);
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 > -dy) { err -= dy; x0 += sx; }
        if (e2 < dx)  { err += dx; y0 += sy; }
    }
}

/* 多灰阶精灵：'.' 透明，'0'~'3' 灰阶 */
static void cf_sprite(const char *const *rows, int n, int ox, int oy)
{
    for (int r = 0; r < n; r++) {
        const char *p = rows[r];
        for (int c = 0; p[c]; c++) {
            char ch = p[c];
            if (ch < '0' || ch > '3') continue;
            cf_pix(ox + c, oy + r, (uint8_t)((ch - '0') * 5));
        }
    }
}

/* (1-t)^1.7：原稿每帧约 6800 次 pow()，ESP32 上 powf 单次近 2µs，一帧 20ms
   撑不住 30fps。改成 65 项等距表 + 线性插值，误差 < 1/255 灰阶。 */
static float s_cf_pow17[65];
static bool  s_cf_pow17_ready = false;

static float cf_pow17(float t)
{
    if (!s_cf_pow17_ready) {
        for (int i = 0; i <= 64; i++) s_cf_pow17[i] = powf((float)i / 64.0f, 1.7f);
        s_cf_pow17_ready = true;
    }
    if (t <= 0.0f) return 0.0f;
    if (t >= 1.0f) return 1.0f;
    float u = t * 64.0f;
    int i = (int)u;
    if (i > 63) i = 63;
    return s_cf_pow17[i] + (s_cf_pow17[i + 1] - s_cf_pow17[i]) * (u - (float)i);
}

/* 地面起伏基线：gy = 52 + round(sin(x*0.045)*1.5)，只与 x 有关，一次算好 */
static int8_t s_cf_gy[CF_W];
static bool   s_cf_gy_ready = false;

static void cf_scene_bonfire(int frame, float phase)
{
    if (!s_cf_gy_ready) {
        for (int x = 0; x < CF_W; x++)
            s_cf_gy[x] = (int8_t)(52 + (int)lroundf(sinf((float)x * 0.045f) * 1.5f));
        s_cf_gy_ready = true;
    }
    const float fireCx = 126.0f, fireCy = 46.0f;

    /* 1. 闪烁星辰 + 像素弯月 */
    for (int i = 0; i < 9; i++) {
        const cf_star_t *s = &s_cf_stars[i];
        int lv = (sinf(phase * 2.0f + (float)s->p10 * 0.1f) > 0.3f) ? 2 : 1;
        cf_pix(s->x, s->y, (uint8_t)(lv * 5));
    }
    cf_sprite(s_cf_moon, 11, 218, 6);

    /* 2. 篝火径向 4x4 Bayer 抖动光晕（随火焰呼吸）
       D523 扫描范围按 haloR 的最大值算，不能像原稿那样写死 y>=16 / x 58..199：
       haloR = 54+pulse（pulse 最大约 +4.7），纵向 59/1.35 ≈ 44 → 椭圆上沿本该到
       y≈2，原稿从 y=16 才开始画，于是 y=16 那一行被硬生生画出来、上一行全黑，
       在真机上就是"光晕上面被一条横线切平"。横向同理按 59/0.85 ≈ 69 放宽到 56..195。 */
    float pulse = sinf(phase * 4.0f) * 3.5f + cosf(phase * 6.0f) * 1.5f;
    float haloR = 54.0f + pulse;
    for (int y = 2; y < CF_H; y++) {
        for (int x = 56; x < 196; x++) {
            float dx = ((float)x - fireCx) * 0.85f;
            float dy = ((float)y - fireCy) * 1.35f;
            float dist = sqrtf(dx * dx + dy * dy);
            if (dist < haloR)
                cf_dither(x, y, cf_pow17(1.0f - dist / haloR) * 2.5f, true);
        }
    }

    /* 3. 起伏暗夜地面：近火处被照亮，两侧融进纯黑 */
    for (int x = 0; x < CF_W; x++) {
        int gy = s_cf_gy[x];
        float distFire = fabsf((float)x - fireCx);
        float gl = 2.6f - distFire * 0.025f + pulse * 0.03f;
        if (gl < 0.15f) gl = 0.15f;
        cf_dither(x, gy, gl, false);
        for (int y = gy + 1; y < CF_H; y++) {
            float v = gl - 0.5f - (float)(y - gy) * 0.16f;
            if (v < 0.0f) v = 0.0f;
            cf_dither(x, y, v, false);
        }
    }

    /* 4. 右侧破败石拱废墟 + 稀疏风吹草叶 */
    cf_sprite(s_cf_ruin, 25, 190, 28);
    static const uint8_t grass[] = { 44, 58, 162, 174, 184, 228, 240 };
    for (int i = 0; i < 7; i++) {
        int gx = grass[i];
        int gy = s_cf_gy[gx];
        int sway = (int)lroundf(sinf(phase * 2.0f - (float)gx * 0.05f) * 1.2f);
        int lv = (abs(gx - 126) < 65) ? 2 : 1;
        cf_line(gx, gy - 1, gx + sway, gy - 4, lv);
    }

    /* 5. 左侧坐姿披风骑士 + 圆木（呼吸时换 B 帧） */
    cf_sprite(s_cf_log_seat, 4, 74, 49);
    bool breath = sinf(phase * 2.0f) > 0.35f;
    cf_sprite(breath ? s_cf_knight_b : s_cf_knight_a, 20, 74, 30);

    /* 6. 中央 4 帧像素篝火 + 旁侧插地宽剑（剑刃随火光闪 1px 高光） */
    cf_sprite(s_cf_fire[(frame / 5) % 4], 12, 119, 41);
    cf_sprite(s_cf_sword, 21, 136, 32);
    if (sinf(phase * 4.0f) > 0.1f) cf_line(140, 40, 140, 48, 3);

    /* 7. 12 颗无缝循环上升火星 */
    for (int i = 0; i < 12; i++) {
        const cf_ember_t *e = &s_cf_embers[i];
        float t = (float)((frame + e->off) % CF_NFRAMES) / (float)CF_NFRAMES;
        float ex = fireCx + (float)e->dx + t * (float)e->drift
                 + sinf(t * 3.14159265f * 4.0f) * 1.8f;
        float ey = 44.0f - t * (float)e->h;
        if (t < 0.88f) {
            int lv = (t < 0.35f) ? 3 : ((t < 0.68f) ? 2 : 1);
            cf_pix_max((int)lroundf(ex), (int)lroundf(ey), (uint8_t)(lv * 5));
        }
    }
}

/* 游戏二级页下屏：整帧篝火营地（清屏由调用方 / 装饰路径负责） */
static void render_games_oled(const ui_t *ui)
{
    (void)ui;
    if (!s_oled) return;
    int f = cf_frame_now();
    cf_scene_bonfire(f, (float)f * (6.28318531f / (float)CF_NFRAMES));
}

/* 装饰节拍问询：帧号变了才值得重绘 + 推屏（30fps / 20ms 一拍时约一半拍空转） */
bool oled_view_games_tick(void)
{
    static int last = -1;
    int f = cf_frame_now();
    if (f == last) return false;
    last = f;
    return true;
}

/* 装饰任务与主循环按键路都会写同一 fb / 走同一 SPI2，互斥保护整帧 clear→画→flush。 */
static SemaphoreHandle_t s_oled_mutex = NULL;
/* #271 待机挂起：true 时所有推帧接口直接返回，避免熄屏后装饰任务又把 OLED 点亮。 */
static bool s_suspended = false;

/* 进写作页过渡动画：先全屏闪白，再从中间水平带向上下两边展开写作帧（白幕退到上下边缘）。
   写作帧备份放 PSRAM bss（不经 DMA，只做 CPU 合成）；旧装饰帧不备份，首帧直接切白覆盖。 */
#define ANIM_WHITE_STEPS  2    /* 白屏停留步数（50ms/步 ≈ 100ms） */
#define ANIM_EXPAND_STEPS 10   /* 上下展开步数（50ms/步 ≈ 500ms），总时长 ≈ 600ms */
#define OV_ROW_BYTES      (OLED1322_WIDTH / 2)
EXT_RAM_BSS_ATTR static uint8_t s_new_fb[OLED1322_FB_BYTES];
static uint8_t  s_anim_phase = 0;   /* 0=空闲；1=白屏；2=上下展开 */
static uint8_t  s_anim_k = 0;
static ui_page_t s_prev_page = UI_PAGE_HOME;

/* 写作页空屏输入光标：250ms 节拍翻转亮灭；仅非会话态由 idle_poll 周期推帧。 */
#define OV_IDLE_DIV 5               /* 5×50ms = 250ms 翻转一次 */
static bool s_cursor_on = true;
static int  s_idle_div = 0;

static int draw_mixed(int x, int y, const char *s, uint8_t gray);
static void draw_cp(int x, int y, uint32_t cp, uint8_t gray);

/* ── 写作页停留计时（#375）─────────────────────────────────────────────────
 * 进入写作页起累计、离开暂停；仅本次会话（不落 NVS）。用 FreeRTOS tick 毫秒，
 * 不依赖 NTP 对时。展示在空闲态下排左侧，低灰阶淡化，不与候选争位。 */
static int64_t  s_focus_accum_ms = 0;
static TickType_t s_focus_enter_tick = 0;

/* 当前写作页已停留毫秒（含在页内未并入 accum 的一段）。 */
static int64_t focus_elapsed_ms(void)
{
    int64_t acc = s_focus_accum_ms;
    if (s_focus_enter_tick != 0)
        acc += (int64_t)(xTaskGetTickCount() - s_focus_enter_tick) * portTICK_PERIOD_MS;
    return acc;
}

/* 进入写作页：记起点 tick（已在页内不重复记）。 */
static void focus_on_enter_write(void)
{
    if (s_focus_enter_tick == 0)
        s_focus_enter_tick = xTaskGetTickCount();
}

/* 离开写作页：把本段并入累计，清起点。 */
static void focus_on_exit_write(void)
{
    if (s_focus_enter_tick != 0) {
        s_focus_accum_ms +=
            (int64_t)(xTaskGetTickCount() - s_focus_enter_tick) * portTICK_PERIOD_MS;
        s_focus_enter_tick = 0;
    }
}

/* 空闲态下排左侧画本次写作时长 HH:MM；秒不读数，冒号按 500ms 节拍闪烁表示秒流逝。 */
static void render_focus_timer(void)
{
    int64_t ms = focus_elapsed_ms();
    if (ms < 1000) return;
    int64_t total_min = ms / 60000;
    int hh = (int)(total_min / 60);
    int mm = (int)(total_min % 60);
    /* 冒号每秒半段亮、半段灭（500ms 节拍），以闪烁代替秒读数。 */
    bool colon_on = ((xTaskGetTickCount() / pdMS_TO_TICKS(500)) & 1) != 0;
    char hbuf[4], mbuf[4];
    snprintf(hbuf, sizeof(hbuf), "%02d", hh);
    snprintf(mbuf, sizeof(mbuf), "%02d", mm);
    int x = OV_MARGIN_X;
    x = draw_mixed(x, OV_Y_C2, hbuf, 0x08);
    if (colon_on) draw_cp(x, OV_Y_C2, ':', 0x08);
    x += OV_PITCH_ASC;
    draw_mixed(x, OV_Y_C2, mbuf, 0x08);
}

void oled_view_init(oled1322_t *oled)
{
    s_oled = oled;
    s_oled_mutex = xSemaphoreCreateMutex();
}

void oled_view_set_suspended(bool suspended)
{
    s_suspended = suspended;
}

/* D379：待机熄屏前先推一帧纯黑。SSD1322 的 display_off 只关 OLED 驱动，
   GDDRAM 不清，下一次 display_on 会先把关屏前那一帧露出来——旧代码里那帧
   通常是"小恐龙 + 中央时间"，用户看到的就是屏保里闪出默认屏保的时间。 */
void oled_view_blank(void)
{
    if (!s_oled) return;
    xSemaphoreTake(s_oled_mutex, portMAX_DELAY);
    oled1322_fb_clear(s_oled, OV_GRAY_OFF);
    oled1322_flush(s_oled);
    xSemaphoreGive(s_oled_mutex);
}

/* UTF-8 解码：从 s[i] 读出码位到 *cp，返回下一字节下标。 */
static int utf8_next(const char *s, int i, uint32_t *cp)
{
    uint8_t b = (uint8_t)s[i];
    if (b < 0x80) { *cp = b; return i + 1; }
    int len;
    if ((b & 0xE0) == 0xC0)      { *cp = b & 0x1F;  len = 2; }
    else if ((b & 0xF0) == 0xE0) { *cp = b & 0x0F;  len = 3; }
    else                         { *cp = b & 0x07;  len = 4; }
    for (int k = 1; k < len; k++)
        *cp = (*cp << 6) | ((uint8_t)s[i + k] & 0x3F);
    return i + len;
}

/* 二分查找中文字模；未收录返回 NULL。 */
static const uint8_t *cjk1616_find(uint32_t cp)
{
    int lo = 0, hi = CJK1616_COUNT - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (cjk1616_cp[mid] == cp) return cjk1616_glyph[mid];
        if (cjk1616_cp[mid] < cp) lo = mid + 1;
        else hi = mid - 1;
    }
    return NULL;
}

static void draw_ascii(int x, int y, char c, uint8_t gray)
{
    int idx = (unsigned char)c - ASC16_FIRST;
    if (idx < 0 || idx > ASC16_LAST - ASC16_FIRST) return;
    const uint8_t *g = ascii16_glyph[idx];
    for (int gy = 0; gy < ASC16_H; gy++) {
        uint8_t b = g[gy];
        for (int gx = 0; gx < ASC16_W; gx++) {
            if (b & (0x80 >> gx))
                oled1322_pixel(s_oled, x + gx, y + gy, gray);
        }
    }
}

static void draw_cjk(int x, int y, const uint8_t *g, uint8_t gray)
{
    for (int gy = 0; gy < CJK1616_H; gy++) {
        uint8_t b0 = g[2 * gy], b1 = g[2 * gy + 1];
        for (int gx = 0; gx < CJK1616_W; gx++) {
            uint8_t byte = gx < 8 ? b0 : b1;
            if (byte & (0x80 >> (gx & 7)))
                oled1322_pixel(s_oled, x + gx, y + gy, gray);
        }
    }
}

static void draw_cp(int x, int y, uint32_t cp, uint8_t gray)
{
    if (cp == 0x00B7) cp = 0x30FB;
    if (cp < 0x80) {
        draw_ascii(x, y, (char)cp, gray);
    } else {
        const uint8_t *g = cjk1616_find(cp);
        if (g) draw_cjk(x, y, g, gray);
    }
}

static int ov_pitch(uint32_t cp)
{
    return cp < 0x80 ? OV_PITCH_ASC : OV_PITCH_CJK;
}

/* 一行 UTF-8 混排文本，返回末字符后的 x。 */
static int draw_mixed(int x, int y, const char *s, uint8_t gray)
{
    int i = 0;
    uint32_t cp;
    while (s[i]) {
        i = utf8_next(s, i, &cp);
        draw_cp(x, y, cp, gray);
        x += ov_pitch(cp);
    }
    return x;
}

/* 一行文本的像素宽（不绘制）。 */
static int mixed_width(const char *s)
{
    int x = 0, i = 0;
    uint32_t cp;
    while (s[i]) {
        i = utf8_next(s, i, &cp);
        x += ov_pitch(cp);
    }
    return x;
}

/* 当前输入模式标识串（临时英文 / 中文 / 英文 / 英文大写锁存）。 */
static void status_tag_str(const ime_t *im, char *buf, size_t n)
{
    if (ime_is_temp_en(im))            snprintf(buf, n, "[EN*]");
    else if (ime_is_cn(im))            snprintf(buf, n, "[CN]");
    else if (hid_kb_caps_lock())        snprintf(buf, n, "[EN^]");
    else                                snprintf(buf, n, "[EN]");
}

/* 上行：左侧拼音串（会话态）；非会话态左侧竖线输入光标（闪烁）；右侧常驻模式标识，
   标识左侧紧邻纯数字字数（标题+正文，中文按字、英文按词）。 */
static void render_py_line(const ui_t *ui)
{
    const ime_t *im = &ui->ime;
    int y = OV_Y_PY;
    char tag[16];
    status_tag_str(im, tag, sizeof(tag));
    int tw = mixed_width(tag);
    int tx = OLED1322_WIDTH - OV_MARGIN_X - tw;

    /* 字数纯数字，右对齐贴在模式标签左侧；超长不越过左缘。 */
    char wbuf[8];
    int wc = editor_count_words(&ui->ed);
    snprintf(wbuf, sizeof(wbuf), "%d", wc);
    int ww = mixed_width(wbuf);
    int wx = tx - OV_GAP - ww;
    if (wx < OV_MARGIN_X) wx = OV_MARGIN_X;
    draw_mixed(wx, y, wbuf, OV_GRAY_ON);

    draw_mixed(tx, y, tag, OV_GRAY_ON);

    if (im->active) {
        /* 英文会话回显原始大小写前缀（en_raw）；中文拼音会话仍回显小写 py。 */
        const char *show = (ime_en_active(im) || ime_en_plain(im)) ? im->en_raw : im->py;
        draw_mixed(OV_MARGIN_X, y, show, OV_GRAY_ON);
    } else if (ui->doc_full) {
        /* 缓冲已满：停止增行不丢字，提示先保存（#368）。 */
        draw_mixed(OV_MARGIN_X, y, "已满请保存", OV_GRAY_ON);
    } else if (s_cursor_on) {
        /* 空屏竖线光标：1px 宽，贴拼音行左侧，高度同字高。 */
        oled1322_fill_rect(s_oled, OV_MARGIN_X, y,
                           OV_MARGIN_X, y + OV_H - 1, OV_GRAY_ON);
    }
}

/* 单个候选项的像素宽（编号位 + 词/字）。 */
static int cand_width(const ime_t *im, int slot)
{
    int w = OV_PITCH_ASC;                       // 编号位
    const char *ew = ime_en_word(im, slot);
    if (ew) {
        w += (int)strlen(ew) * OV_PITCH_ASC;
    } else if (ime_cand_is_word(im, slot)) {
        int n = ime_cand_word_len(im, slot);
        for (int i = 0; i < n; i++)
            w += ov_pitch(ime_cand_word_cp(im, slot, i));
    } else {
        uint32_t cp = ime_cand_at(im, slot);
        if (cp) w += ov_pitch(cp);
    }
    return w;
}

/* 单排候选：编号 + 候选词；选中项整块亮底暗字反色。横排超出屏宽即截断。 */
static void render_cand_row(const ime_t *im, int y, int k0, int k1)
{
    const int max_x = OLED1322_WIDTH - OV_MARGIN_X;
    int x0[IME_PAGE], x1[IME_PAGE];
    int n = 0;

    /* 第一遍：布局，记录每项左右缘；超出屏宽停止。 */
    int x = OV_MARGIN_X;
    for (int k = k0; k < k1; k++) {
        int slot = ime_page_start(im) + k;
        int w = cand_width(im, slot);
        if (x > OV_MARGIN_X && x + w > max_x) break;
        x0[n] = x; x1[n] = x + w;
        x = x1[n] + OV_GAP;
        n++;
    }

    /* 第二遍：绘制。选中项先铺亮底再暗字；未选中亮字。 */
    const int pad_l = 2, pad_t = 1, pad_r = 1, pad_b = 1;
    for (int i = 0; i < n; i++) {
        int k = k0 + i;
        int slot = ime_page_start(im) + k;
        bool sel = (k == im->sel);
        int cx = x0[i];

        if (sel)
            oled1322_fill_rect(s_oled, x0[i] - pad_l, y - pad_t,
                               x1[i] - 1 + pad_r, y + OV_H - 1 + pad_b,
                               OV_GRAY_ON);

        uint8_t gray = sel ? OV_GRAY_OFF : OV_GRAY_ON;
        draw_ascii(cx, y, (char)('1' + k), gray);
        cx += OV_PITCH_ASC;

        const char *ew = ime_en_word(im, slot);
        if (ew) {
            while (*ew) {
                draw_ascii(cx, y, *ew, gray);
                cx += OV_PITCH_ASC;
                ew++;
            }
        } else if (ime_cand_is_word(im, slot)) {
            int wlen = ime_cand_word_len(im, slot);
            for (int j = 0; j < wlen; j++) {
                uint32_t cp = ime_cand_word_cp(im, slot, j);
                draw_cp(cx, y, cp, gray);
                cx += ov_pitch(cp);
            }
        } else {
            uint32_t cp = ime_cand_at(im, slot);
            if (cp) {
                draw_cp(cx, y, cp, gray);
                cx += ov_pitch(cp);
            }
        }
    }
}

/* 下两排：候选平分两行（9 条时上 5 下 4）。 */
static void render_cand_lines(const ime_t *im)
{
    if (!im->active) return;

    int cnt = ime_page_count(im);
    if (cnt == 0) {
        /* 英文纯前缀回显态：下排留空，不画"无匹配"。 */
        if (!ime_en_plain(im))
            draw_mixed(OV_MARGIN_X, OV_Y_C1, i18n_str(I18N_NO_MATCH), OV_GRAY_ON);
        return;
    }

    int half = (cnt + 1) / 2;                 // 上排条数，下排补尾
    render_cand_row(im, OV_Y_C1, 0, half);
    render_cand_row(im, OV_Y_C2, half, cnt);
}

/* 录音中声纹：读最近块实时电平，画一排中间高、两端低的竖条，随电平跳动。 */
static void render_voice_wave(void)
{
    int16_t lpeak = 0;
    int lrms = 0;
    mic_capture_live(&lpeak, &lrms);

    float target = (float)lrms / WAVE_RMS_NORM;
    float pk = (float)lpeak / 32767.0f;
    if (pk > target) target = pk;
    if (target < 0.0f) target = 0.0f;
    if (target > 1.0f) target = 1.0f;
    /* 上升快、下降慢，避免条高随块电平来回剧烈跳。 */
    if (target > s_wave_level) s_wave_level += 0.25f;
    else                        s_wave_level -= 0.15f;
    if (s_wave_level < 0.0f) s_wave_level = 0.0f;
    if (s_wave_level > 1.0f) s_wave_level = 1.0f;

    int total_w = WAVE_BARS * WAVE_BAR_W + (WAVE_BARS - 1) * WAVE_BAR_GAP;
    int x0 = (OLED1322_WIDTH - total_w) / 2;
    int cy = OLED1322_HEIGHT / 2;

    /* D231：静音/还没出声时不再是一条 3px 平线——按微信语音输入那种观感给一条
       缓慢流动的起伏波形（2.2s 一个来回，相邻条相位差 0.55rad）。有声音时照旧
       按实时电平跳。 */
    const float idle = 1.0f - (s_wave_level > 0.10f ? 1.0f : s_wave_level / 0.10f);
    int ms = (int)(xTaskGetTickCount() * portTICK_PERIOD_MS);
    float ph = (float)(ms % 2200) / 2200.0f * 6.2831853f;

    for (int i = 0; i < WAVE_BARS; i++) {
        float t = (float)i / (WAVE_BARS - 1);              /* 0..1 */
        float env = 0.35f + 0.65f * (1.0f - (float)fabs(2.0f * t - 1.0f));
        float jitter = 0.7f + 0.3f * (float)(rand() & 0xFF) / 255.0f;
        float live_h = (float)(WAVE_MIN_H +
                      (WAVE_MAX_H - WAVE_MIN_H) * env * s_wave_level * jitter);
        /* 呼吸波：中间高两边低，相位从左往右推。 */
        float idle_h = (float)WAVE_MIN_H +
                       (float)(WAVE_MAX_H * 0.42f - WAVE_MIN_H) * env *
                       (0.5f + 0.5f * (float)sin(ph + (float)i * 0.55f));
        int h = (int)(live_h * (1.0f - idle) + idle_h * idle);
        if (h < WAVE_MIN_H) h = WAVE_MIN_H;
        if (h > WAVE_MAX_H) h = WAVE_MAX_H;
        int x = x0 + i * (WAVE_BAR_W + WAVE_BAR_GAP);
        int y0 = cy - h / 2;
        oled1322_fill_rect(s_oled, x, y0, x + WAVE_BAR_W - 1, y0 + h - 1,
                           OV_GRAY_ON);
    }
}

/* 识别中：下屏居中画提示文案，不画拼音/候选/字数。 */
static void render_voice_recog(const ui_t *ui)
{
    const char *s = i18n_str(I18N_VOICE_RECOG);
    int w = mixed_width(s);
    int x = (OLED1322_WIDTH - w) / 2;
    int y = (OLED1322_HEIGHT - OV_H) / 2;
    draw_mixed(x, y, s, OV_GRAY_ON);
}

/* 失败/未听清：下屏居中画错误文案；停留时长由主循环超时控制（#264）。 */
static void render_voice_fail(const ui_t *ui)
{
    const char *s = ui->voice_text;
    if (!s[0]) return;
    int w = mixed_width(s);
    int x = (OLED1322_WIDTH - w) / 2;
    int y = (OLED1322_HEIGHT - OV_H) / 2;
    draw_mixed(x, y, s, OV_GRAY_ON);
}

static uint8_t tarot_breath_gray(void);   /* 呼吸表在下面塔罗段，todo/词典共用 */

/* ── 应用页下屏提示统一口径（D226）──────────────────────────────────────
   一行居中文案 + 灰度呼吸，不换行、不堆第二条。256px 宽只放得下一行全角 14 字，
   所以文案必须短；「ESC 退出」「Tab 换向」这类全局手势一律不提示，
   只提示本页真正要做的那一个动作。 */
static void render_breath_line(const char *s)
{
    if (!s || !s[0]) return;
    uint8_t g = tarot_breath_gray();
    int w = mixed_width(s);
    int x = (OLED1322_WIDTH - w) / 2;
    if (x < 2) x = 2;
    draw_mixed(x, (OLED1322_HEIGHT - OV_H) / 2, s, g);
}

/* D407：两行提示（上排 22、下排 42），各自居中、整块同灰阶呼吸，
   用于导出/书架这类要同时交代两个动作的页面；不画装饰时钟。 */
static void render_two_lines(const char *l1, const char *l2)
{
    uint8_t g = tarot_breath_gray();
    const char *ls[2] = { l1, l2 };
    const int ys[2] = { OV_Y_C1, OV_Y_C2 };
    for (int i = 0; i < 2; i++) {
        if (!ls[i] || !ls[i][0]) continue;
        int w = mixed_width(ls[i]);
        int x = (OLED1322_WIDTH - w) / 2;
        if (x < 2) x = 2;
        draw_mixed(x, ys[i], ls[i], g);
    }
}

/* D424：天气关怀两行整体垂直居中。原来固定用 OV_Y_C1/OV_Y_C2 = 22/42，
   整块 22..57 落在 64 高的下屏上——上面空 22、下面空 6，看着整体压底。
   这里按"首行顶→末行底"的实际高度居中（两行 14/34，单行 24）。 */
static void render_two_lines_vcenter(const char *l1, const char *l2)
{
    const bool h1 = l1 && l1[0];
    const bool h2 = l2 && l2[0];
    if (!h1 && !h2) return;
    const uint8_t g = tarot_breath_gray();
    const int pitch = OV_Y_C2 - OV_Y_C1;
    int y1, y2;
    if (h1 && h2) {
        const int span = pitch + OV_H;             /* 两行整块高度 */
        y1 = (OLED1322_HEIGHT - span) / 2;
        y2 = y1 + pitch;
    } else {
        y1 = (OLED1322_HEIGHT - OV_H) / 2;
        y2 = y1;
    }
    const char *ls[2] = { l1, l2 };
    const int   ys[2] = { y1, y2 };
    for (int i = 0; i < 2; i++) {
        if (!ls[i] || !ls[i][0]) continue;
        int w = mixed_width(ls[i]);
        int x = (OLED1322_WIDTH - w) / 2;
        if (x < 2) x = 2;
        draw_mixed(x, ys[i], ls[i], g);
    }
}

/* D486：常亮静态两行（不呼吸）。游戏页是一边看一边按键的页，下屏文字一闪一闪
   反而分心；这里跟 render_two_lines_vcenter 同一套居中立版，只是灰阶固定。 */
static void render_two_lines_static(const char *l1, const char *l2)
{
    const bool h1 = l1 && l1[0];
    const bool h2 = l2 && l2[0];
    if (!h1 && !h2) return;
    const int pitch = OV_Y_C2 - OV_Y_C1;
    int y1, y2;
    if (h1 && h2) {
        const int span = pitch + OV_H;
        y1 = (OLED1322_HEIGHT - span) / 2;
        y2 = y1 + pitch;
    } else {
        y1 = (OLED1322_HEIGHT - OV_H) / 2;
        y2 = y1;
    }
    const char *ls[2] = { l1, l2 };
    const int   ys[2] = { y1, y2 };
    for (int i = 0; i < 2; i++) {
        if (!ls[i] || !ls[i][0]) continue;
        if (i == 1 && h1 && !h2) break;
        int w = mixed_width(ls[i]);
        int x = (OLED1322_WIDTH - w) / 2;
        if (x < 2) x = 2;
        draw_mixed(x, ys[i], ls[i], OV_GRAY_ON);
    }
}

/* ── 书架下屏（D348）──────────────────────────────────────────────────
   列表态回落装饰帧（恐龙+时钟）；正文态用两行把「书名 / 页码」搬下来，
   上屏正文因此能多放一行；目录态给章节序号与当前章节名；检索态变成输入框
   （隐藏时钟，正好空出整行放检索串）。 */
static void ov_trunc(const char *s, int maxw, char *out, int cap)
{
    int o = 0;
    while (*s && o < cap - 1) {
        char tmp[8];
        int n = 0;
        const unsigned char c = (unsigned char)*s;
        if (c < 0x80) n = 1;
        else if ((c & 0xE0) == 0xC0) n = 2;
        else if ((c & 0xF0) == 0xE0) n = 3;
        else n = 4;
        for (int i = 0; i < n && s[i]; i++) tmp[i] = s[i];
        tmp[n] = '\0';
        out[o] = '\0';
        char probe[128];
        snprintf(probe, sizeof(probe), "%s%s", out, tmp);
        if (mixed_width(probe) > maxw) break;
        memcpy(out + o, tmp, (size_t)n);
        o += n;
        s += n;
    }
    out[o] = '\0';
}

static void render_book_oled(const ui_t *ui)
{
    char buf[96];

    if (ui->book_mode == 1 && book_opened()) {
        /* 阅读态：书名 / 页码 / 进度条三件套，越静止越好——
           内容不变时上层根本不会推屏（见 book_push_if_changed）。 */
        const int pages = book_pages();
        int pg = book_page();
        if (pg < 0) pg = 0;

        ov_trunc(book_open_name(), OLED1322_WIDTH - 8, buf, sizeof(buf));
        draw_mixed(2, 2, buf, 0x0A);

        char pct[16];
        snprintf(buf, sizeof(buf), "%d / %d", pg + 1, pages);
        draw_mixed(2, 26, buf, OV_GRAY_ON);
        snprintf(pct, sizeof(pct), "%d%%", (pg + 1) * 100 / pages);
        draw_mixed(OLED1322_WIDTH - mixed_width(pct) - 4, 26, pct, 0x08);

        /* 进度条：底 2px 暗轨 + 实心亮段，翻页时只有这一小截在长 */
        const int x0 = 4, x1 = OLED1322_WIDTH - 5, y0 = 50, y1 = 56;
        oled1322_fill_rect(s_oled, x0, y0, x1, y1, 0x03);
        int w = (x1 - x0 + 1) * (pg + 1) / pages;
        if (w < 6) w = 6;
        if (w > x1 - x0 + 1) w = x1 - x0 + 1;
        oled1322_fill_rect(s_oled, x0, y0, x0 + w - 1, y1, 0x0E);
        return;
    }

    if (ui->book_mode == 2) {
        const int nt = book_toc_count();
        snprintf(buf, sizeof(buf), "目录 %d/%d", ui->book_toc_focus + 1, nt);
        draw_mixed(2, 2, buf, 0x0A);
        ov_trunc(book_toc_title(ui->book_toc_focus), OLED1322_WIDTH - 8, buf, sizeof(buf));
        draw_mixed(2, 30, buf, OV_GRAY_ON);
        return;
    }

    if (ui->book_find) {
        draw_mixed(2, 2, i18n_str(I18N_BOOK_SEARCH), 0x08);   /* 隐藏时钟，只留检索 */
        snprintf(buf, sizeof(buf), "%s_", ui->book_q);
        draw_mixed(2, 26, buf, OV_GRAY_ON);
        if (ui->book_hit_n > 0) {
            char cnt[24];
            snprintf(cnt, sizeof(cnt), "%d", ui->book_hit_n);
            draw_mixed(OLED1322_WIDTH - mixed_width(cnt) - 4, 26, cnt, 0x08);
        }
        return;
    }

    /* D407：列表态不再借装饰帧，直接给动作提示——书架是操作页，不是屏保页。 */
    render_two_lines_vcenter("Ctrl+F 搜索书籍", "Shift+Backspace 删除");
}

/* 待办页下屏：录音走声纹（和写作页同一套），识别/解析走一句话，空闲给键位提示。
   弹窗态给「完成 / 删除」两选。 */
static void render_todo_hint(const ui_t *ui)
{
    if (ui->todo_confirm != 0) {
        /* 弹窗里只认回车执行（空格刻意不执行，防误划），所以这里提示回车。 */
        render_breath_line((ui->todo_confirm == 2) ? "回车删除" : "回车完成");
        return;
    }
    if (ui->voice_busy) {                 /* 录音已停，正在上传识别 */
        render_breath_line("识别中…");
        return;
    }
    if (todo_ai_busy()) {                 /* 识别回来了，正在让模型拆时间+事情 */
        render_breath_line("正在编排…");
        return;
    }
    render_breath_line("按空格录入");
}

/* ── 塔罗下屏提示：灰度呼吸，不闪断 ────────────────────────────────────
   牌义页 / 翻牌页淡入淡出一组「空格」两字；解读出来以后换成一对线稿箭头。
   用 4bpp 灰度在 2~15 之间来回走，看着是呼吸灯而不是开关灯。
   墨水屏上不印任何键位提示（三张牌把版面占满，印了也挤）。 */
#define TAROT_BREATH_MS  2600   /* 一次完整呼吸（淡入 1.3s + 淡出 1.3s） */

/* 24 档三角正弦近似：两端停在 2 不再压到 0，避免"熄灭"观感。 */
static uint8_t tarot_breath_gray(void)
{
    static const uint8_t lv[24] = {
        2, 3, 4, 5, 7, 9, 11, 12,
        13, 14, 15, 15, 15, 15, 14, 13,
        12, 11, 9, 7, 5, 4, 3, 2,
    };
    int ms = (int)(xTaskGetTickCount() * portTICK_PERIOD_MS);
    int k = (int)(((int64_t)(ms % TAROT_BREATH_MS) * 24) / TAROT_BREATH_MS);
    if (k < 0) k = 0;
    if (k > 23) k = 23;
    return lv[k];
}

/* 粗线段：Bresenham 逐点落 t×t 方块，代替实心三角头。
   方块以落点为中心（偏移 -t/2），箭头尖端与杆才对称，不会往一边探出去。 */
static void line_thick(int x0, int y0, int x1, int y1, int t, uint8_t gray)
{
    int dx = x1 > x0 ? x1 - x0 : x0 - x1;
    int dy = y1 > y0 ? y1 - y0 : y0 - y1;
    int sx = x0 < x1 ? 1 : -1;
    int sy = y0 < y1 ? 1 : -1;
    int err = dx - dy;
    const int o = t / 2;
    for (int guard = 0; guard < 256; guard++) {
        oled1322_fill_rect(s_oled, x0 - o, y0 - o, x0 - o + t - 1, y0 - o + t - 1, gray);
        if (x0 == x1 && y0 == y1) break;
        int e2 = err * 2;
        if (e2 > -dy) { err -= dy; x0 += sx; }
        if (e2 < dx)  { err += dx; y0 += sy; }
    }
}

/* 线稿箭头（Lucide arrow-left 的口径）：细杆 + 两道 45° 斜线。
   整体收到 24×18（W=12/H=9/T=2），比原来小一圈；尖端不再补 3×3 方块——
   那一下会往箭头方向多探 1px，看着像"尖儿凸出来"。两道斜线本来就同点起笔，
   去掉补块也不会开口。 */
static void draw_arrow(int cx, int cy, bool right, uint8_t gray)
{
    const int W = 12;    /* 杆半长 */
    const int H = 9;     /* 头半高 */
    const int T = 2;     /* 线宽 */
    int tip  = right ? cx + W : cx - W;
    int tail = right ? cx - W : cx + W;
    int hx   = right ? tip - H : tip + H;
    line_thick(tip, cy, tail, cy, T, gray);       /* 杆 */
    line_thick(tip, cy, hx, cy - H, T, gray);     /* 上斜线 */
    line_thick(tip, cy, hx, cy + H, T, gray);     /* 下斜线 */
}

static void render_tarot_hint(const ui_t *ui)
{
    if (!ui || !ui->tarot_hint) return;

    const int cy = OLED1322_HEIGHT / 2;
    if (ui->tarot_hint == 2) {
        const uint8_t g = tarot_breath_gray();
        draw_arrow(70, cy, false, g);
        draw_arrow(OLED1322_WIDTH - 70, cy, true, g);
        /* D368：页码从主屏右下角挪到两箭头正中间（「1/3」）。
           箭头随呼吸明暗，页码保持常亮，翻页时读数不会被呼吸吃掉。 */
        int pages = render_tarot_ai_pages();
        if (pages < 1) pages = 1;
        int pg = ui->tarot.ai_page;
        if (pg < 0) pg = 0;
        if (pg >= pages) pg = pages - 1;
        char pgb[32];
        snprintf(pgb, sizeof(pgb), "%d/%d", pg + 1, pages);
        const int w = mixed_width(pgb);
        draw_mixed((OLED1322_WIDTH - w) / 2, (OLED1322_HEIGHT - OV_H) / 2, pgb, OV_GRAY_ON);
        return;
    }
    const char *s = NULL;
    switch (ui->tarot_hint) {
    case 1: s = "按空格翻牌"; break;
    case 3: s = "按空格解牌"; break;
    case 4: s = "解读中…";    break;
    case 5: s = "按空格重试"; break;
    /* D428：存文库确认页。原来写「← → 选　回车确定」，字库里没有 ←/→ 字形，
       这两个码位按全角 16px 占位却不落墨，整行看着往一侧偏；改成纯汉字文案，
       mixed_width 与绘制宽度一致，居中就是真居中。左右切换交给主屏按钮高亮。 */
    case 7: s = "按回车确认"; break;   /* D393：存文库确认页 */
    default: break;
    }
    if (ui->tarot_hint == 6) {
        /* D369：单张详解页，中间显示「第几张/3」，两侧淡箭头提示可切换。 */
        const uint8_t g = tarot_breath_gray();
        draw_arrow(70, cy, false, g);
        draw_arrow(OLED1322_WIDTH - 70, cy, true, g);
        int sel = ui->tarot.detail_sel;
        if (sel < 0) sel = 0;
        if (sel > 2) sel = 2;
        char db[16];
        snprintf(db, sizeof(db), "%d/3", sel + 1);
        const int w = mixed_width(db);
        draw_mixed((OLED1322_WIDTH - w) / 2, (OLED1322_HEIGHT - OV_H) / 2, db, OV_GRAY_ON);
        return;
    }
    if (s) render_breath_line(s);
}

/* #322 SD 词库主备均不可用/校验失败回退板上库：下屏居中提示；超时由主循环清文案。 */
static void render_dict_notice(const ui_t *ui)
{
    const char *s = ui->dict_notice;
    if (!s[0]) return;
    int w = mixed_width(s);
    int x = (OLED1322_WIDTH - w) / 2;
    int y = (OLED1322_HEIGHT - OV_H) / 2;
    draw_mixed(x, y, s, OV_GRAY_ON);
}

/* 在线升级检查结果下屏临时提示（已是最新/有更新/失败）；超时由主循环清文案。 */
static void render_ota_notice(const ui_t *ui)
{
    const char *s = ui->ota_notice;
    if (!s[0]) return;
    int w = mixed_width(s);
    int x = (OLED1322_WIDTH - w) / 2;
    int y = (OLED1322_HEIGHT - OV_H) / 2;
    draw_mixed(x, y, s, OV_GRAY_ON);
}

/* #376 上传进度：标签 + 进度条 + 字节计数；完成态停留 DONE/FAIL 徽标。 */
static void render_upload_progress(void)
{
    up_state_t st = upload_prog_state();
    int total = upload_prog_total();
    int recv  = upload_prog_received();
    const char *label = upload_prog_label();

    /* 上排：左标签，右结果徽标。 */
    if (label && label[0])
        draw_mixed(OV_MARGIN_X, OV_Y_PY, label, OV_GRAY_ON);
    const char *res = (st == UP_DONE_OK) ? "DONE" : (st == UP_DONE_FAIL) ? "FAIL" : NULL;
    if (res) {
        int rw = mixed_width(res);
        draw_mixed(OLED1322_WIDTH - OV_MARGIN_X - rw, OV_Y_PY, res, OV_GRAY_ON);
    }

    /* 中排进度条边框 + 内部填充。 */
    int bx0 = OV_MARGIN_X, bx1 = OLED1322_WIDTH - OV_MARGIN_X;
    int by0 = 24, by1 = 35;
    oled1322_fill_rect(s_oled, bx0, by0, bx1, by0, OV_GRAY_ON);
    oled1322_fill_rect(s_oled, bx0, by1, bx1, by1, OV_GRAY_ON);
    oled1322_fill_rect(s_oled, bx0, by0, bx0, by1, OV_GRAY_ON);
    oled1322_fill_rect(s_oled, bx1, by0, bx1, by1, OV_GRAY_ON);
    if (st == UP_DONE_OK) {
        oled1322_fill_rect(s_oled, bx0 + 1, by0 + 1, bx1 - 1, by1 - 1, 0x0A);
    } else if (total > 0) {
        int fill = (bx1 - bx0 - 2) * recv / total;
        if (fill > 0)
            oled1322_fill_rect(s_oled, bx0 + 1, by0 + 1, bx0 + 1 + fill, by1 - 1, 0x0A);
    }

    /* 下排：已收/总字节。 */
    char buf[24];
    snprintf(buf, sizeof(buf), "%d/%d B", recv, total);
    draw_mixed(OV_MARGIN_X, OV_Y_C2, buf, OV_GRAY_ON);
}

/* #377 操作微反馈：居中短促徽标；停留窗由 feedback 模块控制。 */
static void render_feedback(void)
{
    const char *s;
    switch (feedback_kind()) {
    case FB_OK:       s = "保存成功";   break;
    case FB_DEL:      s = "已删除";     break;
    case FB_ERR:      s = "操作失败";   break;
    case FB_CONN_BT: s = "键盘已连接"; break;
    case FB_CONN_WIFI:s = "WiFi已连接"; break;
    default:      s = "";      break;
    }
    if (!s[0]) return;
    int w = mixed_width(s);
    int x = (OLED1322_WIDTH - w) / 2;
    int y = (OLED1322_HEIGHT - OV_H) / 2;
    draw_mixed(x, y, s, OV_GRAY_ON);
}

/* ── 开机仪式（D275 改点阵块）：下屏 OLED 用 3×5 模块化点阵块写 RETROFOLIO ──
   规格按用户给的尺寸表：每个单元 4×4 px、单元间隙 1 px → 单字高 5*4+4*1 = 24 px、
   单字宽 3*4+2*1 = 14 px；字间距 4 px；10 个字共 10*14+9*4 = 176 px，在 256 宽的
   下屏里居中（x0=40），竖排在 64 高里居中（y0=20）。 */
/* [D544] 原值 2500。D543 冷启动实测把这块的口径改了：
   logo 停留的本意是"覆盖主屏进主页的空档"，但主屏整条链只有约 3.25s
   （epd_init 430ms + SD 120ms + 字库 1440ms + SPIFFS 等 610ms + 词库 650ms），
   2500ms 既盖不住那 3.3s 空档，又白占主任务 2.5s（vTaskDelay 阻塞 app_main，
   后面所有初始化都被推后）。改为 0：logo 画完立刻交回主任务，静止画面留在
   OLED 上直到 UI 接管，屏上看不出差别，主页可用时间整体提前约 2.5s。
   想要回开机停留，把 0 改回 2500 即可，下发仍有 vTaskDelay 保护。 */
#define BOOT_LOGO_HOLD  0
#define BOOT_FADE_MS    140   /* 淡入每档间隔 ms */
/* 4bpp 灰度淡入档位：由暗到亮；末档为最亮 0xF。 */
static const uint8_t boot_fade_gray[] = { 3, 6, 9, 12, 15 };
#define BOOT_FADE_N (sizeof(boot_fade_gray) / sizeof(boot_fade_gray[0]))

/* 3×5 字模：每行 3 bit，bit2 是最左一格。只收 RETROFOLIO 用到的 7 个字母。 */
static void glyph3x5(char ch, uint8_t rows[5])
{
    static const uint8_t G_R[5] = { 0x6, 0x5, 0x6, 0x5, 0x5 };  /* 110 101 110 101 101 */
    static const uint8_t G_E[5] = { 0x7, 0x4, 0x6, 0x4, 0x7 };  /* 111 100 110 100 111 */
    static const uint8_t G_T[5] = { 0x7, 0x2, 0x2, 0x2, 0x2 };  /* 111 010 010 010 010 */
    static const uint8_t G_F[5] = { 0x7, 0x4, 0x6, 0x4, 0x4 };
    static const uint8_t G_O[5] = { 0x7, 0x5, 0x5, 0x5, 0x7 };
    static const uint8_t G_L[5] = { 0x4, 0x4, 0x4, 0x4, 0x7 };
    static const uint8_t G_I[5] = { 0x7, 0x2, 0x2, 0x2, 0x7 };
    const uint8_t *src = G_O;                 /* 未收录字符按 O 兜底，肉眼可见不炸版 */
    switch (ch) {
    case 'R': src = G_R; break;
    case 'E': src = G_E; break;
    case 'T': src = G_T; break;
    case 'F': src = G_F; break;
    case 'O': src = G_O; break;
    case 'L': src = G_L; break;
    case 'I': src = G_I; break;
    default: break;
    }
    for (int i = 0; i < 5; i++) rows[i] = src[i];
}

/* 点阵块整词居中画到 OLED；gray=灰度。 */
static void draw_splash_oled(uint8_t gray)
{
    static const char word[] = "RETROFOLIO";
    const int cell = 4, gap = 1;              /* 单元 4×4，间隙 1 */
    const int gw = 3 * cell + 2 * gap;        /* 字宽 14 */
    const int gh = 5 * cell + 4 * gap;        /* 字高 24 */
    const int gspace = 4;                     /* 字间距 */
    const int n = (int)(sizeof(word) - 1);
    const int total = n * gw + (n - 1) * gspace;
    const int x0 = (OLED1322_WIDTH - total) / 2;
    const int y0 = (OLED1322_HEIGHT - gh) / 2;

    for (int i = 0; i < n; i++) {
        uint8_t rows[5];
        glyph3x5(word[i], rows);
        const int gx = x0 + i * (gw + gspace);
        for (int r = 0; r < 5; r++) {
            for (int c = 0; c < 3; c++) {
                if (!(rows[r] & (4 >> c))) continue;
                const int px = gx + c * (cell + gap);
                const int py = y0 + r * (cell + gap);
                for (int yy = 0; yy < cell; yy++)
                    for (int xx = 0; xx < cell; xx++)
                        oled1322_pixel(s_oled, px + xx, py + yy, gray);
            }
        }
    }
}

void oled_view_boot_sequence(void)
{
    if (!s_oled || s_suspended) return;
    xSemaphoreTake(s_oled_mutex, portMAX_DELAY);

    /* 黑屏起步。 */
    oled1322_fb_clear(s_oled, OV_GRAY_OFF);
    oled1322_flush(s_oled);
    vTaskDelay(pdMS_TO_TICKS(120));

    /* 灰度淡入：由暗到亮逐档重绘；末档停留拉长，之后交装饰任务。 */
    for (int i = 0; i < BOOT_FADE_N; i++) {
        oled1322_fb_clear(s_oled, OV_GRAY_OFF);
        draw_splash_oled(boot_fade_gray[i]);
        oled1322_flush(s_oled);
        if (i < BOOT_FADE_N - 1)
            vTaskDelay(pdMS_TO_TICKS(BOOT_FADE_MS));
    }
    ESP_LOGI(OV_TAG, "boot logo shown (hold %dms), 3x5 block 176x24", BOOT_LOGO_HOLD);
    if (BOOT_LOGO_HOLD > 0) {
        vTaskDelay(pdMS_TO_TICKS(BOOT_LOGO_HOLD));
    } else {
        /* D544：不阻塞。静止画面自己留在屏上，主任务立刻继续后面的初始化。 */
        ESP_LOGI(OV_TAG, "no hold: hand back to main task immediately");
    }

    xSemaphoreGive(s_oled_mutex);
}

/* ── 对话（D383）：天枢站仪表板 ──────────────────────────────────────────
   256x64 分四块：左 8 根信号柱（6..59）、中故事内时钟 2 倍 ASCII（66..146）、
   右生命/信任两条短条（158..248）、底部进度/选项块（46..58）。
   只在 UI_PAGE_GAME 生效；装饰任务 50ms 一拍，20fps 够看。 */

static void render_ink_dash(const ui_t *ui);

static void draw_ascii_scaled(int x, int y, char c, int s, uint8_t gray)
{
    int idx = (unsigned char)c - ASC16_FIRST;
    if (idx < 0 || idx > ASC16_LAST - ASC16_FIRST) return;
    const uint8_t *g = ascii16_glyph[idx];
    for (int gy = 0; gy < ASC16_H; gy++) {
        uint8_t b = g[gy];
        for (int gx = 0; gx < ASC16_W; gx++) {
            if (b & (0x80 >> gx))
                oled1322_fill_rect(s_oled, x + gx * s, y + gy * s,
                                   x + gx * s + s - 1, y + gy * s + s - 1, gray);
        }
    }
}

static void dash_small(int x, int y, const char *s, uint8_t gray)
{
    while (*s) {
        uint8_t rows[5];
        glyph3x5(*s, rows);
        for (int r = 0; r < 5; r++)
            for (int c = 0; c < 3; c++)
                if (rows[r] & (0x04 >> c))
                    oled1322_pixel(s_oled, x + c, y + r, gray);
        x += 4;
        s++;
    }
}

static void dash_bar(int x, int y, int w, int h, int pct, uint8_t on)
{
    oled1322_fill_rect(s_oled, x, y, x + w - 1, y + h - 1, OV_GRAY_DIM);
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    int n = w * pct / 100;
    if (n > 0) oled1322_fill_rect(s_oled, x, y, x + n - 1, y + h - 1, on);
}

static void render_game_dash(const ui_t *ui)
{
    const game_state_t *g = &ui->game;
    const game_node_t  *n = game_cur(g);
    const int64_t now = esp_timer_get_time();
    const int32_t t = (int32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);

    /* 左：信号柱。等待回应时跳得更凶（像在守着频道），终局归零。 */
    const int bar_x = 6, bar_w = 4, bar_gap = 3, bars = 8, base_y = 38;
    for (int i = 0; i < bars; i++) {
        int h;
        if (g->state == 2) {
            h = 2;
        } else if (g->state == 1) {
            int ph = (t / 70 + i * 37) % 100;
            h = 8 + ((ph < 50 ? ph : 100 - ph) * 22) / 50 + (i * 7) % 5;
        } else {
            int ph = (t / 150 + i * 23) % 100;
            h = 10 + ((ph < 50 ? ph : 100 - ph) * 16) / 50;
        }
        if (h > 30) h = 30;
        const int x = bar_x + i * (bar_w + bar_gap);
        oled1322_fill_rect(s_oled, x, base_y - h, x + bar_w - 1, base_y, OV_GRAY_ON);
    }
    oled1322_fill_rect(s_oled, bar_x, base_y + 1,
                       bar_x + bars * (bar_w + bar_gap) - bar_gap - 1, base_y + 1,
                       OV_GRAY_DIM);

    /* 中：故事内时钟（2 倍 ASCII，16x32） */
    const char *tm = (n && n->time) ? n->time : "--:--";
    int cx = 66;
    for (const char *p = tm; *p; p++) {
        draw_ascii_scaled(cx, 3, *p, 2, OV_GRAY_ON);
        cx += 16;
    }

    /* 右：生命 / 信任两条 */
    dash_bar(158, 9,  90, 6, g->life,  OV_GRAY_ON);
    dash_bar(158, 25, 90, 6, g->trust, OV_GRAY_ON);
    dash_small(150, 10, "L", OV_GRAY_DIM);
    dash_small(150, 26, "T", OV_GRAY_DIM);

    /* 底：等待进度 / 选项块 / 终局 */
    oled1322_fill_rect(s_oled, 6, 45, 249, 45, OV_GRAY_DIM);
    if (g->state == 1) {
        dash_bar(6, 52, 244, 5, game_wait_pct(g, now), OV_GRAY_ON);
    } else if (g->state == 0 && n) {
        /* 选项数用方块表示，当前焦点实心 */
        for (int i = 0; i < n->nopt; i++) {
            const int bx = 6 + i * 14;
            if (i == g->focus)
                oled1322_fill_rect(s_oled, bx, 52, bx + 9, 58, OV_GRAY_ON);
            else
                oled1322_fill_rect(s_oled, bx, 52, bx + 9, 58, OV_GRAY_DIM);
        }
        dash_small(6 + n->nopt * 14 + 6, 53, "READY", OV_GRAY_DIM);
    } else {
        const char *e = game_ending_title(g->ending);
        int w = mixed_width(e);
        draw_mixed((OLED1322_WIDTH - w) / 2, 48, e, OV_GRAY_ON);
    }
}

/* D490 巨洞/游戏页的下屏内容：按键路径与装饰任务共用这一份。
   原来按键路径没有 ADV 分支，一按键就落到默认装饰帧（恐龙+居中时钟），
   500ms 后才被装饰任务改回来——用户看到的就是"按一下闪一下时间"。 */
static void render_adv_oled(const ui_t *ui)
{
    /* D531 巨洞终局：通关（won）或复活次数耗尽后，下屏整块换成 4.0 s 循环的
       石刻结算牌匾（探险终了 / 迷失洞穴）。restart 走 adv_init()，状态清零后
       自动退回常规出口/快捷槽视图。 */
    if (adv_over_active(ui->adv)) {
        const adv_state_t *g = ui->adv;
        int score = adv_calc_score(g);
        if (score < 0) score = 0;
        int best = (int)settings_get_adv_hi();
        if (score > best) {
            settings_set_adv_hi((uint32_t)score);   /* 只在破纪录那一拍落盘一次 */
            best = score;
        }
        const uint32_t ao_ms = (uint32_t)(esp_timer_get_time() / 1000);
        adv_over_scene(s_oled, adv_over_frame_from_ms(ao_ms), g->won,
                       score, (int)g->turns, adv_treasure_stored(g), best);
        return;
    }
    if (ui->adv_slot) {
        render_two_lines_static(ui->adv_slot == 1 ? "选存档位 Enter 存入"
                                                  : "选存档位 Enter 读取",
                                "左右移动  Esc 返回");
        return;
    }
    if (ui->adv_menu == 2) { render_two_lines_static("帮助与得分", "Esc 返回菜单"); return; }
    if (ui->adv_menu == 1) { render_two_lines_static("上下选择菜单项", "Enter 确认 Esc 关闭"); return; }
    if (ui->adv_intro)     { render_two_lines_static("回车开始", "方向键走位 字母打指令"); return; }

    /* 上行是本房间出口（随房间变），下行是当前可用的 1..4 快捷动作——
       快捷槽内容是真要看的东西，比印一行按键说明有用。没快捷槽时退回按键口径。 */
    char ex[48], l1[64], qs[128];
    adv_exits_str(ui->adv, ex, sizeof(ex));
    snprintf(l1, sizeof(l1), "出口 %s", ex);

    /* 快捷槽按像素宽度一槽一槽往里塞——原来直接拼串，四个槽凑一起会冲出 256 宽被截断。 */
    adv_quick_t q[ADV_QUICK_MAX];
    const int nq = adv_build_quicks(ui->adv, q);
    qs[0] = '\0';
    int kept = 0;
    for (int i = 0; i < nq; i++) {
        char seg[48];
        snprintf(seg, sizeof(seg), "%s%s", i ? " " : "", q[i].label);
        const int have = mixed_width(qs);
        if (have + mixed_width(seg) > OLED1322_WIDTH - 8) break;
        const size_t used = strlen(qs);
        if (used + strlen(seg) + 1 >= sizeof(qs)) break;
        memcpy(qs + used, seg, strlen(seg) + 1);
        kept++;
    }

    if (kept < nq) {
        /* D503 两行四槽版式：地面上有两件物品的房间会凑出四个槽（拿X 拿Y 背包 环顾），
           一条 256 宽的行放不下——旧逻辑在这里 break，于是最后那个槽整个消失，
           看着像"少了个指令"。改成：出口顶到最上一行，槽位按 2×2 网格排两行，
           左列 4 起、右列 132 起，每列 120~124 px（最长标签「1:拿白金金字塔」112 px
           仍有余额），真超宽才按像素裁到列内，四个槽一个不丢。
           三行 16 px 字 + 4 px 行距 = 56，上下各留 4 px。 */
        const int Y_TOP = 4, Y_QA = 24, Y_QB = 44;
        int w = mixed_width(l1);
        int x = (OLED1322_WIDTH - w) / 2;
        if (x < 2) x = 2;
        draw_mixed(x, Y_TOP, l1, OV_GRAY_ON);
        const int per = (nq + 1) / 2;              /* 一行放几个：3→2/1，4→2/2 */
        /* 槽位按行铺：i=0,1 在第一行，i=2,3 在第二行，同 i%2 的槽同列。
           D511 修列宽分列口——原来按 i<per / i>=per 分左右，per=2 时前两槽都算进
           左列宽，右列却在画第 2 槽，于是「2:拿探险干粮」只剩 xr 之后那点宽度被裁成
           「2:拿探险」。改成按 i%2 归列，左右列各取本列最长。
           兜底：两行各挂一个 6 字物品名（「1:拿黑曜石魔杖」128 × 2 > 252）时整块放不下，
           去掉「拿」字重排——快捷槽语境下「1:黑曜石魔杖」照样读得懂。 */
        char lbuf[ADV_QUICK_MAX][28];
        for (int i = 0; i < nq; i++) {
            snprintf(lbuf[i], sizeof(lbuf[i]), "%s", q[i].label);
        }
        int gap = 16;
        int wl = 0, wr = 0;
        for (int i = 0; i < nq; i++) {
            const int cw = mixed_width(lbuf[i]);
            if ((i & 1) == 0) { if (cw > wl) wl = cw; }
            else              { if (cw > wr) wr = cw; }
        }
        if (wl + (wr ? gap + wr : 0) > OLED1322_WIDTH - 8) {
            gap = 8;
            for (int i = 0; i < nq; i++) {
                char *p = strstr(lbuf[i], "拿");
                if (p) memmove(p, p + 3, strlen(p + 3) + 1);
            }
            wl = 0; wr = 0;
            for (int i = 0; i < nq; i++) {
                const int cw = mixed_width(lbuf[i]);
                if ((i & 1) == 0) { if (cw > wl) wl = cw; }
                else              { if (cw > wr) wr = cw; }
            }
        }
        int total = wl + (wr ? gap + wr : 0);
        int xl = (OLED1322_WIDTH - total) / 2;
        if (xl < 2) xl = 2;
        const int xr = xl + wl + gap;
        for (int i = 0; i < nq; i++) {
            const bool r1 = (i >= per);
            const int col = r1 ? (i - per) : i;
            char cell[28];
            ov_trunc(lbuf[i], col ? (OLED1322_WIDTH - 2) - xr : (xr - gap) - xl,
                     cell, sizeof(cell));
            draw_mixed(col ? xr : xl, r1 ? Y_QB : Y_QA, cell, OV_GRAY_ON);
        }
        return;
    }

    render_two_lines_static(l1, qs[0] ? qs : "回车 look  Tab 翻页");
}

/* D531 封面页下屏：游戏名 + 「按空格继续」，固定亮灰不呼吸——
   封面态没有装饰节拍推帧，呼吸会停在某个半暗档上看不清。 */
static void render_cover_hint(const ui_t *ui)
{
    const char *name = "";
    switch (ui->cover) {
    case COVER_THRONE: name = "王座";     break;
    case COVER_CAVE:   name = "巨洞冒险"; break;
    case COVER_YZ:     name = "快艇骰子"; break;
    case COVER_MS:     name = "扫雷";     break;
    default: break;
    }
    const char *ls[2] = { name, "按空格继续" };
    const int   ys[2] = { 14, 38 };
    for (int i = 0; i < 2; i++) {
        if (!ls[i][0]) continue;
        int w = mixed_width(ls[i]);
        int x = (OLED1322_WIDTH - w) / 2;
        if (x < 2) x = 2;
        draw_mixed(x, ys[i], ls[i], OV_GRAY_ON);
    }
}

/* 假定已持锁：清屏 → 按页绘制到 fb（不推屏）。 */
/* D560：设置树里没有专属下屏内容的页面（连接 / 输入 / 屏幕 / 系统 / 关于…）
   本来是"恐龙+居中时钟"占位，于是从设置主页 enter 进任一二级页，下屏就从
   磁带机跳回时间页，观感是断的。这些页统一也播磁带机。
   有专属下屏的页（屏保实时预览等）刻意不在名单里，不会被覆盖。 */
bool oled_view_settings_tree(int page)
{
    switch (page) {
    case UI_PAGE_SETTINGS:
    case UI_PAGE_CONN:       case UI_PAGE_WIFI:     case UI_PAGE_BT:
    case UI_PAGE_USB:        case UI_PAGE_INPUT:    case UI_PAGE_FONT:
    case UI_PAGE_SCREEN:     case UI_PAGE_LOCKMODE: case UI_PAGE_VOICEKEY:
    case UI_PAGE_KEYS:       case UI_PAGE_APPCFG:   case UI_PAGE_SYS:
    case UI_PAGE_SYSINFO:    case UI_PAGE_OTA:      case UI_PAGE_DIAG:
    case UI_PAGE_EXPERIMENT: case UI_PAGE_SHIFT:    case UI_PAGE_USER_WORDS:
        return true;
    default:
        return false;
    }
}

static void render_to_fb_locked(const ui_t *ui)
{
    oled1322_fb_clear(s_oled, OV_GRAY_OFF);

    /* D531 封面页：进游戏先看封面，下屏只留游戏名与「按空格继续」，
       别先把骰子盘/仪表盘挂出来。 */
    if (ui->cover != COVER_NONE) {
        render_cover_hint(ui);
        return;
    }

    if (ui->page == UI_PAGE_WRITE) {
        if (ui->voice_recording) {
            render_voice_wave();          /* 录音中：声纹动画 */
        } else if (ui->voice_busy) {
            render_voice_recog(ui);       /* 识别中：居中提示 */
        } else if (ui->voice_rc < 0 && ui->voice_text[0]) {
            render_voice_fail(ui);        /* 失败/未听清：居中提示，短暂停留 */
        } else {
            render_py_line(ui);
            render_cand_lines(&ui->ime);
            if (!ui->ime.active) render_focus_timer();  /* 空闲态下排左侧时长（#375） */
        }
    } else if (upload_prog_active()) {
        /* 上传进行中/完成停留：进度条优先（#376）。 */
        render_upload_progress();
    } else if (feedback_active()) {
        /* 操作微反馈徽标（#377）。 */
        render_feedback();
    } else if (ui->page == UI_PAGE_TODO) {
        /* 待办页：键位提示搬下屏，墨水屏上只留条目框和翻页按钮 */
        if (ui->voice_recording) render_voice_wave();
        else render_todo_hint(ui);
    } else if (ui->page == UI_PAGE_TAROT && ui->tarot_hint) {
        /* 塔罗页：下屏只慢闪「空格」或左右箭头（D223），不放别的字。 */
        render_tarot_hint(ui);
    } else if (ui->dict_notice[0]) {
        /* 非写作页且有 SD 词库降级提示：居中提示，覆盖装饰帧（#322）。 */
        render_dict_notice(ui);
    } else if (ui->ota_notice[0]) {
        render_ota_notice(ui);
    } else if (ui->page == UI_PAGE_DICT) {
        render_breath_line(ui->dict_mode == 1 ? "上/下 翻页" : "输入即查");
    } else if (ui->page == UI_PAGE_LIBRARY) {
        /* D407：文库两个视图的切换键只有 Tab，键位提示搬下屏，顺带让下屏不再挂时钟。 */
        render_breath_line("Tab 切换 日历/列表");
    } else if (ui->page == UI_PAGE_EXPORT) {
        /* [D476] 文案按用户口径改短并整块居中：超过 2000 字就别扫码了，
           多码拼扫体验差，直接走 WiFi/USB。 */
        render_two_lines_vcenter("超出2000字的文档", "建议用WiFi或者USB");
    } else if (ui->page == UI_PAGE_BOOK) {
        render_book_oled(ui);
    } else if (ui->page == UI_PAGE_GAME) {
        /* D383 对话页：下屏固定是仪表板，不再走恐龙/屏保装饰帧。 */
        render_game_dash(ui);
    } else if (ui->page == UI_PAGE_INK) {
        /* 墨铁王朝：四维仪表盘。 */
        render_ink_dash(ui);
    } else if (oled_view_settings_tree(ui->page)) {
        /* D560 设置树：主页与各二级页下屏固定播「精细复古磁带机」
           （不进屏保列表的专用入口）。
           按键路径和装饰节拍必须画同一份内容，否则按一次键就插一帧
           "恐龙+居中时钟"（D379 踩过的同一个坑）。 */
        oled_fx_draw_cassette(s_oled);
    } else if (ui->page == UI_PAGE_WEATHER) {
        /* D407：关怀句从墨水屏底行搬到下屏，上屏因此能松一点；没数据时回退刷新提示。 */
        char ca[40], cb[40];
        render_weather_care(ca, (int)sizeof(ca), cb, (int)sizeof(cb));
        if (ca[0]) render_two_lines_vcenter(ca, cb);
        else       render_breath_line("回车刷新");
    } else if (ui->page == UI_PAGE_GAMES) {
        /* D522 游戏二级页：下屏整帧篝火营地动画，按键路径与装饰节拍画同一帧，
           否则按一次键就闪一帧别的画面。 */
        render_games_oled(ui);
    } else if (ui->page == UI_PAGE_YZ) {
        /* D506 快艇骰子：下屏是骰子盘，按键路径与 20ms 装饰节拍必须画同一份内容，
           否则会闪出时钟/屏保帧。 */
        render_yz_oled(ui);
    } else if (ui->page == UI_PAGE_MS) {
        /* D508 扫雷：下屏是放大镜面板，同上。 */
        render_ms_oled(ui);
    } else if (ui->page == UI_PAGE_ADV && ui->adv) {
        render_adv_oled(ui);
    } else if (ui->page == UI_PAGE_SSAVER) {
        /* 屏保设置页：下屏显示所选动效的实时预览。按键路径必须画同一内容，
           否则每按一次键就推一帧"恐龙+居中时钟"（默认装饰帧），
           与装饰任务 20ms 一帧的预览交替上屏，看起来就是预览后面闪出时钟。 */
        const int pfx = ui->ssaver_focus;
        if (pfx > 0 && pfx < OLED_FX_COUNT) oled_fx_draw(s_oled, pfx);
        else                                oled_game_render(s_oled);
    } else {
        /* D379：屏保选择必须在按键路径和装饰任务里一致。原来这里硬编码
           oled_game_render（恐龙+中央时钟），装饰任务却按 ssaver_focus 画动效：
           选了动效之后，每按一次键主循环就推一帧默认装饰帧，和 20ms 一帧的
           动效交替上屏，看起来就是屏保里闪出"小恐龙 + 那个时间"。
           非写作页统一走同一套选择：有动效画动效，关掉动效才回恐龙。 */
        const int pfx = ui->ssaver_focus;
        if (pfx > 0 && pfx < OLED_FX_COUNT) oled_fx_draw(s_oled, pfx);
        else                                oled_game_render(s_oled);
    }
}

/* 假定已持有 s_oled_mutex：清屏 → 按页绘制 → 推屏。 */
static void render_locked(const ui_t *ui)
{
    render_to_fb_locked(ui);
    oled1322_flush(s_oled);
}

/* ── D349：阅读态下屏「定住」──────────────────────────────────────────
   书架页原来和其它应用页一样，每 500ms 被装饰任务重画一次恐龙跑酷，
   按键又画一次书名/页码，两块内容来回抢屏就是用户看到的"闪一下"。
   现在阅读态（正文/目录/检索）由这里接管：
   ①装饰任务直接跳过，不再覆盖；
   ②按键刷新只把新帧和上一帧比字节，一致就不推屏，翻页时也只有
     页码那几位 + 进度条那一小截是真的变了。 */
static uint8_t *s_bk_last;
static bool     s_bk_last_valid;

static bool book_hold_frame(const ui_t *ui)
{
    return ui && ui->page == UI_PAGE_BOOK && (ui->book_mode != 0 || ui->book_find);
}

/* 假定已持锁、fb 已画好：与上一帧一致就不推屏。 */
static void book_push_if_changed(void)
{
    if (!s_bk_last) {
        s_bk_last = (uint8_t *)heap_caps_malloc(OLED1322_FB_BYTES, MALLOC_CAP_SPIRAM);
        if (!s_bk_last) { oled1322_flush(s_oled); return; }
        s_bk_last_valid = false;
    }
    if (s_bk_last_valid && memcmp(s_bk_last, s_oled->fb, OLED1322_FB_BYTES) == 0) return;
    memcpy(s_bk_last, s_oled->fb, OLED1322_FB_BYTES);
    s_bk_last_valid = true;
    oled1322_flush(s_oled);
}

/* ── D350/D357：下屏防烧屏 ────────────────────────────────────────────
   阅读态下屏是常驻静态画面（书名/页码/进度条一直亮在同一批像素上），
   PMOLED 长时间盯着同一帧会把那一列像素写老化。这里把整帧在 1px 半径内
   沿着 8 个方位 + 原位循环平移，肉眼几乎察觉不到，但发光像素换了一组。

   D357：原来只有 4 个位置、60s 一换，一轮 4 分钟就回到原点，等于每 4 分钟
   有 1 分钟是同一个发光集合；改成九宫格 9 个位置（原位 + 八方位）、25s 一换，
   一轮 225s，任何一个像素在一个周期里只承担 1/9 的点亮时间，且相邻两步
   位移方向连续（顺时针绕圈），看起来是缓慢的画框漂移而不是抖动。

   基本帧始终是未偏移的 s_bk_last，偏移只在推屏时现场叠加，
   所以不会累积漂移，翻页重画也不会错位。 */
#define BK_SHIFT_US   (25LL * 1000000LL)
#define BK_PHASE_N    9

/* 原位打头，其后按顺时针绕一圈（上、右上、右、右下、下、左下、左、左上）。 */
static const int8_t s_bk_off[BK_PHASE_N][2] = {
    { 0,  0}, { 0, -1}, { 1, -1}, { 1,  0}, { 1,  1},
    { 0,  1}, {-1,  1}, {-1,  0}, {-1, -1},
};

static int      s_bk_phase;
static int64_t  s_bk_shift_t;

/* 把 s_bk_last 按 (dx,dy) 铺到 fb 上（越界补黑）。 */
static void book_blit_shifted(int dx, int dy)
{
    oled1322_fb_clear(s_oled, OV_GRAY_OFF);
    for (int y = 0; y < OLED1322_HEIGHT; y++) {
        const int sy = y - dy;
        if (sy < 0 || sy >= OLED1322_HEIGHT) continue;
        const int sx_lo = dx > 0 ? dx : 0;
        for (int x = sx_lo; x < OLED1322_WIDTH; x++) {
            const int sx = x - dx;
            if (sx < 0 || sx >= OLED1322_WIDTH) continue;
            const uint8_t b = s_bk_last[sy * OV_ROW_BYTES + (sx >> 1)];
            const uint8_t v = (sx & 1) ? (b & 0x0F) : (b >> 4);
            if (v) oled1322_pixel(s_oled, x, y, v);
        }
    }
}

/* 假定已持锁：到点就把当前静态帧挪一格并推屏；未到点什么都不做。 */
static void book_burn_in_poll(void)
{
    if (!s_bk_last || !s_bk_last_valid) return;
    const int64_t now = esp_timer_get_time();
    if (s_bk_shift_t == 0) { s_bk_shift_t = now; return; }
    if (now - s_bk_shift_t < BK_SHIFT_US) return;
    s_bk_shift_t = now;

    s_bk_phase = (s_bk_phase + 1) % BK_PHASE_N;
    book_blit_shifted(s_bk_off[s_bk_phase][0], s_bk_off[s_bk_phase][1]);
    oled1322_flush(s_oled);
}

void oled_view_update(const ui_t *ui)
{
    if (!s_oled || s_suspended) return;
    xSemaphoreTake(s_oled_mutex, portMAX_DELAY);

    /* 非写作页 → 写作页：启动白屏 + 上下展开过渡。画写作帧到 fb 备份为 new，
       动画由装饰任务 anim_poll 异步推进，本帧不直接推屏。 */
    bool entering_write = (s_prev_page != UI_PAGE_WRITE) && (ui->page == UI_PAGE_WRITE);
    s_anim_phase = 0;   /* 按键刷新打断进行中的动画 */

    /* 写作页停留计时：进入记起点、离开并入累计（#375）。 */
    bool is_write  = (ui->page == UI_PAGE_WRITE);
    bool was_write = (s_prev_page == UI_PAGE_WRITE);
    if (was_write && !is_write)      focus_on_exit_write();
    else if (!was_write && is_write)  focus_on_enter_write();

    if (entering_write) {
        render_to_fb_locked(ui);
        memcpy(s_new_fb, s_oled->fb, OLED1322_FB_BYTES);
        s_anim_phase = 1;
        s_anim_k = 0;
    } else if (book_hold_frame(ui)) {
        render_to_fb_locked(ui);      /* 阅读态：画完比字节，没变化不推屏 */
        book_push_if_changed();
    } else {
        render_locked(ui);
        s_bk_last_valid = false;      /* 离开阅读态：作废缓存帧 */
        s_bk_shift_t = 0;             /* 防烧屏节拍也重来 */
    }

    s_prev_page = ui->page;
    xSemaphoreGive(s_oled_mutex);
}

void oled_view_anim_poll(void)
{
    if (!s_oled || s_suspended || !s_anim_phase) return;
    xSemaphoreTake(s_oled_mutex, portMAX_DELAY);

    if (s_anim_phase == 1) {
        /* 阶段一：全屏白（0x0F 亮），停留若干步。 */
        memset(s_oled->fb, 0xFF, OLED1322_FB_BYTES);
        oled1322_flush(s_oled);
        if (++s_anim_k >= ANIM_WHITE_STEPS) { s_anim_phase = 2; s_anim_k = 0; }
        ESP_LOGI(OV_TAG, "anim white %d/%d", s_anim_k, ANIM_WHITE_STEPS);
    } else {
        /* 阶段二：中间水平带向上下展开，带内写作帧、带外白幕。 */
        s_anim_k++;
        if (s_anim_k >= ANIM_EXPAND_STEPS) {
            memcpy(s_oled->fb, s_new_fb, OLED1322_FB_BYTES);
            oled1322_flush(s_oled);
            s_anim_phase = 0;
            ESP_LOGI(OV_TAG, "anim done");
        } else {
            int half = s_anim_k * (OLED1322_HEIGHT / 2) / ANIM_EXPAND_STEPS;
            int top = OLED1322_HEIGHT / 2 - half;
            int bottom = OLED1322_HEIGHT / 2 - 1 + half;
            for (int y = 0; y < OLED1322_HEIGHT; y++) {
                uint8_t *row = s_oled->fb + y * OV_ROW_BYTES;
                if (y < top || y > bottom)
                    memset(row, 0xFF, OV_ROW_BYTES);
                else
                    memcpy(row, s_new_fb + y * OV_ROW_BYTES, OV_ROW_BYTES);
            }
            oled1322_flush(s_oled);
            ESP_LOGI(OV_TAG, "anim expand %d/%d", s_anim_k, ANIM_EXPAND_STEPS);
        }
    }

    xSemaphoreGive(s_oled_mutex);
}

/* 写作页空屏光标闪烁节拍：非会话态、过渡动画空闲时，按 250ms 翻转光标并推一帧。 */
void oled_view_idle_poll(const ui_t *ui)
{
    if (!s_oled || s_suspended || !ui) return;
    if (ui->page != UI_PAGE_WRITE) { s_idle_div = 0; return; }
    if (ui->ime.active || s_anim_phase) { s_idle_div = 0; return; }
    if (++s_idle_div < OV_IDLE_DIV) return;
    s_idle_div = 0;
    s_cursor_on = !s_cursor_on;

    xSemaphoreTake(s_oled_mutex, portMAX_DELAY);
    render_locked(ui);
    xSemaphoreGive(s_oled_mutex);
}

/* 语音会话态（录音/识别中）节拍：装饰任务 50ms 调用，推一帧声纹/识别提示。 */
void oled_view_voice_poll(const ui_t *ui)
{
    if (!s_oled || s_suspended || !ui) return;
    xSemaphoreTake(s_oled_mutex, portMAX_DELAY);
    render_locked(ui);
    xSemaphoreGive(s_oled_mutex);
}

void oled_view_decor_frame(const ui_t *ui)
{
    if (!s_oled || s_suspended) return;
    xSemaphoreTake(s_oled_mutex, portMAX_DELAY);
    /* D349：阅读态（正文/目录/检索）下屏定住，装饰任务一帧都不许碰——
       否则恐龙跑酷和书名页码来回抢屏，翻页时看着就是闪。
       D350：但静止不等于不管，这里只负责定期 1px 平移防烧屏。 */
    if (book_hold_frame(ui)) {
        book_burn_in_poll();
        xSemaphoreGive(s_oled_mutex);
        return;
    }
    oled1322_fb_clear(s_oled, OV_GRAY_OFF);
    /* #376 上传进度 > #377 反馈徽标 > #322 词库降级提示 > 装饰；超时清文案后回装饰。 */
    if (ui && ui->cover != COVER_NONE) {
        /* D531 封面页：装饰帧也只画封面提示，不跑骰子盘/仪表盘/恐龙。 */
        render_cover_hint(ui);
    }
    else if (upload_prog_active()) render_upload_progress();
    else if (feedback_active()) render_feedback();
    /* #425 待办提醒/解析结果：压过词库与升级提示，4 秒后由图主循环清文案回装饰。 */
    else if (ui && ui->todo_notice[0]) {
        int w = mixed_width(ui->todo_notice);
        draw_mixed((OLED1322_WIDTH - w) / 2, (OLED1322_HEIGHT - OV_H) / 2,
                   ui->todo_notice, OV_GRAY_ON);
    }
    else if (ui && ui->dict_notice[0]) render_dict_notice(ui);
    else if (ui && ui->ota_notice[0]) render_ota_notice(ui);
    /* D407：这四个页面的下屏是"操作提示"，装饰任务必须画同一套，
       否则按键一帧提示、下一帧又被恐龙/动效盖掉，看着就是闪。 */
    else if (ui && ui->page == UI_PAGE_LIBRARY) {
        render_breath_line("Tab 切换 日历/列表");
    }
    else if (ui && ui->page == UI_PAGE_EXPORT) {
        render_two_lines_vcenter("超出2000字的文档", "建议用WiFi或者USB");
    }
    else if (ui && ui->page == UI_PAGE_BOOK &&
             ui->book_mode == 0 && !ui->book_find) {
        render_two_lines_vcenter("Ctrl+F 搜索书籍", "Shift+Backspace 删除");
    }
    else if (ui && ui->page == UI_PAGE_WEATHER) {
        char ca[40], cb[40];
        render_weather_care(ca, (int)sizeof(ca), cb, (int)sizeof(cb));
        if (ca[0]) render_two_lines_vcenter(ca, cb);
        else       render_breath_line("回车刷新");
    }
    else if (ui && ui->page == UI_PAGE_GAME) {
        /* D383：仪表板，信号柱/进度条要连续动 */
        render_game_dash(ui);
    }
    else if (ui && ui->page == UI_PAGE_GAMES) {
        /* D522：同上，两处入口一致，换成篝火营地动画。 */
        render_games_oled(ui);
    }
    else if (ui && ui->page == UI_PAGE_YZ) {
        /* D506 快艇骰子：同上，两处入口一致，按键不闪时钟。 */
        render_yz_oled(ui);
    }
    else if (ui && ui->page == UI_PAGE_MS) {
        /* D508 扫雷：同上。 */
        render_ms_oled(ui);
    }
    else if (ui && ui->page == UI_PAGE_ADV && ui->adv) {
        render_adv_oled(ui);
    }
    else if (ui && ui->page == UI_PAGE_INK) {
        render_ink_dash(ui);
    }
    /* D560 设置树：与按键路径同一份磁带机动画（见 render_to_fb_locked 同名分支）。 */
    else if (ui && oled_view_settings_tree(ui->page)) {
        oled_fx_draw_cassette(s_oled);
    }
    else if (ui && (ui->page == UI_PAGE_TODO || ui->page == UI_PAGE_DICT ||
                    (ui->page == UI_PAGE_TAROT && ui->tarot_hint))) {
        /* 待办/词典/塔罗：同一套单行呼吸提示，帧率跟着塔罗页的 100ms 节拍走。 */
        if (ui->page == UI_PAGE_TODO) {
            if (ui->voice_recording) render_voice_wave();   /* D229 录音中：同写作页声纹 */
            else                     render_todo_hint(ui);
        }
        else if (ui->page == UI_PAGE_TAROT) render_tarot_hint(ui);
        else render_breath_line(ui->dict_mode == 1 ? "上/下 翻页" : "输入即查");
    }
    else {
        /* #421 屏保优先：选了动效就不跑恐龙；选"关闭"回恐龙跑酷，与原行为一致。
           设置页里翻列表时同一个 hook 也负责实时演示。 */
        int fx = ui ? ui->ssaver_focus : 0;
        if (fx > 0 && fx < OLED_FX_COUNT) oled_fx_draw(s_oled, fx);
        else                              oled_game_render(s_oled);
    }
    oled1322_flush(s_oled);
    xSemaphoreGive(s_oled_mutex);
}

/* D393：两行居中提示，阻塞型长操作（epub 首次转换）之前先推这一帧，
   免得用户对着不动的屏以为死机。 */
void oled_view_notice2(const char *l1, const char *l2)
{
    if (!s_oled || s_suspended || !l1) return;
    xSemaphoreTake(s_oled_mutex, portMAX_DELAY);
    oled1322_fb_clear(s_oled, OV_GRAY_OFF);
    draw_mixed((OLED1322_WIDTH - mixed_width(l1)) / 2, 12, l1, OV_GRAY_ON);
    if (l2 && l2[0])
        draw_mixed((OLED1322_WIDTH - mixed_width(l2)) / 2, 36, l2, OV_GRAY_ON);
    oled1322_flush(s_oled);
    xSemaphoreGive(s_oled_mutex);
}

/* #425 待办提示：只画一行居中文案推一帧。优先级高于装饰与写作页
   （到点提醒要能压过正在打的字），4 秒后由主循环清文案自动退回常态。 */
void oled_view_todo_notice(const ui_t *ui)
{
    if (!s_oled || s_suspended || !ui || !ui->todo_notice[0]) return;
    xSemaphoreTake(s_oled_mutex, portMAX_DELAY);
    oled1322_fb_clear(s_oled, OV_GRAY_OFF);
    int w = mixed_width(ui->todo_notice);
    int x = (OLED1322_WIDTH - w) / 2;
    int y = (OLED1322_HEIGHT - OV_H) / 2;
    draw_mixed(x, y, ui->todo_notice, OV_GRAY_ON);
    oled1322_flush(s_oled);
    xSemaphoreGive(s_oled_mutex);
}

/* 调试探针：把场景 n 连画 reps 次、不推屏，返回平均耗时（微秒）；失败 -1。
   25ms 帧预算够不够，靠这个从 PC 端直接量，不必等屏保真的跑起来。 */
/* D492 调试探针：把当前下屏帧缓冲导出成 8bit 灰度（4bpp×17），供 PC 端 /oled 看画面。
   与绘制共用一把锁，避免拷到半帧；不推屏、不改任何状态。 */
size_t oled_view_snapshot_gray8(uint8_t *out)
{
    if (!s_oled || !out) return 0;
    xSemaphoreTake(s_oled_mutex, portMAX_DELAY);
    for (int i = 0; i < OLED1322_FB_BYTES; i++) {
        const uint8_t b = s_oled->fb[i];
        out[2 * i]     = (uint8_t)((b >> 4) * 17);
        out[2 * i + 1] = (uint8_t)((b & 0x0F) * 17);
    }
    xSemaphoreGive(s_oled_mutex);
    return OLED1322_WIDTH * OLED1322_HEIGHT;
}

int oled_view_fx_probe(int n, int reps)
{
    if (!s_oled || s_suspended || n <= 0 || n >= OLED_FX_COUNT) return -1;
    if (reps < 1) reps = 1;
    if (reps > 50) reps = 50;
    int64_t t0 = esp_timer_get_time();
    xSemaphoreTake(s_oled_mutex, portMAX_DELAY);
    for (int i = 0; i < reps; i++) {
        oled1322_fb_clear(s_oled, OV_GRAY_OFF);
        oled_fx_draw(s_oled, n);
    }
    xSemaphoreGive(s_oled_mutex);
    return (int)((esp_timer_get_time() - t0) / reps);
}

/* ── 墨铁王朝：下屏四维仪表盘 ──────────────────────────────────────────
   256x64：顶栏（第 N 年 · 王号·王名 · 图鉴 n/12）+ 2x2 四条（教/民/军/金）。
   纯静态，随主循环 500ms 装饰帧刷新；死亡/终结/图鉴态给对应一句话。 */
static void ink_dash_stat(int x, int y, const char *label, int v)
{
    draw_mixed(x, y, label, OV_GRAY_ON);
    const int bx = x + 42, bw = 52, bh = 5;
    oled1322_fill_rect(s_oled, bx, y + 5, bx + bw - 1, y + 5 + bh - 1, OV_GRAY_DIM);
    int n = bw * (v < 0 ? 0 : (v > 100 ? 100 : v)) / 100;
    if (n > 0) oled1322_fill_rect(s_oled, bx, y + 5, bx + n - 1, y + 5 + bh - 1, OV_GRAY_ON);
    char t[8];
    snprintf(t, sizeof(t), "%d", v);
    dash_small(bx + bw + 4, y + 5, t, OV_GRAY_ON);
}

static void render_ink_dash(const ui_t *ui)
{
    const ink_state_t *g = &ui->ink;
    char buf[64];

    if (g->state == 2) {
        snprintf(buf, sizeof(buf), "十二王图鉴  %d / 12", ink_codex_count());
        draw_mixed(6, 6, buf, OV_GRAY_ON);
        int best = 0;
        for (int i = 0; i < 12; i++) {
            uint8_t y2 = ink_codex_yr(i);
            if (y2 && y2 != 255 && y2 > best) best = y2;
        }
        if (best > 0)
            snprintf(buf, sizeof(buf), "最长在位 %d 年", best);
        else
            snprintf(buf, sizeof(buf), "尚无在位记录");
        draw_mixed(6, 30, buf, OV_GRAY_DIM);
        return;
    }
    if (g->state == 1) {
        /* D531 王朝覆灭：下屏交给 256x64 四级灰结算场景（120 帧 / 30fps 循环），
           帧号直接跟 33ms 时钟走，装饰任务 20ms 一问、帧号变了才推屏。 */
        const uint32_t ms = (uint32_t)(esp_timer_get_time() / 1000);
        ink_over_scene(s_oled, ink_over_frame_from_ms(ms), g->death,
                       ink_year(g), (int)ink_codex_yr(g->ki));
        return;
    }
    if (g->state == 3) {
        draw_mixed(6, 4, "长夜之后", OV_GRAY_ON);
        snprintf(buf, sizeof(buf), "在位 %d 年", ink_year(g));
        draw_mixed(6, 24, buf, OV_GRAY_DIM);
        snprintf(buf, sizeof(buf), "图鉴 %d / 12", ink_codex_count());
        draw_mixed(130, 24, buf, OV_GRAY_DIM);
        return;
    }

    /* 顶栏：只留进程年数，右侧图鉴计数 */
    snprintf(buf, sizeof(buf), "第%d年", ink_year(g));
    draw_mixed(4, 0, buf, OV_GRAY_ON);
    snprintf(buf, sizeof(buf), "%d/12", ink_codex_count());
    draw_mixed(OLED1322_WIDTH - mixed_width(buf) - 4, 0, buf, OV_GRAY_DIM);
    const char *cx = "G 图鉴";
    draw_mixed(OLED1322_WIDTH - mixed_width(buf) - mixed_width(cx) - 10, 0, cx, OV_GRAY_DIM);
    oled1322_fill_rect(s_oled, 4, 19, OLED1322_WIDTH - 5, 19, OV_GRAY_DIM);

    /* 2x2 四维，条更短更矮，标签用全称 */
    ink_dash_stat(4,   22, "教会", g->s[0]);
    ink_dash_stat(132, 22, "民意", g->s[1]);
    ink_dash_stat(4,   42, "军队", g->s[2]);
    ink_dash_stat(132, 42, "金钱", g->s[3]);
}


/* ── D505 下屏文字原语（给自包含游戏模块用）────────────────────────────── */
int oled_view_text(int x, int y, const char *utf8, uint8_t gray)
{
    if (!s_oled || !utf8) return x;
    return draw_mixed(x, y, utf8, gray);
}

int oled_view_text_w(const char *utf8)
{
    return utf8 ? mixed_width(utf8) : 0;
}
