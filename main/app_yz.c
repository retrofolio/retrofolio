#include "app_yz.h"
#include "app_yz_over.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "game_draw.h"
#include "mic_capture.h"
#include "oled_view.h"
#include "rng.h"

static const char *TAG = "app_yz";

#define YZ_SAVE_PATH      "/sdcard/yz_hi.sav"
#define YZ_SAVE_VER       1U
#define YZ_CAT_COUNT      13
#define YZ_LEFT_ROWS      6   /* 0..5: 一点..六点 */
#define YZ_RIGHT_ROWS     7   /* 0..6: 三条..全选 */
#define YZ_DICE_COUNT     5
#define YZ_ROLL_ANIM_MS   600U
#define YZ_UPPER_BONUS_TH 63
#define YZ_UPPER_BONUS    35

#pragma pack(push, 1)
typedef struct {
    char     magic[4]; /* "YZH1" */
    uint16_t ver;      /* 1 */
    int32_t  hi;
    int32_t  games;
} yz_save_t;
#pragma pack(pop)

typedef struct {
    bool     active;
    bool     game_over;
    bool     new_record; /* D530：本局破了纪录（结算页标题与下屏徽章都看它） */
    bool     intro;      /* D512：进场介绍页，只认空格继续 */
    bool     epd_dirty;
    bool     oled_dirty;

    uint32_t now_ms;

    uint8_t  round;                    /* 1..13 */
    uint8_t  rolls_left;               /* 0..3 */
    uint8_t  dice[YZ_DICE_COUNT];      /* 最终点数 1..6 */
    uint8_t  disp_dice[YZ_DICE_COUNT]; /* 动画显示点数 1..6 */
    bool     locked[YZ_DICE_COUNT];
    uint32_t roll_until_ms[YZ_DICE_COUNT];

    uint8_t  cur_col;                  /* 0=左列, 1=右列 */
    uint8_t  cur_row;                  /* 左列 0..5, 右列 0..6 */

    bool     filled[YZ_CAT_COUNT];
    int16_t  scores[YZ_CAT_COUNT];
    uint8_t  filled_count;

    int32_t  hi_score;
    int32_t  games_played;
} yz_state_t;

static yz_state_t s_yz;
/* 最高分档是否读成功：SD 没挂/文件缺时置 false，退出时不写回，避免用 0 覆盖真纪录。 */
static bool s_hi_loaded;

/* 上屏 24px 字宽预算：左列 358px(x=16..384 内边距各10), 右列 368px(x=408..776 内边距各10) */
/* 下表每项宽度按 中文=28px, ASCII=14px 计算 */
static const char *const s_left_names[YZ_LEFT_ROWS + 1] = {
    "一点",     /* 56px <= 358px */
    "二点",     /* 56px <= 358px */
    "三点",     /* 56px <= 358px */
    "四点",     /* 56px <= 358px */
    "五点",     /* 56px <= 358px */
    "六点",     /* 56px <= 358px */
    "上区小计"  /* 112px <= 358px */
};

static const char *const s_right_names[YZ_RIGHT_ROWS + 1] = {
    "三条",     /* 56px <= 368px */
    "四条",     /* 56px <= 368px */
    "葫芦",     /* 56px <= 368px */
    "小顺",     /* 56px <= 368px */
    "大顺",     /* 56px <= 368px */
    "快艇",     /* 56px <= 368px */
    "全选",     /* 56px <= 368px */
    "总计"      /* 56px <= 368px */
};

/* ---------------- 内部工具函数 ---------------- */

static uint32_t yz_now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000LL);
}

/* D525：骰子点数改走随机池（rng.c）。
   池子的取数口 rng_u32() 每次都重新混一遍 esp_random()（S3 片上 TRNG）与
   微秒时间，取模用 rng_below 的拒绝采样抹掉 6 的取模偏差；
   掷骰与进场时另外把麦克风底噪 (mic_capture_noise32) 掺进池子，
   所以每一掷的来源是「硬件 TRNG + 环境声底噪 + 按键时刻」三路。 */
static uint8_t yz_rand_die(void)
{
    return (uint8_t)(rng_below(6U) + 1U);
}

static int yz_cursor_cat(uint8_t col, uint8_t row)
{
    if (col == 0U) {
        return (int)row; /* 0..5 */
    }
    return YZ_LEFT_ROWS + (int)row; /* 6..12 */
}

/* D507：光标只在"还没记分的项"之间走。
   依据：记完一项光标原地不动，那一格反白仍亮着，看着像还能按 Enter，
   按了却没反应（filled 保护），手感就是"卡住"。所以记分后自动前进，
   上下/切列也只落在空格上。 */
static int yz_col_rows(uint8_t col)
{
    return (col == 0U) ? YZ_LEFT_ROWS : YZ_RIGHT_ROWS;
}

static bool yz_row_free(uint8_t col, uint8_t row)
{
    return !s_yz.filled[yz_cursor_cat(col, row)];
}

/* 在 col 内从 start_row 起按 dir(+1/-1) 找最近的未填行；返回 -1 = 该方向没有。 */
static int yz_scan_row(uint8_t col, int start_row, int dir)
{
    const int n = yz_col_rows(col);
    for (int r = start_row; r >= 0 && r < n; r += dir) {
        if (yz_row_free(col, (uint8_t)r)) {
            return r;
        }
    }
    return -1;
}

