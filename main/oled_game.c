/**
 * @file oled_game.c
 * @brief OLED 副屏时钟漫步装饰 + 首页按空格无缝小恐龙跑酷（50fps / 4bpp）
 */
#include "oled_game.h"
#include "dino_sprites.h"
#include "font_clock.h"
#include "battery.h"
#include "settings_store.h"
#include "oled1322.h"
#include <time.h>
#include <stdio.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"
static portMUX_TYPE s_dino_mux = portMUX_INITIALIZER_UNLOCKED;
#define DINO_LOCK()   portENTER_CRITICAL(&s_dino_mux)
#define DINO_UNLOCK() portEXIT_CRITICAL(&s_dino_mux)
#else
#define DINO_LOCK()   ((void)0)
#define DINO_UNLOCK() ((void)0)
#endif

/* ── 常态时钟布局常量（与原版完全一致） ──────────────────────────────────── */
#define WALK_STEP     5
#define DINO_TOP      (OLED1322_HEIGHT - DINO_IDLE_H)
#define CLK_SCALE     3
#define CLK_W         (CLK_FONT_W * CLK_SCALE)
#define CLK_H         (CLK_FONT_H * CLK_SCALE)
#define CLK_GAP       4
#define CLK_GRAY      0x0A
#define SHIFT_EVERY   60
#define SHIFT_N       9

static const int8_t SHIFT_OX[SHIFT_N] = { 0,  1,  1,  0, -1, -1, -1,  0,  1 };
static const int8_t SHIFT_OY[SHIFT_N] = { 0,  0,  1,  1,  1,  0, -1, -1, -1 };

/* ── 跑酷常量（256x64 @ 50fps，定点数 Q8 避免浮点开销） ────────────────── */
#define GROUND_Y       58                 /* 跑道地面线 y */
#define DINO_PLAY_X    26                 /* 跑酷时恐龙目标 X */
#define DINO_BASE_Y    (GROUND_Y - DINO_IDLE_H + 2)  /* 脚落在线上 (34) */
#define DINO_DUCK_H    15                 /* 下蹲高度 */
#define JUMP_VEL_Q8    (-1120)            /* 起跳初速度 ≈ -4.37 px/frame */
#define GRAVITY_Q8     64                 /* 重力 ≈ +0.25 px/frame^2 */
#define FAST_FALL_Q8   160                /* 空中按↓速降 */
#define MAX_OBS        3

typedef enum {
    DINO_MODE_CLOCK = 0,
    DINO_MODE_PLAY,
    DINO_MODE_OVER,
} dino_mode_t;

typedef struct {
    bool    active;
    uint8_t type;     /* 0=小仙人掌 1=大仙人掌 2=双仙人掌 3=翼龙(低) 4=翼龙(高,需下蹲) */
    int16_t x;        /* 像素 X */
    int16_t y;        /* 顶 Y */
    uint8_t w, h;
} dino_obs_t;

/* 常态字段 */
static int      s_walk_x, s_walk_dir;
static uint8_t  s_frame;
static uint8_t  s_shift_idx;
static uint16_t s_shift_cnt;

/* 跑酷状态（CPU0 写请求 / CPU1 跑物理，全部受 DINO_LOCK 保护） */
static volatile dino_mode_t s_mode = DINO_MODE_CLOCK;
/* [D497] 起跑位不再固定：恐龙在时钟页走到哪就从哪起跑（原地停步，不往回滑），
   障碍物生成点按起跑位右移同样的距离，保证「恐龙→障碍」的反应距离恒为 230px。 */
static int32_t    s_dino_x;          /* 跑酷恐龙 X（=起跑时时钟页的位置，原地不动） */
static int32_t    s_dino_y_q8;       /* 跑酷恐龙 Y (Q8) */
static int32_t    s_dino_vy_q8;      /* 垂直速度 (Q8) */
static uint8_t    s_jump_buf;        /* 跳跃预输入缓冲帧（落地前几帧按跳也生效） */
static uint8_t    s_duck_ticks;      /* 下蹲保持帧数（按键无抬起事件，按一次蹲 ~16 帧） */
static uint32_t   s_score_sub;       /* 距离累计 */
static uint32_t   s_score;           /* 当前分 */
static uint32_t   s_best;            /* 历史最高分 */
static bool       s_hi_dirty;        /* 最高分变了、待落盘（不能在临界区里写 NVS） */
static uint16_t   s_speed_q8;        /* 跑道速度 (Q8 px/frame) */
static uint16_t   s_ground_scroll;   /* 地面虚线滚动 */
static bool       s_intro;           /* [D500] 起跑过渡：从时钟页位置慢慢走回起点 */
static bool       s_ready;           /* [D502] 已站在起跑线，等再按一次空格才开跑 */
static uint16_t   s_anim_tick;       /* 跑动步频 */
static uint16_t   s_spawn_cd;        /* 下一障碍物冷却 */
static uint8_t    s_hit_flash;       /* 撞击闪白 + 抖动倒计时 */
static uint32_t   s_rng = 0x5A17D100u;
static dino_obs_t s_obs[MAX_OBS];

