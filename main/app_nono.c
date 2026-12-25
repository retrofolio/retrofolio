/* app_nono.c — 数织（Nonogram / Picross）10x10，12 关
 *
 * 由 Gemini 交付的 gemini-code-1797961961605.c 改写而来（D510）。
 * 与交付稿的差异全部集中在渲染与按键收口，算法/题库未动：
 *   ① 垂直布局重排：交付稿顶栏文字 y=6、网格外框底边 y=260，两者都越出安全区
 *      （x 12..780 / y 12..259），真机上字上沿被切、格线压屏底。改成
 *      "列提示 18..72 / 网格外框 77..238"，顶栏信息整体搬到右侧信息区。
 *   ② 完成态原本在上屏正中弹一个 226..565 x 112..184 的白框，会把刚解出来的
 *      像素画盖掉一半——数织的乐趣就是看图案。改成不弹框，右侧信息区出一行
 *      「完成了！N 下一关」，棋盘完整留给用户看。
 *   ③ 按键吞口：交付稿在非完成态对未知字符 return false、在完成态 return false，
 *      都会漏给上层导航（扫雷踩过同一个坑）。改成模块内一律吞掉。
 *
 * 键位：方向键移动 / 空格涂黑 / X 打叉 / Z 擦除 / R 重开本关 / N 下一关 / Esc 退出
 */

#include "app_nono.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "game_draw.h"
#include "oled_view.h"

static const char *TAG = "app_nono";

#define NO_SAVE_PATH  "/sdcard/nono.sav"
#define NO_SAVE_VER   1U
#define NO_SIZE       10
#define NO_LV_COUNT   12
#define NO_MAX_HINTS  5

#define NO_CELL_EMPTY 0U
#define NO_CELL_BLACK 1U
#define NO_CELL_CROSS 2U

/* 上屏几何（安全区 x 12..780 / y 12..259）
 * 两栏：左栏 12..380 放棋盘（棋盘 160 宽在栏内居中 → GX0=116，即 116..275），
 *       右栏 400..776 放关卡/提示。
 * 网格 10x10、格 16px：y 78..237，外框 115..276 / 77..238。
 * 列提示底对齐 y=74、行距 13（5 段时最上 y=12，正好贴安全区顶）。
 * 行提示右对齐，数字间距 12（8px 字形 + 4px 缝），5 段时最左 x=51。 */
#define NO_GX0    207
#define NO_GY0    78
#define NO_CELL   16
#define NO_INFO_X 426

#pragma pack(push, 1)
typedef struct {
    char     magic[4]; /* "NNO1" */
    uint16_t ver;      /* 1 */
    uint16_t cleared;  /* 位 i = 第 i 关已通关 */
    uint8_t  cur;      /* 当前关索引 0..11 */
    uint8_t  pad;
} nono_save_t;

typedef struct {
    const char *name;
    uint16_t    bits[NO_SIZE]; /* bits[r] 第 (9-c) 位为 1 表示黑格 */
} nono_lv_t;
#pragma pack(pop)

