/**
 * @file oled_fx.c
 * @brief 下屏屏保：256x64 / 4-bit 16 灰阶的生成式动效库（21 个场景）。
 *
 * 来源与改写说明
 *   - 场景原型取自一份 1-bit 的 256x64 动效合集（PC 端 HTML 画布，160 款），
 *     这里按用户点选的 21 款逐个改写成 C，并把「非黑即白」升级成 16 级灰度：
 *     远景压到 G1/G2、中景 G3/G4、主体与高光 G5，渐变处用 4x4 Bayer 有序抖动
 *     过渡，避免大面积硬边。灰度正是这块屏（SSD1322）本来的能力，1-bit 只用
 *     了它的最低档。
 *   - 每帧由 decor 任务 50ms 调一次（20 fps）；全帧 8192 B 走 20MHz SPI，
 *     推帧约 3.3ms，不占打字路。
 *   - 时间基用 esp_timer，场景 t∈[0,1) 无缝循环；切换场景自动从 0 起播。
 */

#include <math.h>
#include <stdbool.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>
#include <stdio.h>

#include "esp_timer.h"
#include "oled_fx.h"
#include "font_clock.h"    /* 7x9 点阵数字，与小号时钟同款 */
#include "font_ascii16.h"  /* 8x16 ASCII，弹幕/磁带两场景的正文 */
#include "battery.h"       /* D379：屏保左上角电量标 */

#define FX_W 256
#define FX_H 64

/* 只用 6 档灰度，层次拉得开；16 档全用反而糊成一片。 */
#define G0 0x0   /* 灭 / 背景 */
#define G1 0x2   /* 极暗：远景、雨丝、拖尾末段 */
#define G2 0x4   /* 暗：结构线、草丛、轨道 */
#define G3 0x7   /* 中：次要结构 */
#define G4 0xA   /* 亮：主要线条 */
#define G5 0xF   /* 最亮：主体、高光 */

#define TWO_PI_F 6.2831853f
#define PI_F     3.1415927f

/* ── 绘制上下文 ─────────────────────────────────────────────────────────── */

static oled1322_t *s_o;      /* 当前帧缓冲 */
static uint32_t    s_rng;    /* xorshift32，场景内确定性随机 */
static int         s_cur;    /* 当前场景号，用于检测切换 */
static int64_t     s_t0;     /* 起播时刻（us） */

static inline void px(int x, int y, uint8_t g)
{
    oled1322_pixel(s_o, x, y, g);
}

/* ── 快速三角函数 ──────────────────────────────────────────────────────────
   sinf 是这套场景里最贵的调用（一次 ~400 周期，041/123 每帧上万次）。
   换成 1024 点 Q15 表 + 线性插值：单次只剩十几次浮点运算 + 两次查表，
   视觉上没有可辨差异。cos 用 sin(a+π/2) 平移。 */
#define SIN_N 1024
static int16_t s_sin[SIN_N + 1];
static bool    s_sin_ready = false;

static void sin_init(void)
{
    if (s_sin_ready) return;
    for (int i = 0; i <= SIN_N; i++)
        s_sin[i] = (int16_t)(sinf((float)i * TWO_PI_F / (float)SIN_N) * 32767.0f);
    s_sin_ready = true;
}

static inline float fx_sin(float a)
{
    float k = a * ((float)SIN_N / TWO_PI_F);
    int   i = (int)k;                  /* 截断：小数 f 与 k 同号 */
    float f = k - (float)i;
    if (f < 0.0f) { f += 1.0f; i -= 1; }
    i &= (SIN_N - 1);
    float v0 = (float)s_sin[i];
    return (v0 + ((float)s_sin[i + 1] - v0) * f) * (1.0f / 32767.0f);
}

static inline float fx_cos(float a) { return fx_sin(a + PI_F * 0.5f); }

/* 快速开方：sqrtf 在 Xtensa 上是软件例程（~200 周期），041/123 每帧要开 8192 次。
   这里用"位技巧估 1/√x + 两轮牛顿"替代，误差 <0.001%，对相位环没有可见影响。 */
static inline float fx_sqrt(float x)
{
    if (x <= 0.0f) return 0.0f;
    union { float f; uint32_t u; } v;
    v.f = x;
    v.u = 0x5F3759DFu - (v.u >> 1);
    float y = v.f;
    y = y * (1.5f - 0.5f * x * y * y);
    y = y * (1.5f - 0.5f * x * y * y);
    return x * y;
}

static void rect(int x, int y, int w, int h, uint8_t g)
{
    if (w <= 0 || h <= 0) return;
    oled1322_fill_rect(s_o, x, y, x + w - 1, y + h - 1, g);
}

static void frame_rect(int x, int y, int w, int h, uint8_t g)
{
    if (w <= 0 || h <= 0) return;
    rect(x, y, w, 1, g);
    rect(x, y + h - 1, w, 1, g);
    rect(x, y, 1, h, g);
    rect(x + w - 1, y, 1, h, g);
}