/* D529：把光标整排挪到另一排（0 = 上排 6 个骰面，1 = 下排 7 项），
   在该排里挑离原行号最近的可选项；目标排已填满则原地不动。 */
static void yz_switch_col(uint8_t ncol)
{
    if (ncol == s_yz.cur_col) {
        return;
    }
    int r = yz_scan_row(ncol, (int)s_yz.cur_row, 1);
    if (r < 0) {
        r = yz_scan_row(ncol, (int)s_yz.cur_row - 1, -1);
    }
    if (r < 0) {
        r = yz_scan_row(ncol, 0, 1);
    }
    if (r < 0) {
        return; /* 目标排已全填：不切，免得光标停在已填项上 */
    }
    s_yz.cur_col = ncol;
    s_yz.cur_row = (uint8_t)r;
    s_yz.epd_dirty = true;
}

/* 记分后把光标推到下一个未填项（按 0..12 的表格顺序循环）；全填满则原地。 */
static void yz_cursor_to_next(int from_cat)
{
    for (int k = 1; k <= YZ_CAT_COUNT; k++) {
        const int c = (from_cat + k) % YZ_CAT_COUNT;
        if (!s_yz.filled[c]) {
            s_yz.cur_col = (c < YZ_LEFT_ROWS) ? 0U : 1U;
            s_yz.cur_row = (uint8_t)((c < YZ_LEFT_ROWS) ? c : (c - YZ_LEFT_ROWS));
            return;
        }
    }
}

static int yz_calc_score(int cat, const uint8_t dice[YZ_DICE_COUNT])
{
    int cnt[7] = {0, 0, 0, 0, 0, 0, 0};
    int sum = 0;
    uint8_t mask = 0U;

    for (int i = 0; i < YZ_DICE_COUNT; i++) {
        uint8_t v = dice[i];
        if (v >= 1U && v <= 6U) {
            cnt[v]++;
            sum += (int)v;
            mask |= (uint8_t)(1U << (v - 1U));
        }
    }

    if (cat >= 0 && cat <= 5) {
        int face = cat + 1;
        return cnt[face] * face;
    }

    int max_cnt = 0;
    bool has3 = false;
    bool has2 = false;
    for (int f = 1; f <= 6; f++) {
        if (cnt[f] > max_cnt) {
            max_cnt = cnt[f];
        }
        if (cnt[f] == 3) {
            has3 = true;
        }
        if (cnt[f] == 2) {
            has2 = true;
        }
    }

    switch (cat) {
    case 6: /* 三条 */
        return (max_cnt >= 3) ? sum : 0;
    case 7: /* 四条 */
        return (max_cnt >= 4) ? sum : 0;
    case 8: /* 葫芦：严格 3+2 结构 */
        return (has3 && has2) ? 25 : 0;
    case 9: /* 小顺：1-4 / 2-5 / 3-6 */
        return (((mask & 0x0FU) == 0x0FU) ||
                ((mask & 0x1EU) == 0x1EU) ||
                ((mask & 0x3CU) == 0x3CU)) ? 30 : 0;
    case 10: /* 大顺：1-5 / 2-6 */
        return (((mask & 0x1FU) == 0x1FU) ||
                ((mask & 0x3EU) == 0x3EU)) ? 40 : 0;
    case 11: /* 快艇 */
        return (max_cnt == 5) ? 50 : 0;
    case 12: /* 全选 */
        return sum;
    default:
        return 0;
    }
}

static int yz_upper_subtotal(void)
{
    int sum = 0;
    for (int i = 0; i < YZ_LEFT_ROWS; i++) {
        if (s_yz.filled[i]) {
            sum += (int)s_yz.scores[i];
        }
    }
    if (sum >= YZ_UPPER_BONUS_TH) {
        sum += YZ_UPPER_BONUS;
    }
    return sum;
}

static int yz_total_score(void)
{
    int total = yz_upper_subtotal();
    for (int i = YZ_LEFT_ROWS; i < YZ_CAT_COUNT; i++) {
        if (s_yz.filled[i]) {
            total += (int)s_yz.scores[i];
        }
    }
    return total;
}

static void yz_start_round(void)
{
    s_yz.rolls_left = 3U;
    for (int i = 0; i < YZ_DICE_COUNT; i++) {
        s_yz.locked[i] = false;
        /* D529：待投掷态一律置 0（无效点数），下屏画「待掷」形态。
           原来这里先随机出一组真骰值，进新一轮时下屏立刻显示五个确定点数——
           玩家等于白看一次结果，观感上每轮变成 4 次投掷机会。 */
        s_yz.dice[i] = 0U;
        s_yz.disp_dice[i] = 0U;
        s_yz.roll_until_ms[i] = 0U;
    }
    s_yz.oled_dirty = true;
}

static void yz_reset_game(void)
{
    s_yz.game_over = false;
    s_yz.new_record = false;
    s_yz.round = 1U;
    s_yz.cur_col = 0U;
    s_yz.cur_row = 0U;
    s_yz.filled_count = 0U;
    memset(s_yz.filled, 0, sizeof(s_yz.filled));
    memset(s_yz.scores, 0, sizeof(s_yz.scores));

    yz_start_round();
    s_yz.epd_dirty = true;
    s_yz.oled_dirty = true;
}