/*
 * 8x10 点阵数字（0..9），每数字 10 行、每行 1 字节，MSB 为最左像素。
 * 字符画校验（10 行 x 8 列，'#'=1, '.'=0）：
 *
 * [0]          [1]          [2]          [3]          [4]
 * ..####.. 3C  ...##... 18  ..####.. 3C  ..####.. 3C  ....##.. 0C
 * .##..##. 66  ..###... 38  .##..##. 66  .##..##. 66  ...###.. 1C
 * .##..##. 66  .####... 78  .....##. 06  .....##. 06  ..####.. 3C
 * .##..##. 66  ...##... 18  .....##. 06  .....##. 06  .##.##.. 6C
 * .##..##. 66  ...##... 18  ....##.. 0C  ..####.. 3C  .##.##.. 6C
 * .##..##. 66  ...##... 18  ...##... 18  .....##. 06  .######. 7E
 * .##..##. 66  ...##... 18  ..##.... 30  .....##. 06  ....##.. 0C
 * .##..##. 66  ...##... 18  .##..... 60  .....##. 06  ....##.. 0C
 * .##..##. 66  ...##... 18  .##..... 60  .##..##. 66  ....##.. 0C
 * ..####.. 3C  .######. 7E  .######. 7E  ..####.. 3C  ....##.. 0C
 *
 * [5]          [6]          [7]          [8]          [9]
 * .######. 7E  ..####.. 3C  .######. 7E  ..####.. 3C  ..####.. 3C
 * .##..... 60  .##..##. 66  .....##. 06  .##..##. 66  .##..##. 66
 * .##..... 60  .##..... 60  ....##.. 0C  .##..##. 66  .##..##. 66
 * .#####.. 7C  .#####.. 7C  ....##.. 0C  .##..##. 66  .##..##. 66
 * .....##. 06  .##..##. 66  ...##... 18  ..####.. 3C  .##..##. 66
 * .....##. 06  .##..##. 66  ...##... 18  .##..##. 66  ..#####. 3E
 * .....##. 06  .##..##. 66  ..##.... 30  .##..##. 66  .....##. 06
 * .....##. 06  .##..##. 66  ..##.... 30  .##..##. 66  .....##. 06
 * .##..##. 66  .##..##. 66  ..##.... 30  .##..##. 66  .##..##. 66
 * ..####.. 3C  ..####.. 3C  ..##.... 30  ..####.. 3C  ..####.. 3C
 */
static const uint8_t k_dig810[10][10] = {
    {0x3C, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x3C}, /* 0 */
    {0x18, 0x38, 0x78, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x7E}, /* 1 */
    {0x3C, 0x66, 0x06, 0x06, 0x0C, 0x18, 0x30, 0x60, 0x60, 0x7E}, /* 2 */
    {0x3C, 0x66, 0x06, 0x06, 0x3C, 0x06, 0x06, 0x06, 0x66, 0x3C}, /* 3 */
    {0x0C, 0x1C, 0x3C, 0x6C, 0x6C, 0x7E, 0x0C, 0x0C, 0x0C, 0x0C}, /* 4 */
    {0x7E, 0x60, 0x60, 0x7C, 0x06, 0x06, 0x06, 0x06, 0x66, 0x3C}, /* 5 */
    {0x3C, 0x66, 0x60, 0x7C, 0x66, 0x66, 0x66, 0x66, 0x66, 0x3C}, /* 6 */
    {0x7E, 0x06, 0x0C, 0x0C, 0x18, 0x18, 0x30, 0x30, 0x30, 0x30}, /* 7 */
    {0x3C, 0x66, 0x66, 0x66, 0x3C, 0x66, 0x66, 0x66, 0x66, 0x3C}, /* 8 */
    {0x3C, 0x66, 0x66, 0x66, 0x66, 0x3E, 0x06, 0x06, 0x66, 0x3C}  /* 9 */
};

/*
 * 12 关 10x10 题库（每关黑格数 30..55，无全空行/全空列，连续段最大 9）
 * 名称均 <= 4 汉字。
 */