/* 跨任务按键意图标志 */
static bool s_req_jump;
static bool s_req_duck;
static bool s_req_start;
static bool s_req_exit;

static uint32_t dino_rand(void)
{
    uint32_t x = s_rng ? s_rng : 0x5A17D100u;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    s_rng = x;
    return x;
}

/* [D502] 回起跑线：先把分数/障碍/速度全部归零，位置由调用方决定 */
static void reset_run_locked(void)
{
    s_mode          = DINO_MODE_PLAY;
    s_intro         = false;
    s_ready         = false;
    s_jump_buf      = 0;
    s_duck_ticks    = 0;
    s_score_sub     = 0;
    s_score         = 0;
    s_speed_q8      = 560;     /* ≈ 2.2 px/frame @ 50fps = 110 px/s */
    s_ground_scroll = 0;
    s_anim_tick     = 0;
    s_spawn_cd      = 36;      /* 给足首跳落地观察时间 */
    s_hit_flash     = 0;
    s_dino_vy_q8    = 0;
    s_dino_y_q8     = DINO_BASE_Y << 8;
    memset(s_obs, 0, sizeof(s_obs));
    s_req_jump = s_req_duck = s_req_start = s_req_exit = false;
}

static void start_run_locked(void)
{
    reset_run_locked();
    /* [D502] 从时钟页按空格：恐龙先慢慢走回起点 DINO_PLAY_X，到位后原地站着等，
       再按一次空格才真正开跑。 */
    int start_x = (s_walk_x < 8) ? 8 : (s_walk_x > 200 ? 200 : s_walk_x);
    s_dino_x    = start_x;
    s_intro     = (start_x > DINO_PLAY_X);
    s_ready     = !s_intro;          /* 本来就在起点：直接进入待发 */
}

void oled_game_init(void)
{
    DINO_LOCK();
    s_walk_x    = 0;
    s_walk_dir  = 1;
    s_frame     = 0;
    s_shift_idx = 0;
    s_shift_cnt = 0;
    s_best      = settings_get_dino_hi();   /* D493 跨会话保留最高分 */
    s_mode      = DINO_MODE_CLOCK;
    s_ready     = false;
    s_req_jump = s_req_duck = s_req_start = s_req_exit = false;
    DINO_UNLOCK();
}

bool oled_game_active(void)
{
    return s_mode != DINO_MODE_CLOCK;
}

void oled_game_exit(void)
{
    DINO_LOCK();
    if (s_mode != DINO_MODE_CLOCK) {
        s_walk_x = (int)s_dino_x;
        if (s_walk_x < 0) s_walk_x = 0;
        if (s_walk_x > OLED1322_WIDTH - DINO_IDLE_W) s_walk_x = OLED1322_WIDTH - DINO_IDLE_W;
        s_walk_dir = 1;
        s_mode = DINO_MODE_CLOCK;
        s_intro = false;
        s_ready = false;
    }
    s_req_jump = s_req_duck = s_req_start = s_req_exit = false;
    DINO_UNLOCK();
}

void oled_game_debug(char *buf, size_t cap)
{
    DINO_LOCK();
    int n_obs = 0;
    for (int i = 0; i < MAX_OBS; i++) if (s_obs[i].active) n_obs++;
    snprintf(buf, cap,
             "mode=%d score=%lu best=%lu intro=%d ready=%d exit=%d start=%d jump=%d\n"
             "dino_x=%d yq8=%ld obs=%d speed=%u\n",
             (int)s_mode, (unsigned long)s_score, (unsigned long)s_best,
             (int)s_intro, (int)s_ready, (int)s_req_exit, (int)s_req_start, (int)s_req_jump,
             (int)s_dino_x, (long)s_dino_y_q8, n_obs, (unsigned)s_speed_q8);
    DINO_UNLOCK();
}

uint32_t oled_game_best_score(void) { return s_best; }
void oled_game_set_best_score(uint32_t hi) { s_best = hi; }

bool oled_game_take_dirty_hi(uint32_t *out)
{
    bool dirty = false;
    DINO_LOCK();
    if (s_hi_dirty) { s_hi_dirty = false; dirty = true; if (out) *out = s_best; }
    DINO_UNLOCK();
    return dirty;
}