static void yz_save_hi(void)
{
    /* 从没读成功过、本次也没刷出新纪录 → 不写，免得把 SD 上的真纪录覆盖成 0。 */
    if (!s_hi_loaded && s_yz.hi_score <= 0) {
        return;
    }
    yz_save_t sav;
    sav.magic[0] = 'Y';
    sav.magic[1] = 'Z';
    sav.magic[2] = 'H';
    sav.magic[3] = '1';
    sav.ver = YZ_SAVE_VER;
    sav.hi = s_yz.hi_score;
    sav.games = s_yz.games_played;

    FILE *fp = fopen(YZ_SAVE_PATH, "wb");
    if (fp == NULL) {
        return;
    }
    (void)fwrite(&sav, sizeof(sav), 1U, fp);
    (void)fclose(fp);
}

static void yz_draw_die_oled(oled1322_t *o, int x, int y, uint8_t val, bool locked)
{
    /* D529：待投掷态（val = 0）走虚线空心框 + 中心问号，与已出点数明显区分。
       这一组点数不参与计分，玩家能一眼看出「还没掷」。 */
    if (val < 1U || val > 6U) {
        for (int k = 0; k < 26; k += 4) {
            oled1322_fill_rect(o, x + k, y, x + k + 1, y, 0x08U);
            oled1322_fill_rect(o, x + k, y + 25, x + k + 1, y + 25, 0x08U);
            oled1322_fill_rect(o, x, y + k, x, y + k + 1, 0x08U);
            oled1322_fill_rect(o, x + 25, y + k, x + 25, y + k + 1, 0x08U);
        }
        static const uint8_t qm[7] = {
            0x0EU, /* .###. */
            0x11U, /* #...# */
            0x01U, /* ....# */
            0x02U, /* ...#. */
            0x04U, /* ..#.. */
            0x00U, /* ..... */
            0x04U  /* ..#.. */
        };
        for (int r = 0; r < 7; r++) {
            for (int c = 0; c < 5; c++) {
                if ((qm[r] & (uint8_t)(1U << (4 - c))) != 0U) {
                    oled1322_pixel(o, x + 10 + c, y + 9 + r, 0x0FU);
                }
            }
        }
        return;
    }

    /* D512：骰子从 32px 收到 26px，给下面的 1-5 编号和提示行腾高度。
       D530：编号从骰子下面挪到上面，骰子整体下移到 y=16..41。
       锁定态不再用「框上 2px 短横」（上面已经没有空位），改成整格反白——
       白底黑点，和上屏光标格同一套方言，26px 内一眼分得出哪几颗锁住了。 */
    if (locked) {
        oled1322_fill_rect(o, x, y, x + 25, y + 25, 0x0FU);
    } else {
        oled1322_fill_rect(o, x, y, x + 25, y, 0x0FU);
        oled1322_fill_rect(o, x, y + 25, x + 25, y + 25, 0x0FU);
        oled1322_fill_rect(o, x, y, x, y + 25, 0x0FU);
        oled1322_fill_rect(o, x + 25, y, x + 25, y + 25, 0x0FU);
    }
    const uint8_t pip_gray = locked ? 0x00U : 0x0FU;

    /* 3x3 实心点数：中心相对坐标 {5,13,21} x {5,13,21}，块 [cx-1..cx+1, cy-1..cy+1] */
    static const int8_t pip_pos[6][6][2] = {
        { {13, 13}, {-1, -1}, {-1, -1}, {-1, -1}, {-1, -1}, {-1, -1} }, /* 1 */
        { { 5,  5}, {21, 21}, {-1, -1}, {-1, -1}, {-1, -1}, {-1, -1} }, /* 2 */
        { { 5,  5}, {13, 13}, {21, 21}, {-1, -1}, {-1, -1}, {-1, -1} }, /* 3 */
        { { 5,  5}, {21,  5}, { 5, 21}, {21, 21}, {-1, -1}, {-1, -1} }, /* 4 */
        { { 5,  5}, {21,  5}, {13, 13}, { 5, 21}, {21, 21}, {-1, -1} }, /* 5 */
        { { 5,  5}, {21,  5}, { 5, 13}, {21, 13}, { 5, 21}, {21, 21} }  /* 6 */
    };

    if (val >= 1U && val <= 6U) {
        for (int p = 0; p < 6; p++) {
            int cx = (int)pip_pos[val - 1U][p][0];
            int cy = (int)pip_pos[val - 1U][p][1];
            if (cx < 0) {
                break;
            }
            oled1322_fill_rect(o, x + cx - 2, y + cy - 2, x + cx + 1, y + cy + 1, pip_gray);
        }
    }
}

/* ---------------- 对外契约函数（9 个） ---------------- */

void yz_init(void)
{
    memset(&s_yz, 0, sizeof(s_yz));
    s_hi_loaded = false;

    FILE *fp = fopen(YZ_SAVE_PATH, "rb");
    if (fp != NULL) {
        yz_save_t sav;
        size_t n = fread(&sav, sizeof(sav), 1U, fp);
        (void)fclose(fp);
        if (n == 1U &&
            sav.magic[0] == 'Y' && sav.magic[1] == 'Z' &&
            sav.magic[2] == 'H' && sav.magic[3] == '1' &&
            sav.ver == YZ_SAVE_VER &&
            sav.hi >= 0 && sav.games >= 0) {
            s_yz.hi_score = sav.hi;
            s_yz.games_played = sav.games;
            s_hi_loaded = true;
        }
    }

    ESP_LOGI(TAG, "init hi=%ld games=%ld loaded=%d",
             (long)s_yz.hi_score, (long)s_yz.games_played, (int)s_hi_loaded);
}