static const nono_lv_t k_lv[NO_LV_COUNT] = {
    /* 第 1 关：心形
     * .##....##.  0x186
     * ####..####  0x3CF
     * ##..##..##  0x333
     * ##......##  0x303
     * ##......##  0x303
     * .##....##.  0x186
     * ..##..##..  0x0CC
     * ...####...  0x078
     * ....##....  0x030
     * ....##....  0x030
     */
    { "心形", {0x186, 0x3CF, 0x333, 0x303, 0x303, 0x186, 0x0CC, 0x078, 0x030, 0x030} },

    /* 第 2 关：箭头
     * .....#....  0x010
     * .....##...  0x018
     * .....###..  0x01C
     * #########.  0x3FE
     * .#########  0x1FF
     * .#########  0x1FF
     * #########.  0x3FE
     * .....###..  0x01C
     * .....##...  0x018
     * .....#....  0x010
     */
    { "箭头", {0x010, 0x018, 0x01C, 0x3FE, 0x1FF, 0x1FF, 0x3FE, 0x01C, 0x018, 0x010} },

    /* 第 3 关：笑脸
     * ..######..  0x0FC
     * .##....##.  0x186
     * ##......##  0x303
     * #..#..#..#  0x249
     * #..#..#..#  0x249
     * #........#  0x201
     * #.#....#.#  0x285
     * ##.####.##  0x37B
     * .##....##.  0x186
     * ..######..  0x0FC
     */
    { "笑脸", {0x0FC, 0x186, 0x303, 0x249, 0x249, 0x201, 0x285, 0x37B, 0x186, 0x0FC} },

    /* 第 4 关：房子
     * ....##....  0x030
     * ...####...  0x078
     * ..######..  0x0FC
     * .########.  0x1FE
     * ####..####  0x3CF
     * .#......#.  0x102
     * .#..##..#.  0x132
     * .#..##..#.  0x132
     * .#..##..#.  0x132
     * .########.  0x1FE
     */
    { "房子", {0x030, 0x078, 0x0FC, 0x1FE, 0x3CF, 0x102, 0x132, 0x132, 0x132, 0x1FE} },

    /* 第 5 关：十字
     * ...####...  0x078
     * ...#..#...  0x048
     * ...#..#...  0x048
     * ####..####  0x3CF
     * #........#  0x201
     * #........#  0x201
     * ####..####  0x3CF
     * ...#..#...  0x048
     * ...#..#...  0x048
     * ...####...  0x078
     */
    { "十字", {0x078, 0x048, 0x048, 0x3CF, 0x201, 0x201, 0x3CF, 0x048, 0x048, 0x078} },

    /* 第 6 关：字母H
     * ###....###  0x387
     * .##....##.  0x186
     * .##....##.  0x186
     * .##....##.  0x186
     * .########.  0x1FE
     * .########.  0x1FE
     * .##....##.  0x186
     * .##....##.  0x186
     * .##....##.  0x186
     * ###....###  0x387
     */
    { "字母H", {0x387, 0x186, 0x186, 0x186, 0x1FE, 0x1FE, 0x186, 0x186, 0x186, 0x387} },

    /* 第 7 关：音符
     * ...#######  0x07F
     * ...#.....#  0x041
     * ...#######  0x07F
     * ...#.....#  0x041
     * ...#.....#  0x041
     * ...#.....#  0x041
     * .###...###  0x1C7
     * ####..####  0x3CF
     * ####..####  0x3CF
     * .##....##.  0x186
     */
    { "音符", {0x07F, 0x041, 0x07F, 0x041, 0x041, 0x041, 0x1C7, 0x3CF, 0x3CF, 0x186} },

    /* 第 8 关：杯子
     * .######...  0x1F8
     * .#....#...  0x108
     * .#....###.  0x10E
     * .#....#..#  0x109
     * .#....#..#  0x109
     * .#....#..#  0x109
     * .#....###.  0x10E
     * .#....#...  0x108
     * .######...  0x1F8
     * #########.  0x3FE
     */
    { "杯子", {0x1F8, 0x108, 0x10E, 0x109, 0x109, 0x109, 0x10E, 0x108, 0x1F8, 0x3FE} },

    /* 第 9 关：小树
     * ....##....  0x030
     * ...####...  0x078
     * ..######..  0x0FC
     * ...####...  0x078
     * ..######..  0x0FC
     * .########.  0x1FE
     * ####..####  0x3CF
     * ....##....  0x030
     * ....##....  0x030
     * ..######..  0x0FC
     */
    { "小树", {0x030, 0x078, 0x0FC, 0x078, 0x0FC, 0x1FE, 0x3CF, 0x030, 0x030, 0x0FC} },

    /* 第 10 关：星星
     * ....##....  0x030
     * ....##....  0x030
     * ...####...  0x078
     * ####..####  0x3CF
     * .########.  0x1FE
     * ..######..  0x0FC
     * ..######..  0x0FC
     * .###..###.  0x1CE
     * .##....##.  0x186
     * #........#  0x201
     */
    { "星星", {0x030, 0x030, 0x078, 0x3CF, 0x1FE, 0x0FC, 0x0FC, 0x1CE, 0x186, 0x201} },

    /* 第 11 关：雨伞
     * ....##....  0x030
     * ..######..  0x0FC
     * .########.  0x1FE
     * ####..####  0x3CF
     * ##..##..##  0x333
     * ....##....  0x030
     * ....##....  0x030
     * ....##....  0x030
     * ..#.##....  0x0B0
     * ..####....  0x0F0
     */
    { "雨伞", {0x030, 0x0FC, 0x1FE, 0x3CF, 0x333, 0x030, 0x030, 0x030, 0x0B0, 0x0F0} },

    /* 第 12 关：小鱼
     * .....#....  0x010
     * ....###...  0x038
     * #..#####..  0x27C
     * ##.##.###.  0x36E
     * .#########  0x1FF
     * .#########  0x1FF
     * ##.######.  0x37E
     * #..#####..  0x27C
     * ....###...  0x038
     * .....#....  0x010
     */
    { "小鱼", {0x010, 0x038, 0x27C, 0x36E, 0x1FF, 0x1FF, 0x37E, 0x27C, 0x038, 0x010} }
};

