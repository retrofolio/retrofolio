#include "app_ms.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "game_draw.h"
#include "oled_view.h"

static const char *TAG = "app_ms";

#define MS_COLS         28
#define MS_ROWS         9
#define MS_CELLS        (MS_COLS * MS_ROWS) /* 252 */
#define MS_MINES        56
#define MS_MINE_BYTES   ((MS_CELLS + 7) / 8) /* 32 */
#define MS_TIME_MAX     999

/* D514 上屏几何：去顶栏、盘面占满安全区（x 12..780 / y 12..259）并居中。
   28*27 = 756 → x 18..773（左右各留 6）；9*27 = 243 → y 14..256（上下各留 2/3）。 */
#define MS_CELL         27
#define MS_GX0          18
#define MS_GY0          14

/* 单元格状态字节（1 字节/格）：低 4 位存邻雷数 0..8，高 4 位存标志 */
#define MS_F_ADJ_MASK   0x0FU
#define MS_F_REVEALED   0x10U
#define MS_F_FLAGGED    0x20U
#define MS_F_EXPLODED   0x40U

/* D514 结束动画（下屏 OLED 30fps）——实现全部在文件末尾 */
#define MS_ANIM_NONE    0U
#define MS_ANIM_BOOM    1U   /* 踩雷：引信 → 闪爆 → 烟云 → 终帧 */
#define MS_ANIM_WIN     2U   /* 清完：星空山丘循环场景 */
#define MS_ANIM_MS      33U
#define MS_BOOM_FRAMES  171  /* 0..170 播放（引信/闪爆/烟云），与 HTML 原稿一致 */
#define MS_BOOM_TOTAL   259  /* 171..258 结算帧淡入+扫光（88 帧），之后定格不再刷屏 */
#define MS_WIN_FRAMES   120  /* 胜利场景 4 秒一循环 */

#define MS_DEV_ANIM_KEYS 1   /* 验收用调试键（'9' 判胜 / '0' 判负），定稿置 0 */

static void ms_anim_start(uint8_t kind);

typedef struct {
    bool     active;
    bool     game_over;
    bool     won;
    bool     first_click_done;
    bool     epd_dirty;
    bool     oled_dirty;

    uint32_t rng_state;
    uint32_t start_ms;
    uint32_t now_ms;
    uint16_t elapsed_sec;

    uint8_t  cur_r;
    uint8_t  cur_c;
    uint16_t revealed_cnt;
    uint16_t flagged_cnt;

    uint8_t  anim;          /* MS_ANIM_* */
    uint16_t anim_f;
    uint32_t anim_next_ms;

    uint8_t  cells[MS_CELLS];      /* 252 B */
    uint8_t  mines[MS_MINE_BYTES]; /* 32 B  */
} ms_state_t;

static ms_state_t s_ms;

/* ---------------- 内部工具函数 ---------------- */

static uint32_t ms_xorshift32(void)
{
    uint32_t x = s_ms.rng_state;
    if (x == 0U) {
        x = 0xA5A55A5AU;
    }
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    s_ms.rng_state = x;
    return x;
}

static uint32_t ms_now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000LL);
}

static int ms_idx(int r, int c)
{
    return r * MS_COLS + c;
}

static bool ms_has_mine(int idx)
{
    return (s_ms.mines[idx >> 3] & (uint8_t)(1U << (idx & 7))) != 0U;
}

static void ms_set_mine(int idx)
{
    s_ms.mines[idx >> 3] |= (uint8_t)(1U << (idx & 7));
}

static void ms_recalc_adj(void)
{
    for (int r = 0; r < MS_ROWS; r++) {
        for (int c = 0; c < MS_COLS; c++) {
            int idx = ms_idx(r, c);
            uint8_t cnt = 0U;
            for (int dr = -1; dr <= 1; dr++) {
                int nr = r + dr;
                if (nr < 0 || nr >= MS_ROWS) {
                    continue;
                }
                for (int dc = -1; dc <= 1; dc++) {
                    int nc = c + dc;
                    if ((dr == 0 && dc == 0) || nc < 0 || nc >= MS_COLS) {
                        continue;
                    }
                    if (ms_has_mine(ms_idx(nr, nc))) {
                        cnt++;
                    }
                }
            }
            s_ms.cells[idx] = (uint8_t)((s_ms.cells[idx] & ~MS_F_ADJ_MASK) | (cnt & MS_F_ADJ_MASK));
        }
    }
}

/* 布雷：exclude_r >= 0 时排除 (exclude_r, exclude_c) 及其 8 邻域 */
static void ms_place_mines(int exclude_r, int exclude_c)
{
    uint8_t used[MS_CELLS];
    memset(used, 0, sizeof(used));
    memset(s_ms.mines, 0, sizeof(s_ms.mines));

    int placed = 0;
    while (placed < MS_MINES) {
        int idx = (int)(ms_xorshift32() % (uint32_t)MS_CELLS);
        if (used[idx] != 0U) {
            continue;
        }
        if (exclude_r >= 0) {
            int r = idx / MS_COLS;
            int c = idx % MS_COLS;
            if (abs(r - exclude_r) <= 1 && abs(c - exclude_c) <= 1) {
                continue;
            }
        }
        used[idx] = 1U;
        ms_set_mine(idx);
        placed++;
    }

    ms_recalc_adj();
}

static bool ms_neighborhood_has_mine(int r, int c)
{
    for (int dr = -1; dr <= 1; dr++) {
        int nr = r + dr;
        if (nr < 0 || nr >= MS_ROWS) {
            continue;
        }
        for (int dc = -1; dc <= 1; dc++) {
            int nc = c + dc;
            if (nc < 0 || nc >= MS_COLS) {
                continue;
            }
            if (ms_has_mine(ms_idx(nr, nc))) {
                return true;
            }
        }
    }
    return false;
}

static void ms_reset_game(void)
{
    s_ms.game_over = false;
    s_ms.won = false;
    s_ms.first_click_done = false;
    s_ms.elapsed_sec = 0U;
    s_ms.start_ms = s_ms.now_ms;
    s_ms.cur_r = 4U;
    s_ms.cur_c = 13U;
    s_ms.revealed_cnt = 0U;
    s_ms.flagged_cnt = 0U;
    s_ms.anim = MS_ANIM_NONE;
    s_ms.anim_f = 0U;
    s_ms.anim_next_ms = 0U;

    memset(s_ms.cells, 0, sizeof(s_ms.cells));
    ms_place_mines(-1, -1);

    s_ms.epd_dirty = true;
    s_ms.oled_dirty = true;
}

static void ms_reveal_bfs(int start_r, int start_c)
{
    uint8_t queue[MS_CELLS];
    int head = 0;
    int tail = 0;

    int start_idx = ms_idx(start_r, start_c);
    s_ms.cells[start_idx] |= MS_F_REVEALED;
    s_ms.revealed_cnt++;
    queue[tail++] = (uint8_t)start_idx;

    while (head < tail) {
        int cur = (int)queue[head++];
        if ((s_ms.cells[cur] & MS_F_ADJ_MASK) != 0U) {
            continue;
        }
        int cr = cur / MS_COLS;
        int cc = cur % MS_COLS;
        for (int dr = -1; dr <= 1; dr++) {
            int nr = cr + dr;
            if (nr < 0 || nr >= MS_ROWS) {
                continue;
            }
            for (int dc = -1; dc <= 1; dc++) {
                int nc = cc + dc;
                if ((dr == 0 && dc == 0) || nc < 0 || nc >= MS_COLS) {
                    continue;
                }
                int nidx = ms_idx(nr, nc);
                if ((s_ms.cells[nidx] & (MS_F_REVEALED | MS_F_FLAGGED)) != 0U) {
                    continue;
                }
                if (ms_has_mine(nidx)) {
                    continue;
                }
                s_ms.cells[nidx] |= MS_F_REVEALED;
                s_ms.revealed_cnt++;
                queue[tail++] = (uint8_t)nidx;
            }
        }
    }
}

static int ms_rem_mines(void)
{
    int rem = MS_MINES - (int)s_ms.flagged_cnt;
    return (rem > 0) ? rem : 0;
}