bool oled_game_handle_key(const kb_event_t *ev, bool can_start)
{
    if (!ev) return false;

    DINO_LOCK();
    dino_mode_t m = s_mode;

    /* 1. 常态时钟下：只有按空格且允许启动时无缝进入跑酷 */
    if (m == DINO_MODE_CLOCK) {
        if (can_start && ev->action == KB_ACT_TYPE && ev->ch == ' ') {
            start_run_locked();
            DINO_UNLOCK();
            return true;
        }
        DINO_UNLOCK();
        return false;
    }

    /* 2. 跑酷/结算态：吃掉长按空格触发的语音事件，防止下屏被弹提示覆盖 */
    if (ev->action == KB_ACT_VOICE_HOLD ||
        ev->action == KB_ACT_VOICE_STOP ||
        ev->action == KB_ACT_SPACE_UNDO) {
        DINO_UNLOCK();
        return true;
    }

    /* 3. Esc / Backspace：退出跑酷回到首页时钟态 */
    if (ev->action == KB_ACT_ESC || ev->action == KB_ACT_BACKSPACE) {
        s_req_exit = true;
        DINO_UNLOCK();
        return true;
    }

    if (m == DINO_MODE_PLAY) {
        if ((ev->action == KB_ACT_TYPE && ev->ch == ' ') ||
            ev->action == KB_ACT_UP || ev->action == KB_ACT_NEWLINE) {
            s_req_jump = true;
        } else if (ev->action == KB_ACT_DOWN) {
            s_req_duck = true;
        }
        DINO_UNLOCK();
        return true;
    }

    /* DINO_MODE_OVER：空格/回车/上键立刻重开 */
    if ((ev->action == KB_ACT_TYPE && ev->ch == ' ') ||
        ev->action == KB_ACT_NEWLINE || ev->action == KB_ACT_UP) {
        s_req_start = true;
    }
    DINO_UNLOCK();
    return true;
}

/* ── 5x7 迷你位图数字与字母（用于跑酷分数 / HI / GAME OVER） ──────────── */
static const uint8_t MINI_FONT_5X7[][5] = {
    /* 0..9 */
    {0x3E,0x51,0x49,0x45,0x3E}, {0x00,0x42,0x7F,0x40,0x00},
    {0x42,0x61,0x51,0x49,0x46}, {0x21,0x41,0x45,0x4B,0x31},
    {0x18,0x14,0x12,0x7F,0x10}, {0x27,0x45,0x45,0x45,0x39},
    {0x3C,0x4A,0x49,0x49,0x30}, {0x01,0x71,0x09,0x05,0x03},
    {0x36,0x49,0x49,0x49,0x36}, {0x06,0x49,0x49,0x29,0x1E},
};

static void draw_mini_char(oled1322_t *oled, int x, int y, char c, uint8_t gray)
{
    const uint8_t *cols = NULL;
    static const uint8_t CH_G[5] = {0x3E,0x41,0x49,0x49,0x7A};
    static const uint8_t CH_A[5] = {0x7E,0x11,0x11,0x11,0x7E};
    static const uint8_t CH_M[5] = {0x7F,0x02,0x0C,0x02,0x7F};
    static const uint8_t CH_E[5] = {0x7F,0x49,0x49,0x49,0x41};
    static const uint8_t CH_O[5] = {0x3E,0x41,0x41,0x41,0x3E};
    static const uint8_t CH_V[5] = {0x1F,0x20,0x40,0x20,0x1F};
    static const uint8_t CH_R[5] = {0x7F,0x09,0x19,0x29,0x46};
    static const uint8_t CH_H[5] = {0x7F,0x08,0x08,0x08,0x7F};
    static const uint8_t CH_I[5] = {0x00,0x41,0x7F,0x41,0x00};
    static const uint8_t CH_S[5] = {0x46,0x49,0x49,0x49,0x31};
    static const uint8_t CH_P[5] = {0x7F,0x09,0x09,0x09,0x06};
    static const uint8_t CH_C[5] = {0x3E,0x41,0x41,0x41,0x22};
    static const uint8_t CH_T[5] = {0x01,0x01,0x7F,0x01,0x01};
    static const uint8_t CH_Y[5] = {0x07,0x08,0x70,0x08,0x07};
    if (c >= '0' && c <= '9') cols = MINI_FONT_5X7[c - '0'];
    else switch (c) {
    case 'G': cols = CH_G; break; case 'A': cols = CH_A; break;
    case 'M': cols = CH_M; break; case 'E': cols = CH_E; break;
    case 'O': cols = CH_O; break; case 'V': cols = CH_V; break;
    case 'R': cols = CH_R; break; case 'H': cols = CH_H; break;
    case 'I': cols = CH_I; break; case 'S': cols = CH_S; break;
    case 'P': cols = CH_P; break; case 'C': cols = CH_C; break;
    case 'T': cols = CH_T; break; case 'Y': cols = CH_Y; break;
    default: return;
    }
    for (int col = 0; col < 5; col++) {
        uint8_t bits = cols[col];
        for (int row = 0; row < 7; row++) {
            if (bits & (1u << row)) oled1322_pixel(oled, x + col, y + row, gray);
        }
    }
}