typedef struct {
    bool     active;
    bool     epd_dirty;
    bool     oled_dirty;
    bool     lv_cleared;
    bool     save_pending;

    uint8_t  cur_lv;        /* 0..11 */
    uint16_t cleared_mask;

    uint8_t  cur_r;         /* 0..9 */
    uint8_t  cur_c;         /* 0..9 */
    uint8_t  board[NO_SIZE][NO_SIZE];

    uint8_t  total_black;
    uint8_t  filled_black;

    uint32_t last_blink_ms;
    bool     blink_on;
} no_state_t;

static no_state_t s_no;

/* ---------------- 内部工具函数 ---------------- */

static bool no_ans_bit(uint8_t lv, int r, int c)
{
    return (k_lv[lv].bits[r] & (uint16_t)(1U << (9 - c))) != 0U;
}

static int no_calc_row_hints(uint8_t lv, int r, uint8_t out[NO_MAX_HINTS])
{
    int cnt = 0;
    uint8_t run = 0U;
    for (int c = 0; c < NO_SIZE; c++) {
        if (no_ans_bit(lv, r, c)) {
            run++;
        } else if (run > 0U) {
            if (cnt < NO_MAX_HINTS) {
                out[cnt++] = run;
            }
            run = 0U;
        }
    }
    if (run > 0U && cnt < NO_MAX_HINTS) {
        out[cnt++] = run;
    }
    if (cnt == 0) {
        out[0] = 0U;
        return 1;
    }
    return cnt;
}

static int no_calc_col_hints(uint8_t lv, int c, uint8_t out[NO_MAX_HINTS])
{
    int cnt = 0;
    uint8_t run = 0U;
    for (int r = 0; r < NO_SIZE; r++) {
        if (no_ans_bit(lv, r, c)) {
            run++;
        } else if (run > 0U) {
            if (cnt < NO_MAX_HINTS) {
                out[cnt++] = run;
            }
            run = 0U;
        }
    }
    if (run > 0U && cnt < NO_MAX_HINTS) {
        out[cnt++] = run;
    }
    if (cnt == 0) {
        out[0] = 0U;
        return 1;
    }
    return cnt;
}