/* ---------------- 上屏绘图小工具 ---------------- */

/* 粗直线（Bresenham + 每点铺以该点为中心的 w×w 方块）。
 * 上屏没有斜线原语，✱ 要靠它画。
 * 注意：方块必须**居中于落点**（x0-w/2 .. x0+w/2），否则 3px 方头向右下扩 1px，
 * 三条射线两端同时多出 1px，整个 ✱ 会整体偏右下（D516 真机就是这个问题）。 */
static void ms_thick_line_epd(uint8_t *fb, int x0, int y0, int x1, int y1, int w, bool ink)
{
    int dx = abs(x1 - x0);
    int dy = -abs(y1 - y0);
    int sx = (x0 < x1) ? 1 : -1;
    int sy = (y0 < y1) ? 1 : -1;
    int err = dx + dy;
    const int h = w / 2;

    for (;;) {
        gd_rect(fb, x0 - h, y0 - h, x0 - h + w - 1, y0 - h + w - 1, ink);
        if (x0 == x1 && y0 == y1) {
            break;
        }
        int e2 = 2 * err;
        if (e2 >= dy) {
            err += dy;
            x0 += sx;
        }
        if (e2 <= dx) {
            err += dx;
            y0 += sy;
        }
    }
}

/* ✱：三条过中心的 60° 射线（半径 9）+ 中心 3x3，线宽 3px 方头（D516 由 2px 加粗一档）
 * 占位：横向 cx-10..cx+10（21px）、纵向 cy-9..cy+9（19px），以 cx/cy 严格对称；
 * 格 27px、块 26px，cx=x+13 / cy=y+13 即整格中心，右 23、下 22 都在块内，不压格缝。 */
static void ms_draw_star_epd(uint8_t *fb, int cx, int cy, bool ink)
{
    static const int8_t ax[3] = { 9,  5, -5 };
    static const int8_t ay[3] = { 0,  8,  8 };

    for (int i = 0; i < 3; i++) {
        ms_thick_line_epd(fb, cx - ax[i], cy - ay[i], cx + ax[i], cy + ay[i], 3, ink);
    }
    gd_rect(fb, cx - 1, cy - 1, cx + 1, cy + 1, ink);
}

/* 光标：未翻开（黑格）用 2px 白框内嵌 */
static void ms_draw_cursor_box(uint8_t *fb, int x, int y, bool ink)
{
    gd_frame(fb, x + 1, y + 1, x + MS_CELL - 2, y + MS_CELL - 2, ink);
    gd_frame(fb, x + 2, y + 2, x + MS_CELL - 3, y + MS_CELL - 3, ink);
}

/* 光标：已翻开（白格）用四角 L 标——27px 格塞 24px 数字，整圈框会压字头 */
static void ms_draw_corner_mark(uint8_t *fb, int x, int y, bool ink)
{
    const int L = 5;
    const int x0 = x + 1;
    const int y0 = y + 1;
    const int x1 = x + MS_CELL - 2;
    const int y1 = y + MS_CELL - 2;

    gd_rect(fb, x0, y0, x0 + L, y0 + 1, ink);
    gd_rect(fb, x0, y0, x0 + 1, y0 + L, ink);

    gd_rect(fb, x1 - L, y0, x1, y0 + 1, ink);
    gd_rect(fb, x1 - 1, y0, x1, y0 + L, ink);

    gd_rect(fb, x0, y1 - 1, x0 + L, y1, ink);
    gd_rect(fb, x0, y1 - L, x0 + 1, y1, ink);

    gd_rect(fb, x1 - L, y1 - 1, x1, y1, ink);
    gd_rect(fb, x1 - 1, y1 - L, x1, y1, ink);
}

/* ---------------- 对外契约函数（9 个） ---------------- */

void ms_init(void)
{
    memset(&s_ms, 0, sizeof(s_ms));
}

bool ms_active(void)
{
    return s_ms.active;
}

void ms_enter(void)
{
    uint32_t seed = (uint32_t)(esp_timer_get_time() & 0xFFFFFFFFULL) ^ 0x6C8E9CF5U;
    s_ms.rng_state = (seed != 0U) ? seed : 0x13579BDFU;
    s_ms.now_ms = ms_now_ms();
    s_ms.active = true;
    ms_reset_game();
    ESP_LOGI(TAG, "enter");
}

void ms_exit(void)
{
    if (!s_ms.active) {
        return;
    }
    s_ms.anim = MS_ANIM_NONE;
    s_ms.active = false;
    ESP_LOGI(TAG, "exit");
}

bool ms_key(const kb_event_t *ev)
{
    if (!s_ms.active || ev == NULL) {
        return false;
    }

    if (ev->action == KB_ACT_ESC) {
        ms_exit();
        return true;
    }

    if (ev->action == KB_ACT_TYPE && (ev->ch == 'r' || ev->ch == 'R')) {
        s_ms.now_ms = ms_now_ms();
        ms_reset_game();
        return true;
    }

#if MS_DEV_ANIM_KEYS
    /* 临时验收键（D514 定稿前删）：'9' 直接判胜看胜利动画，'0' 直接判负看爆炸。 */
    if (ev->action == KB_ACT_TYPE && ev->ch == '9') {
        for (int i = 0; i < MS_CELLS; i++) {
            if (!ms_has_mine(i)) {
                s_ms.cells[i] |= MS_F_REVEALED;
            }
        }
        s_ms.revealed_cnt = (uint16_t)(MS_CELLS - MS_MINES);
        s_ms.game_over = true;
        s_ms.won = true;
        ms_anim_start(MS_ANIM_WIN);
        s_ms.epd_dirty = true;
        s_ms.oled_dirty = true;
        return true;
    }
    if (ev->action == KB_ACT_TYPE && ev->ch == '0') {
        s_ms.game_over = true;
        s_ms.won = false;
        ms_anim_start(MS_ANIM_BOOM);
        s_ms.epd_dirty = true;
        s_ms.oled_dirty = true;
        return true;
    }
#endif

    if (s_ms.game_over) {
        /* 结束态吞掉所有键，只认 Enter 重开（动画期间也不许乱跑）。 */
        if (ev->action == KB_ACT_NEWLINE) {
            s_ms.now_ms = ms_now_ms();
            ms_reset_game();
        }
        return true;
    }

    /* 方向键：边界夹紧不绕回。D514 光标搬到上屏，移动必须刷上屏——
       只刷脏行窗口（两行格 54px），不重画整盘。 */
    if (ev->action == KB_ACT_UP) {
        if (s_ms.cur_r > 0U) {
            s_ms.cur_r--;
            s_ms.epd_dirty = true;
            s_ms.oled_dirty = true;
        }
        return true;
    }
    if (ev->action == KB_ACT_DOWN) {
        if (s_ms.cur_r + 1U < MS_ROWS) {
            s_ms.cur_r++;
            s_ms.epd_dirty = true;
            s_ms.oled_dirty = true;
        }
        return true;
    }
    if (ev->action == KB_ACT_LEFT) {
        if (s_ms.cur_c > 0U) {
            s_ms.cur_c--;
            s_ms.epd_dirty = true;
            s_ms.oled_dirty = true;
        }
        return true;
    }
    if (ev->action == KB_ACT_RIGHT) {
        if (s_ms.cur_c + 1U < MS_COLS) {
            s_ms.cur_c++;
            s_ms.epd_dirty = true;
            s_ms.oled_dirty = true;
        }
        return true;
    }

    if (ev->action == KB_ACT_TYPE && (ev->ch == 'f' || ev->ch == 'F')) {
        int idx = ms_idx((int)s_ms.cur_r, (int)s_ms.cur_c);
        if ((s_ms.cells[idx] & MS_F_REVEALED) == 0U) {
            if ((s_ms.cells[idx] & MS_F_FLAGGED) != 0U) {
                s_ms.cells[idx] &= (uint8_t)~MS_F_FLAGGED;
                if (s_ms.flagged_cnt > 0U) {
                    s_ms.flagged_cnt--;
                }
            } else {
                s_ms.cells[idx] |= MS_F_FLAGGED;
                s_ms.flagged_cnt++;
            }
            s_ms.epd_dirty = true;
            s_ms.oled_dirty = true;
        }
        return true;
    }

    if (ev->action == KB_ACT_TYPE && ev->ch == ' ') {
        int r = (int)s_ms.cur_r;
        int c = (int)s_ms.cur_c;
        int idx = ms_idx(r, c);

        if ((s_ms.cells[idx] & (MS_F_REVEALED | MS_F_FLAGGED)) != 0U) {
            return true;
        }

        if (!s_ms.first_click_done) {
            s_ms.first_click_done = true;
            s_ms.start_ms = ms_now_ms();
            s_ms.now_ms = s_ms.start_ms;
            s_ms.elapsed_sec = 0U;
            if (ms_neighborhood_has_mine(r, c)) {
                /* 重排雷位后旧旗已无意义，一起清掉，免得标在空格上骗人 */
                ms_place_mines(r, c);
                for (int i = 0; i < MS_CELLS; i++) {
                    s_ms.cells[i] &= (uint8_t)~MS_F_FLAGGED;
                }
                s_ms.flagged_cnt = 0U;
            }
        }

        if (ms_has_mine(idx)) {
            s_ms.cells[idx] |= (MS_F_REVEALED | MS_F_EXPLODED);
            s_ms.game_over = true;
            s_ms.won = false;
            ms_anim_start(MS_ANIM_BOOM);
        } else {
            ms_reveal_bfs(r, c);
            if (s_ms.revealed_cnt >= (uint16_t)(MS_CELLS - MS_MINES)) {
                s_ms.game_over = true;
                s_ms.won = true;
                ms_anim_start(MS_ANIM_WIN);
            }
        }

        s_ms.epd_dirty = true;
        s_ms.oled_dirty = true;
        return true;
    }

    return false;
}