bool yz_active(void)
{
    return s_yz.active;
}

void yz_enter(void)
{
    /* D525：进场先把两路物理熵拌进随机池——麦克风底噪 + 按键那一刻的微秒时刻。 */
    rng_add_entropy(mic_capture_noise32());
    rng_add_entropy(yz_now_ms() ^ (uint32_t)esp_timer_get_time());
    s_yz.now_ms = yz_now_ms();
    s_yz.active = true;
    s_yz.intro = true;      /* D512：每次进场先给一页玩法说明 */
    yz_reset_game();
    ESP_LOGI(TAG, "enter");
}

void yz_exit(void)
{
    if (!s_yz.active) {
        return;
    }
    s_yz.active = false;
    yz_save_hi();
    ESP_LOGI(TAG, "exit hi=%ld", (long)s_yz.hi_score);
}

bool yz_key(const kb_event_t *ev)
{
    if (!s_yz.active || ev == NULL) {
        return false;
    }

    if (ev->action == KB_ACT_ESC) {
        yz_exit();
        return true;
    }

    /* D512：介绍页只认空格继续，其余键一律吞掉——否则方向键会在背后偷偷挪计分光标，
       玩家一按空格进场就发现光标跑到别处了。 */
    if (s_yz.intro) {
        if (ev->action == KB_ACT_TYPE && ev->ch == ' ') {
            s_yz.intro = false;
            s_yz.epd_dirty = true;
            s_yz.oled_dirty = true;
        }
        return true;
    }

    if (s_yz.game_over) {
        /* 结束态吞掉所有键：只认 Enter 再来一局，其余键不给上层拿去翻页。 */
        if (ev->action == KB_ACT_NEWLINE) {
            yz_reset_game();
        }
        return true;
    }

    if (ev->action == KB_ACT_TYPE) {
        if (ev->ch == ' ') {
            if (s_yz.rolls_left > 0U) {
                uint32_t now = yz_now_ms();
                /* D525：这一掷先采一次麦克风底噪拌进池子，再取点数——
                   同一台机器、同一局、连按同一颗键，点数也不会复现。 */
                rng_add_entropy(mic_capture_noise32());
                s_yz.now_ms = now;
                s_yz.rolls_left--;
                for (int i = 0; i < YZ_DICE_COUNT; i++) {
                    if (!s_yz.locked[i]) {
                        s_yz.dice[i] = yz_rand_die();
                        s_yz.disp_dice[i] = yz_rand_die();
                        s_yz.roll_until_ms[i] = now + YZ_ROLL_ANIM_MS;
                    }
                }
                s_yz.epd_dirty = true;
                s_yz.oled_dirty = true;
            }
            return true;
        }
        if (ev->ch >= '1' && ev->ch <= '5') {
            int idx = (int)(ev->ch - '1');
            s_yz.locked[idx] = !s_yz.locked[idx];
            s_yz.oled_dirty = true;
            return true;
        }
        return false;
    }

    /* D529：上下键 = 在上下两排之间切换（UP 去上排、DOWN 去下排，到头不再动），
       左右键 = 在当排里左右挪一格，Tab 仍保留为「切排」。
       原来上下键在排内上下走、左右键不响应，与横排图标的视觉方向相反。 */
    if (ev->action == KB_ACT_LEFT || ev->action == KB_ACT_RIGHT) {
        const int dir = (ev->action == KB_ACT_LEFT) ? -1 : 1;
        const int r = yz_scan_row(s_yz.cur_col, (int)s_yz.cur_row + dir, dir);
        if (r >= 0) {
            s_yz.cur_row = (uint8_t)r;
            s_yz.epd_dirty = true;
        }
        return true;
    }

    if (ev->action == KB_ACT_UP) {
        yz_switch_col(0U);
        return true;
    }

    if (ev->action == KB_ACT_DOWN) {
        yz_switch_col(1U);
        return true;
    }

    if (ev->action == KB_ACT_TAB) {
        yz_switch_col((s_yz.cur_col == 0U) ? 1U : 0U);
        return true;
    }

    if (ev->action == KB_ACT_NEWLINE) {
        int cat = yz_cursor_cat(s_yz.cur_col, s_yz.cur_row);
        if (!s_yz.filled[cat] && s_yz.rolls_left < 3U) {
            s_yz.scores[cat] = (int16_t)yz_calc_score(cat, s_yz.dice);
            s_yz.filled[cat] = true;
            s_yz.filled_count++;

            if (s_yz.filled_count >= YZ_CAT_COUNT) {
                s_yz.game_over = true;
                int total = yz_total_score();
                /* D530：先判纪录再更新最高分——更新后 total == hi，判不出来。 */
                s_yz.new_record = (total > s_yz.hi_score && total > 0);
                if (total > s_yz.hi_score) {
                    s_yz.hi_score = total;
                    s_hi_loaded = true;   /* 刷出新纪录：退出时一定要落盘 */
                }
                s_yz.games_played++;
                s_hi_loaded = true;
                /* D507：一局落一次盘。原先只在 Esc 退出时写，玩家直接断电/升级/
                   待机断电，破的纪录就白破了（实测 OTA 重启后回到"最高 0"）。 */
                yz_save_hi();
                s_yz.oled_dirty = true;
            } else {
                s_yz.round++;
                yz_start_round();
                yz_cursor_to_next(cat); /* 光标跟着走到下一个空格 */
            }
            s_yz.epd_dirty = true;
        }
        return true;
    }

    return false;
}