static void no_draw_dig810(uint8_t *fb, int x, int y, uint8_t digit)
{
    if (digit > 9U) {
        digit = 9U;
    }
    for (int row = 0; row < 10; row++) {
        uint8_t bits = k_dig810[digit][row];
        if (bits == 0U) {
            continue;
        }
        for (int col = 0; col < 8; col++) {
            if ((bits & (uint8_t)(0x80U >> col)) != 0U) {
                gd_rect(fb, x + col, y + row, x + col, y + row, true);
            }
        }
    }
}

static void no_save_progress(void)
{
    nono_save_t sav;
    sav.magic[0] = 'N';
    sav.magic[1] = 'N';
    sav.magic[2] = 'O';
    sav.magic[3] = '1';
    sav.ver = NO_SAVE_VER;
    sav.cleared = s_no.cleared_mask;
    sav.cur = s_no.cur_lv;
    sav.pad = 0U;

    FILE *fp = fopen(NO_SAVE_PATH, "wb");
    if (fp == NULL) {
        return;
    }
    (void)fwrite(&sav, sizeof(sav), 1U, fp);
    (void)fclose(fp);
    s_no.save_pending = false;
}

static void no_load_level(uint8_t lv)
{
    if (lv >= NO_LV_COUNT) {
        lv = 0U;
    }
    s_no.cur_lv = lv;
    s_no.cur_r = 0U;
    s_no.cur_c = 0U;
    s_no.lv_cleared = false;
    s_no.filled_black = 0U;
    s_no.blink_on = true;
    s_no.last_blink_ms = 0U;
    memset(s_no.board, 0, sizeof(s_no.board));

    uint8_t total = 0U;
    for (int r = 0; r < NO_SIZE; r++) {
        for (int c = 0; c < NO_SIZE; c++) {
            if (no_ans_bit(lv, r, c)) {
                total++;
            }
        }
    }
    s_no.total_black = total;
    s_no.epd_dirty = true;
    s_no.oled_dirty = true;
}

static void no_check_clear(void)
{
    for (int r = 0; r < NO_SIZE; r++) {
        for (int c = 0; c < NO_SIZE; c++) {
            bool is_black = (s_no.board[r][c] == NO_CELL_BLACK);
            if (is_black != no_ans_bit(s_no.cur_lv, r, c)) {
                return;
            }
        }
    }
    s_no.lv_cleared = true;
    s_no.cleared_mask |= (uint16_t)(1U << s_no.cur_lv);
    s_no.save_pending = true;
    s_no.oled_dirty = true;
}

static void no_format_hints(const char *prefix, const uint8_t hints[NO_MAX_HINTS],
                            int cnt, char *out, size_t out_sz)
{
    int pos = snprintf(out, out_sz, "%s", prefix);
    if (pos < 0 || (size_t)pos >= out_sz) {
        return;
    }
    for (int i = 0; i < cnt; i++) {
        int n = snprintf(out + pos, out_sz - (size_t)pos,
                         (i == 0) ? "%u" : " %u", (unsigned)hints[i]);
        if (n < 0) {
            break;
        }
        pos += n;
        if ((size_t)pos >= out_sz) {
            break;
        }
    }
}

/* ---------------- 对外契约函数（9 个） ---------------- */

void no_init(void)
{
    memset(&s_no, 0, sizeof(s_no));

    FILE *fp = fopen(NO_SAVE_PATH, "rb");
    if (fp != NULL) {
        nono_save_t sav;
        size_t n = fread(&sav, sizeof(sav), 1U, fp);
        (void)fclose(fp);
        if (n == 1U &&
            sav.magic[0] == 'N' && sav.magic[1] == 'N' &&
            sav.magic[2] == 'O' && sav.magic[3] == '1' &&
            sav.ver == NO_SAVE_VER &&
            sav.cur < NO_LV_COUNT) {
            s_no.cleared_mask = sav.cleared;
            s_no.cur_lv = sav.cur;
        }
    }

    ESP_LOGI(TAG, "init cur=%u cleared=0x%04X", (unsigned)s_no.cur_lv, (unsigned)s_no.cleared_mask);
}

bool no_active(void)
{
    return s_no.active;
}