bool ms_tick(uint32_t now_ms)
{
    if (!s_ms.active) {
        return false;
    }

    s_ms.now_ms = now_ms;
    bool need_redraw = s_ms.oled_dirty;
    s_ms.oled_dirty = false;

    if (s_ms.anim != MS_ANIM_NONE) {
        /* 动画期间下屏只播动画：30fps 推进。
           爆炸播到结算帧定格（省电、也免得 GAME OVER 一直闪），胜利无限循环。 */
        bool advance = (s_ms.anim == MS_ANIM_WIN) || (s_ms.anim_f < MS_BOOM_TOTAL);
        if (advance && (int32_t)(now_ms - s_ms.anim_next_ms) >= 0) {
            if (s_ms.anim == MS_ANIM_WIN) {
                s_ms.anim_f++;
                if (s_ms.anim_f >= MS_WIN_FRAMES) {
                    s_ms.anim_f = 0U;
                }
            } else if (s_ms.anim_f < MS_BOOM_TOTAL) {
                s_ms.anim_f++;
            }
            s_ms.anim_next_ms = now_ms + MS_ANIM_MS;
            need_redraw = true;
        }
        return need_redraw;
    }

    if (s_ms.first_click_done && !s_ms.game_over) {
        uint32_t diff_ms = now_ms - s_ms.start_ms;
        uint32_t sec = diff_ms / 1000U;
        if (sec > MS_TIME_MAX) {
            sec = MS_TIME_MAX;
        }
        if ((uint16_t)sec != s_ms.elapsed_sec) {
            s_ms.elapsed_sec = (uint16_t)sec;
            need_redraw = true;
        }
    }

    return need_redraw;
}

void ms_render_epd(uint8_t *fb)
{
    /* D514：去掉顶栏（雷数/标题/计时全搬到下屏），盘面自己占满整屏。
       未翻开 = 实心黑块（右下留 1px 白缝当格线），已翻开 = 连块带缝抹白。
       黑底翻白，一挖一大片，比原来的白网格反差强得多。 */
    for (int r = 0; r < MS_ROWS; r++) {
        int y = MS_GY0 + MS_CELL * r;
        for (int c = 0; c < MS_COLS; c++) {
            int x = MS_GX0 + MS_CELL * c;
            int idx = ms_idx(r, c);
            uint8_t cell = s_ms.cells[idx];
            bool revealed = (cell & MS_F_REVEALED) != 0U;
            bool flagged = (cell & MS_F_FLAGGED) != 0U;
            bool exploded = (cell & MS_F_EXPLODED) != 0U;
            bool mine = ms_has_mine(idx);
            /* D517：黑块改 25px（x+1..x+25，中心正好 13 = 整格中心 = cx），
             * 这样 ✱（占 3..23，中心 13）在块里左右上下余量完全相同。
             * 之前的 26px 块（x..x+25，中心 12.5）和奇数宽的星奇偶不一致，
             * 永远差 0.5px，实际看上去左/上余 3、右/下余 2。
             * 白块（已翻开）仍擦满 27px 整格，让翻开的连片区域不留黑缝。 */
            const int bx0 = x + 1;
            const int by0 = y + 1;
            const int bx1 = x + MS_CELL - 2;   /* = x + 25，25px 块 */
            const int by1 = y + MS_CELL - 2;
            const int wx1 = x + MS_CELL - 1;   /* 白块擦满整格 */
            const int wy1 = y + MS_CELL - 1;
            const int cx = x + MS_CELL / 2;
            const int cy = y + MS_CELL / 2;

            if (exploded) {
                /* 踩中的那颗：黑块 + 白 ✱ */
                gd_rect(fb, bx0, by0, bx1, by1, true);
                ms_draw_star_epd(fb, cx, cy, false);
            } else if (s_ms.game_over && !s_ms.won && mine) {
                /* 结束态亮出没踩到的雷：白块 + 黑 ✱ */
                gd_rect(fb, x, y, wx1, wy1, false);
                ms_draw_star_epd(fb, cx, cy, true);
            } else if (revealed) {
                uint8_t adj = cell & MS_F_ADJ_MASK;
                gd_rect(fb, x, y, wx1, wy1, false);
                if (adj >= 1U && adj <= 8U) {
                    char num[2];
                    num[0] = (char)('0' + adj);
                    num[1] = '\0';
                    /* +4：14px 字格里数字墨迹实际偏左，右推对齐格心（D508 的 +3 在格 25 上验收过，
                       D514 格改 27 后真机看着还差 1px）；y+2 让 24px 字在 27px 格里居中 */
                    gd_text_c(fb, cx + 4, y + 2, num, true);
                }
            } else {
                gd_rect(fb, bx0, by0, bx1, by1, true);
                if (flagged) {
                    /* 白旗：2px 杆 14px 高 + 顶宽 8px 逐行收 1px 的白三角 */
                    const int px = x + 9;
                    gd_rect(fb, px, y + 7, px + 1, y + 19, false);
                    for (int k = 0; k < 8; k++) {
                        gd_rect(fb, px + 2, y + 7 + k, px + 9 - k, y + 7 + k, false);
                    }
                }
            }

            if (!s_ms.game_over && r == (int)s_ms.cur_r && c == (int)s_ms.cur_c) {
                if (revealed) {
                    ms_draw_corner_mark(fb, x, y, true);
                } else {
                    ms_draw_cursor_box(fb, x, y, false);
                }
            }
        }
    }
}

void ms_render_oled(oled1322_t *o)
{
    char buf[40];

    /* D514：结束（踩雷/清完）后下屏整屏交给动画，播完停在终帧 */
    if (s_ms.anim == MS_ANIM_BOOM) {
        ms_boom_frame(o, (int)s_ms.anim_f);
        return;
    }
    if (s_ms.anim == MS_ANIM_WIN) {
        ms_win_frame(o, (int)s_ms.anim_f);
        return;
    }

    /* 版面（D514 去掉 5x3 放大镜——光标已经搬到上屏，下屏只留统计与键位提示）。
       64px 高塞三行 16px 字会顶成一块，改成两行：y=6 统计 / y=36 键位。 */
    (void)snprintf(buf, sizeof(buf), "雷 %03d   用时 %03d", ms_rem_mines(), (int)s_ms.elapsed_sec);
    (void)oled_view_text((256 - oled_view_text_w(buf)) / 2, 6, buf, 0x0FU);

    (void)oled_view_text((256 - oled_view_text_w("空格排雷  F插旗  R重开")) / 2, 36,
                         "空格排雷  F插旗  R重开", 0x0FU);
}