static void draw_mini_str(oled1322_t *oled, int x, int y, const char *s, uint8_t gray)
{
    for (; *s; s++, x += 6) draw_mini_char(oled, x, y, *s, gray);
}

/* ── 精灵绘制（复用原版描边逻辑） ────────────────────────────────────────── */

static bool spr_lit(const dino_sprite_t *s, int r, int c)
{
    if (r < 0 || r >= s->h || c < 0 || c >= s->w) return false;
    int nb = (s->w + 7) / 8;
    return (s->rows[r * nb + c / 8] & (0x80 >> (c & 7))) != 0;
}

static void draw_sprite(oled1322_t *oled, const dino_sprite_t *s, int x, int y,
                        uint8_t gray, bool flip, bool outline)
{
    if (outline) {
        for (int r = 0; r < s->h; r++) {
            for (int c = 0; c < s->w; c++) {
                if (!spr_lit(s, r, c)) continue;
                for (int dr = -1; dr <= 1; dr++) {
                    for (int dc = -1; dc <= 1; dc++) {
                        if (!dr && !dc) continue;
                        if (spr_lit(s, r + dr, c + dc)) continue;
                        int nc = flip ? (s->w - 1 - (c + dc)) : (c + dc);
                        oled1322_pixel(oled, x + nc, y + r + dr, 0x00);
                    }
                }
            }
        }
    }
    int nb = (s->w + 7) / 8;
    for (int r = 0; r < s->h; r++) {
        for (int c = 0; c < s->w; c++) {
            int cc = flip ? (s->w - 1 - c) : c;
            if (s->rows[r * nb + cc / 8] & (0x80 >> (cc & 7)))
                oled1322_pixel(oled, x + c, y + r, gray);
        }
    }
}

/* 下蹲姿态恐龙（程序化低趴轮廓 28x15，躲高空翼龙） */
static void draw_dino_duck(oled1322_t *oled, int x, int y, uint8_t frame, uint8_t gray)
{
    /* 低趴躯干 + 伸长的头 + 尾巴 */
    oled1322_fill_rect(oled, x,      y + 5, x + 5,  y + 9,  gray); /* 尾巴 */
    oled1322_fill_rect(oled, x + 5,  y + 3, x + 17, y + 10, gray); /* 躯干 */
    oled1322_fill_rect(oled, x + 17, y + 1, x + 27, y + 7,  gray); /* 头部 */
    oled1322_pixel(oled, x + 21, y + 3, 0x00);                     /* 眼睛 */
    oled1322_fill_rect(oled, x + 22, y + 6, x + 27, y + 6,  0x00); /* 嘴缝 */
    /* 交替奔跑腿 */
    if (frame & 1) {
        oled1322_fill_rect(oled, x + 8,  y + 11, x + 10, y + 14, gray);
        oled1322_fill_rect(oled, x + 14, y + 11, x + 16, y + 12, gray);
    } else {
        oled1322_fill_rect(oled, x + 8,  y + 11, x + 10, y + 12, gray);
        oled1322_fill_rect(oled, x + 14, y + 11, x + 16, y + 14, gray);
    }
}

/* 仙人掌与翼龙绘制（4bpp 灰度增加层次） */
static void draw_cactus(oled1322_t *oled, int x, int y, int w, int h, bool twin)
{
    const uint8_t G = 0x0D;
    const uint8_t S = 0x07;
    if (!twin) {
        int mx = x + w / 2;
        oled1322_fill_rect(oled, mx - 2, y, mx + 2, y + h - 1, G);
        oled1322_fill_rect(oled, mx + 1, y + 1, mx + 2, y + h - 1, S); /* 暗面 */
        /* 左右侧枝 */
        oled1322_fill_rect(oled, x, y + h / 3, mx - 2, y + h / 3 + 2, G);
        oled1322_fill_rect(oled, x, y + h / 3 - 4, x + 2, y + h / 3 + 2, G);
        oled1322_fill_rect(oled, mx + 2, y + h / 2, x + w - 1, y + h / 2 + 2, G);
        oled1322_fill_rect(oled, x + w - 3, y + h / 2 - 5, x + w - 1, y + h / 2 + 2, G);
    } else {
        draw_cactus(oled, x, y + 2, 10, h - 2, false);
        draw_cactus(oled, x + 11, y, 10, h, false);
    }
}