void no_enter(void)
{
    s_no.active = true;
    no_load_level(s_no.cur_lv);
    ESP_LOGI(TAG, "enter lv=%u", (unsigned)(s_no.cur_lv + 1U));
}

void no_exit(void)
{
    if (!s_no.active) {
        return;
    }
    s_no.active = false;
    no_save_progress();
    ESP_LOGI(TAG, "exit");
}

bool no_key(const kb_event_t *ev)
{
    if (!s_no.active || ev == NULL) {
        return false;
    }

    if (ev->action == KB_ACT_ESC) {
        no_exit();
        return true;
    }

    if (ev->action == KB_ACT_TYPE && (ev->ch == 'r' || ev->ch == 'R')) {
        no_load_level(s_no.cur_lv);
        return true;
    }

    /* 完成态：只认 N（下一关）与 R（重开），其余一律吞掉，不往下漏给导航。 */
    if (s_no.lv_cleared) {
        if (ev->action == KB_ACT_TYPE && (ev->ch == 'n' || ev->ch == 'N')) {
            uint8_t next_lv = (uint8_t)((s_no.cur_lv + 1U) % NO_LV_COUNT);
            no_load_level(next_lv);
            return true;
        }
        return true;
    }

    if (ev->action == KB_ACT_UP) {
        if (s_no.cur_r > 0U) {
            s_no.cur_r--;
            s_no.oled_dirty = true;
        }
        return true;
    }
    if (ev->action == KB_ACT_DOWN) {
        if (s_no.cur_r + 1U < NO_SIZE) {
            s_no.cur_r++;
            s_no.oled_dirty = true;
        }
        return true;
    }
    if (ev->action == KB_ACT_LEFT) {
        if (s_no.cur_c > 0U) {
            s_no.cur_c--;
            s_no.oled_dirty = true;
        }
        return true;
    }
    if (ev->action == KB_ACT_RIGHT) {
        if (s_no.cur_c + 1U < NO_SIZE) {
            s_no.cur_c++;
            s_no.oled_dirty = true;
        }
        return true;
    }

    /* 光标移动不再触发上屏局刷：10x10 每走一格刷一次上屏要 100ms+，手感是灾难。
       上屏光标位置只在下屏「行r 列c」里体现，改动格子时才刷上屏。 */

    if (ev->action == KB_ACT_TYPE) {
        uint8_t old_v = s_no.board[s_no.cur_r][s_no.cur_c];
        uint8_t new_v = old_v;

        if (ev->ch == ' ') {
            new_v = NO_CELL_BLACK;
        } else if (ev->ch == 'x' || ev->ch == 'X') {
            new_v = NO_CELL_CROSS;
        } else if (ev->ch == 'z' || ev->ch == 'Z') {
            new_v = NO_CELL_EMPTY;
        } else {
            return true;   /* 未知字符也吞掉，别让它漏到上层当快捷键 */
        }

        if (new_v != old_v) {
            if (old_v == NO_CELL_BLACK && s_no.filled_black > 0U) {
                s_no.filled_black--;
            }
            if (new_v == NO_CELL_BLACK) {
                s_no.filled_black++;
            }
            s_no.board[s_no.cur_r][s_no.cur_c] = new_v;
            no_check_clear();
            s_no.epd_dirty = true;
            s_no.oled_dirty = true;
        }
        return true;
    }

    return true;
}

bool no_tick(uint32_t now_ms)
{
    if (!s_no.active) {
        return false;
    }

    if (s_no.save_pending) {
        no_save_progress();
    }

    bool need_redraw = s_no.oled_dirty;
    s_no.oled_dirty = false;

    if (s_no.lv_cleared) {
        if ((now_ms - s_no.last_blink_ms) >= 500U) {
            s_no.last_blink_ms = now_ms;
            s_no.blink_on = !s_no.blink_on;
            need_redraw = true;
        }
    }

    return need_redraw;
}