bool ms_take_epd_dirty(void)
{
    bool d = s_ms.epd_dirty;
    s_ms.epd_dirty = false;
    return d;
}

/* =====================================================================
 * D514 结束动画（下屏 256x64 / SSD1322 4bpp）
 * 素材来源：用户提供的 Gemini 设计稿 256x64_oled.html（爆炸）与 win.html（胜利）。
 * 适配口径：
 *   - 原稿是 4 级灰（0/1/2/3 → 0x00/0x55/0xAA/0xFF），本屏 16 级（0x00..0x0F），
 *     亮度直接按 0..15 量化，抖动仍用 4x4 Bayer 保证过渡不出现硬边。
 *   - 原稿 30fps，本模块 MS_ANIM_MS=33ms 对齐。
 *   - 全部整数定点（无 float），RNG 用 Mulberry32 保证每次复现同一场爆炸。
 *   - 帧数从原稿的 171 帧压到 102 帧，观感一致但不至于播 6 秒。
 * ===================================================================== */

#define BOOM_CX          128
#define BOOM_CY          40
#define BOOM_PLUMES      16
#define BOOM_DEBRIS      32

#define MS_BOOM_FUSE_END   76   /* 0..75    引信燃烧 + 临爆抖动（原稿 PHASE1_END） */
#define MS_BOOM_FLASH_END  96   /* 76..95   全屏闪爆 + 冲击波环（原稿 PHASE2_END） */
#define MS_BOOM_SMOKE_END  171  /* 96..170  烟云 + 重力碎片（原稿 PHASE3_END） */

typedef struct {
    int16_t x;
    int16_t y;
    int8_t  vx;      /* 1/4 px per frame */
    int8_t  vy;
    uint8_t r;       /* 基础半径 */
    uint8_t delay;
    uint8_t peak;    /* 峰值亮度 0..15 */
} ms_plume_t;

typedef struct {
    int16_t x;
    int16_t y;
    int8_t  vx;
    int8_t  vy;
    uint8_t size;
    uint8_t life;
} ms_debris_t;

static ms_plume_t  s_plumes[BOOM_PLUMES];
static ms_debris_t s_debris[BOOM_DEBRIS];
static uint32_t    s_anim_rng;

static const uint8_t s_bayer4[4][4] = {
    { 0,  8,  2, 10 },
    { 12, 4, 14,  6 },
    { 3, 11,  1,  9 },
    { 15, 7, 13,  5 },
};

/* Mulberry32：与原稿同一族，保证每次爆炸形状一致 */
static uint32_t ms_anim_rand(void)
{
    s_anim_rng += 0x6D2B79F5U;
    uint32_t t = s_anim_rng;
    t = (t ^ (t >> 15)) * (1U | t);
    t += ((t ^ (t >> 7)) * (61U | t)) ^ t;
    return t ^ (t >> 14);
}

/* 0..1 的定点百分比（0..1024） */
static int ms_rand_pm(void)
{
    return (int)(ms_anim_rand() & 0x3FFU);
}

static void ms_anim_start(uint8_t kind)
{
    s_ms.anim = kind;
    s_ms.anim_f = 0U;
    s_ms.anim_next_ms = ms_now_ms() + MS_ANIM_MS;
    s_anim_rng = 0x20260401U;

    if (kind != MS_ANIM_BOOM) {
        return;
    }

    /* 16 团烟：角度均分 + 抖动，速度/半径/延迟各自随机 */
    for (int i = 0; i < BOOM_PLUMES; i++) {
        int ang = (i * 1024) / BOOM_PLUMES + (ms_rand_pm() - 512) / 6;  /* 0..1024 代表 0..2π */
        /* 用查表近似 cos/sin，8 段够用（只做方向抖动，不需要真三角函数） */
        static const int8_t cs[8] = { 127, 90, 0, -90, -127, -90, 0, 90 };
        static const int8_t sn[8] = { 0, 90, 127, 90, 0, -90, -127, -90 };
        int a = ((ang % 1024) + 1024) % 1024;
        int seg = (a * 8) / 1024;
        int spd = 6 + ms_rand_pm() / 128;    /* 6..13 (1/4 px) */

        s_plumes[i].x = (int16_t)(BOOM_CX + (ms_rand_pm() - 512) / 74);
        s_plumes[i].y = (int16_t)(34 + (ms_rand_pm() - 512) / 128);
        s_plumes[i].vx = (int8_t)((cs[seg] * spd) / 127);
        s_plumes[i].vy = (int8_t)((sn[seg] * spd) / 203);   /* 纵向压 0.72 */
        s_plumes[i].r = (uint8_t)(6 + ms_rand_pm() / 68);   /* 6..21 */
        s_plumes[i].delay = (uint8_t)(ms_rand_pm() / 103);  /* 0..9 */
        s_plumes[i].peak = (uint8_t)(i < 5 ? 15 : (i < 11 ? 11 : 7));
    }

    /* 32 块碎片：随机方向 + 重力（vy 恒取负=先向上，重力在渲染时叠加） */
    for (int i = 0; i < BOOM_DEBRIS; i++) {
        int ang = ms_rand_pm() * 4;
        static const int8_t cs[8] = { 127, 90, 0, -90, -127, -90, 0, 90 };
        int a = ((ang % 1024) + 1024) % 1024;
        int seg = (a * 8) / 1024;
        int spd = 7 + ms_rand_pm() / 137;   /* 7..14 */

        s_debris[i].x = BOOM_CX;
        s_debris[i].y = (int16_t)34;
        s_debris[i].vx = (int8_t)((cs[seg] * spd) / 127);
        s_debris[i].vy = (int8_t)(-(6 + ms_rand_pm() / 170));   /* 起手向上 */
        s_debris[i].size = (uint8_t)((ms_rand_pm() > 716) ? 2 : 1);
        s_debris[i].life = (uint8_t)(30 + ms_rand_pm() / 30);   /* 30..64 */
    }
}

/* ---- 下屏绘图原语（4bpp） ---- */

static uint8_t o_get(oled1322_t *o, int x, int y)
{
    if (x < 0 || x >= OLED1322_WIDTH || y < 0 || y >= OLED1322_HEIGHT) {
        return 0U;
    }
    uint8_t b = o->fb[y * (OLED1322_WIDTH / 2) + (x >> 1)];
    return (x & 1) ? (uint8_t)(b & 0x0FU) : (uint8_t)(b >> 4);
}

/* 取较亮：多层烟云叠加时不会被后画的暗团盖掉亮心 */
static void o_max(oled1322_t *o, int x, int y, uint8_t g)
{
    if (x < 0 || x >= OLED1322_WIDTH || y < 0 || y >= OLED1322_HEIGHT) {
        return;
    }
    if (g > o_get(o, x, y)) {
        oled1322_pixel(o, x, y, g);
    }
}

static void o_fill_circle(oled1322_t *o, int cx, int cy, int r, uint8_t g)
{
    if (r <= 0) {
        return;
    }
    int r2 = r * r;
    for (int dy = -r; dy <= r; dy++) {
        int py = cy + dy;
        if (py < 0 || py >= OLED1322_HEIGHT) {
            continue;
        }
        for (int dx = -r; dx <= r; dx++) {
            if (dx * dx + dy * dy <= r2) {
                o_max(o, cx + dx, py, g);
            }
        }
    }
}

static void o_ring(oled1322_t *o, int cx, int cy, int r, uint8_t g)
{
    if (r <= 0) {
        return;
    }
    /* 中点圆 */
    int x = r;
    int y = 0;
    int err = 1 - r;

    while (x >= y) {
        o_max(o, cx + x, cy + y, g);
        o_max(o, cx + y, cy + x, g);
        o_max(o, cx - y, cy + x, g);
        o_max(o, cx - x, cy + y, g);
        o_max(o, cx - x, cy - y, g);
        o_max(o, cx - y, cy - x, g);
        o_max(o, cx + y, cy - x, g);
        o_max(o, cx + x, cy - y, g);
        y++;
        if (err < 0) {
            err += 2 * y + 1;
        } else {
            x--;
            err += 2 * (y - x + 1);
        }
    }
}