static void draw_ptero(oled1322_t *oled, int x, int y, uint8_t flap)
{
    const uint8_t G = 0x0E;
    oled1322_fill_rect(oled, x, y + 4, x + 5, y + 6, G);        /* 鸟喙与头 */
    oled1322_pixel(oled, x + 3, y + 5, 0x00);
    oled1322_fill_rect(oled, x + 5, y + 4, x + 17, y + 8, G);   /* 躯干 */
    if (flap) {
        oled1322_fill_rect(oled, x + 7, y, x + 13, y + 4, 0x0B);/* 上展翅 */
    } else {
        oled1322_fill_rect(oled, x + 7, y + 8, x + 13, y + 12, 0x0B); /* 下扇翅 */
    }
}

/* ── 常态时钟 + 电量（保留原版视觉） ─────────────────────────────────────── */
static void draw_clock(oled1322_t *oled)
{
    time_t now = time(NULL);
    struct tm tm;
#ifdef _WIN32
    localtime_s(&tm, &now);
#else
    localtime_r(&now, &tm);
#endif
    char buf[6];
    snprintf(buf, sizeof(buf), "%02d:%02d", tm.tm_hour, tm.tm_min);
    int total_w = 5 * CLK_W + 4 * CLK_GAP;
    int x = (OLED1322_WIDTH - total_w) / 2 + SHIFT_OX[s_shift_idx];
    int y = (OLED1322_HEIGHT - CLK_H) / 2 + SHIFT_OY[s_shift_idx];

    for (int i = 0; i < 5; i++) {
        const uint8_t *g = clk_glyph(buf[i]);
        if (g) {
            for (int r = 0; r < CLK_FONT_H; r++) {
                uint8_t b = g[r];
                for (int c = 0; c < CLK_FONT_W; c++) {
                    if (b & (0x80 >> c)) {
                        oled1322_fill_rect(oled,
                            x + c * CLK_SCALE, y + r * CLK_SCALE,
                            x + c * CLK_SCALE + CLK_SCALE - 1,
                            y + r * CLK_SCALE + CLK_SCALE - 1, CLK_GRAY);
                    }
                }
            }
        }
        x += CLK_W + CLK_GAP;
    }
}

#define BAT_FONT_W 7
#define BAT_FONT_H 9
static const uint8_t PCT_DATA[BAT_FONT_H] = {
    0xC0, 0xC4, 0x08, 0x10, 0x10, 0x20, 0x40, 0x46, 0x06,
};

static void draw_bat_glyph(oled1322_t *oled, int x, int y, char c, uint8_t gray)
{
    const uint8_t *g = (c == '%') ? PCT_DATA : clk_glyph(c);
    if (!g) return;
    for (int r = 0; r < BAT_FONT_H; r++) {
        uint8_t b = g[r];
        for (int cc = 0; cc < BAT_FONT_W; cc++) {
            if (b & (0x80 >> cc)) oled1322_pixel(oled, x + cc, y + r, gray);
        }
    }
}

static void draw_battery(oled1322_t *oled)
{
    const battery_state_t *st = battery_get_state();
    if (!st || !st->valid) return;
    const uint8_t G = 0x0F;
    const int BW = 12, BH = 9;
    int x1 = OLED1322_WIDTH - 6, x0 = x1 - BW + 1, y0 = 3, y1 = y0 + BH - 1;
    char txt[8];
    snprintf(txt, sizeof(txt), "%d%%", st->soc);
    int len = (int)strlen(txt);
    int tx = x0 - 4 - len * (BAT_FONT_W + 1);
    for (int i = 0; i < len; i++) draw_bat_glyph(oled, tx + i * (BAT_FONT_W + 1), y0, txt[i], G);
    oled1322_fill_rect(oled, x0, y0, x1, y0, G);
    oled1322_fill_rect(oled, x0, y1, x1, y1, G);
    oled1322_fill_rect(oled, x0, y0, x0, y1, G);
    oled1322_fill_rect(oled, x1, y0, x1, y1, G);
    oled1322_fill_rect(oled, x1 + 1, y0 + 3, x1 + 2, y1 - 3, G);
    int fill_w = (BW - 2) * st->soc / 100;
    if (fill_w > 0) oled1322_fill_rect(oled, x0 + 1, y0 + 1, x0 + fill_w, y1 - 1, G);
}