void no_render_epd(uint8_t *fb)
{
    char buf[48];

    /* ── 网格：10x10、格 16px，左上 (200,78) ──
       外框 199..360 / 77..238，内部细线 9 条，第 5 格勾 2px 中线。 */
    gd_frame(fb, NO_GX0 - 1, NO_GY0 - 1,
             NO_GX0 + NO_CELL * NO_SIZE, NO_GY0 + NO_CELL * NO_SIZE - 1, true);
    for (int k = 1; k <= 9; k++) {
        gd_line_v(fb, NO_GX0 + NO_CELL * k, NO_GY0 - 1,
                  NO_GY0 + NO_CELL * NO_SIZE - 1, true);
        gd_line_h(fb, NO_GX0 - 1, NO_GX0 + NO_CELL * NO_SIZE,
                  NO_GY0 + NO_CELL * k, true);
    }
    {
        int mx = NO_GX0 + NO_CELL * 5;
        int my = NO_GY0 + NO_CELL * 5;
        gd_line_v(fb, mx, NO_GY0 - 2, NO_GY0 + NO_CELL * NO_SIZE, true);
        gd_line_v(fb, mx - 1, NO_GY0 - 2, NO_GY0 + NO_CELL * NO_SIZE, true);
        gd_line_h(fb, NO_GX0 - 1, NO_GX0 + NO_CELL * NO_SIZE, my, true);
        gd_line_h(fb, NO_GX0 - 1, NO_GX0 + NO_CELL * NO_SIZE, my - 1, true);
    }

    /* ── 行提示：右对齐到 x = GX0-6 = 110，竖直居中于格（3px 上留白） ──
       数字间距 12（字形 8 + 缝 4）：交付稿用 10，真机上 "2 2" 两段挤成两位数。 */
    for (int r = 0; r < NO_SIZE; r++) {
        uint8_t hints[NO_MAX_HINTS];
        int cnt = no_calc_row_hints(s_no.cur_lv, r, hints);
        int hy = NO_GY0 + NO_CELL * r + 3;
        for (int k = 1; k <= cnt; k++) {
            int hx = NO_GX0 - 6 - 12 * k + 1;
            no_draw_dig810(fb, hx, hy, hints[cnt - k]);
        }
    }

    /* ── 列提示：底对齐 y=74、行距 13（5 段时最上 y=12），水平居中于格（4px） ── */
    for (int c = 0; c < NO_SIZE; c++) {
        uint8_t hints[NO_MAX_HINTS];
        int cnt = no_calc_col_hints(s_no.cur_lv, c, hints);
        int hx = NO_GX0 + NO_CELL * c + 4;
        for (int k = 1; k <= cnt; k++) {
            int hy = 74 - 10 - 13 * (k - 1);
            no_draw_dig810(fb, hx, hy, hints[cnt - k]);
        }
    }

    /* ── 格内容与光标 ── */
    for (int r = 0; r < NO_SIZE; r++) {
        int y = NO_GY0 + NO_CELL * r;
        for (int c = 0; c < NO_SIZE; c++) {
            int x = NO_GX0 + NO_CELL * c;
            uint8_t cell = s_no.board[r][c];
            if (cell == NO_CELL_BLACK) {
                gd_rect(fb, x + 1, y + 1, x + 14, y + 14, true);
            } else if (cell == NO_CELL_CROSS) {
                for (int t = 3; t <= 12; t++) {
                    gd_rect(fb, x + t, y + t, x + t, y + t, true);
                    gd_rect(fb, x + 15 - t, y + t, x + 15 - t, y + t, true);
                }
            }

            if (!s_no.lv_cleared && r == (int)s_no.cur_r && c == (int)s_no.cur_c) {
                bool cur_ink = (cell != NO_CELL_BLACK);
                gd_frame(fb, x + 1, y + 1, x + 14, y + 14, cur_ink);
                gd_frame(fb, x + 2, y + 2, x + 13, y + 13, cur_ink);
            }
        }
    }

    /* ── 右侧信息区 x=380..776 ──
       交付稿把「数织 10×10 / 第 N 关」放在顶栏，但顶栏 y=6 会被安全区切掉上沿，
       这里整体搬到右栏，顶栏直接不画，垂直空间也让给列提示。 */
    (void)snprintf(buf, sizeof(buf), "第 %u 关 %s",
                   (unsigned)(s_no.cur_lv + 1U), k_lv[s_no.cur_lv].name);
    gd_text(fb, NO_INFO_X, 12, buf, true);

    (void)snprintf(buf, sizeof(buf), "已涂 %u/%u",
                   (unsigned)s_no.filled_black, (unsigned)s_no.total_black);
    gd_text(fb, NO_INFO_X, 48, buf, true);

    gd_line_h(fb, NO_INFO_X, NO_INFO_X + 182, 84, true);

    gd_text(fb, NO_INFO_X, 96, "空格 涂黑", true);
    gd_text(fb, NO_INFO_X, 124, "X 打叉  Z 擦除", true);
    gd_text(fb, NO_INFO_X, 152, "R 重开本关", true);

    if (s_no.lv_cleared) {
        gd_text(fb, NO_INFO_X, 190, "完成了！", true);
        gd_text(fb, NO_INFO_X, 218, "N 下一关  Esc 退出", true);
    } else {
        gd_text(fb, NO_INFO_X, 190, "Esc 退出", true);
    }
}