/* Bayer 抖动实心圆：bright 0..240（内部按 0..15 量化） */
static void o_dither_circle(oled1322_t *o, int cx, int cy, int r, int bright)
{
    if (r <= 0 || bright <= 6) {
        return;
    }
    int r2 = r * r;
    for (int dy = -r; dy <= r; dy++) {
        int py = cy + dy;
        if (py < 0 || py >= OLED1322_HEIGHT) {
            continue;
        }
        for (int dx = -r; dx <= r; dx++) {
            int px = cx + dx;
            if (px < 0 || px >= OLED1322_WIDTH) {
                continue;
            }
            int d2 = dx * dx + dy * dy;
            if (d2 > r2) {
                continue;
            }
            /* 径向衰减：1 - (d²/r²)*0.55 */
            int radial64 = 64 - (d2 * 35) / (r2 > 0 ? r2 : 1);
            int val = (bright * radial64) >> 6;      /* 0..240 */
            int lvl = val >> 4;                      /* 0..15 */
            int frac = (val & 15) << 2;              /* 0..60 */
            if (frac > (int)s_bayer4[py & 3][px & 3] * 4 + 2) {
                lvl++;
            }
            if (lvl > 15) {
                lvl = 15;
            }
            if (lvl > 0) {
                o_max(o, px, py, (uint8_t)lvl);
            }
        }
    }
}

static void o_line(oled1322_t *o, int x0, int y0, int x1, int y1, uint8_t g)
{
    int dx = abs(x1 - x0);
    int dy = -abs(y1 - y0);
    int sx = (x0 < x1) ? 1 : -1;
    int sy = (y0 < y1) ? 1 : -1;
    int err = dx + dy;

    for (;;) {
        o_max(o, x0, y0, g);
        if (x0 == x1 && y0 == y1) {
            break;
        }
        int e2 = 2 * err;
        if (e2 >= dy) {
            err += dy;
            x0 += sx;
        }
        if (e2 <= dx) {
            err += dx;
            y0 += sy;
        }
    }
}

/* ---- 5x7 点阵字库（原稿 FONT_5X7 并集：GAMEOVER + YOU WIN + ALL MINES CLEARED）
   每字符 7 行，每行低 5 位是 5 列像素，最高位在左。未收录字符按空格处理。 ---- */
static const char s_f5_chars[] = " GAMEOVRYUWINCLSD";   /* 17 项，含前导空格 */
static const uint8_t s_f5_data[17][7] = {
    { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },   /* ' ' */
    { 0x0E, 0x11, 0x10, 0x13, 0x11, 0x11, 0x0E },   /* G */
    { 0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11 },   /* A */
    { 0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11 },   /* M */
    { 0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F },   /* E */
    { 0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E },   /* O */
    { 0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04 },   /* V */
    { 0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11 },   /* R */
    { 0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04 },   /* Y */
    { 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E },   /* U */
    { 0x11, 0x11, 0x11, 0x15, 0x15, 0x1B, 0x11 },   /* W */
    { 0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E },   /* I */
    { 0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11 },   /* N */
    { 0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E },   /* C */
    { 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F },   /* L */
    { 0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E },   /* S */
    { 0x1C, 0x12, 0x11, 0x11, 0x11, 0x12, 0x1C },   /* D */
};

static int ms_f5_index(char c)
{
    for (int i = 0; i < (int)(sizeof(s_f5_chars) - 1); i++) {
        if (s_f5_chars[i] == c) {
            return i;
        }
    }
    return 0;
}

/* 字串像素宽：每字 5*scale + scale 间距，末字不留间距 */
static int ms_text5x7_w(const char *s, int scale)
{
    int n = (int)strlen(s);
    return (n > 0) ? (n * 6 * scale - scale) : 0;
}

/* shimmer_x 传 -999 表示不扫光；命中时该列提亮到 15
 * shadow 非 0 时先在每像素右下 1px 铺一层（原稿 drawBitmapText 双绘），0 = 不铺 */
static void ms_text5x7(oled1322_t *o, const char *s, int x, int y, int scale,
                       uint8_t gray, int shimmer_x, uint8_t shadow)
{
    int pen = x;

    for (const char *p = s; *p != '\0'; p++) {
        int gi = ms_f5_index(*p);
        for (int row = 0; row < 7; row++) {
            uint8_t bits = s_f5_data[gi][row];
            for (int col = 0; col < 5; col++) {
                if ((bits & (uint8_t)(0x10U >> col)) == 0U) {
                    continue;
                }
                int px = pen + col * scale;
                int py = y + row * scale;
                if (shadow != 0U) {
                    oled1322_fill_rect(o, px + 1, py + 1,
                                       px + scale, py + scale, shadow);
                }
                uint8_t lv = gray;
                if (shimmer_x > -50 && abs(px - shimmer_x) < 10) {
                    lv = 15U;
                }
                oled1322_fill_rect(o, px, py, px + scale - 1, py + scale - 1, lv);
            }
        }
        pen += 6 * scale;
    }
}

/* 二次贝塞尔引信：t 0..64，p0=(cx,cy-16) p1=(cx+6,cy-29) p2=(cx+20,cy-24) */
static void ms_fuse_pt(int t, int bx, int by, int *ox, int *oy)
{
    int u = 64 - t;
    int p0x = bx;
    int p0y = by - 16;
    int p1x = bx + 6;
    int p1y = by - 29;
    int p2x = bx + 20;
    int p2y = by - 24;

    *ox = (u * u * p0x + 2 * u * t * p1x + t * t * p2x) / 4096;
    *oy = (u * u * p0y + 2 * u * t * p1y + t * t * p2y) / 4096;
}

/* ---- 阶段 1：引信燃烧 + 立体炸弹 + 临爆抖动 ---- */
static void ms_boom_fuse(oled1322_t *o, int f)
{
    int urgent = (f > MS_BOOM_FUSE_END - 10);
    int shake_x = 0;
    int shake_y = 0;

    if (urgent) {
        int amp = 1 + (f - (MS_BOOM_FUSE_END - 10)) / 4;
        shake_x = ((int)(ms_anim_rand() % 3) - 1) * amp;
        shake_y = ((int)(ms_anim_rand() % 3) - 1) * amp;
    }

    int bx = BOOM_CX + shake_x;
    int by = BOOM_CY + shake_y;
    int flash = urgent && ((f / 2) % 2 == 0);

    /* 地面阴影 */
    for (int dx = -14; dx <= 14; dx += 2) {
        o_max(o, bx + dx, 57, 3);
    }

    if (flash) {
        o_fill_circle(o, bx, by, 14, 15);
    } else {
        o_fill_circle(o, bx, by, 14, 4);        /* 暗部 */
        o_fill_circle(o, bx - 2, by - 2, 10, 8); /* 中间调 */
        o_fill_circle(o, bx - 5, by - 5, 4, 15); /* 高光 */
        o_ring(o, bx, by, 15, 0);                /* 黑边 */
    }

    /* 引信座 */
    oled1322_fill_rect(o, bx - 4, by - 18, bx + 4, by - 15, flash ? 15 : 10);

    /* 燃烧缩短的引信 */
    int burn = 64 - (f * 64) / MS_BOOM_FUSE_END;
    if (burn < 2) {
        burn = 2;
    }
    for (int i = 0; i <= 20; i++) {
        int px;
        int py;
        ms_fuse_pt((i * burn) / 20, bx, by, &px, &py);
        o_max(o, px, py, 10);
        o_max(o, px, py + 1, 5);
    }

    /* 引信头 + 火星（火星用帧号做确定性抖动，不额外占状态） */
    int tx;
    int ty;
    ms_fuse_pt(burn, bx, by, &tx, &ty);
    o_fill_circle(o, tx, ty, (f % 3 == 0) ? 2 : 1, 15);

    for (int k = 0; k < 3; k++) {
        int sx = tx + ((int)(ms_anim_rand() % 7) - 3);
        int sy = ty - 1 - (int)(ms_anim_rand() % 8);
        o_max(o, sx, sy, (k == 0) ? 15 : 10);
    }
}