bool yz_tick(uint32_t now_ms)
{
    if (!s_yz.active) {
        return false;
    }

    s_yz.now_ms = now_ms;
    bool need_redraw = s_yz.oled_dirty;
    s_yz.oled_dirty = false;

    /* D530：结算动画按时间基准取帧号（30fps），帧号变了才重绘推屏——
       与游戏二级页篝火同一个节拍口径，装饰任务 20ms 一拍时约一半拍空转。 */
    if (s_yz.game_over) {
        static int s_over_frame = -1;
        const int f = yz_over_frame_from_ms(now_ms);
        if (f != s_over_frame) {
            s_over_frame = f;
            need_redraw = true;
        }
        return need_redraw;
    }

    /* D512：介绍页期间不跑掷骰动画——下屏根本不显示骰子，抖点只是白刷 OLED。 */
    if (!s_yz.game_over && !s_yz.intro) {
        for (int i = 0; i < YZ_DICE_COUNT; i++) {
            if (s_yz.roll_until_ms[i] != 0U) {
                if ((int32_t)(now_ms - s_yz.roll_until_ms[i]) >= 0) {
                    s_yz.disp_dice[i] = s_yz.dice[i];
                    s_yz.roll_until_ms[i] = 0U;
                } else {
                    s_yz.disp_dice[i] = yz_rand_die();
                }
                need_redraw = true;
            }
        }
    }

    return need_redraw;
}

/* ============ 上屏计分图标（D524，全部程序化，无位图数组） ============
   33x33 格内作画，13 项各一枚：1..6 点直接画骰面，其余用几何隐喻。
   全部走 gd_* 原语，反白格子里传 ink=false 重画即成白图。 */

#define YZ_IC_SZ 40

/* n 个同尺寸实心块居中横排：三条 / 四条 / 快艇 */
static void yz_icon_row(uint8_t *fb, int x, int y, int n, int blk, int gap, bool ink)
{
    const int total = n * blk + (n - 1) * gap;
    const int sx = x + (YZ_IC_SZ - total) / 2;
    const int by = y + (YZ_IC_SZ - blk) / 2;
    for (int i = 0; i < n; i++) {
        const int bx = sx + i * (blk + gap);
        gd_rect(fb, bx, by, bx + blk - 1, by + blk - 1, ink);
    }
}

/* 骰面：2px 方框 + 8px 点阵（点径:框宽 = 1:5，真骰子比例；左右各距框 5px） */
static void yz_icon_die(uint8_t *fb, int x, int y, int face, bool ink)
{
    gd_frame(fb, x, y, x + YZ_IC_SZ - 1, y + YZ_IC_SZ - 1, ink);
    gd_frame(fb, x + 1, y + 1, x + YZ_IC_SZ - 2, y + YZ_IC_SZ - 2, ink);

    const int L = x + 5, C = x + 16, R = x + 27;
    const int T = y + 5, M = y + 16, B = y + 27;

    switch (face) {
    case 1:
        gd_rect(fb, C, M, C + 7, M + 7, ink);
        break;
    case 2:
        gd_rect(fb, L, T, L + 7, T + 7, ink);
        gd_rect(fb, R, B, R + 7, B + 7, ink);
        break;
    case 3:
        gd_rect(fb, L, T, L + 7, T + 7, ink);
        gd_rect(fb, C, M, C + 7, M + 7, ink);
        gd_rect(fb, R, B, R + 7, B + 7, ink);
        break;
    case 4:
        gd_rect(fb, L, T, L + 7, T + 7, ink);
        gd_rect(fb, R, T, R + 7, T + 7, ink);
        gd_rect(fb, L, B, L + 7, B + 7, ink);
        gd_rect(fb, R, B, R + 7, B + 7, ink);
        break;
    case 5:
        gd_rect(fb, L, T, L + 7, T + 7, ink);
        gd_rect(fb, R, T, R + 7, T + 7, ink);
        gd_rect(fb, C, M, C + 7, M + 7, ink);
        gd_rect(fb, L, B, L + 7, B + 7, ink);
        gd_rect(fb, R, B, R + 7, B + 7, ink);
        break;
    default: /* 6 */
        gd_rect(fb, L, T, L + 7, T + 7, ink);
        gd_rect(fb, R, T, R + 7, T + 7, ink);
        gd_rect(fb, L, M, L + 7, M + 7, ink);
        gd_rect(fb, R, M, R + 7, M + 7, ink);
        gd_rect(fb, L, B, L + 7, B + 7, ink);
        gd_rect(fb, R, B, R + 7, B + 7, ink);
        break;
    }
}