/* ── 跑酷物理步进（50fps） ───────────────────────────────────────────────── */

static void spawn_obstacle(void)
{
    for (int i = 0; i < MAX_OBS; i++) {
        if (s_obs[i].active) continue;
        uint32_t r = dino_rand() % 100;
        dino_obs_t *o = &s_obs[i];
        o->active = true;
        o->x = OLED1322_WIDTH + 6;
        if (s_score >= 120 && r >= 72) {
            /* 翼龙：低空(跳) 或 高空(蹲) */
            bool high = (dino_rand() & 1) != 0;
            o->type = high ? 4 : 3;
            o->w = 18; o->h = 12;
            o->y = high ? (GROUND_Y - 26) : (GROUND_Y - 14);
        } else if (r < 40) {
            o->type = 0; o->w = 10; o->h = 15; o->y = GROUND_Y - o->h;
        } else if (r < 72) {
            o->type = 1; o->w = 12; o->h = 20; o->y = GROUND_Y - o->h;
        } else {
            o->type = 2; o->w = 21; o->h = 17; o->y = GROUND_Y - o->h;
        }
        return;
    }
}

static void play_tick_locked(void)
{
    if (s_req_exit) {
        s_walk_x = (int)s_dino_x;
        if (s_walk_x < 0) s_walk_x = 0;
        if (s_walk_x > OLED1322_WIDTH - DINO_IDLE_W) s_walk_x = OLED1322_WIDTH - DINO_IDLE_W;
        s_mode = DINO_MODE_CLOCK;
        s_req_exit = false;
        return;
    }
    if (s_mode == DINO_MODE_OVER) {
        if (s_hit_flash > 0) s_hit_flash--;
        /* [D502] 重开：恐龙已经在起跑线，直接回到待发态，不再走一遍 */
        if (s_req_start) {
            reset_run_locked();
            s_dino_x = DINO_PLAY_X;
            s_ready  = true;
            s_req_start = false;
        }
        return;
    }

    /* [D502] 起跑过渡：从时钟页站位慢慢走回 DINO_PLAY_X（2px/帧 = 100px/s），
       到位后原地站着等，再按一次空格才真正开跑。途中吞掉跳跃输入，地面静止。 */
    if (s_intro) {
        s_req_jump = false;
        s_req_duck = false;
        if ((s_anim_tick++ & 3) == 0) s_frame ^= 1;      /* 走路摆腿 */
        if (s_dino_x > DINO_PLAY_X) {
            s_dino_x -= 2;
            if (s_dino_x <= DINO_PLAY_X) s_dino_x = DINO_PLAY_X;
        }
        if (s_dino_x <= DINO_PLAY_X) { s_intro = false; s_ready = true; }
        return;
    }

    /* [D502] 待发态：站在起跑线原地小跑，等空格；再按空格才起跳开跑 */
    if (s_ready) {
        s_req_duck = false;
        if ((s_anim_tick++ & 7) == 0) s_frame ^= 1;      /* 原地小跑两帧 */
        s_dino_y_q8  = DINO_BASE_Y << 8;
        s_dino_vy_q8 = 0;
        if (s_req_jump) {
            s_req_jump   = false;
            s_ready      = false;
            s_dino_vy_q8 = JUMP_VEL_Q8;                  /* 起跳＝正式开跑 */
            s_spawn_cd   = 36;
        }
        return;
    }

    /* 消费按键请求 */
    if (s_req_jump) { s_jump_buf = 6; s_duck_ticks = 0; s_req_jump = false; }
    if (s_req_duck) {
        if ((s_dino_y_q8 >> 8) < DINO_BASE_Y) s_dino_vy_q8 += FAST_FALL_Q8 * 2;
        s_duck_ticks = 18;
        s_req_duck = false;
    }
    if (s_duck_ticks > 0) s_duck_ticks--;

    /* 跳跃与重力 */
    bool on_ground = ((s_dino_y_q8 >> 8) >= DINO_BASE_Y && s_dino_vy_q8 >= 0);
    if (s_jump_buf > 0) {
        if (on_ground) {
            s_dino_vy_q8 = JUMP_VEL_Q8;
            s_jump_buf = 0;
            s_duck_ticks = 0;
            on_ground = false;
        } else {
            s_jump_buf--;
        }
    }
    s_dino_y_q8 += s_dino_vy_q8;
    s_dino_vy_q8 += GRAVITY_Q8;
    if ((s_dino_y_q8 >> 8) >= DINO_BASE_Y) {
        s_dino_y_q8 = DINO_BASE_Y << 8;
        s_dino_vy_q8 = 0;
    }

    /* 速度随分数渐增：2.2 → 4.6 px/frame */
    uint16_t target_spd = (uint16_t)(560 + (s_score / 25) * 18);
    if (target_spd > 1180) target_spd = 1180;
    s_speed_q8 = target_spd;

    int dx = (s_speed_q8 + (s_anim_tick & 1 ? 128 : 0)) >> 8;
    if (dx < 2) dx = 2;
    s_ground_scroll = (uint16_t)((s_ground_scroll + dx) & 0xFF);
    s_anim_tick++;
    if ((s_anim_tick % 4) == 0) s_frame ^= 1;

    s_score_sub += (uint32_t)dx;
    s_score = s_score_sub / 8;
    if (s_score > s_best) s_best = s_score;   /* 实时只更新显示值，落盘留到结算那一下 */

    /* 障碍物刷新与移动 */
    if (s_spawn_cd > 0) s_spawn_cd--;
    else {
        spawn_obstacle();
        int min_gap = 36 - (int)(s_score / 120);
        if (min_gap < 20) min_gap = 20;
        s_spawn_cd = (uint16_t)(min_gap + (dino_rand() % 26));
    }

    /* 宽松碰撞盒（内缩 4px 防擦边误判） */
    bool ducking = (s_duck_ticks > 0 && (s_dino_y_q8 >> 8) >= DINO_BASE_Y);
    int px0 = (int)s_dino_x + 5;
    int px1 = (int)s_dino_x + (ducking ? 24 : DINO_IDLE_W - 6);
    int py0 = ducking ? (GROUND_Y - DINO_DUCK_H + 3) : ((s_dino_y_q8 >> 8) + 4);
    int py1 = ducking ? (GROUND_Y - 1) : ((s_dino_y_q8 >> 8) + DINO_IDLE_H - 3);

    for (int i = 0; i < MAX_OBS; i++) {
        if (!s_obs[i].active) continue;
        s_obs[i].x = (int16_t)(s_obs[i].x - dx);
        if (s_obs[i].x + s_obs[i].w < -4) { s_obs[i].active = false; continue; }
        int ox0 = s_obs[i].x + 2, ox1 = s_obs[i].x + s_obs[i].w - 2;
        int oy0 = s_obs[i].y + 2, oy1 = s_obs[i].y + s_obs[i].h - 2;
        if (px0 < ox1 && px1 > ox0 && py0 < oy1 && py1 > oy0) {
            s_mode = DINO_MODE_OVER;
            s_hit_flash = 6;
            s_hi_dirty = true;              /* 一局只落盘一次（NVS 不能按帧写） */
            break;
        }
    }
}