/* ---- 阶段 2：全屏闪爆 + 同心冲击波（原稿 renderPhase2_FlashShockwave） ---- */
static void ms_boom_flash(oled1322_t *o, int f)
{
    /* 原稿 clearFB(3/2/1) 的分段：f<3 → 15、f<6 → 10、f<10 → 5 */
    if (f < 3) {
        oled1322_fill_rect(o, 0, 0, 255, 63, 15);
    } else if (f < 6) {
        oled1322_fill_rect(o, 0, 0, 255, 63, 10);
    } else if (f < 10) {
        oled1322_fill_rect(o, 0, 0, 255, 63, 5);
    }

    int cx = BOOM_CX + ((int)(ms_anim_rand() % 7) - 3);
    int cy = 34 + ((int)(ms_anim_rand() % 5) - 2);

    /* 核心强光球 r = 12 + f*1.15 */
    o_fill_circle(o, cx, cy, 12 + (f * 115) / 100, 15);

    /* 快速扩张的同心单色冲击波 r1 = 10 + f*5.6 */
    int r1 = 10 + (f * 56) / 10;
    o_ring(o, cx, cy, r1, 15);
    if (r1 > 4) {
        o_ring(o, cx, cy, r1 - 3, 10);
    }
    if (r1 > 9) {
        o_ring(o, cx, cy, r1 - 7, 5);
    }
}

/* ---- 阶段 3：烟云 + 重力碎片 ---- */
static void ms_boom_smoke(oled1322_t *o, int f)
{
    const int dur = MS_BOOM_SMOKE_END - MS_BOOM_FLASH_END;   /* 60 */
    int shake = (f < 12) ? (12 - f) / 4 : 0;
    int sx = shake ? ((int)(ms_anim_rand() % 3) - 1) * shake : 0;
    int sy = shake ? ((int)(ms_anim_rand() % 3) - 1) * shake : 0;

    for (int i = 0; i < BOOM_PLUMES; i++) {
        const ms_plume_t *p = &s_plumes[i];
        int age = f + p->delay;
        if (age > dur + 6) {
            continue;
        }
        int prog = (age * 64) / (dur + 6);    /* 0..64 */
        if (prog > 64) {
            prog = 64;
        }
        int x = p->x + ((int)p->vx * age) / 4 + sx;
        int y = p->y + ((int)p->vy * age) / 4 - age / 14 + sy;
        int r = ((int)p->r * (45 + prog * 67 / 64)) / 64;   /* 0.70 .. 1.75 倍 */
        int q = 64 - prog;
        int bright = ((int)p->peak * q * q) / 256;   /* peak*16*(1-t)^2 → 0..240 */
        o_dither_circle(o, x, y, r, bright);
    }

    for (int i = 0; i < BOOM_DEBRIS; i++) {
        const ms_debris_t *d = &s_debris[i];
        if (f > d->life) {
            continue;
        }
        int lr = 64 - (f * 64) / (d->life > 0 ? d->life : 1);
        uint8_t g = (uint8_t)(lr > 38 ? 15 : (lr > 19 ? 10 : 5));
        int x = d->x + ((int)d->vx * f) / 4;
        int y = d->y + ((int)d->vy * f) / 4 + (f * f) / 12;

        if (d->size == 2) {
            oled1322_fill_rect(o, x, y, x + 1, y + 1, g);
        } else {
            o_max(o, x, y, g);
        }
    }
}

/* ---- 结算帧（原稿 renderPhase4_GameOver）：GAME OVER 3x 点阵 + 四角边框 + 扫光 ---- */
void ms_boom_frame(oled1322_t *o, int f)
{
    if (f < MS_BOOM_FUSE_END) {
        ms_boom_fuse(o, f);
        return;
    }
    if (f < MS_BOOM_FLASH_END) {
        ms_boom_flash(o, f - MS_BOOM_FUSE_END);
        return;
    }
    if (f < MS_BOOM_SMOKE_END) {
        ms_boom_smoke(o, f - MS_BOOM_FLASH_END);
        return;
    }

    int g = f - MS_BOOM_SMOKE_END;   /* 0..45 */

    /* 灰阶逐级淡入 0 → 5 → 10 → 15 */
    uint8_t text_gray = 0U;
    if (g >= 4) {
        text_gray = 5U;
    }
    if (g >= 14) {
        text_gray = 10U;
    }
    if (g >= 24) {
        text_gray = 15U;
    }

    /* 四角像素边框（横线全宽 + 四角 L） */
    uint8_t bd = (g < 14) ? 5U : 10U;
    oled1322_fill_rect(o, 12, 8, 243, 8, 5);
    oled1322_fill_rect(o, 12, 55, 243, 55, 5);
    oled1322_fill_rect(o, 8, 8, 18, 8, bd);
    oled1322_fill_rect(o, 8, 8, 8, 15, bd);
    oled1322_fill_rect(o, 237, 8, 247, 8, bd);
    oled1322_fill_rect(o, 247, 8, 247, 15, bd);
    oled1322_fill_rect(o, 8, 55, 18, 55, bd);
    oled1322_fill_rect(o, 8, 48, 8, 55, bd);
    oled1322_fill_rect(o, 237, 55, 247, 55, bd);
    oled1322_fill_rect(o, 247, 48, 247, 55, bd);

    /* GAME OVER 8 字符 * 18 - 3 = 141px 宽、21px 高，居中 (57,21)
     * 原稿：(f-32)*5 % 280 - 20，每帧 5px、56 帧扫完一轮；textGray>1 时带 1px 阴影 */
    if (text_gray > 0U) {
        int shimmer = (g > 32) ? (((g - 32) * 5) % 280 - 20) : -999;
        ms_text5x7(o, "GAMEOVER", 57, 21, 3, text_gray, shimmer,
                   (text_gray > 5U) ? 5U : 0U);
    }

    /* 两侧低频闪烁方块 */
    if (g > 28 && ((g / 15) % 2) == 0) {
        oled1322_fill_rect(o, 28, 29, 31, 34, 10);
        oled1322_fill_rect(o, 224, 29, 227, 34, 10);
    }
}

/* =====================================================================
 * 胜利场景：1:1 移植 win.html（TOTAL_FRAMES=120 @30fps 无缝循环）
 * 原稿 4 级灰 0..3 → 本机 16 级，统一 lv*5 = 0/5/10/15。
 * 原稿 Math.sin/cos 用 64 项定点表（±1000）替代：
 *   index = arg * 64 / (2π)，phase = 2π*f/120  → p2 = 2*phase = f*128/120
 * ===================================================================== */

static const int16_t s_sin64[64] = {
        0,   98,  195,  290,  383,  471,  556,  634,
      707,  773,  831,  882,  924,  957,  981,  995,
     1000,  995,  981,  957,  924,  882,  831,  773,
      707,  634,  556,  471,  383,  290,  195,   98,
        0,  -98, -195, -290, -383, -471, -556, -634,
     -707, -773, -831, -882, -924, -957, -981, -995,
    -1000, -995, -981, -957, -924, -882, -831, -773,
     -707, -634, -556, -471, -383, -290, -195,  -98
};

#define MS_SIN(i)  ((int)s_sin64[(i) & 63])

/* 原稿 setPixel：直接写（覆盖），不是取较亮 */
static void ms_wpx(oled1322_t *o, int x, int y, int lv)
{
    if (x < 0 || x >= 256 || y < 0 || y >= 64) {
        return;
    }
    oled1322_pixel(o, x, y, (uint8_t)(lv * 5));
}