void no_render_oled(oled1322_t *o)
{
    char buf[32];
    char buf2[32];

    /* y=2："已涂 %d"；右端 "行%d 列%d" */
    (void)snprintf(buf, sizeof(buf), "已涂 %u", (unsigned)s_no.filled_black);
    (void)oled_view_text(6, 2, buf, 0x0FU);

    (void)snprintf(buf2, sizeof(buf2), "行%u 列%u",
                   (unsigned)(s_no.cur_r + 1U), (unsigned)(s_no.cur_c + 1U));
    int w_pos = oled_view_text_w(buf2);
    if (w_pos <= 250) {
        (void)oled_view_text(250 - w_pos, 2, buf2, 0x0FU);
    }

    /* y=24：当前行提示（x=6）与当前列提示（x=126） */
    uint8_t hints[NO_MAX_HINTS];
    int rcnt = no_calc_row_hints(s_no.cur_lv, (int)s_no.cur_r, hints);
    no_format_hints("行: ", hints, rcnt, buf, sizeof(buf));
    if (oled_view_text_w(buf) <= 116) {
        (void)oled_view_text(6, 24, buf, 0x0FU);
    }

    int ccnt = no_calc_col_hints(s_no.cur_lv, (int)s_no.cur_c, hints);
    no_format_hints("列: ", hints, ccnt, buf2, sizeof(buf2));
    if (126 + oled_view_text_w(buf2) <= 250) {
        (void)oled_view_text(126, 24, buf2, 0x0FU);
    }

    /* 进度条：底槽 x=6..200, y=48..55；完成时随 blink 在亮/暗之间跳 */
    oled1322_fill_rect(o, 6, 48, 200, 55, 0x04U);
    int p = 0;
    if (s_no.total_black > 0U) {
        p = ((int)s_no.filled_black * 100) / (int)s_no.total_black;
        if (p > 100) {
            p = 100;
        }
    }
    if (p > 0) {
        uint8_t bar_gray = (s_no.lv_cleared && !s_no.blink_on) ? 0x08U : 0x0FU;
        oled1322_fill_rect(o, 6, 48, 6 + (194 * p) / 100, 55, bar_gray);
    }

    (void)snprintf(buf, sizeof(buf), "%d%%", p);
    if (206 + oled_view_text_w(buf) <= 250) {
        (void)oled_view_text(206, 44, buf, 0x0FU);
    }
}

bool no_take_epd_dirty(void)
{
    bool d = s_no.epd_dirty;
    s_no.epd_dirty = false;
    return d;
}