static void line(int x0, int y0, int x1, int y1, uint8_t g)
{
    int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
    int dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    for (;;) {
        px(x0, y0, g);
        if (x0 == x1 && y0 == y1) break;
        int e2 = err * 2;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

static void disc(int cx, int cy, int r, uint8_t g)
{
    if (r <= 0) { px(cx, cy, g); return; }
    for (int dy = -r; dy <= r; dy++) {
        int hw = (int)(sqrtf((float)(r * r - dy * dy)) + 0.5f);
        rect(cx - hw, cy + dy, hw * 2 + 1, 1, g);
    }
}

static void ring(int cx, int cy, int r, uint8_t g)
{
    if (r <= 0) { px(cx, cy, g); return; }
    int x = r, y = 0, err = 1 - r;
    while (x >= y) {
        px(cx + x, cy + y, g); px(cx + y, cy + x, g);
        px(cx - y, cy + x, g); px(cx - x, cy + y, g);
        px(cx - x, cy - y, g); px(cx - y, cy - x, g);
        px(cx + y, cy - x, g); px(cx + x, cy - y, g);
        y++;
        if (err < 0) err += 2 * y + 1;
        else { x--; err += 2 * (y - x) + 1; }
    }
}

/* 字符画精灵：'#' 点亮，其余跳过。 */
static void sprite(const char *const *rows, int n, int x, int y, uint8_t g)
{
    for (int r = 0; r < n; r++) {
        const char *s = rows[r];
        for (int c = 0; s[c]; c++)
            if (s[c] == '#') px(x + c, y + r, g);
    }
}

static void rng_seed(uint32_t v)
{
    s_rng = v ? v : 0x9E3779B9u;
}

static float rnd(void)
{
    s_rng ^= s_rng << 13;
    s_rng ^= s_rng >> 17;
    s_rng ^= s_rng << 5;
    return (float)(s_rng >> 8) / 16777216.0f;
}

static int iround(float v)
{
    return (int)lroundf(v);
}

/* ── 文字（8x16 ASCII，弹幕屏 / 磁带机用） ───────────────────────────────── */

static void text8(const char *s, int x, int y, uint8_t g)
{
    for (; *s; s++, x += ASC16_W) {
        unsigned char c = (unsigned char)*s;
        if (c < ASC16_FIRST || c > ASC16_LAST) continue;
        const uint8_t *gl = ascii16_glyph[c - ASC16_FIRST];
        for (int r = 0; r < ASC16_H; r++) {
            uint8_t b = gl[r];
            for (int cc = 0; cc < ASC16_W; cc++)
                if (b & (0x80 >> cc)) px(x + cc, y + r, g);
        }
    }
}

static int text8_w(const char *s)
{
    return (int)strlen(s) * ASC16_W;
}

/* ── 3x5 迷你字库（矩阵代码雨用；8x16 太粗，塞不进 6px 列） ───────────────── */

static const uint8_t MINI[][5] = {
    { 7, 5, 5, 5, 7 }, /* 0 */
    { 2, 6, 2, 2, 7 }, /* 1 */
    { 7, 1, 7, 4, 7 }, /* 2 */
    { 7, 1, 7, 1, 7 }, /* 3 */
    { 5, 5, 7, 1, 1 }, /* 4 */
    { 7, 4, 7, 1, 7 }, /* 5 */
    { 7, 4, 7, 5, 7 }, /* 6 */
    { 7, 1, 1, 2, 2 }, /* 7 */
    { 7, 5, 7, 5, 7 }, /* 8 */
    { 7, 5, 7, 1, 7 }, /* 9 */
    { 2, 5, 7, 5, 5 }, /* A */
    { 6, 5, 6, 5, 6 }, /* B */
    { 3, 4, 4, 4, 3 }, /* C */
    { 6, 5, 5, 5, 6 }, /* D */
    { 7, 4, 6, 4, 7 }, /* E */
    { 7, 4, 6, 4, 4 }, /* F */
    { 0, 2, 7, 2, 0 }, /* + */
    { 5, 2, 7, 2, 5 }, /* * */
    { 5, 7, 5, 7, 5 }, /* # */
    { 1, 1, 2, 4, 4 }, /* / */
    { 7, 5, 7, 4, 3 }, /* @ */
    { 7, 1, 2, 4, 7 }, /* Z */
};
static const char MINI_CH[] = "0123456789ABCDEF+*#/@Z";
#define MINI_N ((int)(sizeof(MINI_CH) - 1))

static void mini(char c, int x, int y, uint8_t g)
{
    const char *p = strchr(MINI_CH, c);
    if (!p) return;
    int i = (int)(p - MINI_CH);
    for (int r = 0; r < 5; r++) {
        uint8_t b = MINI[i][r];
        for (int cc = 0; cc < 3; cc++)
            if (b & (4 >> cc)) px(x + cc, y + r, g);
    }
}

/* ── 右上角小号时钟（2x，黑底衬垫，避开场景主体） ───────────────────────── */

static void clock_badge(void)
{
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    char buf[6];
    snprintf(buf, sizeof(buf), "%02d:%02d", tm.tm_hour, tm.tm_min);

    const int S = 2, GW = CLK_FONT_W * S, GH = CLK_FONT_H * S, GAP = 2;
    int total = 5 * GW + 4 * GAP;
    /* D381：右端让出 18px 给竖向电量标（原来是 5px）。时间整体左移 13px 后，
       电池贴在右边缘，右上角变成「时间 + 电池」一组，不再占左半屏。 */
    int x0 = FX_W - total - 18, y0 = 3;

    rect(x0 - 3, y0 - 2, total + 6, GH + 4, G0);   /* 衬黑，压住背景噪点 */

    int x = x0;
    for (int i = 0; i < 5; i++) {
        const uint8_t *gl = clk_glyph(buf[i]);
        if (gl) {
            for (int r = 0; r < CLK_FONT_H; r++) {
                uint8_t b = gl[r];
                for (int c = 0; c < CLK_FONT_W; c++)
                    if (b & (0x80 >> c))
                        rect(x + c * S, y0 + r * S, S, S, G5);
            }
        }
        x += GW + GAP;
    }
}

/* ── 右上角竖排电量标（D381）：只画 4 格，不写百分比 ─────────────────────
   D379 那版是横躺的 18x11 摆在左上角，右侧留着正极凸起，肉眼像"这个位置
   还残留了一截百分比"。这版改成竖电池，贴屏幕右边缘、和时间并排：
   总高 18px 与时间字形同高（y=3..20），正极朝上 2px，框 16px 高，
   内区 12px 切 4 格（2px 格 + 1px 缝），按 SOC 从底往上点亮。
   时间相应左移 13px，右上角成为「时间 + 电池」一组。 */
static void batt_badge(void)
{
    if (!s_o) return;
    const battery_state_t *st = battery_get_state();
    if (!st || !st->valid) return;   /* ADC 还没采到就不画，避免画错电量 */

    /* D393：满电显示不满的根因是格子只从底部往上排 11px，框内 14px 顶部永远空 4px。
       框高改 17、格高 3、步进 4，四格刚好填满内区 15px（5..19），满电时顶到上沿。 */
    const int BW = 9, BH = 17;
    const int x0 = FX_W - BW - 3, y0 = 4;     /* 框 4..20，右侧余 3px */
    const int y1 = y0 + BH - 1;

    rect(x0 - 2, y0 - 4, BW + 4, BH + 6, G0);  /* 衬黑：盖住正极上方与左右噪点 */
    frame_rect(x0, y0, BW, BH, G4);            /* 框体 */
    rect(x0 + 3, y0 - 2, 3, 2, G4);            /* 正极朝上 */

    int n = (st->soc + 24) / 25;               /* 1..4 档，<=0 兜底 1 格 */
    if (n < 1) n = 1;
    if (n > 4) n = 4;
    for (int i = 0; i < n; i++)                /* 从底往上点亮，格高 3 缝 1 */
        rect(x0 + 2, y1 - 3 - i * 4, BW - 4, 3, G5);

    /* D382：充电闪电整条删掉。CHRG 脚本来就没接，charging 是 USJ 端口态推出来的，
       屏保上只有插着 USB 时才冒出一个 6x7 的小闪电——在竖电池只有 9px 宽的画面上
       它既塞不进框内，挂在旁边又像素残缺，看着像一个"残余图形"。
       屏保只要电量格，充电与否留给屏上其它地方表达。 */
}

/* ══════════════════════════════ 场景 ══════════════════════════════════════ */

/* 021 赛博雨夜天际线：楼群灰阶分层 + 窗光 + 斜雨 */
static void sc021(float t)
{
    rng_seed(0x2111u);
    int bx = 0;
    while (bx < FX_W) {
        int bw = 12 + (int)(rnd() * 18);
        int bh = 16 + (int)(rnd() * 34);
        int by = 60 - bh;
        rect(bx + 1, by + 1, bw - 2, bh - 1, G1);      /* 楼体 */
        frame_rect(bx, by, bw, bh, G2);                /* 轮廓 */
        for (int wy = by + 3; wy < 57; wy += 4)
            for (int wx = bx + 3; wx < bx + bw - 3; wx += 4)
                if (rnd() > 0.45f) rect(wx, wy, 2, 2, G5);
        bx += bw - 1;
    }
    rect(0, 60, FX_W, 1, G3);                          /* 地面积水线 */

    for (int i = 0; i < 40; i++) {
        float sx = rnd() * 256.0f, sy = rnd() * 60.0f;
        int spd = 1 + (int)(rnd() * 2);
        int len = 3 + (int)(rnd() * 4);
        float prog = fmodf(t * spd + rnd(), 1.0f);
        float cy = fmodf(sy + prog * 60.0f, 60.0f);
        float cx = fmodf(sx - prog * 24.0f + 256.0f, 256.0f);
        for (int l = 0; l < len; l++) {
            int py = (int)(cy - l);
            if (py >= 0 && py < 60)
                px(((int)(cx + l * 0.4f) + 256) % 256, py, l == 0 ? G3 : G1);
        }
    }
}

/* 026 萤火虫夏夜草丛：草叶灰阶 + 光点呼吸 */
static void sc026(float t)
{
    rng_seed(0x2626u);
    for (int x = 0; x < FX_W; x += 3) {
        int h = 8 + (int)(rnd() * 14);
        int bend = iround(sinf(t * TWO_PI_F + x * 0.05f) * 3);
        line(x, 63, x + bend, 63 - h, G2);
        px(x + bend, 63 - h, G3);
    }
    for (int i = 0; i < 26; i++) {
        float cx = 16 + rnd() * 224, cy = 10 + rnd() * 42;
        float rx = 6 + rnd() * 18, ry = 4 + rnd() * 10;
        float fx = cx + cosf(t * TWO_PI_F + i) * rx;
        float fy = cy + sinf(t * 2 * TWO_PI_F + i) * ry;
        float tw = sinf(t * 2 * TWO_PI_F + i * 1.7f);
        if (tw <= -0.2f) continue;
        uint8_t g = tw > 0.75f ? G5 : (tw > 0.3f ? G4 : G2);
        int ix = iround(fx), iy = iround(fy);
        px(ix, iy, g);
        if (g == G5) {   /* 亮点带一圈暗晕，像真的在发光 */
            px(ix + 1, iy, G2); px(ix - 1, iy, G2);
            px(ix, iy + 1, G2); px(ix, iy - 1, G2);
        }
    }
}

/* 035 极光夜空幕布：竖帘灰度自上而下衰减 */
static void sc035(float t)
{
    for (int x = 0; x < FX_W; x += 2) {
        int top = iround(14 + sinf(x * 0.04f + t * TWO_PI_F) * 8);
        int h = iround(22 + cosf(x * 0.07f - t * 2 * TWO_PI_F) * 10);
        for (int y = top; y < top + h; y++) {
            if (y < 0 || y >= FX_H) continue;
            float d = (float)(y - top) / (float)h;
            uint8_t g = d < 0.22f ? G5 : (d < 0.45f ? G4 : (d < 0.7f ? G3 : G1));
            if (((x >> 1) + (y >> 2)) & 1) px(x, y, g);   /* 2x4 网点，帘幕感 */
        }
    }
    /* 顶部几颗星，压住黑场 */
    rng_seed(0x3535u);
    for (int i = 0; i < 18; i++) {
        int sx = (int)(rnd() * 256), sy = (int)(rnd() * 10);
        px(sx, sy, rnd() > 0.5f ? G3 : G2);
    }
}

/* 041 拜耳时空隧道：4x4 有序抖动把连续光波量化成 4 档
   （D208：改用 fx_sin 查表，浮点开销再降一个量级） */
static void sc041(float t)
{
    static const uint8_t bayer[4][4] = {
        { 0, 8, 2, 10 }, { 12, 4, 14, 6 }, { 3, 11, 1, 9 }, { 15, 7, 13, 5 }
    };
    float cx = 128.0f + fx_cos(t * TWO_PI_F) * 24.0f;
    float cy = 32.0f + fx_sin(t * TWO_PI_F) * 8.0f;
    const float freq = 0.20f;
    const float ph0 = -t * 2 * TWO_PI_F;

    for (int y = 0; y < FX_H; y++) {
        float dy = (float)y - cy;
        float dy2 = dy * dy * 2.56f;      /* 行内不变，挪出内层 */
        for (int x = 0; x < FX_W; x += 2) {
            float dx = (float)x - cx;
            float r = fx_sqrt(dx * dx + dy2);
            float val = fx_sin(r * freq + ph0 + dx * dy * 0.0016f);
            float q = (val + 1.0f) * 2.0f + (float)bayer[y & 3][x & 3] / 16.0f;
            int lv = (int)q;
            if (lv < 0) lv = 0;
            if (lv > 3) lv = 3;
            uint8_t g = lv == 0 ? G0 : (lv == 1 ? G2 : (lv == 2 ? G4 : G5));
            px(x, y, g);
            px(x + 1, y, g);
        }
    }
}

/* 042 螺旋 DNA 双链：骨架暗、节点亮、碱基横撑中灰 */
static void sc042(float t)
{
    const int cycles = 3;
    for (int x = 0; x < FX_W; x++) {
        float ph = ((float)x / 256.0f) * TWO_PI_F * cycles - t * 2 * TWO_PI_F;
        px(x, iround(32 + sinf(ph) * 21), G4);
        px(x, iround(32 + sinf(ph + PI_F) * 21), G4);
    }
    for (int x = 8; x < 248; x += 8) {
        float ph = ((float)x / 256.0f) * TWO_PI_F * cycles - t * 2 * TWO_PI_F;
        int y1 = iround(32 + sinf(ph) * 21);
        int y2 = iround(32 + sinf(ph + PI_F) * 21);
        float d = cosf(ph);
        if (fabsf(d) > 0.25f) {
            int lo = y1 < y2 ? y1 : y2, hi = y1 < y2 ? y2 : y1;
            for (int y = lo; y <= hi; y += 2) px(x, y, G2);
        }
        disc(x, y1, d > 0 ? 2 : 1, G5);
        disc(x, y2, d < 0 ? 2 : 1, G5);
    }
}

/* 043 3D 线框立方体：按 z 深度调灰，近亮远暗 */
static void sc043(float t)
{
    static const float V[8][3] = {
        { -1, -1, -1 }, { 1, -1, -1 }, { 1, 1, -1 }, { -1, 1, -1 },
        { -1, -1, 1 }, { 1, -1, 1 }, { 1, 1, 1 }, { -1, 1, 1 }
    };
    static const uint8_t E[12][2] = {
        { 0, 1 }, { 1, 2 }, { 2, 3 }, { 3, 0 }, { 4, 5 }, { 5, 6 },
        { 6, 7 }, { 7, 4 }, { 0, 4 }, { 1, 5 }, { 2, 6 }, { 3, 7 }
    };
    const int cnt = 3;
    float sp = (float)FX_W / cnt;

    for (int c = 0; c < cnt; c++) {
        float cx = sp * (c + 0.5f), cy = 32 + sinf(t * TWO_PI_F + c) * 4;
        float ax = t * TWO_PI_F + c * 0.7f, ay = t * 2 * TWO_PI_F + c * 1.1f;
        int P[8][2];
        float Z[8];
        for (int i = 0; i < 8; i++) {
            float vx = V[i][0], vy = V[i][1], vz = V[i][2];
            float y1 = vy * cosf(ax) - vz * sinf(ax);
            float z1 = vy * sinf(ax) + vz * cosf(ax);
            float x2 = vx * cosf(ay) + z1 * sinf(ay);
            float z2 = -vx * sinf(ay) + z1 * cosf(ay);
            float fov = 3.5f / (3.5f + z2);
            P[i][0] = iround(cx + x2 * 14 * fov);
            P[i][1] = iround(cy + y1 * 14 * fov);
            Z[i] = z2;
        }
        for (int e = 0; e < 12; e++) {
            float z = (Z[E[e][0]] + Z[E[e][1]]) * 0.5f;
            uint8_t g = z < -0.5f ? G5 : (z < 0.6f ? G3 : G1);
            line(P[E[e][0]][0], P[E[e][0]][1], P[E[e][1]][0], P[E[e][1]][1], g);
        }
    }
}

/* 045 无限阶梯传送带：踏面亮、踢面暗，球带高光 */
static void sc045(float t)
{
    const int sw = 24, sh = 12;
    float shift = t * sw;
    for (int i = -2; i < 14; i++) {
        int x0 = iround(i * sw - shift);
        int y0 = iround(8 + (i - t) * (sh * 0.45f));
        rect(x0, y0, sw, 2, G4);
        rect(x0 + sw - 2, y0, 2, sh, G2);
    }
    int by = iround(28 - fabsf(sinf(t * PI_F * 4)) * 14);
    disc(118, by, 4, G5);
    px(117, by - 1, G0);
    px(116, by - 1, G0);
}

/* 048 牛顿摆球碰撞：细线暗、球体亮、高光灭 */
static void sc048(float t)
{
    rect(78, 6, 100, 2, G3);
    float ang = sinf(t * TWO_PI_F) * 0.8f;
    for (int i = 0; i < 5; i++) {
        float ax = 98 + i * 15, a = 0;
        if (i == 0 && ang < 0) a = ang;
        if (i == 4 && ang > 0) a = ang;
        int bx = iround(ax + sinf(a) * 34);
        int by = iround(8 + cosf(a) * 34);
        line(iround(ax), 8, bx, by, G2);
        disc(bx, by, 6, G5);
        px(bx - 2, by - 2, G0);
        px(bx - 3, by - 2, G0);
    }
}

/* 051 波浪点阵矩阵：点大小与灰度同向 */
static void sc051(float t)
{
    for (int y = 4; y < FX_H; y += 8) {
        for (int x = 4; x < FX_W; x += 8) {
            float v = sinf(x * 0.05f + y * 0.1f - t * 2 * TWO_PI_F);
            int sz = v > 0.4f ? 4 : (v > -0.2f ? 2 : 1);
            uint8_t g = v > 0.4f ? G5 : (v > -0.2f ? G3 : G1);
            rect(x - sz / 2, y - sz / 2, sz, sz, g);
        }
    }
}

/* 060 无限缩放走廊：越近越亮，远处压暗 */
static void sc060(float t)
{
    line(0, 0, 255, 63, G1);
    line(255, 0, 0, 63, G1);
    for (int i = 0; i < 6; i++) {
        float p = fmodf(t + i / 6.0f, 1.0f);
        p = powf(p, 1.8f);
        int w = iround(p * 256); if (w < 4) w = 4;
        int h = iround(p * 64);  if (h < 2) h = 2;
        uint8_t g = p < 0.25f ? G2 : (p < 0.6f ? G4 : G5);
        frame_rect(128 - w / 2, 32 - h / 2, w, h, g);
    }
}

/* 062 复古弹幕屏：上下跑马灯 + 中间大字横幅 */
static void sc062(float t)
{
    const char *msg = "RETROFOLIO // 256X64 // 4BIT GRAY LOOP   ";
    const char *sub = "RES 256X64 // GRAY4 // 20FPS // ";

    int shift = (int)(t * 16.0f);
    for (int x = 0; x < FX_W; x++) {
        if ((x + shift) % 8 < 4) px(x, 2, G3);
        if ((x - shift + 256) % 8 < 4) px(x, 61, G3);
    }

    int tw = text8_w(msg), off = (int)(t * (float)tw);
    for (int rep = -1; rep * tw - off < FX_W; rep++) {
        int dx = rep * tw - off;
        if (dx < FX_W && dx + tw > 0) text8(msg, dx, 12, G5);
    }

    int sw = text8_w(sub), soff = (int)(t * (float)sw);
    rect(0, 44, FX_W, 16, G4);
    for (int rep = -1; rep * sw + soff - sw < FX_W; rep++) {
        int dx = rep * sw + soff - sw;
        if (dx < FX_W && dx + sw > 0) text8(sub, dx, 44, G0);
    }
}

/* ── 065 精细复古磁带机 ────────────────────────────────────────────────────
   D559：换成设计稿方案 01（Detailed Tape Deck）的 1:1 移植。
   原稿是 256x64 / 4 级灰 / 120 帧 @30fps（4 秒一轮）。这里保持原稿的帧号驱动
   （label 流动 = frame%16、磁带纹 = frame%8、轮转角 = 2·phase、左右厚度互换 =
   sin(phase)·2.6），只把 0..3 级灰映射到本工程的 6 档（G0/G2/G4/G5）。
   本场景**不进屏保列表**，只由 oled_fx_draw_cassette() 给设置页下屏播。 */

static const uint8_t k_lv4[4] = { G0, G2, G4, G5 };

/* 原稿 drawDitherPx：连续灰按 4x4 Bayer 阈值量化到 4 级（1.15/0.65 这种半档值靠它） */
static void dither_px(int x, int y, float val)
{
    if (x < 0 || x >= FX_W || y < 0 || y >= FX_H) return;
    static const uint8_t bayer[4][4] = {
        { 0, 8, 2, 10 }, { 12, 4, 14, 6 }, { 3, 11, 1, 9 }, { 15, 7, 13, 5 }
    };
    if (val < 0.0f) val = 0.0f;
    if (val > 3.0f) val = 3.0f;
    int   base = (int)val;
    float frac = val - (float)base;
    float th   = ((float)bayer[y & 3][x & 3] + 0.5f) * (1.0f / 16.0f);
    int   lv   = base + (frac > th ? 1 : 0);
    if (lv > 3) lv = 3;
    px(x, y, k_lv4[lv]);
}

/* 单个卷轴：外圈缠绕厚度（同心暗纹 + 抖动）+ 镂空轮心 + 6 颗金属卡爪 */
static void tape_reel(int cx, int cy, int hub_r, int tape_r, float angle)
{
    for (int dy = -tape_r; dy <= tape_r; dy++) {
        for (int dx = -tape_r; dx <= tape_r; dx++) {
            float d = fx_sqrt((float)(dx * dx + dy * dy));
            if (d > (float)hub_r && d <= (float)tape_r)
                dither_px(cx + dx, cy + dy,
                          fx_sin(d * 2.2f) > 0.2f ? 1.15f : 0.65f);
        }
    }
    ring(cx, cy, tape_r, k_lv4[2]);

    disc(cx, cy, hub_r, G0);                 /* 轮心镂空，透出背景 */
    ring(cx, cy, hub_r, k_lv4[3]);
    ring(cx, cy, hub_r - 2, k_lv4[1]);

    for (int i = 0; i < 6; i++) {
        float a  = angle + (float)i * (PI_F / 3.0f);
        float ca = fx_cos(a), sa = fx_sin(a);
        line(iround((float)cx + ca * 3.0f), iround((float)cy + sa * 3.0f),
             iround((float)cx + ca * (float)(hub_r - 1)),
             iround((float)cy + sa * (float)(hub_r - 1)),
             (i % 2 == 0) ? k_lv4[3] : k_lv4[2]);
    }
    disc(cx, cy, 2, G0);
    px(cx, cy, k_lv4[3]);
}

static void sc065(float t)
{
    const int   frame = (int)(t * 120.0f);    /* 与 4s 周期配套 = 30fps 节奏 */
    const float phase = t * TWO_PI_F;

    /* 全屏宽体机壳 x 6..249, y 3..60（原稿起点 cx0=6/cy0=3） */
    const int bx = 6, by = 3, bw = 244, bh = 58;

    /* 框内四周的 Bayer 阴影：只铺边缘一圈，中间观察窗会盖掉 */
    for (int y = by + 2; y < by + bh - 2; y++)
        for (int x = bx + 2; x < bx + bw - 2; x++)
            if (((x + y) & 3) == 0 && (x < 24 || x > 231 || y < 12 || y > 51))
                px(x, y, G1);

    frame_rect(bx, by, bw, bh, k_lv4[2]);
    px(bx, by, G0); px(bx + bw - 1, by, G0);                    /* 四角切角 */
    px(bx, by + bh - 1, G0); px(bx + bw - 1, by + bh - 1, G0);

    static const int8_t s_screw[4][2] = { {14,10}, {241,10}, {14,53}, {241,53} };
    for (int i = 0; i < 4; i++) {                                /* 四角螺丝 */
        ring(s_screw[i][0], s_screw[i][1], 2, k_lv4[1]);
        px(s_screw[i][0], s_screw[i][1], k_lv4[3]);
    }

    /* 顶部标签纸条（左暗底 + 亮边）+ 随帧流动的条纹 */
    rect(26, 7, 204, 5, k_lv4[1]);
    line(26, 7, 229, 7, k_lv4[2]);
    for (int x = 30 + (frame & 15); x < 226; x += 16) line(x, 9, x + 6, 9, k_lv4[3]);

    /* 中央全宽观察窗 */
    rect(26, 15, 204, 32, G0);
    frame_rect(26, 15, 204, 32, k_lv4[2]);
    frame_rect(28, 17, 200, 28, k_lv4[1]);

    /* 两个卷轴：一圈内厚度平滑互换（左厚→右厚），轮转角是相位两倍 */
    const float wave = fx_sin(phase) * 2.6f;
    tape_reel(70,  31, 9, iround(16.0f + wave), phase * 2.0f);
    tape_reel(186, 31, 9, iround(16.0f - wave), phase * 2.0f);

    /* 中央刻度窗：上下齿列 + 流动磁带纹 */
    frame_rect(102, 22, 52, 18, k_lv4[1]);
    for (int x = 107; x <= 149; x += 6) line(x, 23, x, 25, k_lv4[2]);
    for (int x = 107; x <= 149; x += 6) line(x, 37, x, 39, k_lv4[1]);
    for (int x = 104 + (frame & 7); x < 152; x += 8) line(x, 31, x + 3, 31, k_lv4[2]);

    /* 底部梯形磁头/压带轮、定位孔 */
    line(54, 53, 202, 53, k_lv4[2]);
    line(64, 49, 192, 49, k_lv4[1]);
    disc(66, 53, 2, k_lv4[3]);
    disc(190, 53, 2, k_lv4[3]);
    ring(94, 54, 2, k_lv4[1]);
    ring(162, 54, 2, k_lv4[1]);

    /* 中央读取头 + 呼吸指示灯 */
    rect(121, 50, 14, 6, k_lv4[1]);
    frame_rect(121, 50, 14, 6, k_lv4[2]);
    const bool lit = fx_sin(phase * 4.0f) > 0.0f;
    px(126, 52, lit ? k_lv4[3] : k_lv4[1]);
    px(129, 52, lit ? k_lv4[2] : k_lv4[1]);
}

/* 081 太空侵略者方阵 */
static const char *const ALIEN1[] = {
    "..#.....#..", "...#...#...", "..#######..", ".##.###.##.",
    "###########", "#.#######.#", "#.#.....#.#", "...##.##..."
};
static const char *const ALIEN2[] = {
    "..#.....#..", "#..#...#..#", "#..#####..#", "###.###.###",
    "###########", ".#########.", "..#.....#..", ".#.......#."
};
static const char *const SHIP[] = {
    ".....#.....", "....###....", "....###....", ".#########.", "###########"
};

static void sc081(float t)
{
    const char *const *pose = ((int)(t * 8) % 2 == 0) ? ALIEN1 : ALIEN2;
    int sx = iround(sinf(t * TWO_PI_F) * 26);
    for (int r = 0; r < 2; r++)
        for (int c = 0; c < 9; c++)
            sprite(pose, 8, 34 + c * 21 + sx, 6 + r * 13, G5);

    int ship_x = 122 - sx;
    sprite(SHIP, 5, ship_x, 56, G4);
    float prog = fmodf(t * 2.0f, 1.0f);
    rect(ship_x + 5, 54 - (int)(prog * 48), 1, 4, G5);
}

/* 094 矩阵代码雨：头部反白、拖尾按距离降灰。
   D380：改成亚行插值 + 提速 2.4 倍。原来头行是 (int)(...) 直接截成整行，
   一帧只走 0.03 行，要三十多帧才挪 1 行（7px）——看着就是"停半秒、跳一行"。
   现在头行按浮点算、再乘 row_h 取像素，每帧位移连续；速度系数 2.4 让雨落得快些。
   D388：t 在一个周期末尾（0.999→0）会整体复位，原来相位是 t*spd*2.4 圈（非整数），
   收尾位置和开头对不上，看着就是"落一半突然跳回顶上"。现在相位强制取整数圈
   （cyc = spd*2）、字符滚动也取 MINI_N 的整数倍，t 归零时相位、字序都严丝合缝接上，
   循环无接缝。 */
static void sc094(float t)
{
    rng_seed(0x9494u);
    const int pitch = 8, row_h = 7;
    const int chsel = (int)(t * (float)(MINI_N * 2));  /* 整数倍周期，t=1 时字序回 0 */

    for (int c = 0; c < 32; c++) {
        if (rnd() > 0.85f) continue;
        int spd = 1 + (int)(rnd() * 2);
        float off = rnd();
        int len = 5 + (int)(rnd() * 6);
        float rows = (float)(10 + len);
        int cyc = spd * 2;                             /* 整数圈，保证首尾同相 */
        float hf = fmodf(t * (float)cyc + off, 1.0f) * rows;

        for (int k = 0; k < len; k++) {
            int py = (int)((hf - (float)k) * (float)row_h);
            if (py < -5 || py >= FX_H) continue;
            int ci = ((c * 7 + k + chsel) % MINI_N + MINI_N) % MINI_N;
            char ch = MINI_CH[ci];
            if (k == 0) {
                rect(c * pitch, py, 6, row_h, G4);
                mini(ch, c * pitch + 1, py + 1, G0);
            } else {
                mini(ch, c * pitch + 1, py + 1, k < 3 ? G5 : (k < 5 ? G3 : G1));
            }
        }
    }
}

/* 096 金币旋转收集：翻转时的宽窄变化 + 中缝高光 */
static void sc096(float t)
{
    for (int i = 0; i < 6; i++) {
        int cx = 28 + i * 40;
        int cy = 32 + iround(sinf(t * 2 * TWO_PI_F + i) * 6);
        int w = iround(fabsf(cosf(t * 2 * TWO_PI_F + i * 0.5f)) * 7);
        if (w < 1) w = 1;
        rect(cx - w, cy - 9, w * 2, 18, G5);
        if (w > 3) {
            rect(cx - 1, cy - 5, 2, 10, G0);
            px(cx - w, cy - 9, G3);
        }
    }
}

/* 098 生命值红心律动：一颗心跳起，其余中亮 */
static const char *const HEART[] = {
    ".##.##.", "#######", "#######", ".#####.", "..###..", "...#..."
};

static void sc098(float t)
{
    int beat = (int)(t * 8) % 8;
    for (int h = 0; h < 8; h++) {
        int dy = (h == beat) ? -3 : 0;
        uint8_t g = (h == beat) ? G5 : G4;
        sprite(HEART, 6, 22 + h * 28, 28 + dy, g);
        if (h == beat) {   /* 心跳时描一圈暗边，看起来更大 */
            for (int r = 0; r < 6; r++) {
                px(22 + h * 28 - 1, 28 + dy + r, G2);
                px(22 + h * 28 + 7, 28 + dy + r, G2);
            }
        }
    }
}

/* 123 迷幻螺旋黑洞：按半径分档灰度，中心最亮
   （D208：fx_sin 查表；分档改比 r²，只有需要相位时才开方） */
static void sc123(float t)
{
    const float ph0 = -t * 2 * TWO_PI_F;
    for (int y = 0; y < FX_H; y++) {
        float dy = ((float)y - 32.0f) * 2.2f;
        float dy2 = dy * dy;
        for (int x = 0; x < FX_W; x += 2) {
            float dx = (float)x - 128.0f;
            float r2 = dx * dx + dy2;
            uint8_t g = G0;
            /* 先按 r² 判环带，只有可能亮的像素才算相位，省掉一半开方 */
            if (r2 < 32400.0f) {
                float r = fx_sqrt(r2);
                float v = fx_sin(r * 0.25f + dx * dy * 0.0012f + ph0);
                if (v > 0) {
                    if (r < 30) g = G5;
                    else if (r < 70) g = G4;
                    else if (r < 120) g = G3;
                    else if (r < 180) g = G2;
                    else g = G1;
                }
            }
            px(x, y, g);
            px(x + 1, y, g);
        }
    }
}

/* 124 心形脉冲光环：心随呼吸放大 + 外扩圆环 */
static void sc124(float t)
{
    int sc = 2 + iround(fabsf(sinf(t * 2 * TWO_PI_F)) * 2);
    for (int r = 0; r < 6; r++) {
        for (int c = 0; c < 7; c++) {
            if (HEART[r][c] != '#') continue;
            int h = iround(sc * 1.5f);
            rect(iround(128 - (3.5f - c) * sc * 2), iround(32 - (3 - r) * sc * 1.5f),
                 sc * 2, h, G5);
        }
    }
    float rr = fmodf(t * 2.0f, 1.0f);
    ring(128, 32, 8 + (int)(rr * 44), rr < 0.5f ? G3 : G1);
}

/* 126 星空超空间跃迁：星线越靠外越亮 */
static void sc126(float t)
{
    rng_seed(0x126126u);
    for (int i = 0; i < 45; i++) {
        float a = rnd() * TWO_PI_F;
        float pr = fmodf(t * (1 + (i % 2)) + rnd(), 1.0f);
        float r1 = pr * 130.0f;
        float r2 = r1 + pr * 18.0f;
        if (r2 > 135.0f) r2 = 135.0f;
        uint8_t g = pr < 0.3f ? G2 : (pr < 0.7f ? G4 : G5);
        line(iround(128 + cosf(a) * r1), iround(32 + sinf(a) * r1 * 0.45f),
             iround(128 + cosf(a) * r2), iround(32 + sinf(a) * r2 * 0.45f), g);
    }
}

/* 129 激光网格地平线：落日 + Synthwave 透视网格 */
static void sc129(float t)
{
    disc(128, 28, 18, G5);
    for (int y = 14; y < 34; y += 4) rect(108, y, 40, 1, G0);   /* 落日横纹 */
    rect(0, 34, FX_W, FX_H - 34, G0);                           /* 地面压黑 */
    rect(0, 34, FX_W, 1, G5);

    for (int i = -8; i <= 8; i++)
        line(128 + i * 10, 34, 128 + i * 36, 63, G4);

    for (int h = 0; h < 5; h++) {
        float p = fmodf(t + h / 5.0f, 1.0f);
        p = powf(p, 1.6f);
        rect(0, 34 + iround(p * 29), FX_W, 1, G3);
    }
}

/* 140 像素万有引力轨道：恒星 + 三颗不同周期卫星 */
static void sc140(float t)
{
    disc(128, 32, 7, G5);
    ring(128, 32, 10, G2);
    ring(128, 32, 12, G1);

    for (int orb = 1; orb <= 3; orb++) {
        float rx = orb * 34.0f, ry = orb * 8.0f;
        for (int k = 0; k < 64; k += 2) {                   /* 虚线轨道 */
            float aa = (float)k / 64.0f * TWO_PI_F;
            px(iround(128 + cosf(aa) * rx), iround(32 + sinf(aa) * ry), G1);
        }
        float a = t * TWO_PI_F * (4 - orb);
        int bx = iround(128 + cosf(a) * rx), by = iround(32 + sinf(a) * ry);
        disc(bx, by, 3, G4);
        px(bx, by, G5);
    }
}

/* ══════════════════════════ 场景表 ══════════════════════════════════════ */

typedef void (*fx_fn)(float t);

typedef struct {
    const char *name;
    fx_fn       fn;
    uint16_t    period_ms;   /* 一个完整循环的时长 */
} fx_scene_t;

static const fx_scene_t SCENES[] = {
    { "赛博雨夜天际线", sc021, 8000 },
    { "萤火虫夏夜草丛", sc026, 6000 },
    { "极光夜空幕布",   sc035, 8000 },
    { "螺旋 DNA 双链",  sc042, 6000 },
    { "3D 线框立方体",  sc043, 6000 },
    { "牛顿摆球碰撞",   sc048, 4000 },
    { "波浪点阵矩阵",   sc051, 6000 },
    { "无限缩放走廊",   sc060, 6000 },
    { "矩阵代码雨",     sc094, 10000 },
    { "迷幻螺旋黑洞",   sc123, 6000 },
    { "星空超空间跃迁", sc126, 6000 },
    { "激光网格地平线", sc129, 8000 },
    { "像素万有引力",   sc140, 6000 },
};

/* D230：从列表里摘掉的 7 个场景（拜耳隧道/阶梯传送带/弹幕屏/太空侵略者/
   金币/红心/心形脉冲），函数体留着备查，这里给一个"被引用"的占位，避免 unused 警告。
   磁带机 sc065 也不进列表（D559：由 oled_fx_draw_cassette() 专供设置页下屏），
   它被那个函数直接引用，无需占位。 */
static void (*const s_retired_fx[])(float) __attribute__((unused)) = {
    sc041, sc045, sc062, sc081, sc096, sc098, sc124,
};

#define SCENE_N ((int)(sizeof(SCENES) / sizeof(SCENES[0])))

int oled_fx_scene_n(void)
{
    return SCENE_N;
}

const char *oled_fx_name(int idx)
{
    if (idx < 1 || idx > SCENE_N) return NULL;
    return SCENES[idx - 1].name;
}

void oled_fx_reset(void)
{
    s_cur = -1;
}

void oled_fx_draw(oled1322_t *oled, int idx)
{
    if (!oled || idx < 1 || idx > SCENE_N) return;

    sin_init();                  /* 正弦表首帧建一次，之后零成本 */

    if (idx != s_cur) {          /* 换场景：时间基归零，从头起播 */
        s_cur = idx;
        s_t0  = esp_timer_get_time();
    }
    s_o = oled;

    int64_t per_us = (int64_t)SCENES[idx - 1].period_ms * 1000;
    int64_t el = esp_timer_get_time() - s_t0;
    if (el < 0) el = 0;
    float t = (float)(el % per_us) / (float)per_us;

    oled1322_fb_clear(oled, G0);
    SCENES[idx - 1].fn(t);
    clock_badge();
    batt_badge();
}

/* 设置页下屏专用入口：直接播精细磁带机，不经过 SCENES（本场景不进屏保列表）。
   时间基与 oled_fx_draw 共用 s_cur/s_t0，用 200 当哨兵号避开 1..SCENE_N；
   进设置页即从 0 起播，和屏保"换场景重头播"的口径一致。 */
#define FX_CASSETTE_SENTINEL 200
#define FX_CASSETTE_PERIOD_US 4000000LL      /* 原稿 120 帧 @30fps = 4s */

void oled_fx_draw_cassette(oled1322_t *oled)
{
    if (!oled) return;

    sin_init();
    if (s_cur != FX_CASSETTE_SENTINEL) {
        s_cur = FX_CASSETTE_SENTINEL;
        s_t0  = esp_timer_get_time();
    }
    s_o = oled;

    int64_t el = esp_timer_get_time() - s_t0;
    if (el < 0) el = 0;
    float t = (float)(el % FX_CASSETTE_PERIOD_US) / (float)FX_CASSETTE_PERIOD_US;

    oled1322_fb_clear(oled, G0);
    sc065(t);
    /* 不画时钟/电量角标：磁带机是满幅构图（框 6..249 × 3..60），
       右上角标会横切标签纸条和右轮。这是它只给设置页用的原因之一。 */
}