/* 葫芦：上排 3 个 + 下排 2 个（严格 3+2 结构的图形化），上下各距边 7px */
static void yz_icon_house(uint8_t *fb, int x, int y, bool ink)
{
    const int blk = 8, gap = 3;
    const int sx = x + (YZ_IC_SZ - (3 * blk + 2 * gap)) / 2;
    const int bx = x + (YZ_IC_SZ - (2 * blk + gap)) / 2;
    for (int i = 0; i < 3; i++) {
        const int px = sx + i * (blk + gap);
        gd_rect(fb, px, y + 7, px + blk - 1, y + 7 + blk - 1, ink);
    }
    for (int i = 0; i < 2; i++) {
        const int px = bx + i * (blk + gap);
        gd_rect(fb, px, y + 25, px + blk - 1, y + 25 + blk - 1, ink);
    }
}

/* 顺子：阶梯柱，底边对齐 y+34，柱高逐级 +5~7（小顺 4 柱 / 大顺 5 柱） */
static void yz_icon_stairs(uint8_t *fb, int x, int y, int n, bool ink)
{
    const int bw = (n == 4) ? 6 : 5;
    const int gap = (n == 4) ? 4 : 3;
    const int total = n * bw + (n - 1) * gap;
    const int sx = x + (YZ_IC_SZ - total) / 2;
    const int base = y + 34;
    for (int i = 0; i < n; i++) {
        const int h = (n == 4) ? (6 + i * 7) : (5 + i * 6);
        const int bx = sx + i * (bw + gap);
        gd_rect(fb, bx, base - h, bx + bw - 1, base, ink);
    }
}

/* 全选：散落的 6 个点（Chance = 任意组合） */
static void yz_icon_chance(uint8_t *fb, int x, int y, bool ink)
{
    static const int8_t pts[6][2] = {
        {3, 4}, {25, 3}, {14, 14}, {30, 17}, {5, 26}, {22, 28}
    };
    for (int i = 0; i < 6; i++) {
        gd_rect(fb, x + pts[i][0], y + pts[i][1],
                x + pts[i][0] + 5, y + pts[i][1] + 5, ink);
    }
}

/* D527：未记分项的两条短横改自绘，不再交给 '-' 字符。
   ASCII '-' 的 ascii_dy_for() 是 -7（D403 为让天气「12-20」抬到字格中线），
   而 draw_glyph 每画一个字符都会把整块 14x24 字格的**非墨点写成白**（覆盖旧内容用），
   于是画 "--" 时的清除区整体上溢 7px：y=224 的分数行会清掉 217..240，正好把
   上一行汉字擦掉一截（「三」「四」的底横、「点」的四点底左边两点）。
   自绘横线只落墨、不填底，与 '-' 字形同口径：墨在 y+11..y+12，两段各 10px 宽。 */
static void yz_draw_dashes(uint8_t *fb, int cx, int y, bool ink)
{
    gd_rect(fb, cx - 14, y + 11, cx - 5, y + 12, ink);
    gd_rect(fb, cx, y + 11, cx + 9, y + 12, ink);
}

/* cat: 0..5 骰面, 6 三条, 7 四条, 8 葫芦, 9 小顺, 10 大顺, 11 快艇,
        12 全选, 13 上区小计(+), 14 总计(=) */
static void yz_icon_cat(uint8_t *fb, int x, int y, int cat, bool ink)
{
    if (cat >= 0 && cat <= 5) {
        yz_icon_die(fb, x, y, cat + 1, ink);
        return;
    }
    switch (cat) {
    case 6:  yz_icon_row(fb, x, y, 3, 8, 6, ink); break;
    case 7:  yz_icon_row(fb, x, y, 4, 8, 2, ink); break;
    case 8:  yz_icon_house(fb, x, y, ink); break;
    case 9:  yz_icon_stairs(fb, x, y, 4, ink); break;
    case 10: yz_icon_stairs(fb, x, y, 5, ink); break;
    case 11: yz_icon_row(fb, x, y, 5, 6, 2, ink); break;
    case 12: yz_icon_chance(fb, x, y, ink); break;
    case 13:
        gd_rect(fb, x + 7, y + 17, x + 32, y + 22, ink);
        gd_rect(fb, x + 17, y + 7, x + 22, y + 32, ink);
        break;
    default:
        gd_rect(fb, x + 7, y + 11, x + 32, y + 16, ink);
        gd_rect(fb, x + 7, y + 23, x + 32, y + 28, ink);
        break;
    }
}