/* 原稿 drawLine：Bresenham */
static void ms_wline(oled1322_t *o, int x0, int y0, int x1, int y1, int lv)
{
    int dx = (x1 > x0) ? (x1 - x0) : (x0 - x1);
    int dy = (y1 > y0) ? (y1 - y0) : (y0 - y1);
    int sx = (x0 < x1) ? 1 : -1;
    int sy = (y0 < y1) ? 1 : -1;
    int err = dx - dy;

    for (;;) {
        ms_wpx(o, x0, y0, lv);
        if (x0 == x1 && y0 == y1) {
            break;
        }
        int e2 = 2 * err;
        if (e2 > -dy) {
            err -= dy;
            x0 += sx;
        }
        if (e2 < dx) {
            err += dx;
            y0 += sy;
        }
    }
}

/* 原稿 fillRect(x, y, w, h, gray)：左上角 + 宽高 */
static void ms_wrect(oled1322_t *o, int x, int y, int w, int h, int lv)
{
    for (int yy = y; yy < y + h; yy++) {
        for (int xx = x; xx < x + w; xx++) {
            ms_wpx(o, xx, yy, lv);
        }
    }
}

/* 原稿 fillCircle */
static void ms_wcircle(oled1322_t *o, int cx, int cy, int r, int lv)
{
    int r2 = r * r;
    for (int dy = -r; dy <= r; dy++) {
        for (int dx = -r; dx <= r; dx++) {
            if (dx * dx + dy * dy <= r2) {
                ms_wpx(o, cx + dx, cy + dy, lv);
            }
        }
    }
}

/* 原稿 drawDitheredPixel：把 0.00..3.00 的亮度按 4x4 Bayer 量化到 0..3
 * val100 = 亮度 * 100 */
static void ms_wdither(oled1322_t *o, int x, int y, int val100)
{
    if (x < 0 || x >= 256 || y < 0 || y >= 64) {
        return;
    }
    if (val100 < 0) {
        val100 = 0;
    }
    if (val100 > 300) {
        val100 = 300;
    }
    int base = val100 / 100;
    int frac = val100 - base * 100;
    int thr = ((int)s_bayer4[y & 3][x & 3] * 100 + 50) / 16;
    int level = base + ((frac > thr) ? 1 : 0);
    if (level > 3) {
        level = 3;
    }
    oled1322_pixel(o, x, y, (uint8_t)(level * 5));
}

/* 原稿 groundY：左 y≈59 平滑抬到右 y≈45..47 */
static int ms_win_ground(int x)
{
    int t = ((x - 20) * 64) / 170;
    if (t < 0) {
        t = 0;
    }
    if (t > 64) {
        t = 64;
    }
    int smooth = (t * t * (192 - 2 * t)) / 4096;      /* 0..64 */
    int crest100 = 0;
    if (x > 150) {
        int idx = ((x - 150) * 31) / 100;
        crest100 = (MS_SIN(idx) * 120 * smooth) / 64000;   /* ±120 = ±1.2px */
    }
    int y = 59 - (smooth * 13) / 64;
    y += (crest100 >= 0) ? ((crest100 + 50) / 100) : ((crest100 - 50) / 100);
    return y;
}

static int ms_win_clamp_x(int x)
{
    return (x < 0) ? 0 : ((x > 255) ? 255 : x);
}

/* ---- 5.1 天空星辰与风纹 ---- */
static void ms_win_sky(oled1322_t *o, int f)
{
    static const int8_t star[7][3] = {
        {  14,  6,  0 }, {  52,  4, 14 }, {  96,  7, 27 }, { 144,  5, 42 },
        { 162, 12,  9 }, { 192,  6, 34 }, { 244,  8, 51 }
    };
    static const int8_t streak[4][5] = {
        { 10,  9, 14, 1, 1 }, { 130, 18, 18, 2, 1 },
        { 200, 31, 12, 1, 2 }, {  65, 49, 16, 2, 1 }
    };
    int p2 = (f * 128) / MS_WIN_FRAMES;

    /* 闪烁星辰：sin(phase*2 + off) > 0.35 → 亮 */
    for (int i = 0; i < 7; i++) {
        int pulse = MS_SIN(p2 + star[i][2]);
        int lv = (pulse > 350) ? 2 : 1;
        int sx = star[i][0];
        int sy = star[i][1];

        ms_wpx(o, sx, sy, lv);
        if ((i & 1) != 0 && pulse > 100) {   /* size==2 的 4 颗：上下左右补 1px */
            ms_wpx(o, sx - 1, sy, 1);
            ms_wpx(o, sx + 1, sy, 1);
            ms_wpx(o, sx, sy - 1, 1);
            ms_wpx(o, sx, sy + 1, 1);
        }
    }

    /* 水平流动风纹：120 帧内移动整数周期，无缝 */
    for (int i = 0; i < 4; i++) {
        int shift = (f * 296 * streak[i][3]) / MS_WIN_FRAMES;
        int x = ((streak[i][0] + shift) % 296) - 20;
        int y = streak[i][1];
        if (y < ms_win_ground(ms_win_clamp_x(x)) - 2) {
            ms_wline(o, x, y, x + streak[i][2], y, streak[i][4]);
            ms_wpx(o, x + streak[i][2] + 1, y, 1);
        }
    }
}

/* ---- 5.2 左侧结算文字：YOU WIN 3x @(14,14) / ALL MINES CLEARED 1x @(25,41) ---- */
static void ms_win_text(oled1322_t *o, int f)
{
    int p2 = (f * 128) / MS_WIN_FRAMES;
    int shimmer_x = (f * 200) / MS_WIN_FRAMES - 20;

    /* 原稿双绘：先 3 级主体 + 1 级右下阴影，再按呼吸覆盖核心 */
    ms_text5x7(o, "YOU WIN", 14, 14, 3, 10U, shimmer_x, 5U);
    uint8_t core = (MS_SIN(p2) > -600) ? 15U : 10U;
    ms_text5x7(o, "YOU WIN", 14, 14, 3, core, shimmer_x, 0U);

    ms_text5x7(o, "ALL MINES CLEARED", 25, 41, 1, 10U, -999, 0U);
}

/* ---- 5.3 坡地 + 石子 + 草丛 + 已排出的地雷 ---- */
static void ms_win_hillside(oled1322_t *o, int f)
{
    static const int8_t tuft[9] = { 34, 62, 92, 118, 138, 160, 194, 224, 240 };
    int p2 = (f * 128) / MS_WIN_FRAMES;

    for (int x = 0; x < 256; x++) {
        int gy = ms_win_ground(x);

        /* 坡顶亮脊线 */
        ms_wpx(o, x, gy, (x > 140) ? 3 : 2);
        ms_wpx(o, x, gy + 1, 2);

        /* 坡体：受光面稍亮，随深度衰减，Bayer 抖动过渡 */
        int boost = (x > 140) ? 35 : 0;
        for (int y = gy + 2; y < 64; y++) {
            int depth = y - gy;
            int val100 = 200 + boost - depth * 13;
            if (val100 < 15) {
                val100 = 15;
            }
            ms_wdither(o, x, y, val100);
        }
    }

    /* 坡面小石子 */
    ms_wpx(o, 166, ms_win_ground(166) + 5, 3);
    ms_wpx(o, 167, ms_win_ground(167) + 5, 2);
    ms_wpx(o, 216, ms_win_ground(216) + 6, 3);
    ms_wpx(o, 126, ms_win_ground(126) + 4, 2);

    /* 随风轻摆的草丛 */
    for (int i = 0; i < 9; i++) {
        int gx = tuft[i];
        int gy = ms_win_ground(gx);
        int idx = p2 - (gx * 51) / 100;      /* phase*2 - gx*0.05 */
        int sway100 = (MS_SIN(idx) * 110) / 1000;
        int sway = (sway100 >= 0) ? ((sway100 + 50) / 100) : ((sway100 - 50) / 100);

        ms_wline(o, gx, gy - 1, gx + sway, gy - 3, 2);
        ms_wline(o, gx + 2, gy - 1, gx + 2 + sway, gy - 2, 1);
    }

    /* 坡地左侧一颗已安全挖出的复古地雷（x=148） */
    int mx = 148;
    int my = ms_win_ground(mx) - 2;
    ms_wcircle(o, mx, my, 2, 1);
    ms_wpx(o, mx - 1, my - 1, 3);
    ms_wpx(o, mx - 3, my, 2);
    ms_wpx(o, mx + 3, my, 2);
    ms_wpx(o, mx, my - 3, 2);
    ms_wpx(o, mx - 2, my - 2, 1);
    ms_wpx(o, mx + 2, my - 2, 1);
}