void oled_game_tick(ui_page_t page)
{
    if (page == UI_PAGE_WRITE) return;
    DINO_LOCK();
    if (s_mode != DINO_MODE_CLOCK) {
        if (page != UI_PAGE_HOME) {
            s_mode = DINO_MODE_CLOCK;
        } else {
            play_tick_locked();
        }
        DINO_UNLOCK();
        /* [D496] 最高分落盘不能在这里写 NVS！本函数跑在 oled_decor_task 里，
           那个任务的栈分配在 PSRAM，NVS 写 flash 会关 cache →
           assert(esp_task_stack_is_sane_cache_disabled()) → PANIC（与 D303 同一类坑）。
           这里只留脏标记，由主循环（内部 RAM 栈）调 oled_game_take_dirty_hi() 落盘。 */
        return;
    }

    /* 常态漫步 */
    s_walk_x += s_walk_dir * WALK_STEP;
    if (s_walk_x <= 0) { s_walk_x = 0; s_walk_dir = 1; }
    if (s_walk_x >= OLED1322_WIDTH - DINO_IDLE_W) {
        s_walk_x = OLED1322_WIDTH - DINO_IDLE_W; s_walk_dir = -1;
    }
    s_frame ^= 1;
    if (++s_shift_cnt >= SHIFT_EVERY) {
        s_shift_cnt = 0;
        s_shift_idx = (s_shift_idx + 1) % SHIFT_N;
    }
    DINO_UNLOCK();
}