void yz_render_epd(uint8_t *fb)
{
    char buf[32];

    /* D512：进场先给一页玩法说明。
       D524：去掉屏底那行「空格 继续」——下屏已有「按空格开始」，上屏重复一遍只是脏。
       D529：四句散文改成「标签 + 说明」两栏表（标签右对齐到 x=196、说明从 x=216 起），
       逐行对齐后一眼能扫到关键信息；文案也按新键位与待掷态改写。 */
    if (s_yz.intro) {
        static const char *const labs[5] = { "玩法", "掷骰", "锁骰", "记分", "结束" };
        static const char *const desc[5] = {
            "13 轮，每轮最多掷 3 次",
            "空格键掷，最多掷 3 次",
            "1-5 锁住要留的骰子，再掷只滚没锁的",
            "左右键选项、上下键换排，Enter 写入得分",
            "13 项填满即结束，总分越高越好"
        };
        gd_text_c(fb, 396, 32, "快艇骰子", true);
        gd_line_h(fb, 236, 556, 76, true);
        for (int i = 0; i < 5; i++) {
            const int y = 96 + i * 32;
            gd_text_r(fb, 196, y, labs[i], true);
            gd_text(fb, 216, y, desc[i], true);
        }
        return;
    }

    /* D512：顶栏去掉「快艇骰子」标题，最高分靠左、轮次靠右并加粗横线分隔。
       下屏腾给骰子和大号编号后，剩余掷骰次数挪到这里居中显示。 */
    (void)snprintf(buf, sizeof(buf), "最高 %d", (int)s_yz.hi_score);
    gd_text(fb, 16, 6, buf, true);

    (void)snprintf(buf, sizeof(buf), "剩 %u 次", (unsigned)s_yz.rolls_left);
    gd_text_c(fb, 396, 6, buf, true);

    (void)snprintf(buf, sizeof(buf), "第 %u/13 轮", (unsigned)s_yz.round);
    gd_text_r(fb, 776, 6, buf, true);

    gd_line_h(fb, 16, 776, 34, true);

    /* D524：两列文字列表改成「横屏图标卡」网格。
       上区 6 个骰面 + 小计 = 7 格（格宽 104 / 间距 6）；
       下区 7 项 + 总计 = 8 格（格宽 92 / 间距 4）。
       两行都从 x=14 起、右端都收到 777，左右边缘严格对齐。
       每格三段：40x40 图标 / 名称 24px / 分数 24px。
       已记分与小计、总计格用双线框（= 已完成），光标格整块反白。
       D526：两行上下间距 4px → 10px（上区 38..141、下区 152..255）——
       原来上区底边 146 与下区顶边 150 只隔 4px，1bit 上像两条重叠的横线压在
       上区分数下面，光标块一落到下区更显顶字；现在两行各自成排、互不粘连。
       格内三段随之收紧到 +4 / +46 / +72（原 +4 / +50 / +77）。
       D528：上区格宽 104 收到 92、pitch 110 → 112，「小计」与「总计」追平到
       同一个矩形 686..777（宽 92）——原来小计 674..777 宽 104、总计 686..777 宽 92，
       右缘虽齐但左缘差 12px、宽度差 12px，两格看着不是同一号。现在上行 7 格与下行
       8 格同宽 92，只有间距不同（上行 20 / 下行 4），两行格内三段参数也统一成 +26/+46。 */
    for (int i = 0; i <= 6; i++) {
        /* 上区两种宽：6 个骰面格 108（比原来的 104 更宽，间距仍 4），
           小计格 92 与下区「总计」同尺寸、同位置（686..777）。 */
        const bool sub = (i == 6);
        const int gx    = sub ? 686 : (14 + i * 112);
        const int gwide = sub ? 91 : 107;
        const int iconx = sub ? (gx + 26) : (gx + 34);
        const int textx = sub ? (gx + 46) : (gx + 54);
        const int gy = 38;
        const bool filled = (!sub && s_yz.filled[i]);
        const bool sel = (!sub && !s_yz.game_over && s_yz.cur_col == 0U &&
                          s_yz.cur_row == (uint8_t)i && !filled);

        if (sel) {
            gd_rect(fb, gx, gy, gx + gwide, gy + 103, true);
        } else {
            gd_frame(fb, gx, gy, gx + gwide, gy + 103, true);
            if (filled || sub) {
                gd_frame(fb, gx + 1, gy + 1, gx + gwide - 1, gy + 102, true);
            }
        }
        const bool ink = !sel;

        yz_icon_cat(fb, iconx, gy + 4, sub ? 13 : i, ink);
        gd_text_c(fb, textx, gy + 46, sub ? "小计" : s_left_names[i], ink);

        bool dash = false;
        if (sub) {
            (void)snprintf(buf, sizeof(buf), "%d", yz_upper_subtotal());
        } else if (filled) {
            (void)snprintf(buf, sizeof(buf), "%d", (int)s_yz.scores[i]);
        } else if (sel && s_yz.rolls_left < 3U) {
            (void)snprintf(buf, sizeof(buf), "%d", yz_calc_score(i, s_yz.dice));
        } else {
            dash = true;
        }
        if (dash) {
            yz_draw_dashes(fb, gx + 46, gy + 72, ink);
        } else {
            gd_text_c(fb, gx + 46, gy + 72, buf, ink);
        }
    }

    for (int i = 0; i <= 7; i++) {
        const int gx = 14 + i * 96;
        const int gy = 152;
        const bool tot = (i == 7);
        const int cat = YZ_LEFT_ROWS + i;
        const bool filled = (!tot && s_yz.filled[cat]);
        const bool sel = (!tot && !s_yz.game_over && s_yz.cur_col == 1U &&
                          s_yz.cur_row == (uint8_t)i && !filled);

        if (sel) {
            gd_rect(fb, gx, gy, gx + 91, gy + 103, true);
        } else {
            gd_frame(fb, gx, gy, gx + 91, gy + 103, true);
            if (filled || tot) {
                gd_frame(fb, gx + 1, gy + 1, gx + 90, gy + 102, true);
            }
        }
        const bool ink = !sel;

        yz_icon_cat(fb, gx + 26, gy + 4, tot ? 14 : cat, ink);
        gd_text_c(fb, gx + 46, gy + 46, s_right_names[i], ink);

        bool dash = false;
        if (tot) {
            (void)snprintf(buf, sizeof(buf), "%d", yz_total_score());
        } else if (filled) {
            (void)snprintf(buf, sizeof(buf), "%d", (int)s_yz.scores[cat]);
        } else if (sel && s_yz.rolls_left < 3U) {
            (void)snprintf(buf, sizeof(buf), "%d", yz_calc_score(cat, s_yz.dice));
        } else {
            dash = true;
        }
        if (dash) {
            yz_draw_dashes(fb, gx + 46, gy + 72, ink);
        } else {
            gd_text_c(fb, gx + 46, gy + 72, buf, ink);
        }
    }

    if (s_yz.game_over) {
        /* D535：结算态整屏清白，去掉屏顶那一行「最高/剩 N 次/第 13/13 轮」——
           它是游戏中途的顶栏信息，结算页里「最高」已在框中重复，留着只是脏。
           结果框 266..525 / 70..202 的中心 136 正好是屏心（272/2），删掉顶栏后
           框与下方提示在整屏上是居中的，位置不用改。 */
        gd_clear(fb);
        gd_frame(fb, 266, 70, 525, 202, true);
        /* D530：破纪录时标题直接换字，和下屏的「新纪录」徽章同口径；
           按键提示从下屏挪到这里（下屏整块让给了结算动画）。 */
        gd_text_c(fb, 396, 88, s_yz.new_record ? "新纪录" : "本局结束", true);
        (void)snprintf(buf, sizeof(buf), "总分 %d", yz_total_score());
        gd_text_c(fb, 396, 124, buf, true);
        (void)snprintf(buf, sizeof(buf), "最高 %d", (int)s_yz.hi_score);
        gd_text_c(fb, 396, 160, buf, true);
        gd_text_c(fb, 396, 216, "回车再来一局   Esc 退出", true);
    }
}