/* ---- 5.4 排雷小人与铁锹（坡顶 x=178，约 24px 高） ---- */
static void ms_win_sapper(oled1322_t *o, int f)
{
    const int cx = 178;
    int foot_y = ms_win_ground(cx);
    int p2 = (f * 128) / MS_WIN_FRAMES;
    int breath = (MS_SIN(p2) > 450) ? -1 : 0;

    /* 接地阴影 */
    ms_wline(o, cx - 5, foot_y, cx + 6, foot_y, 0);

    /* 1. 双腿与军靴 */
    ms_wrect(o, cx - 3, foot_y - 6, 2, 6, 1);
    ms_wrect(o, cx + 1, foot_y - 6, 2, 6, 2);
    ms_wrect(o, cx - 4, foot_y - 1, 3, 2, 2);
    ms_wrect(o, cx + 1, foot_y - 1, 3, 2, 3);

    /* 2. 躯干与防爆背心 */
    int top = foot_y - 14 + breath;
    ms_wrect(o, cx - 4, top, 8, 8, 2);
    ms_wrect(o, cx - 4, top, 2, 8, 1);
    ms_wline(o, cx - 4, top + 6, cx + 3, top + 6, 3);
    ms_wline(o, cx - 2, top + 0, cx + 2, top + 5, 3);

    /* 3. 颈巾尾端：phase*3 */
    int p3 = (f * 192) / MS_WIN_FRAMES;
    int sw1 = (MS_SIN(p3) * 10) / 1000;                  /* sin(phase*3) * 1.0 */
    int sw2 = (MS_SIN(p3 - 9) * 14) / 1000;              /* sin(phase*3-0.9)*1.4 */
    sw1 = (sw1 >= 0) ? ((sw1 + 5) / 10) : ((sw1 - 5) / 10);
    sw2 = (sw2 >= 0) ? ((sw2 + 5) / 10) : ((sw2 - 5) / 10);

    ms_wpx(o, cx + 4, top, 3);
    ms_wpx(o, cx + 5, top + sw1, 3);
    ms_wpx(o, cx + 6, top + sw1, 2);
    ms_wpx(o, cx + 7, top + sw2, 2);
    ms_wpx(o, cx + 8, top + sw2, 1);

    /* 4. 头部与头盔 */
    int hy = top - 5;
    ms_wrect(o, cx - 2, hy + 1, 5, 4, 2);
    ms_wpx(o, cx + 2, hy + 2, 3);
    ms_wrect(o, cx - 4, hy - 2, 9, 3, 2);
    ms_wline(o, cx - 3, hy - 3, cx + 3, hy - 3, 3);
    ms_wline(o, cx - 3, hy - 2, cx + 1, hy - 2, 3);
    ms_wline(o, cx - 5, hy, cx + 5, hy, 3);

    /* 5. 手臂：左手叉腰，右手握锹柄 */
    ms_wline(o, cx - 4, top + 1, cx - 6, top + 4, 2);
    ms_wline(o, cx - 6, top + 4, cx - 4, top + 6, 2);
    ms_wline(o, cx + 3, top + 2, cx + 8, top + 3, 2);
    ms_wpx(o, cx + 9, top + 3, 3);

    /* 6. 铁锹：斜插在身旁坡土里 */
    int sh_top_x = cx + 10;
    int sh_top_y = foot_y - 22 + breath;
    int sh_bot_x = cx + 8;
    int sh_bot_y = foot_y - 1;

    ms_wline(o, sh_top_x, sh_top_y + 2, sh_bot_x, sh_bot_y - 4, 2);
    ms_wline(o, sh_top_x - 2, sh_top_y, sh_top_x + 2, sh_top_y, 3);
    ms_wline(o, sh_top_x - 1, sh_top_y + 1, sh_top_x + 1, sh_top_y + 1, 2);
    ms_wrect(o, sh_bot_x - 2, sh_bot_y - 5, 5, 5, 2);
    ms_wline(o, sh_bot_x - 2, sh_bot_y - 5, sh_bot_x + 2, sh_bot_y - 5, 3);
    ms_wline(o, sh_bot_x + 2, sh_bot_y - 5, sh_bot_x + 2, sh_bot_y - 1, 3);
    ms_wline(o, sh_bot_x - 1, sh_bot_y, sh_bot_x + 1, sh_bot_y, 3);
}

/* ---- 5.5 随风飘扬的胜利旗帜（旗杆 x=206，旗面 28x14） ---- */
static void ms_win_flag(oled1322_t *o, int f)
{
    const int pole_x = 206;
    const int pole_top = 10;
    int pole_bot = ms_win_ground(pole_x) + 1;
    int flag_w = 28;
    int flag_h = 14;
    int flag_start_y = pole_top + 1;
    int wave = (f * 213) / 100;                          /* phase*2 → index(dx=0) */

    /* 旗杆 + 顶部金属球 + 底部土堆 */
    ms_wline(o, pole_x, pole_top, pole_x, pole_bot, 2);
    ms_wpx(o, pole_x, pole_top, 3);
    ms_wcircle(o, pole_x, pole_top - 1, 1, 3);
    ms_wline(o, pole_x - 2, pole_bot - 1, pole_x + 2, pole_bot - 1, 1);

    for (int dx = 1; dx <= flag_w; dx++) {
        int t100 = (dx * 100) / flag_w;
        int amp100 = (t100 * 26) / 100;                  /* 振幅 0 → 2.6px */
        int idx = (dx * 255) / 100 - wave;               /* dx*0.25 - phase*2 */
        int s = MS_SIN(idx);
        int dy100 = (s * amp100) / 1000;                 /* ±260 = ±2.6px */
        int dy = (dy100 >= 0) ? ((dy100 + 50) / 100) : ((dy100 - 50) / 100);

        int cloth = 2;
        int slope = MS_SIN(idx + 16);                     /* cos = sin+90° */
        if (slope > 350) {
            cloth = 3;
        } else if (slope < -400) {
            cloth = 1;
        }

        int top = flag_start_y + dy;
        int cur_h = flag_h - (t100 * 2) / 100;
        int bot = top + cur_h;

        for (int y = top; y <= bot; y++) {
            if (y == top) {
                ms_wpx(o, pole_x + dx, y, 3);
            } else if (y == bot) {
                ms_wpx(o, pole_x + dx, y, 1);
            } else {
                int rel = y - top;
                int in_emblem = (abs(dx - 11) + abs(rel - 6)) <= 2;
                ms_wpx(o, pole_x + dx, y, in_emblem ? 1 : cloth);
            }
        }
    }
}

void ms_win_frame(oled1322_t *o, int f)
{
    int fr = f % MS_WIN_FRAMES;

    /* 原稿 renderFrame 顺序：sky → text → hillside → flag → sapper */
    ms_win_sky(o, fr);
    ms_win_text(o, fr);
    ms_win_hillside(o, fr);
    ms_win_flag(o, fr);
    ms_win_sapper(o, fr);
}
/*
 * 收尾自检：
 * [x] 没直接读写上屏帧缓冲字节；没有 malloc/递归/float/task/delay
 * [x] render_epd / render_oled 全量重画
 * [x] 首击安全（首翻格与 8 邻域无雷）+ 重排时清旧旗
 * [x] 0 格扩散用迭代队列（固定 252 字节栈数组），不是递归
 * [x] D514 光标搬到上屏：未翻开黑格内嵌 2px 白框，已翻开白格用四角 L 标（整圈框会压 24px 数字字头）
 * [x] 上屏 28x9 格 27：x 18..773 / y 14..256，全在 12..259 安全区内，左右各留 6、上下各留 2/3
 * [x] 结束态吞键，只认 Enter 重开；动画期间同样吞键
 * [x] 动画全部整数定点（无 float/无 malloc），RNG 用 Mulberry32 复现同一场爆炸
 */