void oled_game_render(oled1322_t *oled)
{
    DINO_LOCK();
    dino_mode_t m = s_mode;
    if (m == DINO_MODE_CLOCK) {
        int wx = s_walk_x, wd = s_walk_dir;
        uint8_t fr = s_frame;
        DINO_UNLOCK();
        draw_clock(oled);
        draw_sprite(oled, fr ? &DINO_WALK_B : &DINO_WALK_A, wx, DINO_TOP, 0x0F, wd < 0, true);
        draw_battery(oled);
        return;
    }

    /* 拷贝渲染快照后迅速放锁 */
    int dx = (int)s_dino_x;
    int dy = (int)(s_dino_y_q8 >> 8);
    bool ducking = (s_duck_ticks > 0 && dy >= DINO_BASE_Y);
    uint8_t fr = s_frame;
    uint16_t gscr = s_ground_scroll;
    uint32_t sc = s_score, hi = s_best;
    uint8_t flash = s_hit_flash;
    dino_obs_t obs[MAX_OBS];
    memcpy(obs, s_obs, sizeof(obs));
    bool intro = s_intro;              /* [D500] 走回起点过渡段：恐龙朝左走 */
    DINO_UNLOCK();

    /* 撞击瞬间 1 帧白闪 + 微抖动（无音频时的强视觉打击反馈） */
    if (flash == 6) {
        oled1322_fb_clear(oled, 0x0F);
        return;
    }
    int shake = (flash > 0) ? ((flash & 1) ? 2 : -2) : 0;

    /* 1. 远景云朵（暗灰 0x02，视差 1/4 速） */
    int cx1 = 256 - (((gscr >> 2) + 40) & 0xFF);
    int cx2 = 256 - (((gscr >> 2) + 170) & 0xFF);
    oled1322_fill_rect(oled, cx1, 10, cx1 + 18, 12, 0x02);
    oled1322_fill_rect(oled, cx1 + 4, 8, cx1 + 14, 10, 0x02);
    oled1322_fill_rect(oled, cx2, 16, cx2 + 14, 18, 0x02);

    /* 2. 地面线 + 滚动碎石纹理 */
    oled1322_fill_rect(oled, 0, GROUND_Y + shake, OLED1322_WIDTH - 1, GROUND_Y + shake, 0x06);
    for (int x = -(gscr % 16); x < OLED1322_WIDTH; x += 16) {
        oled1322_fill_rect(oled, x, GROUND_Y + 2 + shake, x + 3, GROUND_Y + 2 + shake, 0x03);
        oled1322_pixel(oled, x + 9, GROUND_Y + 4 + shake, 0x02);
    }

    /* 3. 障碍物 */
    for (int i = 0; i < MAX_OBS; i++) {
        if (!obs[i].active) continue;
        if (obs[i].type >= 3) draw_ptero(oled, obs[i].x + shake, obs[i].y, fr);
        else draw_cactus(oled, obs[i].x + shake, obs[i].y + shake, obs[i].w, obs[i].h, obs[i].type == 2);
    }

    /* 4. 主角恐龙（[D500] 走回起点的过渡段朝左迈步） */
    if (ducking) {
        draw_dino_duck(oled, dx + shake, GROUND_Y - DINO_DUCK_H + shake, fr, 0x0F);
    } else {
        const dino_sprite_t *sp = (dy < DINO_BASE_Y) ? &DINO_IDLE : (fr ? &DINO_WALK_B : &DINO_WALK_A);
        draw_sprite(oled, sp, dx + shake, dy + shake, 0x0F, intro, false);
    }

    /* 5. 右上角得分 & 最高分 */
    char sbuf[32];
    snprintf(sbuf, sizeof(sbuf), "HI %05lu %05lu", (unsigned long)(hi % 100000u), (unsigned long)(sc % 100000u));
    draw_mini_str(oled, OLED1322_WIDTH - (int)strlen(sbuf) * 6 - 4, 4, sbuf, 0x0A);

    /* 6. Game Over 叠层：[D500] 只一行 GAME OVER，水平+竖直都居中，保留上下横线
       （起跑位固定在 DINO_PLAY_X=26 后，居中框已不会挡住恐龙） */
    if (m == DINO_MODE_OVER) {
        const char *go = "GAME OVER";
        int gx = (OLED1322_WIDTH - ((int)strlen(go) * 6 - 1)) / 2;   /* 水平居中 */
        int gy = 28;                                                 /* 板 23..39，文字竖直居中 */
        oled1322_fill_rect(oled, 82, 23, 174, 39, 0x00);
        oled1322_fill_rect(oled, 82, 22, 174, 22, 0x0C);             /* 上横线 */
        oled1322_fill_rect(oled, 82, 40, 174, 40, 0x0C);             /* 下横线（压在地面障碍顶边之上） */
        draw_mini_str(oled, gx, gy, go, 0x0F);
    }
}