void yz_render_oled(oled1322_t *o)
{
    /* D512：介绍页下屏只给一个开始提示 */
    if (s_yz.intro) {
        const char *l1 = "按空格开始";
        (void)oled_view_text((256 - oled_view_text_w(l1)) / 2, 14, l1, 0x0FU);
        const char *l2 = "Esc 退出";
        (void)oled_view_text((256 - oled_view_text_w(l2)) / 2, 34, l2, 0x0FU);
        return;
    }

    if (s_yz.game_over) {
        /* D530：结算画面整屏交给 app_yz_over.c（用户提供的 256x64 四级灰原稿：
           5 颗弹跳骰子 + 居中得分面板 + 破纪录徽章星芒，30fps / 120 帧无缝循环）。
           原来的「Enter 再来一局 / Esc 退出」两行字挪到上屏，下屏不再写字。 */
        yz_over_scene(o, yz_over_frame_from_ms(s_yz.now_ms),
                      (int32_t)yz_total_score(), s_yz.hi_score, s_yz.new_record);
        return;
    }

    /* D530：每颗骰子上方标 1..5（编号→骰子的对应关系比原来更直观），
       骰子随之下移到 y=16..41；锁定时编号走亮白、骰子整格反白。 */
    for (int i = 0; i < YZ_DICE_COUNT; i++) {
        const int dx = 43 + i * 36;

        char num[2];
        num[0] = (char)('1' + i);
        num[1] = '\0';
        (void)oled_view_text(dx + 9, 0, num, s_yz.locked[i] ? 0x0FU : 0x0AU);

        yz_draw_die_oled(o, dx, 16, s_yz.disp_dice[i], s_yz.locked[i]);
    }

    /* D529：键位改成「上下换排、左右选项」后提示行同步。
       宽度按 ASCII 10px / 中文 18px 算：
       "空格掷 1-5锁 上下换排 回车" = 54+10+48+10+72+10+36 = 240px <= 250px。
       （写 "Enter" 会到 254px 顶出 250px 预算，整行被 if 拦掉、屏上直接消失。） */
    const char *hint = "空格掷 1-5锁 上下换排 回车";
    if (oled_view_text_w(hint) <= 250) {
        (void)oled_view_text((256 - oled_view_text_w(hint)) / 2, 46, hint, 0x0FU);
    }
}

bool yz_take_epd_dirty(void)
{
    bool d = s_yz.epd_dirty;
    s_yz.epd_dirty = false;
    return d;
}

/*
 * 收尾自检：
 * [x] 没有任何一处直接读写帧缓冲字节（上屏全走 gd_*，下屏文字走 oled_view_text，图形走 oled1322_fill_rect）
 * [x] 没有 malloc / 递归 / float / 新增任务 / delay
 * [x] render_epd / render_oled 都是全量重画，不依赖上一帧
 * [x] 上屏只在内容真变化时置 dirty（注：因光标与候选分在上屏渲染，仅当光标实际发生移动时才置 dirty 且单 bool 自然合并，越界按键不置 dirty）
 * [x] 每行中文文案宽度都 <= 预算（已逐行标注并含 oled_view_text_w <= 250 自检）
 * [x] -Wall -Wextra -Werror 下无告警（无未使用变量/参数，显式类型转换）
 * [x] 13 项计分函数对经典边界用例算对（快艇 50、大顺 40、小顺 30、葫芦严格 3+2 记 25、三条/四条 0 或 5 颗之和）
 */
