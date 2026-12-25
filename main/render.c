#include "render.h"
#include "game_draw.h"
#include "game_cover.h"
#include "app_ms.h"
#include "app_yz.h"
#include "display.h"
#include "font14x24.h"
#include "font_cjk16x24.h"
#include "font_provider.h"
#include "i18n.h"
#include "ui.h"
#include "ble_kb.h"
#include "doc_store.h"
#include "qr_view.h"
#include "home_icons.h"
#include "set_icons.h"
#include "game_icons.h"
#include "weather_icons.h"
#include "ink_badge.h"
#include "weather.h"
#include "tarot_meaning.h"
#include "font_splash.h"
#include "wifi_ap.h"
#include "asr_client.h"
#include "time_sync.h"
#include "fw_version.h"
#include "settings_store.h"
#include <math.h>
#include <time.h>
#include "llm_client.h"
#include "oled_fx.h"
#include "app_todo.h"
#include "app_dict.h"
#include "app_book.h"
#include "voice_session.h"
#include "diag_log.h"
#include "usb_msc.h"
#include "esp_chip_info.h"
#include "esp_mac.h"
#include "esp_idf_version.h"
#include "esp_heap_caps.h"
#include <string.h>
#include <stdio.h>
#include <stdarg.h>
#include <time.h>
#include "wallpaper.h"
#include "app_ink.h"
#include "ink_face.h"

/* 排版别名：指向全局显示 metrics，换屏只改 g_display.m，渲染逻辑不动。 */
#define SCR_W  g_display.m.width
#define SCR_H  g_display.m.height
#define MW     g_display.m.margin_x
#define MH     g_display.m.margin_y
#define PX     g_display.m.pitch_x
#define PY     g_display.m.pitch_y
#define VL     g_display.m.visible_lines

/* 文库/导出列表一屏可见行数；超出部分随焦点上下滚动。 */
/* #418 列表可视行数 8→7：行距放宽到 31px 后，8 行会超出屏底边距
   （起始 43 + 7×31 + 24 = 284 > 272）。7 行收在 253，仍有余量。 */
/* 可视条数：行高 35 时 7 行会顶出屏底（43+7*35+24=290>272），收回 6 行。
   6 行底边 = LIST_Y0+5*35+24 = 254，留 18px 下边距。 */
#define LIST_VISIBLE  6
/* 标题行(基线 MH)与首条列表之间额外让出的间距，用来拉开层级；行高加大后
   这个 gap 才有空间加，不会再挤压列表本身。 */
#define LIST_HEAD_GAP 8
#define LIST_Y0 (MH + PY + LIST_HEAD_GAP)

/* 设置页每页条数（D338 起根页只有 6 组，不再翻页；SET_ITEM_COUNT 在 ui.h）。 */
#define SET_PAGE_SIZE  6

static void set_pixel(uint8_t *fb, int x, int y, bool black)
{
    if (x < 0 || x >= SCR_W || y < 0 || y >= SCR_H) return;
    int idx = y * (SCR_W / 8) + x / 8;
    uint8_t mask = (uint8_t)(0x80 >> (x % 8));
    if (black) fb[idx] &= (uint8_t)(~mask);
    else       fb[idx] |= mask;
}

static void fill_rect(uint8_t *fb, int x0, int y0, int x1, int y1, bool black)
{
    for (int y = y0; y <= y1; y++)
        for (int x = x0; x <= x1; x++)
            set_pixel(fb, x, y, black);
}

/* 画一个 w x h 位图（每行 (w+7)/8 字节，MSB 在左）。天气图标三套尺寸共用。 */
static void draw_icon_sz(uint8_t *fb, int x, int y, int w, int h, const uint8_t *g, int scale)
{
    const int bpr = (w + 7) / 8;
    for (int gy = 0; gy < h; gy++) {
        const uint8_t *row = &g[gy * bpr];
        for (int gx = 0; gx < w; gx++) {
            bool on = (row[gx / 8] & (0x80 >> (gx % 8))) != 0;
            if (!on) continue;
            if (scale <= 1) {
                set_pixel(fb, x + gx, y + gy, true);
            } else {
                fill_rect(fb, x + gx * scale, y + gy * scale,
                          x + gx * scale + scale - 1, y + gy * scale + scale - 1, true);
            }
        }
    }
}

/* 画一个 w x h 位图（每行 bpr 字节）；图标不参与焦点反色，焦点只反色下方文字。 */
static void draw_icon_wh(uint8_t *fb, int x, int y, int w, int h, int bpr, const uint8_t *g)
{
    for (int gy = 0; gy < h; gy++) {
        const uint8_t *row = &g[gy * bpr];
        for (int gx = 0; gx < w; gx++) {
            bool on = (row[gx / 8] & (0x80 >> (gx % 8))) != 0;
            set_pixel(fb, x + gx, y + gy, on);
        }
    }
}

/* 主页/应用页的 44x44 图标。 */
static void draw_icon(uint8_t *fb, int x, int y, const uint8_t *g)
{
    draw_icon_wh(fb, x, y, HOME_ICON_W, HOME_ICON_H, (HOME_ICON_W + 7) / 8, g);
}

/* D396：半角字模 12x24 换成缝合像素后，墨迹占第 8..23 行（旧方正字库是 0..17），
   而全角汉字墨迹占 1..22。原来 +3 的下移补偿是给旧字库的，套在新字库上会让
   英文/数字比汉字低 4px——这就是主页括号错位、天气数字与汉字不齐的根因。
   新字库 -3：墨迹 5..20，底边比汉字(22)高 2px，但垂直中心(12.5)贴近汉字中线(11.5)，
   数字/字母不再「沉底显小」；再往下就回到底对齐的偏下观感。填充块仍占整格不动。 */
#define ASCII_DY 0

/* D404：字模重排成统一四线——x-height 8..19 / 上伸 4..19 / 下伸 20..23 / 基线 19，
   于是数字字母本体就落在 4..19，中心正好是汉字中线 11.5，默认不再加偏移。
   括号本体 0..19、中心 9.5，补 +2 回到 11.5；
   连字符本体 18..19，抬 -7 到 11..12。 */
static int ascii_dy_for(uint32_t cp)
{
    switch (cp) {
    case '-':
        return -7;
    case '[': case ']': case '(': case ')': case '{': case '}':
    case '|': case '/': case '\\':
        return 2;
    default:
        return ASCII_DY;
    }
}

/* D405：'[' '(' '{' 的字形墨迹压在格子左缘(0..5)，右移 7px 时左空 7、右空 2，看着偏右；
   改右移 4px，左边 4、右边 5，与 ']' 侧的 4 基本对称。 */
static int ascii_dx_for(uint32_t cp)
{
    switch (cp) {
    case '[': case '(': case '{':
        return 4;
    /* D408：冒号/分号字形只有 2px 宽且压在格子左缘，"19:05" 看着像"19: 05"，
       右移 5px 后左右各留 5/4，时间显示才连成一串。 */
    case ':':
        return 5;
    default:
        return 0;
    }
}

/* 画一个字符；invert=true 时为反色块（黑底白字）；fill_bg=false 时只反色绘字、
 * 不单独填单字底（用于整块黑底之上绘字）。字库每行 2 字节：byte0=列0..7，byte1=列8..12。 */
static void draw_glyph(uint8_t *fb, int x, int y, char c, bool invert, bool fill_bg)
{
    int idx = (unsigned char)c - FONT14X24_FIRST;
    if (idx < 0 || idx > FONT14X24_LAST - FONT14X24_FIRST) idx = 0;  // 越界按空格

    if (invert && fill_bg) {
        fill_rect(fb, x, y, x + FONT14X24_W - 1, y + FONT14X24_H - 1, true); // 黑底
    }

    const uint8_t *rows = font14x24[idx];
    const int xx = ascii_dx_for((unsigned char)c);
    for (int gy = 0; gy < FONT14X24_H; gy++) {
        uint8_t b0 = rows[gy * 2];
        uint8_t b1 = rows[gy * 2 + 1];
        int yy = y + gy + ascii_dy_for((unsigned char)c);
        for (int gx = 0; gx < FONT14X24_W; gx++) {
            uint8_t byte = gx < 8 ? b0 : b1;
            bool on = (byte & (0x80 >> (gx % 8))) != 0;
            if (invert) {
                set_pixel(fb, x + gx + xx, yy, !on);   // 墨点变白，其余黑
            } else {
                set_pixel(fb, x + gx + xx, yy, on);
            }
        }
    }
}

/* UTF-8 解码：从 s[i] 读出一个码位到 *cp，返回下一字节下标。 */
static int utf8_next(const char *s, int i, uint32_t *cp)
{
    uint8_t b = (uint8_t)s[i];
    if (b < 0x80) {
        *cp = b;
        return i + 1;
    }
    int len;
    if ((b & 0xE0) == 0xC0)      { *cp = b & 0x1F;  len = 2; }
    else if ((b & 0xF0) == 0xE0) { *cp = b & 0x0F;  len = 3; }
    else                         { *cp = b & 0x07;  len = 4; }
    for (int k = 1; k < len; k++) {
        *cp = (*cp << 6) | ((uint8_t)s[i + k] & 0x3F);
    }
    return i + len;
}

/* 二分查找中文字模；未收录返回 NULL。 */
static const uint8_t *cjk_find(uint32_t cp)
{
    int lo = 0, hi = CJK16_COUNT - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (cjk16_cp[mid] == cp) return cjk16_glyph[mid];
        if (cjk16_cp[mid] < cp) lo = mid + 1;
        else hi = mid - 1;
    }
    return NULL;
}

/* 画一个 24x24 中文字模；invert 黑底白字；fill_bg=false 时不单独填字底。每行 3 字节。 */
static void draw_cjk_glyph(uint8_t *fb, int x, int y, const uint8_t *g, bool invert, bool fill_bg)
{
    if (invert && fill_bg)
        fill_rect(fb, x, y, x + CJK16_W - 1, y + CJK16_H - 1, true);
    for (int gy = 0; gy < CJK16_H; gy++) {
        const uint8_t *row = &g[gy * 3];
        for (int gx = 0; gx < CJK16_W; gx++) {
            uint8_t byte = row[gx / 8];
            bool on = (byte & (0x80 >> (gx % 8))) != 0;
            set_pixel(fb, x + gx, y + gy, invert ? !on : on);
        }
    }
}

/* 通用点阵绘制：w×h，每行 bpc 字节，bit7=左，位=1 墨点。 */
static void draw_glyph_generic(uint8_t *fb, int x, int y, const uint8_t *g,
                               int w, int h, int bpc, bool invert, bool fill_bg)
{
    if (invert && fill_bg)
        fill_rect(fb, x, y, x + w - 1, y + h - 1, true);
    for (int gy = 0; gy < h; gy++) {
        const uint8_t *row = &g[gy * bpc];
        for (int gx = 0; gx < w; gx++) {
            uint8_t byte = row[gx / 8];
            bool on = (byte & (0x80 >> (gx % 8))) != 0;
            set_pixel(fb, x + gx, y + gy, invert ? !on : on);
        }
    }
}

/* D367：字库 bundle 生成时是按"墨迹 bbox 垂直居中"贴进字格的（gen_font_bundle.py
 * 的 render_one），标点墨迹本来就小，居中之后就浮在字格中线上——，。、；：！？
 * 这些点状标点正常应在字格下 1/4 处。这里在绘制层按字号比例下移，不动字库。
 * 只收"点状"标点：括号/引号/破折号本身居中是对的。 */
static bool is_low_punct(uint32_t cp)
{
    switch (cp) {
    case 0xFF0C:  /* ， */
    case 0x3002:  /* 。 */
    case 0x3001:  /* 、 */
    case 0xFF1B:  /* ； */
    case 0xFF1A:  /* ： */
    case 0xFF01:  /* ！ */
    case 0xFF1F:  /* ？ */
    case 0xFF0E:  /* ． */
    case 0x2026:  /* … */
        return true;
    default:
        return false;
    }
}

/* 标点下移量：字格高的 1/4（24px 档 → 6px，16px 档 → 4px）。只对 SD 字体 bundle 生效——
 * bundle 生成时按墨迹 bbox 居中贴格，点状标点会浮到字格中线，需要下移；
 * 内置 24×24 字库（思源黑体按基线栅格化）本来就在正确位置（「：」两点占第 5–8、18–21 行），
 * 再下移 6px 就整个掉出字格下沿了（D504 修：ADV 正文「已拾取：黄铜提灯」冒号偏低即此因）。 */
static int low_punct_dy(uint32_t cp, int h)
{
    return is_low_punct(cp) ? h / 4 : 0;
}

/* 按码位分发绘制：半角走 ASCII 字库，全角走中文字库（内置兜底；菜单/列表用此路径）。 */
static void draw_cp(uint8_t *fb, int x, int y, uint32_t cp, bool invert, bool fill_bg)
{
    /* 字库没收 U+00B7（中点），借片假名中点 U+30FB，字形几乎一致，避免画成空心方框。 */
    if (cp == 0x00B7) cp = 0x30FB;
    if (cp < 0x80) {
        draw_glyph(fb, x, y, (char)cp, invert, fill_bg);
    } else {
        const uint8_t *g = cjk_find(cp);
        /* D504：内置字库按基线栅格化，标点不再下移。
           D511：唯独全角冒号 U+FF1A 字库里两点占第 5~8 / 18~21 行（视觉中心 13），
           汉字墨迹占 1~22（中心 11.5），并排时冒号看着往下坠 2px，这里上提 2px 对齐字身中线。 */
        int dy = (cp == 0xFF1A) ? -2 : 0;
        if (g) {
            if (dy && invert && fill_bg) {
                /* 反色块保持原格，只有字形下移，别把底框也带下去。 */
                fill_rect(fb, x, y, x + CJK16_W - 1, y + CJK16_H - 1, true);
                draw_cjk_glyph(fb, x, y + dy, g, invert, false);
            } else {
                draw_cjk_glyph(fb, x, y + dy, g, invert, fill_bg);
            }
        } else {
            fill_rect(fb, x, y, x + CJK16_W - 1, y + CJK16_H - 1, invert && fill_bg);
        }
    }
}

/* 写作页专用：先取当前字体/字号 bundle，未命中回退内置字库。菜单/列表/OLED 不走此路径。 */
static void draw_cp_provider(uint8_t *fb, int x, int y, uint32_t cp, bool invert, bool fill_bg)
{
    if (cp < 0x80) {
        int w, h;
        const uint8_t *g = font_provider_ascii(cp, &w, &h);
        if (g) {
            if (invert && fill_bg) fill_rect(fb, x, y, x + w - 1, y + h - 1, true);
            draw_glyph_generic(fb, x + ascii_dx_for(cp), y + ascii_dy_for(cp), g, w, h, (w + 7) / 8, invert, false);
            return;
        }
        draw_glyph(fb, x, y, (char)cp, invert, fill_bg);
        return;
    }
    int w, h;
    const uint8_t *g = font_provider_cjk(cp, &w, &h);
    if (g) {
        int dy = low_punct_dy(cp, h);
        if (dy && invert && fill_bg) {
            fill_rect(fb, x, y, x + w - 1, y + h - 1, true);
            draw_glyph_generic(fb, x, y + dy, g, w, h, (w + 7) / 8, invert, false);
        } else {
            draw_glyph_generic(fb, x, y + dy, g, w, h, (w + 7) / 8, invert, fill_bg);
        }
        return;
    }
    g = cjk_find(cp);
    int dy = (cp == 0xFF1A) ? -2 : 0;   /* D504/D511：内置字库兜底同理，冒号上提 2px */
    if (g) draw_cjk_glyph(fb, x, y + dy, g, invert, fill_bg);
    else   fill_rect(fb, x, y, x + CJK16_W - 1, y + CJK16_H - 1, invert && fill_bg);
}

/* 菜单/列表/设置/弹窗固定走内置 24 档字间距（半角 14 / 全角 28），
 * 不随写作页 provider 字号档变化；写作打字区才用 editor_cp_pitch（provider）。 */
static int menu_cp_pitch(uint32_t cp)
{
    return cp < 0x80 ? 14 : 28;
}

/* 一行 UTF-8 混排文本的像素宽（按各码位 pitch 累加）。 */
static int mixed_width(const char *s)
{
    int w = 0, i = 0;
    uint32_t cp;
    while (s[i]) {
        i = utf8_next(s, i, &cp);
        w += menu_cp_pitch(cp);
    }
    return w;
}

/* 按像素宽把 UTF-8 串截断写入 out（不切断多字节字符）；超长部分丢弃。 */
/* 按像素宽度截断；真被截断时尾部补「…」，别让长书名硬切掉看不出还有字。 */
static void truncate_to_width(const char *s, int max_w, char *out, int out_len)
{
    int i = 0, o = 0;
    uint32_t cp;
    int total = 0, ti = 0;
    while (s[ti]) { ti = utf8_next(s, ti, &cp); total += menu_cp_pitch(cp); }
    const int ell_w = menu_cp_pitch(0x2026);
    const bool need = (total > max_w) && (max_w > ell_w * 2);
    const int limit = need ? max_w - ell_w : max_w;

    int w = 0;
    while (s[i]) {
        int ni = utf8_next(s, i, &cp);
        int cw = menu_cp_pitch(cp);
        if (w + cw > limit) break;
        if (o + (ni - i) + (need ? 3 : 1) >= out_len) break;
        for (int k = i; k < ni; k++) out[o++] = s[k];
        w += cw;
        i = ni;
    }
    if (need) {
        out[o++] = (char)0xE2;
        out[o++] = (char)0x80;
        out[o++] = (char)0xA6;
    }
    out[o] = '\0';
}

/* 画一行 UTF-8 混排文本，返回末字符后的 x；fill_bg 控制反色时是否单字填底。 */
static int draw_mixed(uint8_t *fb, int x, int y, const char *s, bool invert, bool fill_bg)
{
    int i = 0;
    uint32_t cp;
    while (s[i]) {
        i = utf8_next(s, i, &cp);
        draw_cp(fb, x, y, cp, invert, fill_bg);
        x += menu_cp_pitch(cp);
    }
    return x;
}

/* 只画字形墨点、不动背景：原位再叠一遍就是"加粗"（墨水屏没有粗字模）。 */
static void draw_cp_ink(uint8_t *fb, int x, int y, uint32_t cp, bool black)
{
    if (cp < 0x80) {
        int idx = (unsigned char)cp - FONT14X24_FIRST;
        if (idx < 0 || idx > FONT14X24_LAST - FONT14X24_FIRST) return;
        const uint8_t *rows = font14x24[idx];
        x += ascii_dx_for(cp);
        y += ascii_dy_for(cp);               /* 与 draw_glyph 同口径，粗叠不会错位 */
        for (int gy = 0; gy < FONT14X24_H; gy++) {
            uint8_t b0 = rows[gy * 2], b1 = rows[gy * 2 + 1];
            for (int gx = 0; gx < FONT14X24_W; gx++) {
                uint8_t byte = gx < 8 ? b0 : b1;
                if (byte & (0x80 >> (gx % 8))) set_pixel(fb, x + gx, y + gy, black);
            }
        }
        return;
    }
    const uint8_t *g = cjk_find(cp);
    if (!g) return;
    for (int gy = 0; gy < CJK16_H; gy++) {
        const uint8_t *row = &g[gy * 3];
        for (int gx = 0; gx < CJK16_W; gx++) {
            if (row[gx / 8] & (0x80 >> (gx % 8))) set_pixel(fb, x + gx, y + gy, black);
        }
    }
}

/* 加粗绘制：正常画一遍（反白时单字填黑底），再右移 1px 只叠墨点。 */
static int draw_mixed_bold(uint8_t *fb, int x, int y, const char *s, bool invert)
{
    int end = draw_mixed(fb, x, y, s, invert, invert);
    int cx = x, i = 0;
    uint32_t cp;
    while (s[i]) {
        i = utf8_next(s, i, &cp);
        draw_cp_ink(fb, cx + 1, y, cp, !invert);
        cx += menu_cp_pitch(cp);
    }
    return end;
}

/* ── #202 高亮样式：去大黑块，选中态改中括号 / 左箭头，减少色块残影 ── */

/* 箭头列宽与文字让位间距；列表文字统一从 LIST_TEXT_X 起排，避免选中时左右跳动。 */
#define ARROW_W     12
#define ARROW_GAP   4
#define LIST_TEXT_X (MW + ARROW_W + ARROW_GAP)

/* 单个码位字面宽（不含字间距）：半角 12，全角 24。 */
static int glyph_w(uint32_t cp)
{
    return cp < 0x80 ? FONT14X24_W : CJK16_W;
}

/* 文字字面总宽（末字符不计其后字间距），括号据此紧贴文字，不留尾空格。 */
static int mixed_glyph_width(const char *s)
{
    int w = 0, i = 0;
    uint32_t cp, lastcp = 0;
    while (s[i]) {
        i = utf8_next(s, i, &cp);
        w += menu_cp_pitch(cp);
        lastcp = cp;
    }
    if (lastcp) w = w - menu_cp_pitch(lastcp) + glyph_w(lastcp);
    return w;
}

/* 选中态中括号标注的总像素宽（两侧括号 + 间隙），供调用方整体居中排布。 */
static int bracket_width(const char *s)
{
    return FONT14X24_W + 4 + mixed_glyph_width(s) + 4 + FONT14X24_W;
}

/* 括号标注：x 为文字左缘，选中/未选中文字都落在同一 x（不左右跳动）；
 * sel=true 在文字左右外侧补 [ ]；inv=true 用于黑底（白字白括号），默认白底黑字黑括号。 */
static void draw_bracketed(uint8_t *fb, int x, int y, const char *s, bool sel, bool inv)
{
    int lw = mixed_glyph_width(s);
    if (sel) {
        int bx0 = x - FONT14X24_W - 4;
        int bx1 = x + lw + 4;
        draw_glyph(fb, bx0, y, '[', inv, false);
        draw_mixed(fb, x, y, s, inv, false);
        draw_glyph(fb, bx1, y, ']', inv, false);
    } else {
        draw_mixed(fb, x, y, s, inv, !inv);
    }
}

/* 弹窗选项按括号整体宽水平居中，返回文字左缘 x（选中/未选中一致，不跳动）。 */
static int bracketed_center_x(int px, int pw, const char *s)
{
    int bw = bracket_width(s);
    return px + (pw - bw) / 2 + FONT14X24_W + 4;
}

/* 圆角矩形外框（只描边）：四角用 1/4 圆的像素补齐，r 为圆角半径。
   词典搜索框、待办条目框、翻页按钮统一走这个，别再各画各的直角框。 */
static void draw_round_frame(uint8_t *fb, int x0, int y0, int x1, int y1, int r, bool black)
{
    if (x1 <= x0 || y1 <= y0) return;
    if (r * 2 > (y1 - y0)) r = (y1 - y0) / 2;
    if (r * 2 > (x1 - x0)) r = (x1 - x0) / 2;
    if (r < 1) {
        for (int x = x0; x <= x1; x++) {
            set_pixel(fb, x, y0, black);
            set_pixel(fb, x, y1, black);
        }
        for (int y = y0; y <= y1; y++) {
            set_pixel(fb, x0, y, black);
            set_pixel(fb, x1, y, black);
        }
        return;
    }
    /* 直边 */
    for (int x = x0 + r; x <= x1 - r; x++) {
        set_pixel(fb, x, y0, black);
        set_pixel(fb, x, y1, black);
    }
    for (int y = y0 + r; y <= y1 - r; y++) {
        set_pixel(fb, x0, y, black);
        set_pixel(fb, x1, y, black);
    }
    /* 四角：逐行走圆的解析式。圆心在 (x0+r, y0+r)，某一行 y 上的弧点
       x = (x0+r) - sqrt(r² - (r-dy)²)——注意是"减"，画成"加"就是凹进去的反倒角。
       弧点在整数行上会横向跳格（r=10 时 dy=0→1 一下跳 4px），单点落笔就是断线；
       所以每行走一条从本行弧点到上一行弧点的横线，把跳格补齐。 */
    int prev_l = x0 + r, prev_r = x1 - r;
    for (int dy = 0; dy < r; dy++) {
        double rr = (double)r;
        double t = rr - dy;
        double h = rr * rr - t * t;
        int dx = (int)(sqrt(h < 0 ? 0 : h) + 0.5);
        if (dx < 0) dx = 0;
        if (dx > r) dx = r;
        const int yl = y0 + dy, yr = y1 - dy;
        const int xl = x0 + r - dx, xr = x1 - r + dx;
        int lo = xl < prev_l ? xl : prev_l;
        int hi = xl < prev_l ? prev_l : xl;
        for (int x = lo; x <= hi; x++) {
            set_pixel(fb, x, yl, black);
            set_pixel(fb, x, yr, black);
        }
        lo = xr < prev_r ? xr : prev_r;
        hi = xr < prev_r ? prev_r : xr;
        for (int x = lo; x <= hi; x++) {
            set_pixel(fb, x, yl, black);
            set_pixel(fb, x, yr, black);
        }
        prev_l = xl;
        prev_r = xr;
    }
}

/* 黑色矩形外框轮廓（只描边、不填充）。 */
static void draw_frame(uint8_t *fb, int x0, int y0, int x1, int y1)
{
    for (int x = x0; x <= x1; x++) {
        set_pixel(fb, x, y0, true);
        set_pixel(fb, x, y1, true);
    }
    for (int y = y0; y <= y1; y++) {
        set_pixel(fb, x0, y, true);
        set_pixel(fb, x1, y, true);
    }
}

/* 左侧实心朝右小三角 ▸，与字行同高；black 为墨点颜色（白底黑三角 / 黑底白三角）。 */
static void draw_arrow_tri(uint8_t *fb, int x, int y, bool black)
{
    const int ah = FONT14X24_H;
    const int half_h = ah / 2;
    for (int gy = 0; gy < ah; gy++) {
        int dy = gy - half_h;
        int ad = dy < 0 ? -dy : dy;
        int half = (ARROW_W - 1) - (ARROW_W - 1) * ad / half_h;
        if (half < 0) half = 0;
        for (int gx = 0; gx <= half; gx++)
            set_pixel(fb, x + gx, y + gy, black);
    }
}

/* 一行混排文本，逐字填底反色（字符间距处黑底断开）；返回末字符后的 x。 */
static int draw_text(uint8_t *fb, int x, int y, const char *s, bool invert)
{
    return draw_mixed(fb, x, y, s, invert, true);
}

#if 0  /* #81-A 拼音行/候选行迁至 OLED 副屏；以下墨水屏旧实现保留备查，回滚 B 时恢复调用。 */
/* 拼音行（倒数第二行）：会话态显拼音串；非会话态右上角标注当前输入模式。 */
static void render_ime_py_line(uint8_t *fb, const ime_t *im)
{
    int y = SCR_H - PY * 2 - 2;

    if (!im->active) {
        char tag[16];
        if (ime_is_temp_en(im))            snprintf(tag, sizeof(tag), "[EN*]");
        else if (ime_is_cn(im))            snprintf(tag, sizeof(tag), "[CN]");
        else if (hid_kb_caps_lock())        snprintf(tag, sizeof(tag), "[EN^]");
        else                                snprintf(tag, sizeof(tag), "[EN]");
        int w = mixed_width(tag);
        draw_text(fb, SCR_W - MW - w, y, tag, false);
        return;
    }

    /* 英文会话回显原始大小写前缀（en_raw）；中文拼音会话仍回显小写 py。 */
    const char *show = (ime_en_active(im) || ime_en_plain(im)) ? im->en_raw : im->py;
    draw_text(fb, MW, y, show, false);
}

/* 候选行（最后一行左侧）：编号 + 候选词；选中项整块贯通反色（编号与词、词内字间不留缝）。 */
static void render_ime_cand_line(uint8_t *fb, const ime_t *im)
{
    if (!im->active) return;
    int y = SCR_H - PY - 2;

    int cnt = ime_page_count(im);
    if (cnt == 0) {
        draw_text(fb, MW, y, i18n_str(I18N_NO_MATCH), false);
        return;
    }

    int x0[IME_PAGE], x1[IME_PAGE];

    /* 第一遍：布局，记录每项左右缘（编号 + 词）。 */
    int x = MW;
    for (int k = 0; k < cnt; k++) {
        int slot = ime_page_start(im) + k;
        x0[k] = x;
        x += PX;                      // 编号位
        if (ime_cand_is_word(im, slot)) {
            int n = ime_cand_word_len(im, slot);
            for (int i = 0; i < n; i++)
                x += menu_cp_pitch(ime_cand_word_cp(im, slot, i));
        } else {
            uint32_t cp = ime_cand_at(im, slot);
            if (cp) x += menu_cp_pitch(cp);
        }
        x1[k] = x;                                // 词末后缘（不含项间距）
        x += 6;
    }

    /* 第二遍：绘制。选中项先铺一整块贯通黑底再白字；未选中逐字普通绘制。 */
    const int pad_l = 3, pad_t = 2, pad_r = 1, pad_b = 1;
    for (int k = 0; k < cnt; k++) {
        int slot = ime_page_start(im) + k;
        bool sel = (k == im->sel);
        int cx = x0[k];

        if (sel) {
            fill_rect(fb, x0[k] - pad_l, y - pad_t,
                      x1[k] - 1 + pad_r, y + FONT14X24_H - 1 + pad_b, true);
        }

        draw_cp(fb, cx, y, (uint32_t)('1' + k), sel, !sel);
        cx += PX;

        if (ime_cand_is_word(im, slot)) {
            int n = ime_cand_word_len(im, slot);
            for (int i = 0; i < n; i++) {
                uint32_t cp = ime_cand_word_cp(im, slot, i);
                draw_cp(fb, cx, y, cp, sel, !sel);
                cx += menu_cp_pitch(cp);
            }
        } else {
            uint32_t cp = ime_cand_at(im, slot);
            if (cp) {
                draw_cp(fb, cx, y, cp, sel, !sel);
                cx += menu_cp_pitch(cp);
            }
        }
    }
}
#endif

void render_editor(uint8_t *fb, const ui_t *ui)
{
    const editor_t *ed = &ui->ed;
    display_fb_clear(fb, true);   // 白底

    int sel_lo = 0, sel_hi = 0;
    bool has_sel = editor_sel_range(ed, &sel_lo, &sel_hi);

    const int line_w = g_display.m.line_w;
    int n = ed->len;

    /* #419 正文块垂直居中：按"VL 行满排"的块高定首行基线，上下空白均分。
       块高 = (VL-1)*PY + 字高；24 档 = 6*35+24 = 234，上下各留 19px。
       注意这里居中定位的是"排版块"，不是内容——写一行时仍落在首行，不会浮到屏中间。 */
    const int gh0 = font_provider_cjk_h();
    int y0 = (SCR_H - ((VL - 1) * PY + gh0)) / 2;
    if (y0 < MH) y0 = MH;

    /* 扫描扁平串动态折行，同时记录光标所在行与 x；只绘可视窗口 [view_top, +VL)。 */
    int cur = 0, x = MW;
    int caret_line = 0, caret_x = MW;

    for (int i = 0; i < n; i++) {
        uint32_t cp = ed->buf[i];
        int p = editor_cp_pitch(cp);

        if (cp == CP_NL) {
            cur++; x = MW;
            if (i == ed->caret) { caret_line = cur; caret_x = x; }
            continue;
        }

        if (x - MW + p > line_w && x > MW) {
            /* 当前字归下一行，先断行。 */
            cur++; x = MW;
        }

        /* 光标落在 i 之前：记录本光标行与列前累计宽（断行后口径）。 */
        if (i == ed->caret) { caret_line = cur; caret_x = x; }

        int r = cur - ed->view_top;
        if (r >= 0 && r < VL) {
            int y = y0 + r * PY;
            bool in_sel = has_sel && (i >= sel_lo && i < sel_hi);
            draw_cp_provider(fb, x, y, cp, in_sel, true);
        }
        x += p;
    }
    if (ed->caret == n) { caret_line = cur; caret_x = x; }

    /* 光标：字符间隙插入符——4px 黑竖线骑在前后两字边界上（左右各压 2px 字身，
       用户确认可接受），不再反色覆盖后一个字。行尾/段末落在空白处。 */
    int vy = caret_line - ed->view_top;
    if (!has_sel && vy >= 0 && vy < VL) {
        int cy  = y0 + vy * PY;
        int gh  = font_provider_cjk_h();
        int top = cy + 1;
        int bot = cy + gh - 2;
        if (bot - top < 8) bot = top + 7;
        int bx = caret_x - 2;          /* 以边界为中心：前字右边压 2px、后字左边压 2px */
        if (bx < 0) bx = 0;
        fill_rect(fb, bx, top, bx + 3, bot, true);
    }

    /* #81-A 拼音行/候选行已迁至 OLED 副屏（oled_view），墨水屏不再绘制。 */

    /* #178 退出保存确认窗：白色遮罩盖住正文，黑色外框，三个选项水平居中（无标题行）。 */
    if (ui->write_confirm_open) {
        static const i18n_key_t keys[3] = {
            I18N_SAVE, I18N_CONFIRM_DISCARD, I18N_CONFIRM_CANCEL
        };
        int pw = 240;
        int px = (SCR_W - pw) / 2;
        int ph = 3 * PY + 12;
        int py = (SCR_H - ph) / 2;
        fill_rect(fb, px, py, px + pw - 1, py + ph - 1, false);
        draw_frame(fb, px, py, px + pw - 1, py + ph - 1);
        for (int i = 0; i < 3; i++) {
            int my = py + 6 + i * PY;
            const char *s = i18n_str(keys[i]);
            bool sel = (i == ui->write_confirm_focus);
            int tx = bracketed_center_x(px, pw, s);
            draw_bracketed(fb, tx, my, s, sel, false);
        }
    }

    /* #262/#264 录音中、识别中、失败/未听清提示全部挪到下屏 OLED；
       上屏不再画任何语音状态/失败浮层，避免状态文字变化触发不必要全刷。 */
}

/* ── 主页：文字图标横排居中（四枚；开启应用入口后为五枚，应用插在导出与设置之间）── */

void render_home(uint8_t *fb, const ui_t *ui)
{
    display_fb_clear(fb, true);

    static const i18n_key_t keys_off[4] = {
        I18N_HOME_WRITE, I18N_HOME_LIBRARY, I18N_HOME_EXPORT, I18N_HOME_SETTINGS,
    };
    static const uint8_t *const icons_off[4] = {
        home_icon_write, home_icon_library, home_icon_export, home_icon_settings,
    };
    static const i18n_key_t keys_on[5] = {
        I18N_HOME_WRITE, I18N_HOME_LIBRARY, I18N_HOME_EXPORT, I18N_HOME_APPS,
        I18N_HOME_SETTINGS,
    };
    static const uint8_t *const icons_on[5] = {
        home_icon_write, home_icon_library, home_icon_export, home_icon_apps,
        home_icon_settings,
    };

    const int n = ui->apps_on ? 5 : 4;
    const i18n_key_t *keys  = ui->apps_on ? keys_on : keys_off;
    const uint8_t *const *icons = ui->apps_on ? icons_on : icons_off;

    const char *labels[5];
    /* 五图标时组间距 56（5*44+4*56=444，左右各留 174）：比 40 舒展，
     * 又不至于散成两点一线；四图标维持 64。 */
    const int gap_h = ui->apps_on ? 56 : 64;
    const int gap_v = 10;
    int total = n * HOME_ICON_W + gap_h * (n - 1);
    int x = (SCR_W - total) / 2;
    int y_icon = (SCR_H - HOME_ICON_H - gap_v - FONT14X24_H) / 2;
    int y_label = y_icon + HOME_ICON_H + gap_v;

    for (int i = 0; i < n; i++) {
        labels[i] = i18n_str(keys[i]);
        draw_icon(fb, x, y_icon, icons[i]);
        int lw = mixed_width(labels[i]);
        int lx = x + (HOME_ICON_W - lw) / 2;
        draw_bracketed(fb, lx, y_label, labels[i], i == ui->home_focus, false);
        x += HOME_ICON_W + gap_h;
    }
}

/* ── 应用首页：天气 / 词典 / 待办 / 塔罗 / 书架 ──────────────────────────── */

void render_apps(uint8_t *fb, const ui_t *ui)
{
    display_fb_clear(fb, true);

    static const i18n_key_t keys[APP_SLOT_COUNT] = {
        I18N_APP_WEATHER, I18N_APP_DICT, I18N_APP_TODO, I18N_APP_TAROT, I18N_APP_BOOK,
        I18N_APP_GAME,
    };
    static const uint8_t *const icons[APP_SLOT_COUNT] = {
        app_icon_weather, app_icon_dict, app_icon_todo, app_icon_tarot, app_icon_book,
        app_icon_game,
    };

    /* D339：只画设置里打开的应用；图标整块居中、间距均等。
       D342：天气图标用 52x52 原生图（D207 定的观感），比其余四枚大一圈，
       所以按条目给宽度，而不是一律 HOME_ICON_W；纵向上以 44 框中心对齐。 */
    int map[APP_SLOT_COUNT];
    const int n = ui_app_visible(map);

    const int gap_h = 56;
    const int gap_v = 10;
    int total = gap_h * (n - 1);
    for (int i = 0; i < n; i++)
        total += (map[i] == 0) ? APP_ICON_W : HOME_ICON_W;
    int x = (SCR_W - total) / 2;
    const int y_icon = (SCR_H - HOME_ICON_H - gap_v - FONT14X24_H) / 2;
    const int y_label = y_icon + HOME_ICON_H + gap_v;

    for (int i = 0; i < n; i++) {
        const int idx = map[i];
        const int iw = (idx == 0) ? APP_ICON_W : HOME_ICON_W;
        if (idx == 0)
            draw_icon_wh(fb, x, y_icon - (APP_ICON_H - HOME_ICON_H) / 2,
                         APP_ICON_W, APP_ICON_H, APP_ICON_BPR, icons[idx]);
        else
            draw_icon(fb, x, y_icon, icons[idx]);
        const char *label = i18n_str(keys[idx]);
        int lw = mixed_width(label);
        draw_bracketed(fb, x + (iw - lw) / 2, y_label, label,
                       i == ui->apps_focus, false);
        x += iw + gap_h;
    }
}

/* ── 天气页（#419 / #427 重排，D222 定版）────────────────────────────────
   布局参考 RLCD 工程 weather_board_ui.cc：上屏左右分栏，共 6 块信息——
     第 1 块（左）：今天，128px 原生主图标 1:1 + 城市/温度/状况/低温~高温/更新时间；
     第 2~6 块（右）：往后 5 天，标日期（12-17 ~ 12-21），不写今天/明天/后天，
                     因为左边那块就是今天，再标一次是重复；
     下半屏：湿度、风、更新时间 / 日出日落、距日落 / 天气关怀一句。
   取数走 weather.c 的后台任务，本函数只读快照，不做网络。 */

#define WX_HERO_X      12
#define WX_HERO_Y      16
#define WX_TXT_X       148
#define WX_FC_X        312
#define WX_FC_COL      94
#define WX_FC_N        5
#define WX_DIV_Y       174

static void wx_line(uint8_t *fb, int x, int y, const char *fmt, ...)
{
    char buf[80];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    draw_mixed(fb, x, y, buf, false, true);
}

static void draw_mixed_center_in(uint8_t *fb, int x, int box_w, int y, const char *s);

/* 按码位截断（宽列里放长天气词，别溢到下一列）。 */
static void trunc_cp(char *dst, size_t cap, const char *src, int max_cp)
{
    const uint8_t *p = (const uint8_t *)src;
    size_t o = 0;
    int n = 0;
    while (*p && n < max_cp) {
        int len = ((*p & 0x80) == 0) ? 1 : ((*p & 0xE0) == 0xC0) ? 2 : ((*p & 0xF0) == 0xE0) ? 3 : 4;
        if (o + (size_t)len + 1 >= cap) break;
        memcpy(dst + o, p, (size_t)len);
        o += (size_t)len;
        p += len;
        n++;
    }
    dst[o] = '\0';
}

/* 距日落：本地时间与 "HH:MM" 比，返回一句话；算不出就返回空串。 */
static void wx_daylight_left(const char *sunset, char *out, size_t cap)
{
    out[0] = '\0';
    if (!sunset || strlen(sunset) < 5) return;
    time_t now = time(NULL);
    struct tm tm_now;
    localtime_r(&now, &tm_now);
    int sh = atoi(sunset);
    const char *colon = strchr(sunset, ':');
    int sm = colon ? atoi(colon + 1) : 0;
    int nowm = tm_now.tm_hour * 60 + tm_now.tm_min;
    int setm = sh * 60 + sm;
    if (tm_now.tm_year < 120) return;          /* 还没对时 */
    if (nowm >= setm) {
        snprintf(out, cap, "已日落");
    } else {
        int left = setm - nowm;
        snprintf(out, cap, "距日落 %d:%02d", left / 60, left % 60);
    }
}

/* 温度区间「3–8」：分隔横线自己画，别用 '~'。
   '~' 在 24px 字模里落在大写高度（数字顶端那一带），一屏看下来像是数字上方多了道线；
   这里在字高的垂直中点补一条 3px 短横，左右各留 4px，视觉上才是"中间的低–高"。 */
static void wx_temp_range(uint8_t *fb, int x, int box_w, int y, const char *lo, const char *hi)
{
    const int dash_w = 9;
    const int pad = 4;
    int wl = mixed_width(lo), wh = mixed_width(hi);
    int total = wl + pad * 2 + dash_w + wh;
    int cx = x + (box_w - total) / 2;
    if (cx < x) cx = x;
    draw_mixed(fb, cx, y, lo, false, true);
    int dx = cx + wl + pad;
    fill_rect(fb, dx, y + FONT14X24_H / 2 - 1, dx + dash_w - 1, y + FONT14X24_H / 2, true);
    draw_mixed(fb, dx + dash_w + pad, y, hi, false, true);
}

/* 当前温度「4°C」：字库没有 U+00B0 / U+2103，度号用 3x3 空心点手绘，后面接大写 C。
   24px 字高下看起来就是标准摄氏度符号，且不需要动字库。 */
static int wx_temp_c(uint8_t *fb, int x, int y, const char *num)
{
    const int x1 = draw_mixed(fb, x, y, num, false, true);
    const int cx = x1 + 6, cy = y + 4;          /* 度号圆心：贴数字顶沿（数字墨高 17px） */
    set_pixel(fb, cx - 1, cy - 1, true);
    set_pixel(fb, cx,     cy - 1, true);
    set_pixel(fb, cx + 1, cy - 1, true);
    set_pixel(fb, cx - 2, cy,     true);
    set_pixel(fb, cx + 2, cy,     true);
    set_pixel(fb, cx - 1, cy + 1, true);
    set_pixel(fb, cx,     cy + 1, true);
    set_pixel(fb, cx + 1, cy + 1, true);
    /* C 是圆体，墨高 18px 且顶部过冲 3px，下移 3px 才和数字上下对齐 */
    return draw_mixed(fb, x1 + 12, y + 3, "C", false, true);
}

/* 底部一行「天气关怀」：按当前状况给一句人话，纯本地判断，不联网。
   优先级从"有危险"往"只是舒适"排，命中最要紧的那一条就收。
   D407：拆成「情境 / 建议」两行搬到下屏 OLED，每类备 3 句轮换，
   种子按「日期 + 小时」变，同一天不同时段进来换一句，停留时不闪。 */
static uint8_t wx_care_rot(const wx_data_t *w)
{
    static char last_key[32];
    static uint8_t idx = 0;
    struct tm tmv;
    time_t now = time(NULL);
    localtime_r(&now, &tmv);
    char key[32];
    snprintf(key, sizeof(key), "%s|%d", w->days[0].date, (int)tmv.tm_hour);
    if (strcmp(key, last_key) != 0) {
        snprintf(last_key, sizeof(last_key), "%s", key);
        idx = (uint8_t)((tmv.tm_yday * 7 + tmv.tm_hour * 13 + (unsigned)now % 97) & 0xFF);
    }
    return idx;
}

static void wx_care_lines(const wx_data_t *w, char *l1, size_t c1, char *l2, size_t c2)
{
    const char *t = w->text;
    int tmin = atoi(w->days[0].tmin);
    int tmax = atoi(w->days[0].tmax);
    int wind = atoi(w->wind_scale);
    int humi = atoi(w->humidity);
    const int r = wx_care_rot(w) % 3;
    const char *a = NULL, *b = NULL;

    static const char *HA_A[] = { "下冰雹了", "有冰雹", "冰雹天" };
    static const char *HA_B[] = { "找地方躲一下", "别在外面久留", "护住头快走" };
    static const char *SN_A[] = { "下雪了", "有雪", "雪天" };
    static const char *SN_B[] = { "路面湿滑 慢点走", "注意脚下防滑", "出门加件厚的" };
    static const char *TH_A[] = { "有雷雨", "打雷了", "雷雨天" };
    static const char *TH_B[] = { "避开空旷和树下", "别在窗边久站", "等雨停了再走" };
    static const char *RC_A[] = { "有雨还冷", "下雨又降温", "雨天偏冷" };
    static const char *RC_B[] = { "带伞 再多穿一件", "雨具和外套都带上", "别淋着 当心着凉" };
    static const char *RN_A[] = { "有雨", "今天有雨", "下雨了" };
    static const char *RN_B[] = { "出门记得带伞", "伞别忘了", "路上慢点 别溅一身" };
    static const char *FG_A[] = { "能见度低", "有雾", "雾霾天" };
    static const char *FG_B[] = { "出行留神", "开车慢一点", "敏感的话戴个口罩" };
    static const char *DU_A[] = { "有浮尘", "风里带沙", "沙尘天" };
    static const char *DU_B[] = { "关好门窗", "少在户外待", "出门护住口鼻" };
    static const char *CL_A[] = { "严寒", "冷得厉害", "零下天气" };
    static const char *CL_B[] = { "注意防冻", "手别露在外面", "路面可能结冰" };
    static const char *HT_A[] = { "高温", "今天很热", "晒得厉害" };
    static const char *HT_B[] = { "注意补水防晒", "正午少出门", "别顶着日头走" };
    static const char *WD_A[] = { "风大", "风有点猛", "大风天" };
    static const char *WD_B[] = { "注意防风", "帽子抓紧点", "骑车留神侧风" };
    static const char *CM_A[] = { "明日降温", "明天要冷下来", "明天变天" };
    static const char *CM_B[] = { "记得添衣", "今晚把厚衣备好", "别按今天的穿" };
    static const char *CD_A[] = { "早晚偏冷", "昼夜温差大", "夜里凉" };
    static const char *CD_B[] = { "注意添衣", "出门带件外套", "睡前关好窗" };
    static const char *HM_A[] = { "湿度偏大", "有点闷", "潮气重" };
    static const char *HM_B[] = { "注意通风", "屋里开开窗", "衣物当心返潮" };
    static const char *OK_A[] = { "天气平稳", "天气不错", "晴得干净" };
    static const char *OK_B[] = { "适合外出", "出去走走正好", "适合翻两页书" };

    if (strstr(t, "雹")) { a = HA_A[r]; b = HA_B[r]; }
    else if (strstr(t, "雪")) { a = SN_A[r]; b = SN_B[r]; }
    else if (strstr(t, "雷")) { a = TH_A[r]; b = TH_B[r]; }
    else if (strstr(t, "雨") && w->days[0].tmin[0] && tmin <= 5) { a = RC_A[r]; b = RC_B[r]; }
    else if (strstr(t, "雨")) { a = RN_A[r]; b = RN_B[r]; }
    else if (strstr(t, "雾") || strstr(t, "霾")) { a = FG_A[r]; b = FG_B[r]; }
    else if (strstr(t, "沙") || strstr(t, "尘")) { a = DU_A[r]; b = DU_B[r]; }
    else if (w->days[0].tmax[0] && tmax <= 0) { a = CL_A[r]; b = CL_B[r]; }
    else if (w->days[0].tmax[0] && tmax >= 33) { a = HT_A[r]; b = HT_B[r]; }
    else if (wind >= 5) { a = WD_A[r]; b = WD_B[r]; }
    else if (w->days[1].tmax[0] && w->days[0].tmax[0] &&
             atoi(w->days[1].tmax) - tmax <= -5) {
        a = CM_A[r];
        static char drop[32];
        snprintf(drop, sizeof(drop), "降 %d 度 记得添衣", tmax - atoi(w->days[1].tmax));
        b = (r == 0) ? drop : CM_B[r];
    }
    else if (w->days[0].tmin[0] && tmin <= 3) { a = CD_A[r]; b = CD_B[r]; }
    else if (humi >= 85) { a = HM_A[r]; b = HM_B[r]; }
    else { a = OK_A[r]; b = OK_B[r]; }

    snprintf(l1, c1, "%s", a ? a : "");
    snprintf(l2, c2, "%s", b ? b : "");
}

/* D401：预报日期「12-20」中间的 '-' 字模落在格子下部，看着像下划线（用户反馈"中间是下划线"）。
   拆成「12」+ 手绘中线横线 + 「20」：横线压在第 11..12 行，与 24 号字中线对齐。 */
static void draw_fc_date(uint8_t *fb, int cx, int colw, int y, const char *mmdd)
{
    const char *dash = strchr(mmdd, '-');
    if (!dash) { draw_mixed_center_in(fb, cx, colw, y, mmdd); return; }
    char a[8], b[8];
    int la = (int)(dash - mmdd);
    if (la > 7) la = 7;
    memcpy(a, mmdd, (size_t)la); a[la] = '\0';
    snprintf(b, sizeof(b), "%s", dash + 1);
    const int gap = 10;                       /* 横线两侧各留 3px */
    const int total = mixed_width(a) + gap + mixed_width(b);
    int x = cx + (colw - total) / 2;
    draw_mixed(fb, x, y, a, false, true);
    x += mixed_width(a);
    fill_rect(fb, x + 3, y + 11, x + 6, y + 12, true);
    x += gap;
    draw_mixed(fb, x, y, b, false, true);
}

/* D407：把关怀两行交给下屏 OLED 用（上屏不再画这一行）。 */
void render_weather_care(char *l1, int c1, char *l2, int c2)
{
    if (l1 && c1 > 0) l1[0] = '\0';
    if (l2 && c2 > 0) l2[0] = '\0';
    const wx_data_t *w = weather_data();
    if (!w || !w->valid) return;
    wx_care_lines(w, l1, (size_t)c1, l2, (size_t)c2);
}

void render_weather(uint8_t *fb, const ui_t *ui)
{
    (void)ui;
    display_fb_clear(fb, true);

    const wx_data_t *w = weather_data();
    const bool busy = weather_busy();

    if (!w->valid) {
        /* 第一次进页 / 上次失败：整屏只给状态，别画半张空版面。 */
        const char *m;
        const char *sub = NULL;
        if (busy || (w->err == 0 && !w->valid)) {
            m = i18n_str(I18N_WX_LOADING);
        } else {
            m = i18n_str(I18N_WX_FAIL);
            sub = wx_err_text(w->err);
            if (!sub || !*sub) sub = NULL;
        }
        int y = (SCR_H - FONT14X24_H) / 2 - (sub ? PY / 2 : 0);
        draw_mixed(fb, (SCR_W - mixed_width(m)) / 2, y, m, false, true);
        if (sub) {
            draw_mixed(fb, (SCR_W - mixed_width(sub)) / 2, y + PY, sub, false, true);
        }
        return;
    }

    /* 左上：128px 原生主图标（1:1，不缩放） */
    draw_icon_sz(fb, WX_HERO_X, WX_HERO_Y, WH_W, WH_H, wx_hug[weather_icon_index(w->icon)], 1);

    /* 图标右侧：城市 / 温度 / 状况 / 高低温（D407 整体下移到 16 起，与图标顶端对齐） */
    draw_mixed(fb, WX_TXT_X, 16, w->city, false, true);
    wx_temp_c(fb, WX_TXT_X, 46, w->temp);
    wx_line(fb, WX_TXT_X, 76, "%s", w->text);
    if (w->days[0].tmax[0]) {
        /* 低在前：3°C/9°C，不写 9/3，免得读成零下；单位与主温度统一用 °C */
        int xr = wx_temp_c(fb, WX_TXT_X, 106, w->days[0].tmin);
        xr = draw_mixed(fb, xr + 2, 106, "/", false, true);
        wx_temp_c(fb, xr + 2, 106, w->days[0].tmax);
    }
    /* 右上：5 列预报。左边那块已经是今天，这里从明天起排，标日期不标今天/明天。 */
    for (int i = 0; i < WX_FC_N && i + 1 < WX_DAY_N; i++) {
        const wx_day_t *d = &w->days[i + 1];
        if (!d->text[0]) continue;
        const int cx = WX_FC_X + i * WX_FC_COL;
        draw_fc_date(fb, cx, WX_FC_COL, 16, d->date);
        draw_icon_sz(fb, cx + (WX_FC_COL - WM_W) / 2, 48, WM_W, WM_H,
                     wx_mid[weather_icon_index(d->icon)], 1);
        char cond[24];
        trunc_cp(cond, sizeof(cond), d->text, 3);
        draw_mixed_center_in(fb, cx, WX_FC_COL, 110, cond);
        /* 温度区间「3–8」：分隔横线手绘在字高中点，不用 '~'（它落在大写高度） */
        wx_temp_range(fb, cx, WX_FC_COL, 140, d->tmin, d->tmax);
    }

    /* 下半屏：分隔线 + 湿度/风 + 日出日落/距日落。
       D407：关怀句搬去下屏后这里只剩两行，按「17 / 18 / 16」三段重排，
       顶底留白基本对称，不再贴着 244 行把版面撑满。 */
    fill_rect(fb, MW, WX_DIV_Y, SCR_W - MW - 1, WX_DIV_Y, true);

    wx_line(fb, MW + 4, 190, "%s %s%%", i18n_str(I18N_WX_HUMI), w->humidity);
    /* 风：接口给的 wind_dir 本身就是「西北风」，再拼一个「风」会变成「西北风风1级」 */
    {
        const char *wu = i18n_str(I18N_WX_WIND);
        size_t wl = strlen(w->wind_dir), ul = strlen(wu);
        char wtxt[48];
        if (ul && wl >= ul && strcmp(w->wind_dir + wl - ul, wu) == 0) {
            snprintf(wtxt, sizeof(wtxt), "%s%s级", w->wind_dir, w->wind_scale);
        } else {
            snprintf(wtxt, sizeof(wtxt), "%s%s%s级", w->wind_dir, wu, w->wind_scale);
        }
        draw_mixed(fb, 280, 190, wtxt, false, true);
    }
    if (w->upd[0]) {
        char buf[48];
        snprintf(buf, sizeof(buf), "%s %s", i18n_str(I18N_WX_UPDATED), w->upd);
        draw_mixed(fb, SCR_W - MW - 4 - mixed_width(buf), 190, buf, false, true);
    }

    if (w->sunrise[0]) {
        wx_line(fb, MW + 4, 232, "%s %s", i18n_str(I18N_WX_SUNRISE), w->sunrise);
    }
    if (w->sunset[0]) {
        wx_line(fb, 280, 232, "%s %s", i18n_str(I18N_WX_SUNSET), w->sunset);
        char dl[32];
        wx_daylight_left(w->sunset, dl, sizeof(dl));
        if (dl[0]) {
            draw_mixed(fb, SCR_W - MW - 4 - mixed_width(dl), 232, dl, false, true);
        }
    }
}

/* ── 塔罗页：抽牌（三张牌背横排）/ 解牌（三组释义一屏）────────────────── */

/* 三张牌横排几何：31 + 202 + 62 + 202 + 62 + 202 + 31 = 792（主屏三等分，格宽 264，
 * 牌在格内居中）。牌面用 1.54 现役导出版 202x200 原尺寸 1:1，不缩放；
 * 垂直居中：牌占 20..219，牌位标签落在 228 行（24 号字高 24，收到 252），底留 20px。 */
#define TAROT_GAP         62
#define TAROT_X0          31
#define TAROT_LABEL_Y    228
#define TAROT_CARD_Y      20

/* 解牌页：三组「标题 + 释义」，组内行距 28，组间再空 20；整块在屏内垂直居中
   （D368：原来从 12 起排、底部空 70 多像素，看着上重下轻）。 */
#define TAROT_READ_LINE   28
#define TAROT_READ_GROUP  20
/* 整块高 = 3*(行距 + 字高) + 2*组间距 = 3*52 + 40 = 196，(272-196)/2 = 38 */
#define TAROT_READ_Y0     38

/* 画一张 1bpp 位图；rot180=true 时原地旋转 180°（塔罗逆位）。 */
static void blit_bitmap(uint8_t *fb, int dx, int dy, const uint8_t *bits,
                        int w, int h, int stride, bool rot180)
{
    for (int y = 0; y < h; y++) {
        const int sy = rot180 ? (h - 1 - y) : y;
        const uint8_t *row = &bits[sy * stride];
        for (int x = 0; x < w; x++) {
            const int sx = rot180 ? (w - 1 - x) : x;
            bool on = (row[sx >> 3] & (0x80 >> (sx & 7))) != 0;
            set_pixel(fb, dx + x, dy + y, on);
        }
    }
}

/* 在 [x, x+box_w) 区间内水平居中画一行；超宽时退化为左对齐，不往左溢出。 */
static void draw_mixed_center_in(uint8_t *fb, int x, int box_w, int y, const char *s)
{
    const int w = mixed_width(s);
    int x0 = x + (box_w - w) / 2;
    if (x0 < x) x0 = x;
    draw_mixed(fb, x0, y, s, false, true);
}

/* ── 塔罗 AI 解读页（#416）─────────────────────────────────────────────────
   一屏 8 行，行距 30，整块在屏内垂直居中（7*30 + 24 = 234，(272-234)/2 = 19）。
   页码不再印在上屏（D368）：挪到下屏 OLED 左右箭头之间。 */

#define TAROT_AI_LINES      8
#define TAROT_AI_LINE_H     30
#define TAROT_AI_Y0         19     /* D368：行距拉开后总体居中，上 19 / 下 19 */
#define TAROT_AI_MAX_LINES  120
#define TAROT_AI_LINE_BUF   96

/* 塔罗解读折行的行首禁则：这些字符不许起行（否则出现单独一个「。」占一行）。 */
static bool tarot_no_start(uint32_t cp)
{
    switch (cp) {
    /* D369：原来写的是多字节字符常量（case '。'），C 里那是实现定义的整数，
       和 utf8 解出来的码位对不上——禁则一直没真正生效，句号照样单独起行。
       统一改成码位。 */
    case 0xFF0C:  /* ， */
    case 0x3002:  /* 。 */
    case 0x3001:  /* 、 */
    case 0xFF1B:  /* ； */
    case 0xFF1A:  /* ： */
    case 0xFF01:  /* ！ */
    case 0xFF1F:  /* ？ */
    case 0xFF09:  /* ） */
    case 0x3011:  /* 】 */
    case 0x300B:  /* 》 */
    case 0x300D:  /* 」 */
    case 0x300F:  /* 』 */
    case 0x2026:  /* … */
    case 0xFF0E:  /* ． */
    case 0x00B7:  /* · */
    case ',':
    case '.':
    case ';':
    case ':':
    case '!':
    case '?':
    case ')':
    case ']':
        return true;
    default:
        return false;
    }
}

/* 逐字累加码位宽度折行；\n 当硬换行。返回行数。
   D368：加行首禁则——断点正好落在标点上时，把本行最后一个字符退到下一行，
   让标点和那个字符一起下去（不退字的话句号会单独占一行）。 */
static int tarot_ai_wrap(const char *s, const char **starts, int *lens)
{
    const int maxw = g_display.m.line_w;
    int n = 0;
    const char *p = s;
    while (*p && n < TAROT_AI_MAX_LINES) {
        const char *line0 = p;
        int w = 0;
        while (*p && *p != '\n') {
            uint32_t cp;
            int ni = utf8_next(p, 0, &cp);
            int cw = menu_cp_pitch(cp);
            if (w + cw > maxw) {
                if (tarot_no_start(cp)) {
                    const char *last = line0, *q = line0;
                    while (q < p) {
                        uint32_t t; int nq = utf8_next(q, 0, &t);
                        if (nq <= 0) break;
                        last = q; q += nq;
                    }
                    if (last > line0) p = last;
                }
                break;
            }
            w += cw;
            p += ni;
        }
        starts[n] = line0;
        lens[n] = (int)(p - line0);
        n++;
        while (*p == '\n') p++;
    }
    return n;
}

static int tarot_ai_page_count(void)
{
    const char *txt = tarot_ai_text();
    if (!txt || !*txt) return 1;
    static const char *starts[TAROT_AI_MAX_LINES];
    static int lens[TAROT_AI_MAX_LINES];
    int n = tarot_ai_wrap(txt, starts, lens);
    int pages = (n + TAROT_AI_LINES - 1) / TAROT_AI_LINES;
    return pages < 1 ? 1 : pages;
}

int render_tarot_ai_pages(void)
{
    return tarot_ai_page_count();
}

static void render_tarot_ai(uint8_t *fb, const tarot_state_t *t)
{
    const int st = tarot_ai_state();
    const char *txt = tarot_ai_text();

    if (st == TAROT_AI_READY && txt && *txt) {
        static const char *starts[TAROT_AI_MAX_LINES];
        static int lens[TAROT_AI_MAX_LINES];
        static char line[TAROT_AI_LINE_BUF];
        int n = tarot_ai_wrap(txt, starts, lens);
        int pages = (n + TAROT_AI_LINES - 1) / TAROT_AI_LINES;
        if (pages < 1) pages = 1;
        int pg = t->ai_page;
        if (pg >= pages) pg = pages - 1;
        for (int k = 0; k < TAROT_AI_LINES; k++) {
            int i = pg * TAROT_AI_LINES + k;
            if (i >= n) break;
            int l = lens[i] < TAROT_AI_LINE_BUF - 1 ? lens[i] : TAROT_AI_LINE_BUF - 1;
            memcpy(line, starts[i], (size_t)l);
            line[l] = '\0';
            draw_mixed(fb, MW, TAROT_AI_Y0 + k * TAROT_AI_LINE_H, line, false, true);
        }
        /* 页码与键位提示都不再印在上屏（D223 移走提示，D368 移走页码）：
           下屏 OLED 呼吸左右箭头，页码落在两箭头之间。 */
        return;
    }

    /* 还没文本：整屏只留状态文案，别让人看见空版。 */
    const char *m;
    const char *sub = NULL;
    if (!llm_ready()) {
        /* 三家都没填 key：这不是“请求失败”，别让人以为是程序坏了。 */
        m = i18n_str(I18N_TAROT_AI_NOKEY);
        sub = i18n_str(I18N_KEYS_HINT);
    } else if (st == TAROT_AI_FAIL) {
        m = i18n_str(I18N_TAROT_AI_FAIL);
        sub = tarot_ai_status();
        if (!sub || !*sub) sub = NULL;
    } else {
        m = i18n_str(I18N_TAROT_AI_WAIT);
    }
    int y = (SCR_H - FONT14X24_H) / 2 - (sub ? PY / 2 : 0);
    draw_mixed(fb, (SCR_W - mixed_width(m)) / 2, y, m, false, true);
    if (sub) {
        draw_mixed(fb, (SCR_W - mixed_width(sub)) / 2, y + PY, sub, false, true);
    }
    /* D369：失败/没密钥时给第二条路，别让人以为只能一直重试。 */
    if (st == TAROT_AI_FAIL || !llm_ready()) {
        const char *h = "← 回牌义  空格重试";
        draw_mixed(fb, (SCR_W - mixed_width(h)) / 2, y + PY * 2, h, false, false);
    }
}

/* ── 单张牌详解页（D369）────────────────────────────────────────────────
   牌义页回车进来：标题（位置・牌名（正/逆位））+ 分隔线 + 详解正文 6 行。
   ↑↓ 切三张牌，回车/退格回牌义页。 */
#define TAROT_DETAIL_LINES 6
static void render_tarot_detail(uint8_t *fb, const ui_t *ui)
{
    static const i18n_key_t k_pos[TAROT_SPREAD] = {
        I18N_TAROT_PAST, I18N_TAROT_NOW, I18N_TAROT_FUTURE,
    };
    const tarot_state_t *t = &ui->tarot;
    int sel = t->detail_sel;
    if (sel < 0) sel = 0;
    if (sel >= TAROT_SPREAD) sel = TAROT_SPREAD - 1;
    const int idx = t->idx[sel];
    if (idx < 0 || idx >= TAROT_CARD_COUNT) return;

    char head[96];
    snprintf(head, sizeof(head), "%s・%s（%s）",
             i18n_str(k_pos[sel]), tarot_name[idx],
             i18n_str(t->rev[sel] ? I18N_TAROT_REVERSED : I18N_TAROT_UPRIGHT));
    draw_mixed(fb, MW, MH, head, false, true);

    const int ly = MH + FONT14X24_H + 8;
    for (int x = MW; x < SCR_W - MW; x++) set_pixel(fb, x, ly, true);

    /* 正文折行：与 AI 页同一套字宽与禁则口径。 */
    static const char *starts[TAROT_AI_MAX_LINES];
    static int lens[TAROT_AI_MAX_LINES];
    static char line[TAROT_AI_LINE_BUF];
    const char *txt = tarot_detail[idx];
    int n = tarot_ai_wrap(txt, starts, lens);
    if (n > TAROT_DETAIL_LINES) n = TAROT_DETAIL_LINES;

    /* 整块在分隔线以下垂直居中：行少就拉开行距（36），行多退回 28。 */
    const int area_top = ly + 14;
    const int area_bot = SCR_H - MH;
    int lh = 36;
    while (n > 1 && (n - 1) * lh + FONT14X24_H > area_bot - area_top) lh -= 2;
    if (lh < 26) lh = 26;
    const int block_h = (n > 0 ? (n - 1) * lh + FONT14X24_H : 0);
    const int y0 = area_top + ((area_bot - area_top) - block_h) / 2;
    for (int k = 0; k < n; k++) {
        int l = lens[k] < TAROT_AI_LINE_BUF - 1 ? lens[k] : TAROT_AI_LINE_BUF - 1;
        memcpy(line, starts[k], (size_t)l);
        line[l] = '\0';
        draw_mixed(fb, MW, y0 + k * lh, line, false, true);
    }
}

/* D393：解牌读完后的「要不要收进文库」确认页。两枚按钮横排，选中 3px 粗框。
   不用黑底填充——大面积黑块在墨水屏上残影重，粗框一样能看出选没选中。 */
static void render_tarot_save(uint8_t *fb, const ui_t *ui)
{
    const char *l1 = "解牌已读完";
    const char *l2 = "要存进文库吗";
    draw_mixed(fb, (SCR_W - mixed_width(l1)) / 2, 60, l1, false, true);
    draw_mixed(fb, (SCR_W - mixed_width(l2)) / 2, 96, l2, false, true);

    static const char *const opts[2] = { "保存", "取消" };
    const int bw = 200, bh = 72, gap = 64;
    const int x0 = SCR_W / 2 - (bw * 2 + gap) / 2;
    for (int i = 0; i < 2; i++) {
        const int x = x0 + i * (bw + gap);
        const int y = 160;
        const bool on = (ui->tarot_save_sel == i);
        const int t = on ? 3 : 1;
        for (int k = 0; k < t; k++) {
            fill_rect(fb, x + k, y + k, x + bw - 1 - k, y + k, true);
            fill_rect(fb, x + k, y + bh - 1 - k, x + bw - 1 - k, y + bh - 1 - k, true);
            fill_rect(fb, x + k, y + k, x + k, y + bh - 1 - k, true);
            fill_rect(fb, x + bw - 1 - k, y + k, x + bw - 1 - k, y + bh - 1 - k, true);
        }
        const int tw = mixed_width(opts[i]);
        draw_mixed(fb, x + (bw - tw) / 2, y + (bh - FONT14X24_H) / 2, opts[i], false, on);
    }
}

void render_tarot(uint8_t *fb, const ui_t *ui)
{
    display_fb_clear(fb, true);
    const tarot_state_t *t = &ui->tarot;

    static const i18n_key_t k_pos[TAROT_SPREAD] = {
        I18N_TAROT_PAST, I18N_TAROT_NOW, I18N_TAROT_FUTURE,
    };

    /* D356：历史列表（Ctrl+H 进）。每行「时间 + 三张牌名」，逆位牌名前带 *。 */
    if (ui->tarot_hist_open) {
        draw_mixed(fb, MW, MH, i18n_str(I18N_TAROT_HIST), false, false);
        const int hn = tarot_hist_count();
        if (hn == 0) {
            const char *e = i18n_str(I18N_TAROT_NO_HIST);
            draw_mixed(fb, (SCR_W - mixed_width(e)) / 2, SCR_H / 2 - 12, e, false, false);
            return;
        }
        int htop = 0;
        if (ui->tarot_hist_sel >= LIST_VISIBLE)
            htop = ui->tarot_hist_sel - LIST_VISIBLE + 1;
        for (int r = 0; r < LIST_VISIBLE && htop + r < hn; r++) {
            const int k = htop + r;
            const tarot_hist_t *h = tarot_hist_at(k);
            if (!h) continue;
            const int y = LIST_Y0 + r * PY;
            if (k == ui->tarot_hist_sel) draw_arrow_tri(fb, MW, y, true);
            char tbuf[24];
            if (h->ts >= 100000) {
                const time_t tt = (time_t)h->ts;
                struct tm tmv;
                if (localtime_r(&tt, &tmv))
                    snprintf(tbuf, sizeof(tbuf), "%02d-%02d %02d:%02d",
                             tmv.tm_mon + 1, tmv.tm_mday, tmv.tm_hour, tmv.tm_min);
                else snprintf(tbuf, sizeof(tbuf), "--");
            } else {
                snprintf(tbuf, sizeof(tbuf), "--");
            }
            char line[160];
            int o = snprintf(line, sizeof(line), "%s  ", tbuf);
            for (int i = 0; i < TAROT_SPREAD && o < (int)sizeof(line) - 40; i++) {
                const int idx = h->idx[i];
                if (idx < 0 || idx >= TAROT_CARD_COUNT) continue;
                o += snprintf(line + o, sizeof(line) - (size_t)o, "%s%s%s",
                              i ? " " : "", h->rev[i] ? "*" : "", tarot_name[idx]);
            }
            draw_mixed(fb, LIST_TEXT_X, y, line, false, false);
        }
        return;
    }

    if (t->stage == TAROT_STAGE_READ) {
        if (t->read_page == 3) {
            render_tarot_save(fb, ui);
            return;
        }
        if (t->read_page == 2) {
            render_tarot_detail(fb, ui);
            return;
        }
        if (t->read_page == 1) {
            render_tarot_ai(fb, t);
            return;
        }
        for (int i = 0; i < TAROT_SPREAD; i++) {
            const int idx = t->idx[i];
            if (idx < 0 || idx >= TAROT_CARD_COUNT) continue;
            const int y = TAROT_READ_Y0 + i * (TAROT_READ_LINE * 2 + TAROT_READ_GROUP);
            char head[96];
            snprintf(head, sizeof(head), "%s・%s（%s）",
                     i18n_str(k_pos[i]), tarot_name[idx],
                     i18n_str(t->rev[i] ? I18N_TAROT_REVERSED : I18N_TAROT_UPRIGHT));
            draw_mixed(fb, MW, y, head, false, true);
            draw_mixed(fb, MW, y + TAROT_READ_LINE,
                       t->rev[i] ? tarot_rev[idx] : tarot_up[idx], false, true);
        }
        return;   /* 牌义页也不印提示：下屏闪「空格」 */
    }

    /* 抽牌阶段：未翻开的画牌背，已翻开的画牌面（逆位旋转 180°）。 */
    for (int i = 0; i < TAROT_SPREAD; i++) {
        const int x = TAROT_X0 + i * (TAROT_CARD_W + TAROT_GAP);
        const int idx = t->idx[i];
        char label[64];
        if (i < t->drawn && idx >= 0 && idx < TAROT_CARD_COUNT) {
            blit_bitmap(fb, x, TAROT_CARD_Y, tarot_card_bits[idx],
                        TAROT_CARD_W, TAROT_CARD_H, TAROT_CARD_STRIDE, t->rev[i] != 0);
            snprintf(label, sizeof(label), "%s・%s", i18n_str(k_pos[i]), tarot_name[idx]);
        } else {
            blit_bitmap(fb, x, TAROT_CARD_Y, tarot_back_bits,
                        TAROT_CARD_W, TAROT_CARD_H, TAROT_CARD_STRIDE, false);
            snprintf(label, sizeof(label), "%s", i18n_str(k_pos[i]));
        }
        draw_mixed_center_in(fb, x, TAROT_CARD_W, TAROT_LABEL_Y, label);
    }
}

/* ── 写前菜单：新建 / 打开 ──────────────────────────────────────────────── */

void render_write_menu(uint8_t *fb, int focus)
{
    display_fb_clear(fb, true);

    static const i18n_key_t keys[2] = { I18N_MENU_NEW, I18N_MENU_OPEN };
    const char *labels[2];
    int widths[2];
    for (int i = 0; i < 2; i++) {
        labels[i] = i18n_str(keys[i]);
        widths[i] = mixed_width(labels[i]);
    }

    int y = (SCR_H - 2 * FONT14X24_H - PY) / 2 + 12;
    for (int i = 0; i < 2; i++) {
        int x = (SCR_W - widths[i]) / 2;
        draw_bracketed(fb, x, y, labels[i], i == focus, false);
        y += PY;
    }
}

/* ── 占位页面 ───────────────────────────────────────────────────────────── */

void render_placeholder(uint8_t *fb, const char *title)
{
    display_fb_clear(fb, true);

    int len = (int)strlen(title);
    int tw = len * PX;
    int x = (SCR_W - tw) / 2;
    int y = (SCR_H - FONT14X24_H) / 2 - 20;
    draw_text(fb, x, y, title, false);

    const char *hint = "(placeholder)";
    int hlen = (int)strlen(hint);
    int htw = hlen * PX;
    draw_text(fb, (SCR_W - htw) / 2, y + PY, hint, false);
}

/* ── 文库页：左列表 + 右日历网格 ────────────────────────────────────────── */

void render_library(uint8_t *fb, const ui_t *ui)
{
    display_fb_clear(fb, true);
    const char *lib_title = i18n_str(I18N_LIB_TITLE);
    draw_text(fb, MW, MH, lib_title, false);
    // 模式标签：列表 / 日历，紧跟标题右侧
    const char *mode = i18n_str(ui->lib_zone == 1 ? I18N_LIB_MODE_CAL : I18N_LIB_MODE_LIST);
    int mode_x = MW + mixed_width(lib_title) + PX;
    draw_text(fb, mode_x, MH, mode, false);

    // 当前本地时间；未对时回退占位月份与对齐。
    struct tm now;
    bool synced = time_sync_local_tm(&now);
    int cur_y  = synced ? now.tm_year + 1900 : 0;
    int cur_m  = synced ? now.tm_mon + 1      : 0;
    int today  = synced ? now.tm_mday         : 0;
    // 日历视图所选年月（可翻月）；未对时占位 2026-11。
    int cy = ui->cal_year  > 0 ? ui->cal_year  : 2026;
    int cm = ui->cal_month > 0 ? ui->cal_month : 11;

    char my[24];
    snprintf(my, sizeof(my), "%02d-%04d", cm, cy);
    draw_text(fb, SCR_W - MW - 7 * PX,
              MH, my, false);

    // 当月天数与 1 号星期（0=周日），按所选年月。
    static const int dim[12] = {31,28,31,30,31,30,31,31,30,31,30,31};
    int days = dim[cm - 1];
    if (cm == 2 && ((cy % 4 == 0 && cy % 100 != 0) || cy % 400 == 0))
        days = 29;
    struct tm t1;
    memset(&t1, 0, sizeof(t1));
    t1.tm_year = cy - 1900;
    t1.tm_mon  = cm - 1;
    t1.tm_mday = 1;
    mktime(&t1);
    int first_wday = t1.tm_wday;

    // 当月有文稿的日期黑点表。
    bool has[32] = {false};
    int total = doc_store_count();
    for (int i = 0; i < total; i++) {
        const doc_t *d = doc_store_get(i);
        if (d->mtime >= TIME_SYNC_VALID_AFTER) {
            struct tm dt;
            time_t t = (time_t)d->mtime;
            localtime_r(&t, &dt);
            if (dt.tm_year + 1900 == cy && dt.tm_mon + 1 == cm &&
                dt.tm_mday >= 1 && dt.tm_mday <= 31)
                has[dt.tm_mday] = true;
        }
    }

    // 左半：按日筛选后的文稿列表（视口随焦点滚动）
    int cnt = doc_store_filtered_count(ui->cal_year, ui->cal_month, ui->lib_day);
    /* 列表模式：标题与首条拉开 LIST_HEAD_GAP 区分层级；
       日历模式与右侧周表头同行对齐，不加这段间距。 */
    int y0 = (ui->lib_zone == 0) ? LIST_Y0 : (MH + PY);
    if (cnt == 0) {
        draw_text(fb, MW, y0, i18n_str(I18N_NO_ITEMS), false);
    } else {
        int top = 0;
        if (cnt > LIST_VISIBLE) {
            top = ui->lib_focus - (LIST_VISIBLE - 1);
            if (top < 0) top = 0;
            if (top > cnt - LIST_VISIBLE) top = cnt - LIST_VISIBLE;
        }
        for (int row = 0; row < LIST_VISIBLE && top + row < cnt; row++) {
            int k = top + row;
            int idx = doc_store_filtered_idx(ui->cal_year, ui->cal_month, ui->lib_day, k);
            char name[9 + DOC_TITLE_CP * 3 + 1];
            char shown[sizeof(name)];
            doc_store_display_name(idx, name, sizeof(name));
            /* D369：与「全部书籍」对齐，每行先印两位序号。 */
            char pre[16];
            snprintf(pre, sizeof(pre), "%02d", k + 1);
            truncate_to_width(name, 364 - (mixed_width(pre) + 12), shown, sizeof(shown));  // 不侵入右侧日历区
            bool sel = (ui->lib_zone == 0 && k == ui->lib_focus);
            int y = y0 + row * PY;
            if (sel) draw_arrow_tri(fb, MW, y, true);
            draw_text(fb, LIST_TEXT_X, y, pre, false);
            draw_text(fb, LIST_TEXT_X + mixed_width(pre) + 12, y, shown, false);
        }
    }

    // 右半：日历网格
    int cx0 = 400, cx1 = SCR_W - MW;
    int head_y = MH + PY;
    int top = head_y + PY;
    int bottom = SCR_H - MH;
    int cols = 7, rows = 5;
    int cw = (cx1 - cx0) / cols, ch = (bottom - top) / rows;

    static const char *wd[7] = {"S", "M", "T", "W", "T", "F", "S"};
    for (int c = 0; c < cols; c++) {
        int ww = PX;
        draw_text(fb, cx0 + c * cw + (cw - ww) / 2, head_y, wd[c], false);
    }

    // 网格线
    for (int x = cx0; x <= cx1; x++) {
        set_pixel(fb, x, top, true);
        set_pixel(fb, x, bottom, true);
    }
    for (int yy = top; yy <= bottom; yy++) {
        set_pixel(fb, cx0, yy, true);
        set_pixel(fb, cx1, yy, true);
    }
    for (int c = 1; c < cols; c++) {
        int x = cx0 + c * cw;
        for (int yy = top; yy <= bottom; yy++) set_pixel(fb, x, yy, true);
    }
    for (int r = 1; r < rows; r++) {
        int yy = top + r * ch;
        for (int x = cx0; x <= cx1; x++) set_pixel(fb, x, yy, true);
    }

    // 日期格：1 号对齐真实星期
    for (int d = 1; d <= days; d++) {
        int pos = first_wday + (d - 1);
        int row = pos / 7, col = pos % 7;
        if (row >= rows) continue;
        int gx = cx0 + col * cw, gy = top + row * ch;
        char ds[16];
        snprintf(ds, sizeof(ds), "%d", d);
        int dw = (int)strlen(ds) * PX;
        int dx = gx + (cw - dw) / 2;
        int dy = gy + (ch - FONT14X24_H) / 2;

        // 日历光标日 / 今日：整格黑底白字强调（今日高亮仅在所选年月为本机当前月）
        bool today_on = (cur_y == cy && cur_m == cm && d == today);
        bool on = (ui->lib_zone == 1 && d == ui->cal_day) || today_on;
        if (on)
            fill_rect(fb, gx, gy, gx + cw - 1, gy + ch - 1, true);
        draw_text(fb, dx, dy, ds, on);

        // 有文稿日右上角点：黑块日画白点，白底日画黑点
        if (has[d]) {
            int bx = gx + cw - 6, by = gy + 3;
            fill_rect(fb, bx, by, bx + 2, by + 2, !on);
        }
    }

    /* 条目小菜单浮层：打开 / 删除 */
    if (ui->lib_menu_open) {
        static const i18n_key_t menu_keys[2] = {
            I18N_MENU_OPEN, I18N_MENU_DELETE
        };
        int pw = 220;
        int px = (SCR_W - pw) / 2;
        int py = 84;
        int ph = 2 * PY + 12;
        /* 白色遮罩盖住后方列表/日历，再描黑色外框；选项水平居中。 */
        fill_rect(fb, px, py, px + pw - 1, py + ph - 1, false);
        draw_frame(fb, px, py, px + pw - 1, py + ph - 1);
        for (int i = 0; i < 2; i++) {
            int my = py + 6 + i * PY;
            const char *s = i18n_str(menu_keys[i]);
            bool sel = (i == ui->lib_menu_focus);
            int tx = bracketed_center_x(px, pw, s);
            draw_bracketed(fb, tx, my, s, sel, false);
        }
    }

    /* 删除确认提示条（覆盖底部一行） */
    if (ui->lib_confirm >= 0) {
        int cy = SCR_H - PY - 2;
        fill_rect(fb, MW, cy - 2, SCR_W - MW - 1,
                  cy + FONT14X24_H - 1 + 1, true);
        draw_mixed(fb, MW, cy, i18n_str(I18N_LIB_DEL_CONFIRM), true, false);
    }
}

/* ── 导出页：项目列表 + 二维码方式 / TXT 桩 ─────────────────────────────── */

void render_export(uint8_t *fb, const ui_t *ui)
{
    display_fb_clear(fb, true);
    draw_text(fb, MW, MH, i18n_str(I18N_EXPORT_TITLE), false);

    int cnt = doc_store_count();
    int y0 = LIST_Y0;

    if (cnt == 0) {
        draw_text(fb, MW, y0, i18n_str(I18N_NO_ITEMS), false);
    } else {
        int top = 0;
        if (cnt > LIST_VISIBLE) {
            top = ui->exp_focus - (LIST_VISIBLE - 1);
            if (top < 0) top = 0;
            if (top > cnt - LIST_VISIBLE) top = cnt - LIST_VISIBLE;
        }
        for (int row = 0; row < LIST_VISIBLE && top + row < cnt; row++) {
            int k = top + row;
            char name[9 + DOC_TITLE_CP * 3 + 1];
            char shown[sizeof(name)];
            doc_store_display_name(k, name, sizeof(name));
            /* 箭头让位后可用宽 752，再多收一个全角字(28px)余量，避免顶边。 */
            truncate_to_width(name, 724, shown, sizeof(shown));
            bool sel = (k == ui->exp_focus);
            int y = y0 + row * PY;
            if (sel) draw_arrow_tri(fb, MW, y, true);
            draw_text(fb, LIST_TEXT_X, y, shown, false);
        }
    }

    /* 方式弹窗：二维码 / WiFi，白色遮罩 + 黑色外框，选项水平居中。 */
    if (ui->exp_menu_open) {
        static const i18n_key_t mkey[2] = { I18N_EXPORT_QR, I18N_EXPORT_WIFI };
        int pw = 220;
        int px = (SCR_W - pw) / 2;
        int py = 84;
        int ph = 2 * PY + 12;
        fill_rect(fb, px, py, px + pw - 1, py + ph - 1, false);
        draw_frame(fb, px, py, px + pw - 1, py + ph - 1);
        for (int i = 0; i < 2; i++) {
            int my = py + 6 + i * PY;
            const char *s = i18n_str(mkey[i]);
            bool sel = (i == ui->exp_menu_focus);
            int tx = bracketed_center_x(px, pw, s);
            draw_bracketed(fb, tx, my, s, sel, false);
        }
    }
}

/* ── 设置页：开关桩 ────────────────────────────────────────────────────── */

/* WiFi STA 状态 → 界面文案（设置页与 WiFi 二级页共用，实时读栈状态）。 */
static const char *wifi_state_text(void)
{
    switch (wifi_sta_state()) {
    case WIFI_STA_CONNECTED:  return i18n_str(I18N_BT_CONNECTED);
    case WIFI_STA_CONNECTING: return i18n_str(I18N_BT_CONNECTING);
    case WIFI_STA_FAILED:     return i18n_str(I18N_WIFI_FAILED);
    case WIFI_STA_SAVED:      return i18n_str(I18N_SAVED);
    default:                  return i18n_str(I18N_WIFI_NOT_CONFIG);
    }
}

static const i18n_key_t FAMILY_KEYS[FONT_FAMILY_COUNT] = {
    I18N_FONT_FZX, I18N_FONT_HEI_HM,
    I18N_FONT_ZHSONG, I18N_FONT_CUHEISONG, I18N_FONT_LIUSONG,
};

/* 分组列表：固定行距（PY）从顶边往下排，条目少也留空，不撑满屏。
   focus 只在本页条目内；vals[i] 为空串则不画右值。 */
static void group_list(uint8_t *fb, int focus,
                       const i18n_key_t *keys, const char *const *vals, int n)
{
    const int pad = 4;
    for (int i = 0; i < n; i++) {
        int y = MH + i * PY;
        if (i == focus) draw_arrow_tri(fb, MW, y, true);
        draw_text(fb, LIST_TEXT_X, y, i18n_str(keys[i]), false);
        if (vals[i] && vals[i][0]) {
            int vw = mixed_width(vals[i]);
            draw_text(fb, SCR_W - MW - pad - vw, y, vals[i], false);
        }
    }
}

/* 一级设置：6 个分组，一屏放下，右值一律留空（状态都在组内页里）。 */
void render_settings(uint8_t *fb, const ui_t *ui)
{
    display_fb_clear(fb, true);

    static const i18n_key_t keys[SET_ITEM_COUNT] = {
        I18N_SET_CONN, I18N_SET_INPUT, I18N_SET_SCREEN,
        I18N_SET_VOICEKEY, I18N_SET_APPCFG, I18N_SET_SYS,
    };
    static const char *const vals[SET_ITEM_COUNT] = { "", "", "", "", "", "" };
    /* [D472] 六组图标：连接=globe、输入=letters、屏幕=monitor、
       语音键=key-square、应用配置=layout-grid-plus、系统=file-sliders。 */
    static const uint8_t *const icons[SET_ITEM_COUNT] = {
        set_icon_conn, set_icon_input, set_icon_screen,
        set_icon_voice, set_icon_apps, set_icon_sys,
    };

    const int pad = 4;
    const int top = MH;
    const int cell = (SCR_H - 2 * MH) / SET_ITEM_COUNT;   /* 6 项撑满，行距 41 */
    const int icon_x = LIST_TEXT_X;
    const int text_x = icon_x + SET_ICON_W + 8;
    for (int i = 0; i < SET_ITEM_COUNT; i++) {
        int y = top + i * cell + (cell - FONT14X24_H) / 2;
        if (i == ui->set_focus) draw_arrow_tri(fb, MW, y, true);
        draw_icon_wh(fb, icon_x, y, SET_ICON_W, SET_ICON_H, (SET_ICON_W + 7) / 8, icons[i]);
        draw_text(fb, text_x, y, i18n_str(keys[i]), false);
        if (vals[i][0]) {
            int vw = mixed_width(vals[i]);
            draw_text(fb, SCR_W - MW - pad - vw, y, vals[i], false);
        }
    }
}

/* ── 六个分组二级页 ─────────────────────────────────────────────────────── */

/* 连接：WiFi / 蓝牙 / USB 文件传输 */
void render_conn(uint8_t *fb, const ui_t *ui)
{
    display_fb_clear(fb, true);
    static const i18n_key_t keys[3] = { I18N_SET_WIFI, I18N_SET_BT, I18N_SET_USB };
    const char *bt = (ble_kb_state() == BLE_KB_CONNECTED)
                   ? i18n_str(I18N_BT_CONNECTED) : i18n_str(I18N_BT_OFFLINE);
    const char *vals[3] = { wifi_state_text(), bt, "" };
    group_list(fb, ui->conn_focus, keys, vals, 3);
}

/* 输入：语言 / 模糊音 / 个人词库 / 字体 / 输入习惯 */
void render_input(uint8_t *fb, const ui_t *ui)
{
    display_fb_clear(fb, true);
    static const i18n_key_t keys[6] = {
        I18N_SET_LANG, I18N_SET_FUZZY, I18N_SET_VOICE, I18N_SET_USER_WORDS, I18N_SET_FONT,
        I18N_SET_INPUTADV,
    };
    char uwcnt[12];
    snprintf(uwcnt, sizeof(uwcnt), "%d", hist_user_count());
    char fontval[28];
    snprintf(fontval, sizeof(fontval), "%s %dpx",
             i18n_str(FAMILY_KEYS[ui->font_family]), font_provider_cjk_h());
    /* [D565] 「输入习惯」这一行右侧只显示"已开几项"，具体开关进子页看。 */
    char advcnt[12];
    int on = (ui->iw_sympick ? 1 : 0) + (ui->iw_punct ? 1 : 0) + (ui->iw_lettersel ? 1 : 0);
    snprintf(advcnt, sizeof(advcnt), "%d/3", on);
    const char *vals[6] = {
        ui->lang == LANG_EN ? i18n_str(I18N_LANG_EN_NAME) : i18n_str(I18N_LANG_ZH_NAME),
        ui->set_fuzzy ? i18n_str(I18N_ON) : i18n_str(I18N_OFF),
        ui->voice_on ? i18n_str(I18N_ON) : i18n_str(I18N_OFF),
        uwcnt,
        fontval,
        advcnt,
    };
    group_list(fb, ui->input_focus, keys, vals, 6);
}

/* [D565] 输入习惯：三个开关，默认全关（等于历史行为）。
   D586 增「字母选字」：候选态轻点 Shift 后 q..o 依次选第 1..9 个候选。 */
void render_inputadv(uint8_t *fb, const ui_t *ui)
{
    display_fb_clear(fb, true);
    static const i18n_key_t keys[3] = { I18N_IW_SYMPICK, I18N_IW_PUNCT, I18N_IW_LETTERSEL };
    const char *vals[3] = {
        ui->iw_sympick   ? i18n_str(I18N_ON) : i18n_str(I18N_OFF),
        ui->iw_punct     ? i18n_str(I18N_ON) : i18n_str(I18N_OFF),
        ui->iw_lettersel ? i18n_str(I18N_ON) : i18n_str(I18N_OFF),
    };
    group_list(fb, ui->inputadv_focus, keys, vals, 3);
}

/* 屏幕：锁屏内容 / 下屏屏保（校准项不在这，走 系统→工程模式） */
void render_screen(uint8_t *fb, const ui_t *ui)
{
    display_fb_clear(fb, true);
    static const i18n_key_t keys[2] = { I18N_SET_LOCKMODE, I18N_SET_SSAVER };
    const char *ssname = ui->ssaver_focus > 0 ? oled_fx_name(ui->ssaver_focus) : NULL;
    if (!ssname) ssname = i18n_str(I18N_SSAVER_OFF);
    const char *vals[2] = { lockmode_name(ui->lockmode), ssname };
    group_list(fb, ui->screen_focus, keys, vals, 2);
}

/* 语音与密钥：开关 + 密钥入口（回车进密钥页，再回车才开热点） */
/* 双码（连热点 / 打开页面）实现放在本文件后段，先声明给前面的页面用。 */
static void draw_qr_pair(uint8_t *fb, const char *l0, const char *l1);

void render_voicekey(uint8_t *fb, const ui_t *ui)
{
    display_fb_clear(fb, true);
    static const i18n_key_t keys[1] = { I18N_SET_KEYS };
    const char *vals[1] = {
        asr_client_configured() ? i18n_str(I18N_VOICE_KEY_SET)
                                : i18n_str(I18N_VOICE_KEY_EMPTY),
    };
    group_list(fb, ui->vk_focus, keys, vals, 1);
    draw_mixed(fb, MW, SCR_H - MH - FONT14X24_H, i18n_str(I18N_KEYS_ENTER_AP), false, false);
    draw_qr_pair(fb, "连热点", "密钥页");
}

/* 应用：唯一的结构开关（主页是否出现"应用"入口）；下面一行只读列出会出现的应用，
   让"关掉入口后这些去哪儿了"这件事在页面上说得清。 */
void render_appcfg(uint8_t *fb, const ui_t *ui)
{
    display_fb_clear(fb, true);

    /* D339：第 0 行是主页"应用"入口总开关，1..6 是各应用在应用页里显示 / 隐藏。 */
    static const i18n_key_t keys[1 + APP_SLOT_COUNT] = {
        I18N_SET_APPS,
        I18N_APP_WEATHER, I18N_APP_DICT, I18N_APP_TODO, I18N_APP_TAROT, I18N_APP_BOOK,
        I18N_APP_GAME,
    };
    const uint8_t mask = settings_get_app_mask();
    const char *on  = i18n_str(I18N_ON);
    const char *off = i18n_str(I18N_OFF);
    const char *vals[1 + APP_SLOT_COUNT];
    vals[0] = ui->apps_on ? on : off;
    for (int i = 0; i < APP_SLOT_COUNT; i++) {
        vals[i + 1] = (mask & (1u << i)) ? on : off;
    }
    group_list(fb, ui->appcfg_focus, keys, vals, 1 + APP_SLOT_COUNT);
}

/* 系统：启动页 / 待机时长 / 系统信息 / 在线升级 / 日志诊断 / 工程模式（末位，需连按三次）
   D368：待机时长提到「启动页」下面第二项。 */
void render_sys(uint8_t *fb, const ui_t *ui)
{
    display_fb_clear(fb, true);
    static const i18n_key_t keys6[6] = {
        I18N_SET_BOOT, I18N_SET_IDLE, I18N_ABOUT_SYSINFO, I18N_SET_OTA,
        I18N_ABOUT_DIAG, I18N_SET_ENG,
    };
    char idleval[20];
    if (ui->idle_min > 0) snprintf(idleval, sizeof(idleval), "%d %s", ui->idle_min,
                                   i18n_str(I18N_MIN_UNIT));
    else                  snprintf(idleval, sizeof(idleval), "%s", i18n_str(I18N_IDLE_NEVER));
    const char *vals[6] = {
        ui->set_boot ? i18n_str(I18N_BOOT_WRITE) : i18n_str(I18N_BOOT_HOME),
        idleval, "", "", "",
        i18n_str(I18N_ENG_GATE),
    };
    group_list(fb, ui->sys_focus, keys6, vals, 6);
    /* 连按计数反馈：按下第几下就在底部亮几个点，避免"按了没反应"的错觉。 */
    if (ui->sys_focus == 5 && ui->eng_press > 0) {
        int n = ui->eng_press > 3 ? 3 : ui->eng_press;
        int y = SCR_H - MH - 8;
        for (int i = 0; i < n; i++)
            fill_rect(fb, MW + i * 14, y, MW + i * 14 + 8, y + 8, true);
    }
}

/* ── WiFi 配网页：已保存 → 扫描按钮 → 扫描结果（点过扫描才出） ────────────── */

/* 按像素宽度截断后绘制：SSID 等不定长文本画到二维码列之前必须收住，
   否则会压进码里。超过 maxw 就停笔，不补省略号（1bit 屏上点还是干净的）。 */
static void draw_text_clip(uint8_t *fb, int x, int y, const char *s, int maxw)
{
    if (!s || maxw <= 0) return;
    char buf[96];
    int acc = 0, i = 0, o = 0;
    uint32_t cp;
    while (s[i] && o < (int)sizeof(buf) - 4) {
        int j = utf8_next(s, i, &cp);
        int w = menu_cp_pitch(cp);
        if (acc + w > maxw) break;
        memcpy(buf + o, s + i, (size_t)(j - i));
        o += j - i;
        acc += w;
        i = j;
    }
    buf[o] = '\0';
    draw_text(fb, x, y, buf, false);
}

/* 扫描结果能放几行：已保存最多 1 行、下面固定一行扫描按钮，余额按行距整除。
   render 与按键滚动共用这一份几何，改布局只改这里。 */
int wifi_scan_rows(int saved)
{
    int used = MH + saved * PY + PY;
    int rows = (SCR_H - MH - used) / PY;
    return rows < 1 ? 1 : rows;
}

void render_wifi_page(uint8_t *fb, const ui_t *ui)
{
    display_fb_clear(fb, true);

    /* 状态行靠右：按 STA 状态取文案。 */
    const char *st = wifi_state_text();

    const int top = MH;
    int y = top;
    int saved = wifi_sta_configured() ? 1 : 0;
    int focus = ui->wifi_focus;
    /* 右侧留出二维码列：文字区收到 col_r 以内，超宽按像素截断。 */
    const int col_r = SCR_W - MW - 40 - 132 - 12;

    if (saved) {
        int sw = mixed_width(st);
        if (focus == 0) draw_arrow_tri(fb, MW, y, true);
        draw_text_clip(fb, LIST_TEXT_X, y, wifi_sta_ssid(), col_r - LIST_TEXT_X - sw - 8);
        draw_text(fb, col_r - sw, y, st, false);
        y += PY;
    }

    /* 扫描按钮：只有点它才扫，结果落在下面。 */
    if (focus == saved) draw_arrow_tri(fb, MW, y, true);
    draw_text(fb, LIST_TEXT_X, y, i18n_str(I18N_SCAN), false);
    if (!saved) {
        int sw = mixed_width(st);
        draw_text(fb, col_r - sw, y, st, false);
    }
    y += PY;

    int n = ui->wifi_listed ? ui->wifi_scan_n : 0;
    if (n == 0) {
        if (ui->wifi_listed) draw_text_clip(fb, LIST_TEXT_X, y, i18n_str(I18N_BT_NO_DEV), col_r - LIST_TEXT_X);
    } else {
        int rows = wifi_scan_rows(saved);
        int at = 0;
        int ai = focus - saved - 1;
        if (ai >= 0) {
            at = ai - (rows - 1);
            if (at < 0) at = 0;
            if (at > n - rows) at = n - rows;
            if (at < 0) at = 0;
        }
        for (int i = at; i < at + rows && i < n; i++) {
            char line[48];
            const char *lock = (ui->wifi_scan[i].authmode == WIFI_AUTH_OPEN) ? "" : "*";
            snprintf(line, sizeof(line), "%s%s %d", lock, ui->wifi_scan[i].ssid,
                     ui->wifi_scan[i].rssi);
            if (focus == saved + 1 + i) draw_arrow_tri(fb, MW, y, true);
            draw_text_clip(fb, LIST_TEXT_X, y, line, col_r - LIST_TEXT_X);
            y += PY;
        }
    }

    /* 密码输入面板：SSID + 明文密码，白色遮罩 + 黑色外框。
   D352：不再用 '*' 掩码——这台设备随身带，被旁人瞄一眼的风险远小于
   "大小写到底打对了没有"看不出来的麻烦。面板加宽到 560px；
   密码超宽时从头部裁掉，保证刚敲进去的尾段始终可见。 */
    if (ui->wifi_zone == 1) {
        int pw = 560;
        int px = (SCR_W - pw) / 2;
        int py = 80;
        int ph = 2 * PY + 12;
        fill_rect(fb, px, py, px + pw - 1, py + ph - 1, false);
        draw_frame(fb, px, py, px + pw - 1, py + ph - 1);
        draw_mixed(fb, px + 12, py + 6, ui->wifi_pick, false, false);

        const int avail = pw - 24;
        const char *lbl = i18n_str(I18N_WIFI_PASSWORD);
        const char *tail = ui->wifi_pass;      /* 纯 ASCII，按字节退就行 */
        char plabel[128];
        for (;;) {
            snprintf(plabel, sizeof(plabel), "%s: %s", lbl, tail);
            if (mixed_width(plabel) <= avail || !*tail) break;
            tail++;
        }
        draw_mixed(fb, px + 12, py + 6 + PY, plabel, false, false);
    }

    /* 密码面板张开时先不画码，避免两套黑框叠在一起。 */
    if (ui->wifi_zone != 1) draw_qr_pair(fb, "连热点", "配网页");
}

/* ── 密钥配置页（#416）：三类 key 的填写状态 + 手机填写地址 ───────────────── */

/* 一行：左标签 + 右侧"已填/未填"。 */
static void keys_row(uint8_t *fb, int y, const char *label, bool set)
{
    draw_mixed(fb, MW, y, label, false, true);
    const char *v = i18n_str(set ? I18N_KEYS_ON : I18N_KEYS_OFF);
    draw_mixed(fb, SCR_W - MW - mixed_width(v), y, v, false, true);
}

void render_keys(uint8_t *fb, const ui_t *ui)
{
    (void)ui;
    display_fb_clear(fb, true);

    int y = MH;
    draw_mixed(fb, MW, y, i18n_str(I18N_KEYS_TITLE), false, true);
    y += PY;

    char a[96], b[80], c[96], d[96];
    for (int i = 0; i < SET_LLM_PROV_N; i++) {
        settings_get_llm(i, a, sizeof(a), b, sizeof(b), c, sizeof(c), d, sizeof(d));
        char lab[32];
        snprintf(lab, sizeof(lab), "%s%d", i18n_str(I18N_KEYS_LLM), i + 1);
        keys_row(fb, y, lab, b[0] != 0);
        y += PY;
    }
    settings_get_wx(a, sizeof(a), b, sizeof(b), c, sizeof(c));
    keys_row(fb, y, i18n_str(I18N_KEYS_WX), a[0] != 0);
    y += PY;

    bool has_key = settings_get_asr_key(a, sizeof(a));
    bool has_sec = settings_get_asr_secret(b, sizeof(b));
    keys_row(fb, y, i18n_str(I18N_KEYS_ASR), has_key && has_sec);
    y += PY;

    draw_mixed(fb, MW, y, i18n_str(I18N_KEYS_HINT), false, true);
}

/* ── 蓝牙二级页：已保存 → 扫描按钮 → 可用列表（点过扫描才出） ─────────────── */

#define BT_SAVED_ROW_MAX 3

/* 可用列表能放几行：已保存最多占 3 行、下面固定一行扫描按钮，余额按行距整除。
   render 与按键滚动共用这一份几何。 */
int bt_avail_rows(int saved)
{
    int sv = saved < BT_SAVED_ROW_MAX ? saved : BT_SAVED_ROW_MAX;
    int used = MH + sv * PY + PY;
    int rows = (SCR_H - MH - used) / PY;
    return rows < 1 ? 1 : rows;
}

void render_bt_page(uint8_t *fb, int focus, int confirm, int listed)
{
    display_fb_clear(fb, true);

    ble_kb_state_t st = ble_kb_state();
    const char *conn = ble_kb_conn_name();
    int sc = ble_kb_saved_count();
    int sv = sc < BT_SAVED_ROW_MAX ? sc : BT_SAVED_ROW_MAX;

    /* 已保存区随焦点滚动（最多 8 条，屏上只放 3 行）。 */
    int stop = 0;
    if (sc > sv && focus < sc) {
        stop = focus - (sv - 1);
        if (stop < 0) stop = 0;
        if (stop > sc - sv) stop = sc - sv;
    }

    int y = MH;
    for (int i = stop; i < stop + sv; i++) {
        ble_dev_t d;
        if (!ble_kb_saved_copy(i, &d)) continue;
        const char *nm = d.name[0] ? d.name : "-";
        bool on = ble_kb_saved_is_connected(i);
        const char *stxt = on ? i18n_str(I18N_BT_CONNECTED) : i18n_str(I18N_BT_OFFLINE);
        int sw = mixed_width(stxt);
        if (focus == i) draw_arrow_tri(fb, MW, y, true);
        draw_text(fb, LIST_TEXT_X, y, nm, false);
        draw_text(fb, SCR_W - MW - sw, y, stxt, false);
        y += PY;
    }

    /* 扫描按钮：点一次才扫一轮，扫出来的设备落在它下面。 */
    if (focus == sc) draw_arrow_tri(fb, MW, y, true);
    draw_text(fb, LIST_TEXT_X, y, i18n_str(I18N_SCAN), false);
    {
        const char *s = NULL;
        if (st == BLE_KB_CONNECTING)               s = i18n_str(I18N_BT_CONNECTING);
        else if (ble_kb_user_scanning())           s = i18n_str(I18N_BT_SCANNING);
        else if (conn && conn[0])                  s = conn;
        if (s) draw_text(fb, SCR_W - MW - mixed_width(s), y, s, false);
    }
    y += PY;

    int an = listed ? ble_kb_dev_count() : 0;
    if (an == 0) {
        if (listed && !ble_kb_user_scanning())
            draw_text(fb, LIST_TEXT_X, y, i18n_str(I18N_BT_NO_DEV), false);
    } else {
        int rows = bt_avail_rows(sc);
        int at = 0;
        int ai = focus - (sc + 1);
        if (ai >= 0) {
            at = ai - (rows - 1);
            if (at < 0) at = 0;
            if (at > an - rows) at = an - rows;
            if (at < 0) at = 0;
        }
        const char *kb_tag = i18n_str(I18N_BT_KB_TAG);
        for (int i = at; i < at + rows && i < an; i++) {
            ble_dev_t d;
            if (!ble_kb_dev_copy(i, &d)) continue;

            char label[40];
            const char *nm = d.name[0] ? d.name : "-";
            if (d.is_keyboard) snprintf(label, sizeof(label), "[%s] %s", kb_tag, nm);
            else               snprintf(label, sizeof(label), "%s", nm);

            char rssi[12];
            snprintf(rssi, sizeof(rssi), "%d", d.rssi);
            int rx = SCR_W - MW - mixed_width(rssi);

            if (focus == sc + 1 + i) draw_arrow_tri(fb, MW, y, true);
            draw_text(fb, LIST_TEXT_X, y, label, false);
            draw_text(fb, rx, y, rssi, false);
            y += PY;
        }
    }

    /* 删除确认提示条（覆盖底部一行） */
    if (confirm >= 0) {
        int cy = SCR_H - PY - 2;
        fill_rect(fb, MW, cy - 2, SCR_W - MW - 1,
                  cy + FONT14X24_H - 1 + 1, true);
        draw_mixed(fb, MW, cy, i18n_str(I18N_BT_DEL_CONFIRM), true, false);
    }
}

/* ── 个人自造词库页：词面 + 拼音 + 次数，列表滚动 + 逐条删除确认 ────────────── */

void render_user_words(uint8_t *fb, const ui_t *ui)
{
    display_fb_clear(fb, true);

    int n = hist_user_count();
    char cntxt[12];
    snprintf(cntxt, sizeof(cntxt), "%d", n);
    int cw = mixed_width(cntxt);
    const int cell = (SCR_H - 2 * MH) / SET_PAGE_SIZE;
    int ry0 = MH + (cell - FONT14X24_H) / 2;
    draw_text(fb, SCR_W - MW - cw, ry0, cntxt, false);

    if (n == 0) {
        draw_text(fb, MW, ry0, i18n_str(I18N_UW_EMPTY), false);
    } else {
        int top = 0;
        if (n > LIST_VISIBLE) {
            top = ui->uw_focus - (LIST_VISIBLE - 1);
            if (top < 0) top = 0;
            if (top > n - LIST_VISIBLE) top = n - LIST_VISIBLE;
        }
        for (int row = 0; row < LIST_VISIBLE && top + row < n; row++) {
            int k = top + row;
            uint8_t len = 0;
            const uint16_t *cp = hist_user_cp(k, &len);
            const char *py = hist_user_py(k);
            uint8_t cc = hist_user_cnt(k);
            bool sel = (k == ui->uw_focus);
            int y = ry0 + row * PY;
            if (sel) draw_arrow_tri(fb, MW, y, true);

            /* 左侧词面逐字绘制。 */
            int x = LIST_TEXT_X;
            for (int i = 0; i < len; i++) {
                draw_cp(fb, x, y, cp[i], false, true);
                x += menu_cp_pitch(cp[i]);
            }

            /* 右侧：次数最右，拼音紧邻其左。 */
            char ct[12];
            snprintf(ct, sizeof(ct), "x%d", cc);
            int nw = mixed_width(ct);
            int nx = SCR_W - MW - nw;
            draw_text(fb, nx, y, ct, false);
            int pw = mixed_width(py);
            int px = nx - PX - pw;
            if (px < x + PX) px = x + PX;
            draw_text(fb, px, y, py, false);
        }
    }

    /* 删除确认提示条（覆盖底部一行）。 */
    if (ui->uw_confirm >= 0) {
        int cy = SCR_H - PY - 2;
        fill_rect(fb, MW, cy - 2, SCR_W - MW - 1,
                  cy + FONT14X24_H - 1 + 1, true);
        draw_mixed(fb, MW, cy, i18n_str(I18N_BT_DEL_CONFIRM), true, false);
    }
}

/* ── 二维码展示页：一页三码点阵并排 ──────────────────────────────────────── */

/* 单码绘制：在 (x0,y0) 起的 box×box 区域内居中画第 idx 码（模块取整数倍，余量留白）。 */
static void draw_qr_slot(uint8_t *fb, int x0, int y0, int box, int idx)
{
    int sz = qr_view_size(idx);
    if (sz <= 0) return;
    int mpx = box / sz;
    if (mpx < 1) return;
    int off = (box - mpx * sz) / 2;
    x0 += off;
    y0 += off;
    for (int my = 0; my < sz; my++)
        for (int mx = 0; mx < sz; mx++)
            if (qr_view_module(idx, mx, my))
                fill_rect(fb, x0 + mx * mpx, y0 + my * mpx,
                          x0 + (mx + 1) * mpx - 1, y0 + (my + 1) * mpx - 1, true);
}

/* 双码并排：左"连热点"、右"打开页面"，码下各带一行标签。
   连热点码是 WIFI:T:nopass;S:<ssid>;; —— 系统相机扫了直接问"加入网络"，不用手进设置。 */
static void draw_qr_pair(uint8_t *fb, const char *l0, const char *l1)
{
    int cnt = qr_view_count();
    if (cnt <= 0) return;

    const int box = 132, gap = 16;
    int n = (cnt > 1) ? 2 : 1;
    int total = box * n + gap * (n - 1);
    int bx = SCR_W - MW - 40 - total;
    int by = (SCR_H - box) / 2 - 8;

    draw_qr_slot(fb, bx, by, box, 0);
    draw_mixed(fb, bx + (box - mixed_width(l0)) / 2, by + box + 4, l0, false, false);

    if (n > 1) {
        draw_qr_slot(fb, bx + box + gap, by, box, 1);
        draw_mixed(fb, bx + box + gap + (box - mixed_width(l1)) / 2,
                   by + box + 4, l1, false, false);
    }
}

void render_qr_page(uint8_t *fb, const ui_t *ui)
{
    display_fb_clear(fb, true);
    draw_text(fb, MW, MH, i18n_str(I18N_QR_TITLE), false);

    int cnt   = qr_view_count();
    int pages = qr_view_pages();
    int page  = ui->qr_page;
    if (page < 0)       page = 0;
    if (page >= pages)  page = pages - 1;

    /* 页码放标题行右侧；若放底部会与码下片号行垂直叠字（两行 y 仅差 4px 且都居中）。 */
    char pg[24];
    snprintf(pg, sizeof(pg), "%d/%d", page + 1, pages);
    int pw = (int)strlen(pg) * PX;
    draw_text(fb, SCR_W - MW - pw, MH, pg, false);

    const int CODE = 184;                              // 码边像素（高度受限）
    const int centers[QR_PER_PAGE] = {132, 396, 660};  // 三码水平居中列

    for (int slot = 0; slot < QR_PER_PAGE; slot++) {
        int idx = page * QR_PER_PAGE + slot;           // 全局段索引
        if (idx >= cnt) continue;
        int sz = qr_view_size(idx);
        if (sz <= 0) continue;
        int mpx = CODE / sz;                           // 单模块像素（随版本自适应）
        int x0 = centers[slot] - CODE / 2;
        int y0 = 48;

        for (int my = 0; my < sz; my++)
            for (int mx = 0; mx < sz; mx++)
                if (qr_view_module(idx, mx, my))
                    fill_rect(fb, x0 + mx * mpx, y0 + my * mpx,
                              x0 + (mx + 1) * mpx - 1, y0 + (my + 1) * mpx - 1, true);

        char tag[24];
        snprintf(tag, sizeof(tag), "%d/%d", idx + 1, cnt);
        int tw = (int)strlen(tag) * PX;
        draw_text(fb, centers[slot] - tw / 2, y0 + CODE + 6, tag, false);
    }
}

/* WiFi 热点导出页：热点名 / 本机地址 / 就绪状态 / 操作提示。 */
void render_wifi_export(uint8_t *fb, const ui_t *ui)
{
    (void)ui;
    display_fb_clear(fb, true);
    draw_text(fb, MW, MH,
              i18n_str(I18N_WIFI_EXPORT_TITLE), false);

    char line[64];
    int y = MH + PY;

    snprintf(line, sizeof(line), "SSID: %s", wifi_ap_ssid());
    draw_text(fb, MW, y, line, false);
    y += PY;

    snprintf(line, sizeof(line), "IP:   http://%s/", wifi_ap_ip());
    draw_text(fb, MW, y, line, false);
    y += PY;

    draw_text(fb, MW, y,
              wifi_ap_ready() ? "Ready" : "Starting...", false);
    y += PY;

    draw_text(fb, MW, y, i18n_str(I18N_WIFI_HINT), false);
    y += PY;

    snprintf(line, sizeof(line), "Docs: %d", doc_store_count());
    draw_text(fb, MW, y, line, false);

    draw_text(fb, MW, SCR_H - PY, "Esc: back", false);

    /* 右侧双码：左"连热点"（WIFI:）直接连上本机热点，右"打开"进导出页。 */
    draw_qr_pair(fb, "连热点", "打开");
}

/* ── D336 USB 文件传输：状态行 + 提示 + 屏上"关闭"按钮 ─────────────────────
 * 本机没有触摸，按钮是"看得见的入口"：回车 / Esc 等同按下它，靠说明行交代。 */

void render_usb(uint8_t *fb, const ui_t *ui)
{
    display_fb_clear(fb, true);
    draw_text(fb, MW, MH, i18n_str(I18N_USB_TITLE), false);

    usb_msc_state_t st = usb_msc_state();
    const char *line;
    if (ui->usb_close_req || st == USB_MSC_STOPPING) {
        /* 请求已置但主循环还没执行完：先让屏上说明白"在断"，别让人以为没反应。 */
        line = i18n_str(I18N_USB_CLOSING);
    } else if (ui->usb_start_req) {
        line = i18n_str(I18N_USB_STARTING);
    } else {
        switch (st) {
        case USB_MSC_READY:    line = i18n_str(I18N_USB_READY);    break;
        case USB_MSC_NOCARD:   line = i18n_str(I18N_USB_NOCARD);   break;
        case USB_MSC_FAILED:   line = i18n_str(I18N_USB_FAILED);   break;
        case USB_MSC_STARTING:
        default:               line = i18n_str(I18N_USB_STARTING); break;
        }
    }

    int y = MH + PY;
    draw_text(fb, MW, y, line, false);

    if (st == USB_MSC_READY) {
        char sz[32];
        snprintf(sz, sizeof(sz), "%u MB", usb_msc_size_mb());
        draw_text(fb, MW + mixed_width(line) + 12, y, sz, false);
    }

    y += PY;
    /* 关闭被拒时把提示行换成"电脑仍占用"，比"先安全弹出"更有指向性。 */
    draw_text(fb, MW, y, i18n_str(ui->usb_warn ? I18N_USB_HOLD : I18N_USB_TIP), false);

    /* 关闭按钮：黑底白字实心块，水平居中，贴底。 */
    const char *lab = i18n_str(I18N_USB_CLOSE);
    int lw = mixed_width(lab);
    int bw = lw + 48, bh = FONT14X24_H + 10;
    int bx = (SCR_W - bw) / 2;
    int by = SCR_H - MH - bh;
    for (int yy = by; yy < by + bh; yy++)
        for (int xx = bx; xx < bx + bw; xx++) set_pixel(fb, xx, yy, true);
    draw_text(fb, bx + (bw - lw) / 2, by + 5, lab, true);
}

/* ── 字体字号二级页：切换写作页字体族与字号档（仅作用写作页） ────────────── */

void render_font(uint8_t *fb, const ui_t *ui)
{
    display_fb_clear(fb, true);

    char sizeval[12];
    snprintf(sizeval, sizeof(sizeval), "%dpx", font_provider_cjk_h());
    const char *labels[2] = {
        i18n_str(I18N_FONT_FAMILY),
        i18n_str(I18N_FONT_SIZE),
    };
    const char *vals[2] = {
        i18n_str(FAMILY_KEYS[ui->font_family]),
        sizeval,
    };

    const int pad = 4;
    const int top = MH, bottom = SCR_H - MH;
    /* 行距与行内垂直居中同一级设置页 cell 口径，栏目从第一行起排，避免进二级页顶部跳动。 */
    const int cell = (bottom - top) / SET_PAGE_SIZE;

    /* 字体/字号两行（第 0、1 行）：行距与一级页一致。 */
    for (int i = 0; i < 2; i++) {
        bool sel = (i == ui->font_focus);
        int vw = mixed_width(vals[i]);
        int vx = SCR_W - MW - pad - vw;
        int ry = top + i * cell + (cell - FONT14X24_H) / 2;
        if (sel) draw_arrow_tri(fb, MW, ry, true);
        draw_text(fb, LIST_TEXT_X, ry, labels[i], false);
        draw_text(fb, vx, ry, vals[i], false);
    }

    /* 右下预览框：黑线框，框内用当前选中字体渲染样例（中文 / 英文 / 数字），切族/档随动。 */
    const int box_w = 380, box_h = 100, bp = 10;
    int bx1 = SCR_W - MW, bx0 = bx1 - box_w;
    int by1 = SCR_H - MH, by0 = by1 - box_h;
    draw_frame(fb, bx0, by0, bx1, by1);

    /* 行 1：中文样例。 */
    int py = by0 + bp;
    {
        const char *s = "永字山中";
        int px = bx0 + bp;
        int i = 0;
        uint32_t cp;
        while (s[i]) {
            i = utf8_next(s, i, &cp);
            draw_cp_provider(fb, px, py, cp, false, true);
            px += (cp < 0x80 ? font_provider_pitch_ascii() : font_provider_pitch_cjk());
        }
    }
    /* 行 2：英文 + 数字。 */
    py = by0 + bp + 36;
    {
        const char *s = "Ag 0123";
        int px = bx0 + bp;
        int i = 0;
        uint32_t cp;
        while (s[i]) {
            i = utf8_next(s, i, &cp);
            draw_cp_provider(fb, px, py, cp, false, true);
            px += (cp < 0x80 ? font_provider_pitch_ascii() : font_provider_pitch_cjk());
        }
    }
}

/* ── #413 实验功能页 ────────────────────────────────────────────────────────
 * 刷新策略在同一页直接切换（不做二级页：二级页与一级页都是"默认/快刷"两行，
 * 上机看着像"点不进去"，容易误连按）。
 *
 *   默认档：只有一行
 *     [刷新策略]  默认
 *   快刷档：三块
 *     [刷新策略]  快刷 109
 *     [极化平衡]  30          ← 回车开洗
 *      快刷欠债: N 屏
 *     底部一句残影提示
 *
 * 极化平衡/欠债对默认档没有意义，默认档一律不画——既避免误导，也防误触洗屏。 */

/* ── D338 工程模式页（原 #413 实验功能）────────────────────────────────────
 * 只从 系统 → 工程模式 连按确认键 3 次进入；页内固定一行警示，提醒这是
 * 出厂校准用途。刷新策略同页直接切换（不做二级页：两行一模一样容易误判）。
 *
 *   标题：[工程模式]
 *   警示：仅出厂校准使用，误改可能显示异常
 *   行 4  调试模式     开 / 关              ← WiFi 常连 + 不自动待机
 *   行 0  刷新策略    默认 / 快刷 109      ← 回车切换；开快刷先弹风险确认
 *   行 1  极化平衡    30                  ← 仅快刷档，回车开洗
 *   行 2  排版偏移    +N px               ← 进偏移页
 *   行 3  反转实体按键 开 / 关
 *   快刷档另有：欠债行 + 底部残影提示
 * 焦点用 exp_row_of() 换成行号，行号口径：0=刷新 1=极化 2=偏移 3=反转。 */

/* 焦点下标 → 行号（极化平衡只在快刷档占一行，后面的行要顺延）。
   与 ui.c 的 exp_row_of() 同口径：默认档 3 行、快刷档 4 行。 */
static int exp_row_of_focus(const ui_t *ui, int focus)
{
    if (!ui->refresh_fast && focus >= 1) return focus + 1;
    return focus;
}

void render_experiment(uint8_t *fb, const ui_t *ui)
{
    display_fb_clear(fb, true);

    const bool fast = (ui->refresh_fast != 0);
    const int pad = 4;

    /* 标题 + 警示行：这两行占了原来第 0 行的位置，所以列表整体下移。 */
    const char *title = i18n_str(I18N_SET_ENG);
    draw_mixed(fb, (SCR_W - mixed_width(title)) / 2, MH, title, false, true);
    draw_mixed(fb, MW, MH + 28, i18n_str(I18N_ENG_WARN), false, false);

    /* 列表：行距 32 固定（4 行收在 190 以内，下面还给欠债行和底部提示留位）。
       条目按实际存在顺序连续排，默认档没有极化平衡行，不留空档。 */
    const int top = MH + 58;
    /* 快刷档要放 5 行 + 欠债行，行距收到 28 才不与底部风险提示打架；
       默认档 4 行仍用 32。 */
    const int cell = fast ? 28 : 32;
    const int focus_row = exp_row_of_focus(ui, ui->lab_focus);
    const int n = fast ? 5 : 4;

    int seq = 0;
    for (int i = 0; i < n; i++) {
        /* 行号口径：0刷新 1极化 2偏移 3反转 4调试；默认档没有极化行，行号顺延。 */
        int row = fast ? i : (i == 0 ? 0 : i + 1);
        int ry = top + seq * cell;
        seq++;
        if (row == 0) {
            /* 刷新策略（两档都在）。焦点字段必须是 lab_focus
               （exp_focus 是导出页的，早先误用导致焦点乱跳）。 */
            const char *v = fast ? i18n_str(I18N_REFRESH_FAST) : i18n_str(I18N_REFRESH_DEFAULT);
            int vx = SCR_W - MW - pad - mixed_width(v);
            if (focus_row == 0) draw_arrow_tri(fb, MW, ry, true);
            draw_text(fb, LIST_TEXT_X, ry, i18n_str(I18N_EXP_REFRESH), false);
            draw_text(fb, vx, ry, v, false);
        } else if (row == 1) {
            /* 极化平衡（仅快刷档，右值为轮数，回车开洗）。 */
            char roundbuf[12];
            snprintf(roundbuf, sizeof(roundbuf), "%d", WASH_ROUNDS_DEFAULT);
            int vx = SCR_W - MW - pad - mixed_width(roundbuf);
            if (focus_row == 1) draw_arrow_tri(fb, MW, ry, true);
            draw_text(fb, LIST_TEXT_X, ry, i18n_str(I18N_EXP_POLARIZE), false);
            draw_text(fb, vx, ry, roundbuf, false);
        } else if (row == 2) {
            char shiftval[16];
            if (ui->xshift == 0) snprintf(shiftval, sizeof(shiftval), "0 px");
            else                 snprintf(shiftval, sizeof(shiftval), "%+d px", ui->xshift);
            int vx = SCR_W - MW - pad - mixed_width(shiftval);
            if (focus_row == 2) draw_arrow_tri(fb, MW, ry, true);
            draw_text(fb, LIST_TEXT_X, ry, i18n_str(I18N_SET_SHIFT), false);
            draw_text(fb, vx, ry, shiftval, false);
        } else if (row == 3) {
            const char *kv = ui->swap_keys ? i18n_str(I18N_ON) : i18n_str(I18N_OFF);
            int vx = SCR_W - MW - pad - mixed_width(kv);
            if (focus_row == 3) draw_arrow_tri(fb, MW, ry, true);
            draw_text(fb, LIST_TEXT_X, ry, i18n_str(I18N_SET_KEYSWAP), false);
            draw_text(fb, vx, ry, kv, false);
        } else {
            /* [D441] 调试模式：WiFi 常连 + 不自动待机。 */
            const char *dv = ui->dbg_mode ? i18n_str(I18N_ON) : i18n_str(I18N_OFF);
            int vx = SCR_W - MW - pad - mixed_width(dv);
            if (focus_row == 4) draw_arrow_tri(fb, MW, ry, true);
            draw_text(fb, LIST_TEXT_X, ry, i18n_str(I18N_SET_DBG), false);
            draw_text(fb, vx, ry, dv, false);
        }
    }

    if (fast) {
        /* 欠债按屏幕面积显示（与自动还债同币种，毫屏/1000 = 屏）。
           #423 到达提示门槛后追加常驻标记：下屏那次"建议平衡"只是一闪而过，
           打字时基本不看下屏，很容易整段漏掉；这一行会一直挂到真正洗过为止。 */
        char debtline[64];
        unsigned long debt_screens = (unsigned long)(settings_get_fast_debt() / 1000u);
        if (debt_screens >= FAST_DEBT_HINT_SCREENS) {
            snprintf(debtline, sizeof(debtline), "%s: %lu 屏 · %s",
                     i18n_str(I18N_FAST_DEBT), debt_screens, i18n_str(I18N_WASH_HINT));
        } else {
            snprintf(debtline, sizeof(debtline), "%s: %lu 屏",
                     i18n_str(I18N_FAST_DEBT), debt_screens);
        }
        draw_text(fb, LIST_TEXT_X, top + 5 * cell, debtline, false);

        /* 底行：一句风险提示，不加术语。 */
        draw_mixed(fb, MW, SCR_H - MH - FONT14X24_H, i18n_str(I18N_FAST_WARN), false, false);
    }

    /* 风险确认框：只在"默认 → 快刷"这一步弹，取消 / 开启。 */
    if (ui->rm_confirm >= 0) {
        int pw = 560;
        int px = (SCR_W - pw) / 2;
        int ph = 3 * PY + 14;
        int py = (SCR_H - ph) / 2;
        fill_rect(fb, px, py, px + pw - 1, py + ph - 1, false);
        draw_frame(fb, px, py, px + pw - 1, py + ph - 1);
        draw_mixed(fb, px + 10, py + 6, i18n_str(I18N_FAST_WARN), false, false);
        static const i18n_key_t opts[2] = { I18N_CONFIRM_CANCEL, I18N_EXP_ENABLE };
        for (int i = 0; i < 2; i++) {
            int my = py + 12 + PY + i * PY;
            const char *s = i18n_str(opts[i]);
            bool sel = (i == ui->rm_confirm);
            int tx = bracketed_center_x(px, pw, s);
            draw_bracketed(fb, tx, my, s, sel, false);
        }
    }
}

/* ── 排版偏移：整屏水平平移，用来适配前后两批外壳的开窗差 ──────────────────
 * 1px ≈ 0.33mm（792px ≈ 260mm），所以"偏 0.7~0.9mm"大约就是 2~3px。
 * 页面上画一条 ±XSHIFT_LIMIT 刻度尺 + 游标，回车归零。本页自身不参与平移，
 * 否则一边调一边整屏跟着动，游标就没法当参照了（在 main.c 里排除）。 */

void render_shift(uint8_t *fb, const ui_t *ui)
{
    display_fb_clear(fb, true);

    /* [D452] 对齐检查框（把"实际会被平移多少"直接画出来，不用盯小游标）：
       · 细框（1px 宽，内缩 2px）= 面板可显边缘，固定不动；
       · 粗框（2px 宽，内缩 8px 后再整体平移 xshift）= 当前内容区的真实落点。
       两框在左右两侧错开的像素数，就是这次偏移上屏后的实际效果；
       xshift = 0 时两框平行、四边间距均匀，一眼能看出"其实不用偏移"。 */
    {
        const int e = 2;
        fill_rect(fb, e, e, SCR_W - 1 - e, e, true);
        fill_rect(fb, e, SCR_H - 1 - e, SCR_W - 1 - e, SCR_H - 1 - e, true);
        fill_rect(fb, e, e, e, SCR_H - 1 - e, true);
        fill_rect(fb, SCR_W - 1 - e, e, SCR_W - 1 - e, SCR_H - 1 - e, true);
    }
    {
        const int in = 8;
        const int dx = ui->xshift;
        int x0 = in + dx, x1 = SCR_W - 1 - in + dx;
        int y0 = in, y1 = SCR_H - 1 - in;
        for (int t = 0; t < 2; t++) {
            fill_rect(fb, x0 + t, y0 + t, x1 - t, y0 + t, true);
            fill_rect(fb, x0 + t, y1 - t, x1 - t, y1 - t, true);
            fill_rect(fb, x0 + t, y0 + t, x0 + t, y1 - t, true);
            fill_rect(fb, x1 - t, y0 + t, x1 - t, y1 - t, true);
        }
    }

    const char *title = i18n_str(I18N_SHIFT_TITLE);
    draw_mixed(fb, (SCR_W - mixed_width(title)) / 2, 48, title, false, true);

    char buf[24];
    if (ui->xshift == 0) snprintf(buf, sizeof(buf), "0 px");
    else                 snprintf(buf, sizeof(buf), "%+d px", ui->xshift);
    int by = 80;
    draw_mixed_bold(fb, (SCR_W - mixed_width(buf)) / 2, by, buf, false);

    /* 刻度尺：中点 ±XSHIFT_LIMIT 档，每档 14px；0 处刻长线，游标落在当前值上。 */
    const int rx = SCR_W / 2;
    const int ry = 126;
    const int step = 14;
    fill_rect(fb, rx - XSHIFT_LIMIT * step, ry, rx + XSHIFT_LIMIT * step, ry + 1, true);
    for (int i = -XSHIFT_LIMIT; i <= XSHIFT_LIMIT; i++) {
        int tx = rx + i * step;
        int th = (i == 0) ? 12 : 6;
        fill_rect(fb, tx, ry - th / 2, tx, ry + th / 2, true);
    }
    {
        int cx = ry - 14;                       /* 游标：一个小方块 + 竖线 */
        fill_rect(fb, rx + ui->xshift * step - 3, cx, rx + ui->xshift * step + 3, cx + 6, true);
        fill_rect(fb, rx + ui->xshift * step, cx + 6, rx + ui->xshift * step, ry - 1, true);
    }

    const char *hint = i18n_str(I18N_SHIFT_HINT);
    draw_mixed(fb, (SCR_W - mixed_width(hint)) / 2, 178, hint, false, false);
    const char *unit = "1px = 0.33mm   range -8 ~ +8";
    draw_text(fb, (SCR_W - mixed_width(unit)) / 2, 212, unit, false);
}

/* ── #421 下屏屏保列表：21 个灰度动效，选中的那个同时在下屏跑起来 ─────────────
 * 0 号是"关闭"（下屏回恐龙跑酷）。本页不画预览——真正的预览就在下屏。 */

void render_ssaver(uint8_t *fb, const ui_t *ui)
{
    display_fb_clear(fb, true);

    const int n = oled_fx_scene_n() + 1;          /* +1 关掉 */

    /* 标题行：左标题，右"当前/总数" */
    draw_mixed(fb, MW, MH, i18n_str(I18N_SSAVER_TITLE), false, true);
    char pg[32];
    snprintf(pg, sizeof(pg), "%d/%d", ui->ssaver_focus + 1, n);
    draw_text(fb, SCR_W - MW - mixed_width(pg), MH, pg, false);

    int top = ui->ssaver_top;
    if (top > n - SSAVER_VISIBLE) top = n - SSAVER_VISIBLE;
    if (top < 0) top = 0;

    const int ry0 = MH + PY;
    for (int row = 0; row < SSAVER_VISIBLE && top + row < n; row++) {
        int k = top + row;
        int y = ry0 + row * PY;
        bool sel = (k == ui->ssaver_focus);
        if (sel) draw_arrow_tri(fb, MW, y, true);

        /* 左侧序号（两位，等宽，方便扫读） */
        char num[16];
        snprintf(num, sizeof(num), "%02d", k);
        draw_text(fb, LIST_TEXT_X, y, num, false);

        /* 名称：0 = 关闭，1.. = 场景中文名 */
        const char *nm = (k == 0) ? i18n_str(I18N_SSAVER_OFF) : oled_fx_name(k);
        if (!nm) nm = "-";
        int x = LIST_TEXT_X + 3 * PX;
        int i = 0;
        uint32_t cp;
        while (nm[i]) {
            i = utf8_next(nm, i, &cp);
            draw_cp(fb, x, y, cp, false, true);
            x += menu_cp_pitch(cp);
        }
    }

    const char *hint = i18n_str(I18N_SSAVER_HINT);
    draw_mixed(fb, (SCR_W - mixed_width(hint)) / 2,
               SCR_H - MH - FONT14X24_H - 6, hint, false, false);
}

/* 锁屏内容：0=默认 logo 1=信息综合(天气+待办) 2=只待办 3=只天气 4=壁纸 */
static void todo_checkbox(uint8_t *fb, int x, int y, int size, bool done, bool invert);
static const i18n_key_t lockmode_keys[5] = {
    I18N_LOCK_DEFAULT, I18N_LOCK_ALL, I18N_LOCK_TODO_ONLY, I18N_LOCK_WX_ONLY,
    I18N_LOCK_WALLPAPER,
};

/* 页面行序：默认 → 壁纸 → 综合 → 只待办 → 只天气（壁纸紧跟默认，符合直觉） */
const int render_lock_row2mode[5] = {0, 4, 1, 2, 3};

const char *lockmode_name(int mode)
{
    if (mode < 0 || mode > 4) mode = 0;
    return i18n_str(lockmode_keys[mode]);
}

/* ── 锁屏内容选择页（D241）：5 项，右侧当前生效项打勾；壁纸行右侧显示文件名 ── */

#define LOCKMODE_N 5

void render_lockmode(uint8_t *fb, const ui_t *ui)
{
    display_fb_clear(fb, true);
    draw_mixed(fb, MW, MH, i18n_str(I18N_LOCKMODE_TITLE), false, true);

    const int top  = MH + PY;
    const int cell = 40;
    for (int i = 0; i < LOCKMODE_N; i++) {
        const int mode = render_lock_row2mode[i];
        int y = top + i * cell;
        if (i == ui->lock_focus) draw_arrow_tri(fb, MW, y, true);
        draw_text(fb, LIST_TEXT_X, y, lockmode_name(mode), false);

        if (mode == 4) {                          /* 壁纸：右侧标出当前这张 */
            char nm[WP_NAME_LEN + 8];
            if (ui->wp_count <= 0) snprintf(nm, sizeof(nm), "%s", i18n_str(I18N_WP_NONE));
            else if (!wp_name(ui->wp_index, nm, WP_NAME_LEN)) snprintf(nm, sizeof(nm), "-");
            draw_text(fb, SCR_W - MW - 18 - mixed_width(nm), y, nm, false);
        }
        if (mode == ui->lockmode)                 /* 当前生效：右侧小方块打勾 */
            todo_checkbox(fb, SCR_W - MW - 18, y + 4, 16, true, true);
    }
}

/* ── 待办（#425 / D275）──────────────────────────────────────────────────
   第一行固定是「录入待办」按钮，下面 4 行是条目；条目由 app_todo 按提醒时间
   排序，整页随焦点滚动（ui->todo_scroll），不再有上下页标签。长按空格只在
   按钮行生效；条目上按空格/回车弹「是否完成 / 是否删除」。 */

#define TODO_ROW_Y0   44
#define TODO_ROW_H    43
#define TODO_BOX_H    38
#define TODO_BOX_R    9
#define TODO_NUM_X    (MW + 20)
#define TODO_TEXT_X   (MW + 52)
#define TODO_WHEN_W   160
#define TODO_TEXT_MAXW (SCR_W - MW - TODO_WHEN_W - 16 - TODO_TEXT_X)
#define TODO_ROWS     5          /* 1 行按钮 + 4 行条目 */

static void dash_hline(uint8_t *fb, int x0, int x1, int y, int on, int off)
{
    for (int x = x0; x <= x1; x++)
        if (((x - x0) % (on + off)) < on) set_pixel(fb, x, y, true);
}

static void dash_vline(uint8_t *fb, int x, int y0, int y1, int on, int off)
{
    for (int y = y0; y <= y1; y++)
        if (((y - y0) % (on + off)) < on) set_pixel(fb, x, y, true);
}

/* 一条待办的正文（已截断到 max_w），返回画完的右缘 x。 */
static int todo_draw_text(uint8_t *fb, int x, int y, const char *s, int max_w, bool done)
{
    char cut[128];
    truncate_to_width(s, max_w, cut, sizeof(cut));
    int x1 = draw_mixed(fb, x, y, cut, false, true);
    if (done) {
        /* 划线：字面中线偏下 1px，2px 粗，左右各留 2px 余量 */
        fill_rect(fb, x, y + 13, x1 - 2, y + 14, true);
    }
    return x1;
}

static void todo_when_short(const todo_item_t *it, char *buf, int len);

/* 待办正文：正常直接给 text；早期版本把「YYYY-MM-DD HH:MM」写进了正文、时间也没
   单独存（现场两条老数据就是这样），这里按前缀剥掉，并顺手当作右列时间用。
   只在绘制侧处理，不改 NVS。 */
static const char *todo_text_body(const todo_item_t *it, char *wbuf, int len)
{
    static char s_tmp[96];       /* 只在一次 draw 调用内即取即用 */
    todo_when_short(it, wbuf, len);
    const char *t = it->text;
    if (!t || it->due > 0) return t;
    /* 早期落盘的是「2026-12-23 10:10\n包饺子」：日期行与正文之间是换行，不是空格。 */
    if (strlen(t) < 17 || (t[16] != ' ' && t[16] != '\n')) return t;
    for (int i = 0; i < 16; i++) {
        const char c = t[i];
        if (i == 4 || i == 7) { if (c != '-') return t; }
        else if (i == 10)     { if (c != ' ') return t; }
        else if (i == 13)     { if (c != ':') return t; }
        else if (c < '0' || c > '9') return t;
    }
    snprintf(wbuf, len, "%.5s %.5s", t + 5, t + 11);   /* 12-23 10:10 */
    const char *body = t + 17;
    if (strchr(body, '\n')) {                          /* 正文里还有换行：拍平成空格 */
        int n = 0;
        while (body[n] && n < (int)sizeof(s_tmp) - 1) {
            s_tmp[n] = (body[n] == '\n') ? ' ' : body[n];
            n++;
        }
        s_tmp[n] = '\0';
        return s_tmp;
    }
    return body;
}

/* 待办时间：优先按 due 现算 "MM-DD HH:MM"（D241）。老数据里的 when 串是带年的
   长格式，直接画会把右侧挤到框外，所以只要 due 有效就不看存下来的字符串。 */
static void todo_when_short(const todo_item_t *it, char *buf, int len)
{
    if (!buf || len <= 0) return;
    buf[0] = '\0';
    if (it->due > 0) {
        time_t t = (time_t)it->due;
        struct tm tm;
        if (localtime_r(&t, &tm)) {
            snprintf(buf, len, "%02d-%02d %02d:%02d",
                     tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min);
            return;
        }
    }
    /* 没有 due（只有文字）就不写时间，避免把老格式串画出去 */
}

/* 待办复选框（D241）：默认小方块（圆角 3），完成后框内打勾。用户的诉求是
   「左侧数字排序换成小方块，完成之后除文字划线还打对号」——序号本身没信息量，
   方块能直接看出这条做没做。size 为方框边长（含边），done=true 才画勾。 */
static void todo_checkbox(uint8_t *fb, int x, int y, int size, bool done, bool invert)
{
    draw_round_frame(fb, x, y, x + size - 1, y + size - 1, 3, true);
    if (!done) return;
    /* 勾：两段斜线，按整数插值落点，2px 粗一点更好认 */
    const int w = size;
    int x0 = x + w * 22 / 100, y0 = y + w * 52 / 100;
    int x1 = x + w * 42 / 100, y1 = y + w * 76 / 100;
    int x2 = x + w * 80 / 100, y2 = y + w * 24 / 100;
    for (int t = 0; t <= 100; t++) {
        int ax = x0 + (x1 - x0) * t / 100, ay = y0 + (y1 - y0) * t / 100;
        set_pixel(fb, ax, ay, invert);
        set_pixel(fb, ax + 1, ay, invert);
        set_pixel(fb, ax, ay + 1, invert);
    }
    for (int t = 0; t <= 100; t++) {
        int ax = x1 + (x2 - x1) * t / 100, ay = y1 + (y2 - y1) * t / 100;
        set_pixel(fb, ax, ay, invert);
        set_pixel(fb, ax + 1, ay, invert);
        set_pixel(fb, ax, ay + 1, invert);
    }
}

/* 确认弹窗：问题一行 + [确认] [取消] 两项。 */
static void todo_dialog(uint8_t *fb, const ui_t *ui)
{
    const int bw = 380, bh = 108;
    const int x0 = (SCR_W - bw) / 2, y0 = (SCR_H - bh) / 2;
    fill_rect(fb, x0, y0, x0 + bw - 1, y0 + bh - 1, false);
    draw_frame(fb, x0, y0, x0 + bw - 1, y0 + bh - 1);

    const char *q = i18n_str(ui->todo_confirm == TODO_CONFIRM_DEL ? I18N_TODO_ASK_DEL
                                                                  : I18N_TODO_ASK_DONE);
    draw_mixed(fb, x0 + (bw - mixed_width(q)) / 2, y0 + 18, q, false, true);

    const char *yes = i18n_str(ui->todo_confirm == TODO_CONFIRM_DEL ? I18N_TODO_DEL
                                                                   : I18N_TODO_DONE);
    const char *no  = i18n_str(I18N_TODO_CANCEL);
    const int gap = 60;
    const int wy = bracket_width(yes), wn = bracket_width(no);
    const int xs = x0 + (bw - (wy + gap + wn)) / 2;
    const int by = y0 + 66;
    /* bracket 的文字左缘 = 框左缘 + 左括号宽 + 4 */
    draw_bracketed(fb, xs + FONT14X24_W + 4, by, yes, ui->todo_confirm_focus == 0, false);
    draw_bracketed(fb, xs + wy + gap + FONT14X24_W + 4, by, no,
                   ui->todo_confirm_focus == 1, false);
}

void render_todo(uint8_t *fb, const ui_t *ui)
{
    display_fb_clear(fb, true);

    /* 标题行：左「待办」+ 未完成条数（D275 去掉右上角页码） */
    char head[48];
    snprintf(head, sizeof(head), "%s %d", i18n_str(I18N_APP_TODO), todo_pending());
    draw_mixed(fb, MW, MH, head, false, true);

    const int n = todo_count();
    const int tyb = (TODO_BOX_H - 2 - FONT14X24_H) / 2;

    for (int r = 0; r < TODO_ROWS; r++) {
        int y   = TODO_ROW_Y0 + r * TODO_ROW_H;
        int by1 = y - 2 + TODO_BOX_H;

        if (r == 0) {
            /* 行 0：「+ 录入待办」按钮（焦点 0 常驻在这里） */
            bool sel = (ui->todo_focus == 0);
            draw_round_frame(fb, MW, y - 2, SCR_W - MW - 1, by1, TODO_BOX_R, true);
            if (sel) {
                draw_round_frame(fb, MW + 1, y - 1, SCR_W - MW - 2, by1 - 1, TODO_BOX_R, true);
                draw_arrow_tri(fb, MW + 6, y + tyb, true);
            }
            const char *lab = i18n_str(I18N_TODO_ADD);
            int tx = MW + 56, ty = y + tyb;
            fill_rect(fb, tx - 22, ty + 10, tx - 10, ty + 12, true);
            fill_rect(fb, tx - 17, ty + 5, tx - 15, ty + 17, true);
            draw_mixed(fb, tx, ty, lab, false, true);
            continue;
        }

        int idx = ui->todo_scroll + (r - 1);
        const todo_item_t *it = (idx < n) ? todo_get(idx) : NULL;
        bool sel = (it && it->used && ui->todo_focus == idx + 1);

        /* 每条一个圆角矩形外框：选中时加粗（画两圈）＋箭头指位 */
        draw_round_frame(fb, MW, y - 2, SCR_W - MW - 1, by1, TODO_BOX_R, true);
        if (sel) {
            draw_round_frame(fb, MW + 1, y - 1, SCR_W - MW - 2, by1 - 1, TODO_BOX_R, true);
            draw_arrow_tri(fb, MW + 6, y + tyb, true);
        }
        if (!it || !it->used) continue;          /* 空行只留框 */

        const int cy = y + (TODO_BOX_H - 2 - 18) / 2 + 1;
        todo_checkbox(fb, MW + 20, cy, 18, it->done != 0, true);

        int ty = y + tyb;
        char wbuf[16];
        const char *body = todo_text_body(it, wbuf, sizeof(wbuf));
        todo_draw_text(fb, TODO_TEXT_X, ty, body, TODO_TEXT_MAXW, it->done != 0);
        if (wbuf[0]) {
            draw_mixed(fb, SCR_W - MW - 14 - mixed_width(wbuf), ty, wbuf, false, true);
        }
    }

    if (ui->todo_confirm != TODO_CONFIRM_NONE) todo_dialog(fb, ui);
}

/* ── 待机/锁屏（#425 / D241）──────────────────────────────────────────────
   屏保内容由设置项决定（默认 logo / 信息综合 / 只待办 / 只天气），不再按
   「有没有待办」自动切屏。综合页按用户口径改成 **左天气、右待办**。
   天气面板原来挤在右侧 268px 里，"日落 16:53" 被裁掉；现在换成图标在上、
   四行文字在下的竖排，宽度需求降到 236px，日出/日落各占一行，不再裁字。 */

#define TL_ROW_H      40
#define TL_ROWS       5

/* 风：接口的 wind_dir 本身是「东南风」，再拼一个「风」会变成「东南风风」；
   已带「风」就直接接「2级」，否则补上单位（与天气页同一口径）。 */
static void wx_wind_text(const wx_data_t *wx, char *out, int len)
{
    const char *wu = i18n_str(I18N_WX_WIND);
    const size_t wl = strlen(wx->wind_dir), ul = strlen(wu);
    if (ul && wl >= ul && strcmp(wx->wind_dir + wl - ul, wu) == 0)
        snprintf(out, len, "%s%s级", wx->wind_dir, wx->wind_scale);
    else
        snprintf(out, len, "%s%s%s级", wx->wind_dir, wu, wx->wind_scale);
}

/* 综合档左栏的天气面板（x0 起、宽约 236px）。
   图标用 wx_mid 56x56 原生 1:1（缩放会出锯齿：48→84 非整数倍在现场就是一片毛边），
   温度用 wx_temp_c 画成「4°C」，城市/状况跟在图标右侧，湿度、风、高低温、日出、日落五行竖排。 */
static void lock_wx_panel(uint8_t *fb, int x0, int y0)
{
    const wx_data_t *wx = weather_data();
    if (!wx || !wx->valid) {
        /* 锁屏上没法按键，别提示"回车重试"：取数中就写「正在获取」，否则留个 "--"。 */
        const char *t = weather_busy() ? i18n_str(I18N_WX_LOADING) : "--";
        draw_mixed(fb, x0, y0 + 40, t, false, true);
        return;
    }

    /* 56x56 原生图标，1:1 不缩放 */
    draw_icon_sz(fb, x0, y0, WM_W, WM_H, wx_mid[weather_icon_index(wx->icon)], 1);

    const int cor_x = x0 + WM_W + 14;
    wx_temp_c(fb, cor_x, y0 + 4, wx->temp);

    char lb[64];
    snprintf(lb, sizeof(lb), "%s %s", wx->city, wx->text);
    draw_mixed(fb, cor_x, y0 + 34, lb, false, true);

    /* 图标 20..76；文字块从 100 起、行距 31，和上面那簇脱开一档呼吸 */
    const int lh = 31;
    int y = y0 + 80;

    snprintf(lb, sizeof(lb), "%s %s%%", i18n_str(I18N_WX_HUMI), wx->humidity);
    draw_mixed(fb, x0, y, lb, false, true); y += lh;

    char wtxt[48];
    wx_wind_text(wx, wtxt, sizeof(wtxt));
    draw_mixed(fb, x0, y, wtxt, false, true); y += lh;

    if (wx->days[0].tmax[0]) {
        /* 标签与数值不空：带空格时右端顶到 265（离虚线 19px），去掉后约 235。 */
        snprintf(lb, sizeof(lb), "%s%s%s %s%s%s",
                 i18n_str(I18N_WX_HI), wx->days[0].tmax, i18n_str(I18N_WX_DEG),
                 i18n_str(I18N_WX_LO), wx->days[0].tmin, i18n_str(I18N_WX_DEG));
        draw_mixed(fb, x0, y, lb, false, true);
    }
    y += lh;

    /* 日出、日落各占一行：两段塞一行时，窄栏里必然右侧裁字（现场就是日落 16: 被切） */
    if (wx->sunrise[0]) {
        snprintf(lb, sizeof(lb), "%s %s", i18n_str(I18N_WX_SUNRISE), wx->sunrise);
        draw_mixed(fb, x0, y, lb, false, true);
    }
    y += lh;
    if (wx->sunset[0]) {
        snprintf(lb, sizeof(lb), "%s %s", i18n_str(I18N_WX_SUNSET), wx->sunset);
        draw_mixed(fb, x0, y, lb, false, true);
    }
}

/* 待办面板：只列未完成项（锁屏是"还要做什么"的清单），左侧一律小方块，
   右侧时间按 due 现算成 MM-DD HH:MM——老数据里的长格式串不再直接画。 */
static void lock_todo_panel(uint8_t *fb, int x0, int x1, int y_title, int rows)
{
    char head[48];
    snprintf(head, sizeof(head), "%s %d", i18n_str(I18N_TODO_LOCK), todo_pending());
    draw_mixed(fb, x0, y_title, head, false, true);

    int shown = 0, idx = -1;
    int y = y_title + 34;
    while (shown < rows && (idx = todo_first_pending(idx + 1)) >= 0) {
        const todo_item_t *it = todo_get(idx);
        if (!it) break;
        todo_checkbox(fb, x0, y + 5, 16, false, true);

        char wbuf[16];
        const char *body = todo_text_body(it, wbuf, sizeof(wbuf));
        const int tw = wbuf[0] ? mixed_width(wbuf) : 0;
        const int tx = x0 + 26;
        int avail = x1 - tx - (tw ? tw + 12 : 0);
        todo_draw_text(fb, tx, y, body, avail, false);
        if (tw) draw_mixed(fb, x1 - tw, y, wbuf, false, true);

        if (shown < rows - 1) dash_hline(fb, x0, x1, y + 32, 4, 4);
        y += TL_ROW_H;
        shown++;
    }
    if (shown == 0) draw_mixed(fb, x0, y, i18n_str(I18N_TODO_EMPTY), false, true);
}

void render_todo_lock(uint8_t *fb, int mode)
{
    display_fb_clear(fb, true);

    if (mode == 2) {                       /* 只待办：整屏宽列表，最多 6 条 */
        lock_todo_panel(fb, 32, SCR_W - 32, 14, 6);   /* 满屏档仍是 6 行，标题留在 14 才不压底 */
        return;
    }
    if (mode == 3) {                       /* 只天气：直接把天气 App 整页搬过来 */
        const wx_data_t *wx = weather_data();
        if (wx && wx->valid) {
            render_weather(fb, NULL);
        } else {
            const char *t = weather_busy() ? i18n_str(I18N_WX_LOADING) : "--";
            draw_mixed(fb, (SCR_W - mixed_width(t)) / 2, (SCR_H - FONT14X24_H) / 2, t, false, true);
        }
        return;
    }

    /* 信息综合：左天气 / 右待办。虚线两边各留 32px 空白，两栏看着才是居中的 */
    const int div = 269;
    lock_wx_panel(fb, 32, 20);
    dash_vline(fb, div, 18, SCR_H - 14, 4, 4);
    lock_todo_panel(fb, div + 32, SCR_W - 32, 22, TL_ROWS);
}

/* ── 词典（#426）──────────────────────────────────────────────────────────
   列表页：查询框 + 5 条前缀命中；词条页：词头 / 音标（或拼音）/ 释义自动折行分页
   + 星级考试标签。英中 14/28 混排宽度与正文一致，行高 28。 */

#define DX_BOX_Y     (MH)
#define DX_BOX_H     34
#define DX_BOX_R     10
#define DX_LIST_Y    (DX_BOX_Y + DX_BOX_H + 12)
#define DX_ROW_H     34
#define DX_ROWS      5
#define DX_HEAD_H    34                 /* 词头反白条：黑底白字 + 1px 叠墨，观感等同放大加粗 */
#define DX_HEAD_Y    (MH - 2)
#define DX_LINE_H    27
#define DX_BODY_Y0   (MH + 38)          /* 正文起点（反白条下沿之后） */
#define DX_BODY_BOT  (SCR_H - MH - 26)  /* 正文最低到 flag 行之上 */
#define DX_MAX_LINES 72

/* 词条释义排版（D223）：把词典里的“一行词性 + 逗号串义项”拆成带层级的行。
   行表 + 一个字符池，静态常驻；一个词条最多 1.8KB 文本，够放下 1536 的 body。 */
static char     s_dxarena[1856];
static uint16_t s_dxoff[DX_MAX_LINES];   /* 行首在字符池的偏移 */
static uint8_t  s_dxind[DX_MAX_LINES];   /* 缩进档：0 词性 / 1 义项 */
static uint8_t  s_dxnum[DX_MAX_LINES];   /* 1 = 义项编号行（画时用粗体） */
static int      s_dxn;

static int dx_cp_len(uint8_t b)
{
    if (b < 0x80) return 1;
    if ((b & 0xE0) == 0xC0) return 2;
    if ((b & 0xF0) == 0xE0) return 3;
    return 4;
}

static int dx_cp_w(uint8_t b)
{
    return (b < 0x80) ? 14 : 28;
}

static void dx_line_put(int ind, int num, const char *s, int len, int *pool)
{
    if (s_dxn >= DX_MAX_LINES) return;
    if (*pool + len + 1 >= (int)sizeof(s_dxarena)) return;
    s_dxoff[s_dxn] = (uint16_t)*pool;
    s_dxind[s_dxn] = (uint8_t)ind;
    s_dxnum[s_dxn] = (uint8_t)num;
    memcpy(s_dxarena + *pool, s, (size_t)len);
    *pool += len;
    s_dxarena[(*pool)++] = '\0';
    s_dxn++;
}

/* 一段文本按可用宽度折成若干行，首行带义项编号。 */
static void dx_wrap_put(int ind, int num, const char *text, int *pool)
{
    int maxw = SCR_W - 2 * MW - ind * 28;
    const char *p = text;
    int first = 1;
    while (*p) {
        char buf[260];
        int bl = 0;
        if (first && num) {
            char mk[8];
            int mn = snprintf(mk, sizeof(mk), "%d. ", num);
            for (int k = 0; k < mn && bl < (int)sizeof(buf) - 1; k++) buf[bl++] = mk[k];
        }
        int w = bl * 14;
        const char *q = p;
        while (*q) {
            int l = dx_cp_len((uint8_t)*q);
            int cw = dx_cp_w((uint8_t)*q);
            if (w + cw > maxw) break;
            if (bl + l >= (int)sizeof(buf) - 1) break;
            for (int k = 0; k < l; k++) buf[bl++] = q[k];
            w += cw;
            q += l;
        }
        if (q == p) break;                          /* 防死循环 */
        dx_line_put(ind, (first && num) ? 1 : 0, buf, bl, pool);
        first = 0;
        p = q;
        while (*p == ' ') p++;
    }
}

/* ── 词条释义拆层级（D223） ─────────────────────────────────────────────
   词典原始 body 是「词性 + 一长串逗号义项」的平铺文本，一屏看下来没有层次。
   这里把它拆成：词性独占一行（粗体）→ 每条义项一行（带 1. 2. 3. 编号）。
   编号只能用 ASCII：字库没有 ①~⑩（U+2460~2469）。 */

/* 把一段义项文本按 , ; ， ； 切开，逐条入行表。 */
static void dx_put_senses(const char *s, int *pool, int *no)
{
    char buf[300];
    int bl = 0;
    for (const char *p = s; *p; ) {
        bool sep = false;
        int sl = 0;
        if (*p == ',' && (p[1] == ' ' || p[1] == '\0')) { sep = true; sl = 1; }
        else if (*p == ';') { sep = true; sl = 1; }
        else if ((uint8_t)p[0] == 0xEF && (uint8_t)p[1] == 0xBC &&
                 ((uint8_t)p[2] == 0x8C || (uint8_t)p[2] == 0x9B)) { sep = true; sl = 3; }
        if (sep) {
            while (bl > 0 && buf[bl - 1] == ' ') bl--;
            buf[bl] = '\0';
            if (bl > 0) {
                if (++(*no) <= 10) dx_wrap_put(1, *no, buf, pool);
                bl = 0;
            }
            p += sl;
            while (*p == ' ') p++;
            continue;
        }
        int l = dx_cp_len((uint8_t)*p);
        if (bl + l < (int)sizeof(buf) - 1) {
            for (int k = 0; k < l; k++) buf[bl++] = *p++;
        } else {
            p += l;                        /* 超长直接丢，别写爆行缓冲 */
        }
    }
    buf[bl] = '\0';
    if (bl > 0 && ++(*no) <= 10) dx_wrap_put(1, *no, buf, pool);
}

/* 按当前词条重排行表；dir = DICT_DIR_EN 时识别行首词性（vt. / n. / adj. …）。 */
static void dx_build(const pdict_entry_t *e, int dir)
{
    s_dxn = 0;
    if (!e) return;
    int pool = 0;
    int no = 0;
    const char *p = e->body;

    while (*p && s_dxn < DX_MAX_LINES) {
        char ln[300];
        int n = 0;
        while (*p && *p != '\n' && n < (int)sizeof(ln) - 1) ln[n++] = *p++;
        ln[n] = '\0';
        if (*p == '\n') p++;
        while (n > 0 && ln[n - 1] == ' ') ln[--n] = '\0';
        if (!n) continue;

        /* D228：行首 '@' = 上一条义项的续行（长英文释义折行用）。
           不参与编号、不重置词性组，缩进对齐到义项正文（ind=2 ≈ 编号宽度）。 */
        if (ln[0] == '@') {
            dx_line_put(2, 0, ln + 1, n - 1, &pool);
            continue;
        }

        const char *senses = ln;
        if (dir == DICT_DIR_EN) {
            int i = 0;
            while (i < 8 && ((ln[i] >= 'a' && ln[i] <= 'z') || (ln[i] >= 'A' && ln[i] <= 'Z') ||
                             ln[i] == '.')) i++;
            if (i > 1 && ln[i - 1] == '.' && (ln[i] == ' ' || ln[i] == '\0')) {
                dx_line_put(0, 0, ln, i, &pool);   /* 词性单占一行 */
                no = 0;
                senses = ln + i;
                while (*senses == ' ') senses++;
            }
        }
        if (*senses) dx_put_senses(senses, &pool, &no);
    }
}

static int dx_body_lines_per_page(void)
{
    int n = (DX_BODY_BOT - DX_BODY_Y0) / DX_LINE_H;
    return n < 1 ? 1 : n;
}

/* 词条正文档数（供 ui 侧限制翻页范围）。 */
int render_dict_pages(const pdict_entry_t *e, int dir)
{
    dx_build(e, dir);
    int per = dx_body_lines_per_page();
    int pages = (s_dxn + per - 1) / per;
    return pages < 1 ? 1 : pages;
}

/* 左下角的「英中  Tab  中英」方向标：当前方向反白，另一个只描文字。 */
static void dx_dir_tab(uint8_t *fb, int x, int y, const ui_t *ui)
{
    const char *a = i18n_str(I18N_DICT_EN2CN);
    const char *b = i18n_str(I18N_DICT_CN2EN);
    const char *tab = "Tab";
    bool a_on = (ui->dict_dir == DICT_DIR_EN);
    if (a_on) fill_rect(fb, x - 6, y - 3, x + mixed_width(a) + 5, y + FONT14X24_H + 2, true);
    draw_mixed(fb, x, y, a, a_on, false);
    x += mixed_width(a) + 14;
    draw_mixed(fb, x, y, tab, false, true);
    x += mixed_width(tab) + 14;
    if (!a_on) fill_rect(fb, x - 6, y - 3, x + mixed_width(b) + 5, y + FONT14X24_H + 2, true);
    draw_mixed(fb, x, y, b, !a_on, false);
}

void render_dict(uint8_t *fb, const ui_t *ui)
{
    /* [D451] 整帧持锁：列表要逐行 pdict_open() 取摘要、词条页直接读 pdict_entry() 的指针，
       中途放开会被 httpd 的 /pdict 把 s_entry 换成别的词。锁里确实会做 SD 读（pdict_open
       里的 fseek/fread），这是明知代价换正确性——[D456] 上一版注释写"只读内存、不碰 SPI"
       是错的，照实写清楚，别让后来人以为这里可以随手加 SD 操作。 */
    pdict_lock();
    display_fb_clear(fb, true);
    const int maxw = SCR_W - 2 * MW;

    if (ui->dict_mode == 0) {
        /* 查询框：圆角矩形，左上角起，不再占一整行标题 */
        draw_round_frame(fb, MW, DX_BOX_Y, SCR_W - MW - 1, DX_BOX_Y + DX_BOX_H - 1,
                         DX_BOX_R, true);
        char q[40];
        const int hitn = pdict_hit_count();
        const char *ph = ui->dict_query[0] ? ui->dict_query
                       : (pdict_hist_mode() && hitn > 0 ? i18n_str(I18N_DICT_RECENT)
                                                        : i18n_str(I18N_DICT_PROMPT));
        snprintf(q, sizeof(q), "%s%s", ph,
                 (xTaskGetTickCount() / 50) & 1 ? "|" : " ");
        /* 空态占位也是黑字（用户口径：不要黑底白字反白），只是不反白。 */
        draw_mixed(fb, MW + 12, DX_BOX_Y + 5, q, false, false);

        int n = hitn;
        if (n > 0) {
            char cnt[24];
            snprintf(cnt, sizeof(cnt), "%d 条", n);
            draw_mixed(fb, SCR_W - MW - 10 - mixed_width(cnt), DX_BOX_Y + 5, cnt, false, false);
        }
        if (n == 0) {
            if (ui->dict_query[0]) {
                const char *e = i18n_str(I18N_DICT_NOHIT);
                draw_mixed(fb, (SCR_W - mixed_width(e)) / 2, DX_LIST_Y + 30, e, false, false);
            }
        }
        for (int r = 0; r < DX_ROWS && r < n; r++) {
            int y = DX_LIST_Y + r * DX_ROW_H;
            bool sel = (r == ui->dict_sel);
            char key[24];
            pdict_hit_key(r, key, sizeof(key));
            /* 中英的键是无声调拼音，同一个拼音常对应多个汉字词条；
               列表左侧改显示词条里的汉字，右侧放英文释义，避免一排重复的 shijie。
               D357：历史模式下命中表里只有词头、没有数据偏移，不能去 open 词条。 */
            const char *label = key;
            char snip[96] = "";
            if (!pdict_hist_mode() && pdict_open(ui->dict_dir, r)) {
                const pdict_entry_t *e = pdict_entry();
                if (ui->dict_dir == DICT_DIR_CN) label = e->word;
                const char *src = e->body;
                int k = 0;
                while (*src && *src != '\n' && k < (int)sizeof(snip) - 1) snip[k++] = *src++;
                snip[k] = '\0';
            }
            if (sel) fill_rect(fb, MW, y - 4, MW + mixed_width(label) + 12, y + FONT14X24_H + 2, true);
            draw_mixed(fb, MW + 6, y, label, sel, false);
            if (snip[0]) {
                char cut[128];
                truncate_to_width(snip, maxw - 320, cut, sizeof(cut));
                draw_mixed(fb, MW + 300, y, cut, false, false);
            }
            dash_hline(fb, MW, SCR_W - MW, y + FONT14X24_H + 6, 3, 3);
        }
        /* 顶部不再堆提示：方向标只留「英中 Tab 中英」压左下角 */
        dx_dir_tab(fb, MW, SCR_H - MH - FONT14X24_H - 2, ui);
        pdict_unlock();
        return;
    }

    /* 词条页：词头反白条 + 音标（右对齐同一行）+ 分层级释义 */
    const pdict_entry_t *e = pdict_entry();
    dx_build(e, ui->dict_dir);

    int per = dx_body_lines_per_page();
    int pages = (s_dxn + per - 1) / per;
    if (pages < 1) pages = 1;
    int page = ui->dict_page;
    if (page >= pages) page = pages - 1;
    if (page < 0) page = 0;

    /* 反白条：词条放大观感靠黑底白字 + 1px 叠墨加粗，不用另建大字模 */
    fill_rect(fb, MW, DX_HEAD_Y, SCR_W - MW - 1, DX_HEAD_Y + DX_HEAD_H - 1, true);
    draw_mixed_bold(fb, MW + 10, DX_HEAD_Y + 5, e->word, true);
    if (e->phon[0]) {
        char ph[56];
        snprintf(ph, sizeof(ph), "/%s/", e->phon);
        int w = mixed_width(ph);
        int x = SCR_W - MW - 12 - w;
        if (x > MW + 14 + mixed_width(e->word) + 12)
            draw_mixed(fb, x, DX_HEAD_Y + 5, ph, true, false);
    }

    for (int k = 0; k < per; k++) {
        int i = page * per + k;
        if (i >= s_dxn) break;
        int y = DX_BODY_Y0 + k * DX_LINE_H;
        int x = MW + s_dxind[i] * 28;
        const char *t = s_dxarena + s_dxoff[i];
        if (s_dxind[i] == 0 || s_dxnum[i]) {      /* 词性行 / 义项首行：加粗 */
            draw_mixed_bold(fb, x, y, t, false);
        } else {
            draw_mixed(fb, x, y, t, false, false);
        }
    }

    char pg[32];
    snprintf(pg, sizeof(pg), "%d/%d", page + 1, pages);
    draw_mixed(fb, SCR_W - MW - mixed_width(pg), SCR_H - MH - FONT14X24_H + 2, pg, false, false);

    if (e->flag[0]) {
        const char *f = e->flag;
        draw_mixed(fb, MW, SCR_H - MH - FONT14X24_H + 2, f, false, false);
    }
    pdict_unlock();
}

/* ── 书架（D343 / D348）：两标签书目列表 / 正文 7 行 / 目录菜单 ───────────
   D348 改动：顶部标题换成「正在阅读 / 书架」两个小按钮（Tab、←/→ 切换），
   列表底部操作提示删除；正文状态条搬去下屏 OLED，上屏正文吃满 7 行；
   新增目录菜单与检索结果两张表，都复用同一套 6 行列表口径。 */
#define BOOK_LIST_VISIBLE 6
#define BOOK_ROWS_RENDER  BOOK_ROWS     /* = 7，与 app_book 的分页口径一致 */
#define BOOK_TAB_H        32            /* 顶部标签按钮高度：字高 24 + 上下各留 4 */
#define BOOK_TAB_PAD      14
#define BOOK_TAB_R        4             /* 圆角半径（D368 由直角改圆角矩形） */

/* 圆角矩形（1bpp），filled=false 走描边。逐行算左右内缩，让四个角是"阶梯圆弧"。
   D394：光逐行画点会在台阶处留对角空档（(2,0) 与 (1,1) 只斜着挨着，墨水屏上看就是缝），
   所以相邻两行内缩量不等时，把两者之间的水平段补在本行上，保证 4 连通不断。 */
static void draw_round_box(uint8_t *fb, int x, int y, int w, int h, int r, bool filled)
{
    if (r < 1) r = 1;
    if (r * 2 > h) r = h / 2;
    if (r * 2 > w) r = w / 2;
    const float rr = (float)(r - 1) + 0.5f;
    int prev = -1;
    for (int yy = 0; yy < h; yy++) {
        int d;
        if (yy < r)                d = r - 1 - yy;
        else if (yy >= h - r)      d = yy - (h - r);
        else                       d = -1;
        int ins = 0;
        if (d >= 0) {
            const float dy = (float)d;
            const float v = rr * rr - dy * dy;
            ins = (v > 0.0f) ? (r - 1 - (int)sqrtf(v)) : (r - 1);
            if (ins < 0)     ins = 0;
            if (ins > r - 1) ins = r - 1;
        }
        const int xl = x + ins, xr = x + w - 1 - ins;
        if (filled) {
            for (int xx = xl; xx <= xr; xx++) set_pixel(fb, xx, y + yy, true);
        } else if (yy == 0 || yy == h - 1) {
            for (int xx = xl; xx <= xr; xx++) set_pixel(fb, xx, y + yy, true);
        } else {
            if (prev >= 0 && prev != ins) {
                const int lo = (prev < ins) ? prev : ins;
                const int hi = (prev < ins) ? ins : prev;
                for (int k = lo; k <= hi; k++) {
                    set_pixel(fb, x + k, y + yy, true);                 /* 左角台阶 */
                    set_pixel(fb, x + w - 1 - k, y + yy, true);         /* 右角镜像 */
                }
            }
            set_pixel(fb, xl, y + yy, true);
            set_pixel(fb, xr, y + yy, true);
        }
        prev = ins;
    }
}

/* 一个标签按钮：选中=黑底白字，未选中=白底黑框；圆角矩形。
   字与框上下各留 4px，文字不再顶出边框压到隔壁按钮。返回占用宽度。 */
static int draw_book_tab(uint8_t *fb, int x, int y, const char *s, bool on)
{
    const int w = mixed_width(s) + BOOK_TAB_PAD * 2;
    const int h = BOOK_TAB_H;
    draw_round_box(fb, x, y, w, h, BOOK_TAB_R, on);
    draw_mixed(fb, x + BOOK_TAB_PAD, y + (h - FONT14X24_H) / 2, s, on, false);
    return w;
}

/* 一行书：▶ + [序号] + 显示名 + [页码] + 进度条 + 右侧字节数。no>0 时在名字前印两位序号
   （D368：「全部书籍」每行编号）；note 非空时在进度条左侧印「12/86」（D369）。 */
static void draw_book_row(uint8_t *fb, int y, const char *name, int bytes, int pct, bool sel, int no,
                          const char *note)
{
    if (sel) draw_arrow_tri(fb, MW, y, true);
    char shown[80];
    int nx = LIST_TEXT_X;
    if (no > 0) {
        char pre[16];
        snprintf(pre, sizeof(pre), "%02d", no);
        draw_mixed(fb, nx, y, pre, false, false);
        nx += mixed_width(pre) + 12;
    }
    truncate_to_width(name, 520 - (nx - LIST_TEXT_X), shown, sizeof(shown));
    draw_mixed(fb, nx, y, shown, false, false);
    char sz[16];
    if (bytes >= 1024) snprintf(sz, sizeof(sz), "%dK", bytes / 1024);
    else               snprintf(sz, sizeof(sz), "%dB", bytes);
    const int szw = mixed_width(sz);
    int rx = SCR_W - MW - szw;
    draw_mixed(fb, rx, y, sz, false, false);
    if (note && *note) {
        const int nw = mixed_width(note);
        rx -= 12 + nw;
        draw_mixed(fb, rx, y, note, false, false);
    }
    /* D359：进度条（60×5，描边 + 已读填充）；-1 = 比例未知，不画。 */
    if (pct >= 0) {
        const int bw = 60, bh = 5;
        const int bx = rx - 12 - bw;
        const int by = y + (FONT14X24_H - bh) / 2;
        draw_frame(fb, bx, by, bx + bw - 1, by + bh - 1);
        const int fw = (bw - 2) * (pct > 100 ? 100 : pct) / 100;
        if (fw > 0) fill_rect(fb, bx + 1, by + 1, bx + fw, by + bh - 2, true);
    }
}

void render_book(uint8_t *fb, const ui_t *ui)
{
    display_fb_clear(fb, true);
    char line[224];

    /* ① 正文阅读：7 行，上下留白均分（原来从 MH=12 起排，底部余 26px、顶部 12px，
   看着就是"下边宽上面窄"）。正文块高 = 6*PY + 字高，屏内居中。 */
    if ((ui->book_mode == 1 || ui->book_mode == 3) && book_opened()) {
        const int y0 = (SCR_H - (BOOK_ROWS_RENDER - 1) * PY - FONT14X24_H) / 2;
        for (int r = 0; r < BOOK_ROWS_RENDER; r++) {
            if (book_line(book_page(), r, line, sizeof(line)) > 0) {
                /* D358：段首缩进两字（原文自己缩过的不重复缩）。 */
                const int lx = MW + (book_line_para(book_page(), r) ? 2 * BOOK_CJK_W : 0);
                draw_mixed(fb, lx, y0 + r * PY, line, false, false);
            }
        }
        /* D353：本页有书签 → 右上角 8x16 小书签标，Ctrl+D 加/删后重绘即时可见。 */
        if (book_bm_has(book_page())) {
            const int bx = SCR_W - MW + 4;
            fill_rect(fb, bx, y0, bx + 7, y0 + 15, true);
            fill_rect(fb, bx, y0 + 13, bx + 1, y0 + 15, false);
            fill_rect(fb, bx + 6, y0 + 13, bx + 7, y0 + 15, false);
            fill_rect(fb, bx, y0 + 11, bx + 2, y0 + 12, false);
            fill_rect(fb, bx + 5, y0 + 11, bx + 7, y0 + 12, false);
        }
        /* D371 跳页浮层：白底遮罩 + 黑框，中间是已输入页码（空串显示 "_"），
           下面一行「/ 共 N 页」，再一行小提示。 */
        if (ui->book_mode == 3) {
            const int pw = 320;
            const int px = (SCR_W - pw) / 2;
            const int ph = 3 * PY + 8;
            const int py = (SCR_H - ph) / 2;
            fill_rect(fb, px, py, px + pw - 1, py + ph - 1, false);
            draw_frame(fb, px, py, px + pw - 1, py + ph - 1);
            const char *typed = ui->book_goto_buf[0] ? ui->book_goto_buf : "_";
            snprintf(line, sizeof(line), "%s / %d", typed, book_pages());
            draw_mixed(fb, px + (pw - mixed_width(line)) / 2, py + 8, line, false, false);
            const char *hint1 = "数字键 + 回车";
            const char *hint2 = "ESC 取消";
            draw_mixed(fb, px + (pw - mixed_width(hint1)) / 2, py + 8 + PY, hint1, false, false);
            draw_mixed(fb, px + (pw - mixed_width(hint2)) / 2, py + 8 + 2 * PY, hint2, false, false);
        }
        return;
    }

    /* ② 目录菜单：标题 + 6 行（前 nbm 项是书签，其后章节按层级缩进） */
    if (ui->book_mode == 2) {
        const int nb = book_bm_count();
        const int nt = book_toc_count();
        const int n  = nb + nt;
        draw_mixed(fb, MW, MH, i18n_str(I18N_BOOK_TOC), false, false);
        if (n == 0) {
            const char *e = i18n_str(I18N_BOOK_NO_TOC);
            draw_mixed(fb, (SCR_W - mixed_width(e)) / 2, SCR_H / 2 - 12, e, false, false);
            return;
        }
        int top = 0;
        if (ui->book_toc_focus >= BOOK_LIST_VISIBLE) top = ui->book_toc_focus - BOOK_LIST_VISIBLE + 1;
        for (int r = 0; r < BOOK_LIST_VISIBLE && top + r < n; r++) {
            const int k = top + r;
            const int y = LIST_Y0 + r * PY;
            if (k == ui->book_toc_focus) draw_arrow_tri(fb, MW, y, true);
            if (k < nb) {
                char shown[80];
                snprintf(shown, sizeof(shown), "* %s %d", i18n_str(I18N_BOOK_BM),
                         book_bm_page(k) + 1);
                draw_mixed(fb, LIST_TEXT_X, y, shown, false, false);
                continue;
            }
            const int c = k - nb;
            int x = LIST_TEXT_X + book_toc_level(c) * 16;
            const int maxw = SCR_W - MW - x - 60;
            char shown[80];
            truncate_to_width(book_toc_title(c), maxw, shown, sizeof(shown));
            draw_mixed(fb, x, y, shown, false, false);
            char pg[16];
            snprintf(pg, sizeof(pg), "%d", book_toc_page(c) + 1);
            draw_mixed(fb, SCR_W - MW - mixed_width(pg), y, pg, false, false);
        }
        return;
    }

    /* ③ 检索结果：上屏只有列表（检索串在下屏），焦点行高亮 */
    if (ui->book_find) {
        const int n = ui->book_hit_n;
        if (n == 0) {
            const char *e = i18n_str(I18N_BOOK_EMPTY);
            draw_mixed(fb, (SCR_W - mixed_width(e)) / 2, SCR_H / 2 - 12, e, false, false);
            return;
        }
        int top = 0;
        if (ui->book_focus >= BOOK_LIST_VISIBLE) top = ui->book_focus - BOOK_LIST_VISIBLE + 1;
        for (int r = 0; r < BOOK_LIST_VISIBLE && top + r < n; r++) {
            const int k = top + r;
            const int idx = ui->book_hit[k];
            draw_book_row(fb, MH + r * PY, book_name(idx), book_size(idx), book_progress_pct(idx), k == ui->book_focus, 0, NULL);
        }
        return;
    }

    /* ④ 列表：顶部两个标签按钮（最近/全部），下面 6 行列表 */
    const int recent_n = book_recent_count();
    const int all_n    = book_count();
    const bool on_recent = ui->book_tab == 0;
    int x = MW;
    x += draw_book_tab(fb, x, MH - 4, i18n_str(I18N_BOOK_RECENT), on_recent) + 8;
    draw_book_tab(fb, x, MH - 4, i18n_str(I18N_BOOK_SHELF), !on_recent);

    /* D355：右上角显示当前排序口径（Ctrl+O 切换）。 */
    {
        const int sm = book_sort_mode();
        const char *s = i18n_str(sm == 1 ? I18N_SORT_SIZE : sm == 2 ? I18N_SORT_RECENT : I18N_SORT_NAME);
        draw_mixed(fb, SCR_W - MW - mixed_width(s), MH - 4, s, false, false);
    }

    const int n = on_recent ? recent_n : all_n;
    if (n == 0) {
        const char *e = on_recent ? i18n_str(I18N_BOOK_NO_RECENT) : i18n_str(I18N_BOOK_EMPTY);
        draw_mixed(fb, (SCR_W - mixed_width(e)) / 2, SCR_H / 2 - 12, e, false, false);
        return;
    }
    int top = 0;
    if (ui->book_focus >= BOOK_LIST_VISIBLE) top = ui->book_focus - BOOK_LIST_VISIBLE + 1;
    for (int r = 0; r < BOOK_LIST_VISIBLE && top + r < n; r++) {
        const int k = top + r;
        const int idx = on_recent ? book_recent_at(k) : k;
        if (idx < 0) continue;
        /* D369：「最近」tab 额外印「读到第几页/共几页」。 */
        char pg[20];
        pg[0] = '\0';
        if (on_recent) book_progress_text(idx, pg, sizeof(pg));
        draw_book_row(fb, LIST_Y0 + r * PY, book_name(idx), book_size(idx), book_progress_pct(idx),
                      k == ui->book_focus, on_recent ? 0 : k + 1, on_recent ? pg : NULL);
    }
}

/* #416 整屏水平平移：把 framebuffer 每行按位移像素重排，移出的地方填白。
   只在前台排页面时调用一次（272 行 × 792 位 ≈ 2ms），打字路的局部重绘不受影响。
   dx > 0 = 画面右移。
   D453：原来逐像素判位（272×792 = 21.5 万次移位判断/帧，约 2ms）。改成按字节左右拼合：
   一次 8 位一起搬，每行 99 字节，整帧不到 2.7 万次循环，实测压到 ~0.2ms 级。
   语义与原实现逐位等价（离线比对 dx∈[-16,16] × 随机行 0 差异）：out(x) = in(x - dx)，
   越界位为白（0xFF，本屏 bit=1 为白）。本屏 792 位正好 99 整字节，不涉及行尾残位。
   位序口径：fb 是 MSB-first（0x80 = 该字节最左像素），所以"内容右移 dx"在整数上是右移，
   跨字节的进位取自前一字节低位。 */
void render_shift_x(uint8_t *fb, int dx)
{
    if (!fb || dx == 0) return;
    const int rb = (SCR_W + 7) / 8;
    if (rb > 128) return;                       /* 本屏 792 宽 = 99 字节/行 */
    int k  = dx / 8;                            /* 整字节偏移（floor） */
    int sh = dx % 8;                            /* 位内偏移 0..7 */
    if (sh < 0) { sh += 8; k -= 1; }
    uint8_t tmp[128];
    for (int y = 0; y < SCR_H; y++) {
        uint8_t *row = fb + (size_t)y * rb;
        for (int i = 0; i < rb; i++) {
            const int a = i - k;                /* 源字节 */
            const int b = a - 1;                /* 低位方向的前一字节（补进位） */
            /* [D455] 越界补白必须补"白"= 0xFF：本屏 fb 是 bit=1 白（display_fb_clear(true) 走 memset 0xFF）。
               这里原先是 0u，等于给移出来的列画黑边——#416 起就埋着，只因两台机 xshift 一直是 0 没显形；
               1 号机 -3px 后右边缘多出一条 3px 黑边就是它。 */
            const unsigned cur  = (a >= 0 && a < rb) ? row[a] : 0xFFu;
            const unsigned prev = (b >= 0 && b < rb) ? row[b] : 0xFFu;
            tmp[i] = (uint8_t)(((cur >> sh) | (sh ? (prev << (8 - sh)) : 0u)) & 0xFFu);
        }
        memcpy(row, tmp, (size_t)rb);
    }
}

/* ── 语音凭证接入提示页：热点名 / 填写地址 / 操作提示，仿 WiFi 导出页。 */
void render_voice_ap(uint8_t *fb, const ui_t *ui)
{
    (void)ui;
    display_fb_clear(fb, true);
    draw_text(fb, MW, MH, i18n_str(I18N_VOICE_API), false);

    char line[64];
    int y = MH + PY;

    snprintf(line, sizeof(line), "SSID: %s", wifi_ap_ssid());
    draw_text(fb, MW, y, line, false);
    y += PY;

    snprintf(line, sizeof(line), "http://%s/setup", wifi_ap_ip());
    draw_text(fb, MW, y, line, false);
    y += PY;

    draw_text(fb, MW, y,
              wifi_ap_ready() ? "Ready" : "Starting...", false);
    y += PY;

    draw_text(fb, MW, y, i18n_str(I18N_VOICE_AP_HINT), false);

    draw_text(fb, MW, SCR_H - PY, "Esc: back", false);

    /* 右侧双码：左"连热点"直接连上本机热点，右"打开"进 /setup 设置页。 */
    draw_qr_pair(fb, "连热点", "设置页");
}

/* 退出保存后的底部居中提示条（白底遮罩 + 黑色外框 + 黑字）；只渲染一次，由调用方清标志。 */
void render_saved_hint(uint8_t *fb, bool show)
{
    if (!show) return;   /* 提示条隐藏：不叠加浮层；页面渲染开头已整屏清白底，旧黑块由页面 clear 与脏行推帧清除。 */
    const char *s = i18n_str(I18N_SAVED_HINT);
    int w  = mixed_width(s);
    int pw = w + 24;
    int ph = FONT14X24_H + 12;
    int px = (SCR_W - pw) / 2;
    int py = SCR_H - ph - MH;
    fill_rect(fb, px, py, px + pw - 1, py + ph - 1, false);
    draw_frame(fb, px, py, px + pw - 1, py + ph - 1);
    draw_mixed(fb, px + 12, py + 6, s, false, false);
}

/* ── 关于页：版本号 + 固件信息 ─────────────────────────────────────── */

static const char *chip_model_name(esp_chip_model_t m)
{
    switch (m) {
    case CHIP_ESP32:    return "ESP32";
    case CHIP_ESP32S2:  return "ESP32-S2";
    case CHIP_ESP32S3:  return "ESP32-S3";
    case CHIP_ESP32C3:  return "ESP32-C3";
    case CHIP_ESP32C2:  return "ESP32-C2";
    case CHIP_ESP32C6:  return "ESP32-C6";
    default:            return "ESP32-?";
    }
}

static void fmt_size(uint32_t bytes, char *out, size_t n)
{
    uint32_t mb = bytes / (1024u * 1024u);
    if (mb > 0) snprintf(out, n, "%lu MB", (unsigned long)mb);
    else        snprintf(out, n, "%lu KB", (unsigned long)(bytes / 1024u));
}

/* ── 系统信息：固件版本/构建时间/芯片/Flash/PSRAM/MAC/IDF 只读展示。 ── */

void render_sysinfo(uint8_t *fb, const ui_t *ui)
{
    (void)ui;
    display_fb_clear(fb, true);

    esp_chip_info_t chip;
    esp_chip_info(&chip);

    uint32_t psram_bytes = (uint32_t)heap_caps_get_total_size(MALLOC_CAP_SPIRAM);

    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_STA);

    char chip_txt[24], psram_txt[16], mac_txt[20], idf_txt[20];
    snprintf(chip_txt, sizeof(chip_txt), "%s rev%d",
             chip_model_name(chip.model), chip.revision);
    if (psram_bytes > 0) fmt_size(psram_bytes, psram_txt, sizeof(psram_txt));
    else                 snprintf(psram_txt, sizeof(psram_txt), "-");
    snprintf(mac_txt, sizeof(mac_txt), "%02X:%02X:%02X:%02X:%02X:%02X",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    snprintf(idf_txt, sizeof(idf_txt), "%s", esp_get_idf_version());

    const i18n_key_t keys[8] = {
        I18N_ABOUT_VER, I18N_ABOUT_BUILD, I18N_ABOUT_CHIP,
        I18N_ABOUT_FLASH, I18N_ABOUT_PSRAM, I18N_ABOUT_MAC, I18N_ABOUT_IDF,
        I18N_ABOUT_REPO,
    };
    const char *vals[8] = {
        FW_VERSION_STR,
        __DATE__ " " __TIME__,
        chip_txt, CONFIG_ESPTOOLPY_FLASHSIZE, psram_txt, mac_txt, idf_txt,
        "github.com/retrofolio/retrofolio",
    };

    const int info_h = SCR_H - 2 * MH;
    const int acell = info_h / 8;
    for (int i = 0; i < 8; i++) {
        int y = MH + i * acell + (acell - FONT14X24_H) / 2;
        draw_text(fb, MW, y, i18n_str(keys[i]), false);
        int vw = mixed_width(vals[i]);
        draw_text(fb, SCR_W - MW - vw, y, vals[i], false);
    }
}

/* ── 诊断页：重启记录（最新 1 条上屏，完整记录走网页导出）+ 运行日志滚动。 ── */

#define DIAG_LOG_VISIBLE 5

void render_diag(uint8_t *fb, const ui_t *ui)
{
    display_fb_clear(fb, true);

    diag_boot_rec_t recs[DIAG_BOOT_MAX];
    int n = diag_boot_history(recs, DIAG_BOOT_MAX);

    const int cell = (SCR_H - 2 * MH) / SET_PAGE_SIZE;
    int y = MH + (cell - FONT14X24_H) / 2;
    draw_text(fb, MW, y, i18n_str(I18N_DIAG_HISTORY), false);
    y += PY;

    if (n == 0) {
        draw_text(fb, LIST_TEXT_X, y, i18n_str(I18N_DIAG_NONE), false);
    } else {
        char line[128];
        snprintf(line, sizeof(line), "%s  b%u  uptime %lus  free %uKB",
                 diag_reset_name(recs[0].reset_reason),
                 recs[0].fw_build,
                 recs[0].uptime_ms / 1000u,
                 (unsigned)(recs[0].heap_free / 1024u));
        truncate_to_width(line, SCR_W - 2 * MW, line, sizeof(line));
        draw_text(fb, LIST_TEXT_X, y, line, false);
    }
    y += PY;

    draw_text(fb, MW, y, i18n_str(I18N_DIAG_LOGS), false);
    y += PY;

    int total = diag_log_count();
    int maxoff = total > DIAG_LOG_VISIBLE ? total - DIAG_LOG_VISIBLE : 0;
    int off = ui->diag_offset;
    if (off < 0) off = 0;
    if (off > maxoff) off = maxoff;

    if (total == 0) {
        draw_text(fb, LIST_TEXT_X, y, i18n_str(I18N_DIAG_NONE), false);
    } else {
        for (int r = 0; r < DIAG_LOG_VISIBLE; r++) {
            int idx = off + r;
            if (idx >= total) break;
            const char *m = diag_log_at(idx);
            if (!m) continue;
            char shown[DIAG_LOG_MSG_LEN + 1];
            truncate_to_width(m, SCR_W - 2 * MW, shown, sizeof(shown));
            draw_text(fb, LIST_TEXT_X, y, shown, false);
            y += PY;
        }
    }
}

/* ── 在线升级二级页：当前/最新版本 + 检查更新结果提示。 ── */

void render_ota(uint8_t *fb, const ui_t *ui)
{
    display_fb_clear(fb, true);

    const char *latest = (ui->ota_latest[0] != '\0') ? ui->ota_latest : "—";

    /* 行距与一级设置页 / 字体页同一 cell 分格口径，栏目从首行起排，进出不跳动。 */
    const int top = MH, bottom = SCR_H - MH;
    const int cell = (bottom - top) / SET_PAGE_SIZE;
    int row = 0;
    int ry = top + row * cell + (cell - FONT14X24_H) / 2;

    draw_text(fb, LIST_TEXT_X, ry, i18n_str(I18N_OTA_CURRENT), false);
    int cw = mixed_width(FW_VERSION_STR);
    draw_text(fb, SCR_W - MW - cw, ry, FW_VERSION_STR, false);
    row++;
    ry = top + row * cell + (cell - FONT14X24_H) / 2;

    draw_text(fb, LIST_TEXT_X, ry, i18n_str(I18N_OTA_LATEST), false);
    int lw = mixed_width(latest);
    draw_text(fb, SCR_W - MW - lw, ry, latest, false);
    row++;
    ry = top + row * cell + (cell - FONT14X24_H) / 2;

    int n = (ui->ota_state == 2) ? 3 : 2;

    if (ui->ota_focus == 0) draw_arrow_tri(fb, MW, ry, true);
    draw_text(fb, LIST_TEXT_X, ry, i18n_str(I18N_OTA_CHECK), false);
    row++;
    ry = top + row * cell + (cell - FONT14X24_H) / 2;

    if (ui->ota_state == 2) {
        if (ui->ota_focus == 1) draw_arrow_tri(fb, MW, ry, true);
        draw_text(fb, LIST_TEXT_X, ry, i18n_str(I18N_OTA_REBOOT), false);
        row++;
        ry = top + row * cell + (cell - FONT14X24_H) / 2;
    }

    if (ui->ota_focus == n - 1) draw_arrow_tri(fb, MW, ry, true);
    draw_text(fb, LIST_TEXT_X, ry, i18n_str(I18N_OTA_BACK), false);
}

/* #271 待机屏保：白底正中画小写 retrofolio，其余区域全空。 */
void render_splash(uint8_t *fb)
{
    fill_rect(fb, 0, 0, SCR_W - 1, SCR_H - 1, false);   // 清白底
    const char *word = "retrofolio";

    int total = 0;
    for (const char *p = word; *p; p++) {
        int idx = splash_map[(unsigned char)*p];
        if (idx >= 0) total += splash_adv[idx];
    }
    int x = (SCR_W - total) / 2;
    int y = (SCR_H - SPLASH_H) / 2;

    for (const char *p = word; *p; p++) {
        int idx = splash_map[(unsigned char)*p];
        if (idx < 0) continue;
        const uint8_t *g = splash_glyph[idx];
        for (int gy = 0; gy < SPLASH_H; gy++) {
            for (int gx = 0; gx < SPLASH_W_MAX; gx++) {
                uint8_t b = g[gy * SPLASH_ROW_BYTES + gx / 8];
                if (b & (0x80 >> (gx % 8)))
                    set_pixel(fb, x + gx, y + gy, true);
            }
        }
        x += splash_adv[idx];
    }
}

/* ── 对话（D383）：天枢站 ─────────────────────────────────────────────────
   上屏是"信息框"：顶栏（站名 + 呼号 + 故事内时间 + 当前状态）、正文 4 行、
   底部三个回复选项。下屏仪表板在 oled_view.c 的 render_game_dash()。
   正文与选项统一走菜单 24 档字（全角 pitch 28），一行 26 个汉字。 */
#define GAME_X         20
#define GAME_RIGHT     (SCR_W - 20)
#define GAME_TOP_Y     4
#define GAME_MSG_Y     44
#define GAME_MSG_H     28
#define GAME_MSG_LINES 4
#define GAME_OPT_Y     176
#define GAME_OPT_H     32
#define GAME_SEP1_Y    34
#define GAME_SEP2_Y    162

/* 折行绘制：按菜单 pitch 累加，超宽就换行；返回占用行数。 */
static int game_wrap(uint8_t *fb, int x, int y, int max_w, int line_h,
                     int max_lines, const char *s, bool invert)
{
    int i = 0, line = 0, cx = 0;
    uint32_t cp;
    while (s && s[i] && line < max_lines) {
        int ni = utf8_next(s, i, &cp);
        int w = menu_cp_pitch(cp);
        if (cx + w > max_w) {
            line++; cx = 0; y += line_h;
            if (line >= max_lines) break;
        }
        draw_cp(fb, x + cx, y, cp, invert, false);
        cx += w;
        i = ni;
    }
    return line + 1;
}

/* ── D531 游戏封面页 ────────────────────────────────────────────────────
   进了游戏但还没按空格：整屏只画 792x272 封面位图，页面自己的排版一概不画。
   封面是 gzip 压着的 26928 字节，运行期解进 fb（与 EPD_FB_BYTES 同尺寸）。 */
static bool cover_override(uint8_t *fb, const ui_t *ui)
{
    if (ui->cover == COVER_NONE) {
        return false;
    }
    gd_clear(fb);
    if (!game_cover_blit(fb, (int)ui->cover - 1)) {
        gd_text_c(fb, 396, 124, "封面解压失败", true);
    }
    return true;
}

void render_game(uint8_t *fb, const ui_t *ui)
{
    display_fb_clear(fb, true);
    const game_state_t *g = &ui->game;
    const game_node_t *n = game_cur(g);

    /* 顶栏：左「天枢站 · 呼号 · 时间」，右状态 */
    char left[80];
    snprintf(left, sizeof(left), "天枢站 · %s · %s", n->who, n->time);
    draw_mixed(fb, GAME_X, GAME_TOP_Y, left, false, true);

    const char *st = (g->state == 1) ? "等待回应"
                   : (g->state == 2) ? game_ending_title(g->ending)
                   : "选择回复";
    draw_mixed(fb, GAME_RIGHT - mixed_width(st), GAME_TOP_Y, st, false, true);
    fill_rect(fb, GAME_X, GAME_SEP1_Y, GAME_RIGHT - 1, GAME_SEP1_Y, true);

    /* 正文 */
    if (g->state == 1 && g->pick >= 0 && g->pick < g->log_n) {
        char buf[320];
        snprintf(buf, sizeof(buf), "> %s", g->log[g->pick].text);
        int used = game_wrap(fb, GAME_X, GAME_MSG_Y, GAME_RIGHT - GAME_X, GAME_MSG_H,
                             2, buf, false);
        int y = GAME_MSG_Y + used * GAME_MSG_H + 6;
        draw_mixed(fb, GAME_X, y, "对方正在回应……", false, true);
    } else {
        game_wrap(fb, GAME_X, GAME_MSG_Y, GAME_RIGHT - GAME_X, GAME_MSG_H,
                  GAME_MSG_LINES, n->msg, false);
    }

    fill_rect(fb, GAME_X, GAME_SEP2_Y, GAME_RIGHT - 1, GAME_SEP2_Y, true);

    /* 选项 / 结局 */
    if (g->state == 0) {
        for (int i = 0; i < n->nopt; i++) {
            char buf[160];
            snprintf(buf, sizeof(buf), "%d  %s", i + 1, n->opt[i].label);
            const int oy = GAME_OPT_Y + i * GAME_OPT_H;
            const bool sel = (i == g->focus);
            if (sel) fill_rect(fb, GAME_X - 8, oy - 4, GAME_RIGHT + 7, oy + 24, true);
            draw_mixed(fb, GAME_X, oy, buf, sel, false);
        }
    } else if (g->state == 2) {
        char title[64];
        snprintf(title, sizeof(title), "— %s —", game_ending_title(g->ending));
        draw_mixed(fb, (SCR_W - mixed_width(title)) / 2, GAME_OPT_Y, title, false, true);
        const char *hint = "回车 重新开始    退格 返回应用";
        draw_mixed(fb, (SCR_W - mixed_width(hint)) / 2, GAME_OPT_Y + 42, hint, false, true);
    }
}

/* ── 墨铁王朝（Reigns 式卡牌）：上屏卡面 / 死亡页 / 图鉴 ───────────────────
   顶栏「王名 + 幕与年」→ 头像 96×96 → 说话人反色条 → 正文 3 行 → 分隔线 →
   底部左右两个选项（选中整块反色）。下屏四维仪表盘在 oled_view.c。 */
#define INK_PAD        16
#define INK_TOP_Y      2
#define INK_LINE1_Y    32
#define INK_FACE_X     16
#define INK_FACE_Y     36
#define INK_TXT_X      134
#define INK_SPK_Y      36
#define INK_SPK_H      30
#define INK_BODY_Y     74
#define INK_BODY_LH    32
#define INK_BODY_LINES 3
#define INK_LINE2_Y    176
#define INK_OPT_Y      190
#define INK_OPT_H      72
#define INK_RIGHT      (SCR_W - INK_PAD)

static void ink_blit_face(uint8_t *fb, int x, int y, int fi)
{
    if (fi < 0 || fi >= INK_FACE_COUNT) fi = 0;
    const uint8_t *p = ink_faces[fi];
    for (int r = 0; r < INK_FACE_H; r++) {
        const uint8_t *row = p + r * (INK_FACE_W / 8);
        for (int c = 0; c < INK_FACE_W; c++) {
            if (row[c >> 3] & (0x80 >> (c & 7)))
                set_pixel(fb, x + c, y + r, true);
        }
    }
    /* 1px 外框，和卡面留出边界 */
    fill_rect(fb, x - 1, y - 1, x + INK_FACE_W, y - 1, true);
    fill_rect(fb, x - 1, y + INK_FACE_H, x + INK_FACE_W, y + INK_FACE_H, true);
    fill_rect(fb, x - 1, y, x - 1, y + INK_FACE_H - 1, true);
    fill_rect(fb, x + INK_FACE_W, y, x + INK_FACE_W, y + INK_FACE_H - 1, true);
}

static int ink_wrap(uint8_t *fb, int x, int y, int max_w, int line_h, int max_lines,
                    const char *s, bool invert)
{
    int i = 0, line = 0, cx = 0;
    uint32_t cp;
    while (s && s[i] && line < max_lines) {
        int ni = utf8_next(s, i, &cp);
        int w = menu_cp_pitch(cp);
        if (cx + w > max_w) {
            line++; cx = 0; y += line_h;
            if (line >= max_lines) break;
        }
        draw_cp(fb, x + cx, y, cp, invert, false);
        cx += w;
        i = ni;
    }
    return line + 1;
}

static void ink_draw_opt(uint8_t *fb, int x0, int x1, int y, const char *txt, bool sel, bool left)
{
    /* 选中用 3px 实框、未选中 1px 细框：墨水屏上黑块会留残影，框线更安全；
       3px 是为了让左右两栏一眼能分出谁是选中态。 */
    const int th = sel ? 3 : 1;
    for (int t = 0; t < th; t++) {
        fill_rect(fb, x0 + t, y + t, x1 - t, y + t, true);
        fill_rect(fb, x0 + t, y + INK_OPT_H - 1 - t, x1 - t, y + INK_OPT_H - 1 - t, true);
        fill_rect(fb, x0 + t, y + t, x0 + t, y + INK_OPT_H - 1 - t, true);
        fill_rect(fb, x1 - t, y + t, x1 - t, y + INK_OPT_H - 1 - t, true);
    }
    int tw = mixed_width(txt);
    int tx = x0 + (x1 - x0 + 1 - tw) / 2;
    if (tx < x0 + 10) tx = x0 + 10;
    draw_mixed(fb, tx, y + (INK_OPT_H - 26) / 2, txt, false, false);

    /* 箭头：左栏朝左、右栏朝右（尖在内侧，底靠框边） */
    const int ay = y + INK_OPT_H / 2;
    if (left) {
        int ax = x0 + 7;
        for (int i = 0; i < 6; i++) {
            int h = (i + 1) * 2;
            fill_rect(fb, ax + i, ay - h / 2, ax + i, ay - h / 2 + h - 1, true);
        }
    } else {
        int ax = x1 - 12;
        for (int i = 0; i < 6; i++) {
            int h = (6 - i) * 2;
            fill_rect(fb, ax + i, ay - h / 2, ax + i, ay - h / 2 + h - 1, true);
        }
    }
}

/* 预估折行数（不画），用于把「说话人 + 正文」整块垂直居中 */
static int ink_wrap_lines(const char *s, int max_w)
{
    int i = 0, cx = 0, line = 1;
    uint32_t cp;
    while (s && s[i]) {
        int ni = utf8_next(s, i, &cp);
        int w = menu_cp_pitch(cp);
        if (cx + w > max_w) { line++; cx = 0; }
        cx += w;
        i = ni;
    }
    return line;
}


/* 把 24×24 徽章（1=落墨）贴到帧缓冲，供十二王图鉴当作"收藏纹章"用。 */
static void ink_blit_badge(uint8_t *fb, int x, int y, int idx)
{
    if (idx < 0 || idx >= INK_KING_COUNT) return;
    const uint8_t *b = ink_badges[idx];
    for (int r = 0; r < INK_BADGE_H; r++) {
        const uint8_t *row = b + r * INK_BADGE_BPR;
        for (int c = 0; c < INK_BADGE_W; c++) {
            if (row[c >> 3] & (0x80 >> (c & 7)))
                fill_rect(fb, x + c, y + r, x + c, y + r, true);
        }
    }
}


void render_ink(uint8_t *fb, const ui_t *ui)
{
    if (cover_override(fb, ui)) {
        return;
    }
    display_fb_clear(fb, true);
    const ink_state_t *g = &ui->ink;
    const ink_king_t *k = ink_king(g->ki);

    /* ── 死亡页 ── */
    if (g->state == 1) {
        const ink_death_t *d = ink_death(g->death);
        int y = 26;
        int tw = mixed_width(d->title);
        draw_mixed(fb, (SCR_W - tw) / 2, y, d->title, false, true);
        y += 44;

        char sub[96];
        snprintf(sub, sizeof(sub), "%s. %s · %s　在位 %d 年", k->r, k->ep, k->nm, ink_year(g));
        int sw = mixed_width(sub);
        draw_mixed(fb, (SCR_W - sw) / 2, y, sub, false, true);
        y += 46;

        ink_wrap(fb, INK_PAD + 24, y, SCR_W - (INK_PAD + 24) * 2, 30, 2, d->desc, false);
        y += 74;

        char will[160];
        snprintf(will, sizeof(will), "「%s」", k->w);
        ink_wrap(fb, INK_PAD + 60, y, SCR_W - (INK_PAD + 60) * 2, 28, 1, will, false);

        fill_rect(fb, INK_PAD, SCR_H - 40, INK_RIGHT, SCR_H - 40, true);
        char foot[96];
        if (g->ki < INK_KING_COUNT - 1) {
            const ink_king_t *nk = ink_king(g->ki + 1);
            snprintf(foot, sizeof(foot), "回车 传位于 %s. %s　·　G 图鉴", nk->r, nk->ep);
        } else {
            snprintf(foot, sizeof(foot), "回车 重开王朝　·　G 图鉴");
        }
        draw_mixed(fb, INK_PAD, SCR_H - 32, foot, false, true);
        return;
    }

    /* ── 王朝终结页 ── */
    if (g->state == 3) {
        const char *t = ink_finale_title(g->death);
        const char *d = ink_finale_desc(g->death);
        int tw = mixed_width(t);
        draw_mixed(fb, (SCR_W - tw) / 2, 40, t, false, true);
        char sub[96];
        snprintf(sub, sizeof(sub), "%s. %s · %s　在位 %d 年", k->r, k->ep, k->nm, ink_year(g));
        int sw = mixed_width(sub);
        draw_mixed(fb, (SCR_W - sw) / 2, 86, sub, false, true);
        ink_wrap(fb, INK_PAD + 24, 130, SCR_W - (INK_PAD + 24) * 2, 30, 3, d, false);
        fill_rect(fb, INK_PAD, SCR_H - 40, INK_RIGHT, SCR_H - 40, true);
        draw_mixed(fb, INK_PAD, SCR_H - 32, "回车 传位下一位王　·　G 图鉴", false, true);
        return;
    }

    /* ── 图鉴 ── */
    if (g->state == 2) {
        char hdr[64];
        int n = ink_codex_count();
        snprintf(hdr, sizeof(hdr), "十二王图鉴　%d / 12", n);
        draw_mixed(fb, INK_PAD, 4, hdr, false, true);
        draw_mixed(fb, INK_RIGHT - mixed_width("G / Esc 返回"), 4, "G / Esc 返回", false, true);
        fill_rect(fb, INK_PAD, 32, INK_RIGHT, 32, true);

        const int cw = (SCR_W - INK_PAD * 2) / 4;   /* 190 */
        const int ch = 68;
        for (int i = 0; i < INK_KING_COUNT; i++) {
            int col = i % 4, row = i / 4;
            int x0 = INK_PAD + col * cw;
            int y0 = 42 + row * 76;                 /* 42 / 118 / 194，均匀铺满下半屏 */
            int x1 = x0 + cw - 6, y1 = y0 + ch;
            fill_rect(fb, x0, y0, x1, y0, true);
            fill_rect(fb, x0, y1, x1, y1, true);
            fill_rect(fb, x0, y0, x0, y1, true);
            fill_rect(fb, x1, y0, x1, y1, true);

            const ink_king_t *kk = ink_king(i);
            uint8_t yr = ink_codex_yr(i);
            char l2[48];
            /* 24x24 纹章外面套 30x30 的章槽，让它在卡里显得像"藏品"而不是小图标 */
            const int sx0 = x0 + 8, sy0 = y0 + 7, sx1 = sx0 + 29, sy1 = sy0 + 29;
            fill_rect(fb, sx0, sy0, sx1, sy0, true);
            fill_rect(fb, sx0, sy1, sx1, sy1, true);
            fill_rect(fb, sx0, sy0, sx0, sy1, true);
            fill_rect(fb, sx1, sy0, sx1, sy1, true);
            if (yr) {
                ink_blit_badge(fb, sx0 + 3, sy0 + 3, i);
                /* 文字顶 10、字高 24 → 中心 22；章槽 7..36 中心也是 22，纹章与汉字同高中线 */
                draw_mixed(fb, x0 + 44, y0 + 10, kk->nm, false, true);
                if (yr == 255)
                    snprintf(l2, sizeof(l2), "在位中 %d年", ink_year(g));
                else
                    snprintf(l2, sizeof(l2), "%d年 %s", yr, ink_codex_cause(i));
            } else {
                draw_mixed(fb, x0 + 44, y0 + 10, "？？？", false, true);
                snprintf(l2, sizeof(l2), "未登基");
            }
            draw_mixed(fb, x0 + 8, y0 + 38, l2, false, true);
        }
        return;
    }

    /* ── 卡面 ── */
    const ink_view_t *v = ink_view(g);

    /* 顶栏三段：左「王号：王名」· 中「幕名」· 右「第 N 年」 */
    char kl[64];
    snprintf(kl, sizeof(kl), "%s：%s", k->ep, k->nm);
    draw_mixed(fb, INK_PAD, INK_TOP_Y, kl, false, true);

    const char *an = ink_act_name(g->act);
    int aw = mixed_width(an);
    draw_mixed(fb, (SCR_W - aw) / 2, INK_TOP_Y, an, false, true);

    char yr[32];
    snprintf(yr, sizeof(yr), "第%d年", ink_year(g));
    int yrw = mixed_width(yr);
    draw_mixed(fb, INK_RIGHT - yrw, INK_TOP_Y, yr, false, true);

    /* 年份左侧标出图鉴入口：G 开、G/Esc 关 */
    const char *codex_hint = "G 图鉴";
    draw_mixed(fb, INK_RIGHT - yrw - 18 - mixed_width(codex_hint), INK_TOP_Y,
               codex_hint, false, true);

    fill_rect(fb, INK_PAD, INK_LINE1_Y, INK_RIGHT, INK_LINE1_Y, true);

    /* 对话区：头像与「说话人 + 正文」合成一块，在 36..176 内上下居中 */
    const int area_top = INK_FACE_Y;
    const int area_h  = INK_LINE2_Y - area_top;
    const int lh = 32, gap = 8;
    const int bw = INK_RIGHT - INK_TXT_X;
    int nl = ink_wrap_lines(v->text, bw);
    if (nl < 1) nl = 1;
    if (nl > 3) nl = 3;

    int th = INK_SPK_H + gap + nl * lh;
    int bh = (th > INK_FACE_H) ? th : INK_FACE_H;
    int btop = area_top + (area_h - bh) / 2;
    if (btop < area_top) btop = area_top;

    ink_blit_face(fb, INK_FACE_X, btop + (bh - INK_FACE_H) / 2, v->portrait);

    int ty = btop + (bh - th) / 2;
    int sw = mixed_width(v->speaker) + 20;
    if (sw > bw) sw = bw;
    fill_rect(fb, INK_TXT_X, ty, INK_TXT_X + sw, ty + INK_SPK_H - 1, true);
    draw_mixed(fb, INK_TXT_X + 10, ty + 3, v->speaker, true, false);

    ink_wrap(fb, INK_TXT_X, ty + INK_SPK_H + gap, bw, lh, nl, v->text, false);

    fill_rect(fb, INK_PAD, INK_LINE2_Y, INK_RIGHT, INK_LINE2_Y, true);

    /* 选项两栏 */
    int mid = SCR_W / 2;
    ink_draw_opt(fb, INK_PAD, mid - 8, INK_OPT_Y, v->ltext, g->focus == 0, true);
    ink_draw_opt(fb, mid + 8, INK_RIGHT, INK_OPT_Y, v->rtext, g->focus == 1, false);
}


/* ══ D483 游戏二级页：王座 / 巨洞 / 快艇骰子 / 扫雷 ════════════════════════
   与应用页同一套图标口径（44x44 / 6B 每行 / 居中 + 下方两字标签）。
   D519 去掉数织回四格：44*4 + 间距 3*56 = 344，居中后每格两侧留 224。 */
void render_games(uint8_t *fb, const ui_t *ui)
{
    display_fb_clear(fb, true);

    static const i18n_key_t keys[4] = { I18N_GAME_THRONE, I18N_GAME_CAVE,
                                        I18N_GAME_YAHTZEE, I18N_GAME_MINESWEEPER };
    static const uint8_t *const icons[4] = { game_icon_throne, game_icon_cave,
                                             game_icon_dice, game_icon_mine };

    const int gap_h = 56;
    const int gap_v = 10;
    const int total = HOME_ICON_W * 4 + gap_h * 3;
    int x = (SCR_W - total) / 2;
    const int y_icon = (SCR_H - HOME_ICON_H - gap_v - FONT14X24_H) / 2;
    const int y_label = y_icon + HOME_ICON_H + gap_v;

    for (int i = 0; i < 4; i++) {
        draw_icon(fb, x, y_icon, icons[i]);
        const char *label = i18n_str(keys[i]);
        const int lw = mixed_width(label);
        draw_bracketed(fb, x + (HOME_ICON_W - lw) / 2, y_label, label,
                       i == ui->games_focus, false);
        x += HOME_ICON_W + gap_h;
    }
}

/* ══ D490 巨洞冒险（文字冒险）════════════════════════════════════════════
   竖版分工（272 高、四边 12，全部落在 12..259 之间）：
     12..35  顶栏：左 房间名，右 分数/回合/灯油
     41      分隔线
     47..191 正文 5 行（行高 30，Tab 翻页）
     197..220 命令行回显（左侧，> 前缀）；同排右侧是页码
     226     分隔线（把正文/输入 和 底部提示分开）
     232..255 底部操作提示（左 走位/回车，右 快捷/翻页/菜单）
   菜单（Esc）、存档位页、帮助页都画在这块屏上，覆盖正文。 */
#define ADV_PAGE_LINES 5
#define ADV_LINE_H     30
#define ADV_Y_HEAD     MH                       /* 12 */
#define ADV_Y_RULE1    (MH + FONT14X24_H + 6)   /* 41 */
#define ADV_Y_BODY     (ADV_Y_RULE1 + 6)        /* 47 */
#define ADV_Y_CMD      (ADV_Y_BODY + ADV_PAGE_LINES * ADV_LINE_H + 6)   /* 203 */
#define ADV_Y_RULE2    (ADV_Y_CMD + FONT14X24_H + 6)                     /* 233 */
#define ADV_Y_HINT     (ADV_Y_RULE2 + 6)                                 /* 239 */

static const char *const k_adv_menu_items[6] = {
    "继续游戏", "帮助与得分", "存档", "读取存档", "重新开始", "退出游戏",
};

/* 菜单浮层：白底黑框，选中项加方括号（与应用页/游戏页同一套选中语言）。
   D490：去掉标题行、行距 34 拉匀，框上下各留 14 正好压住命令行与提示行，
   在 272 里是竖直居中的，不再"躲着"下边那排。 */
static void adv_draw_menu(uint8_t *fb, const ui_t *ui)
{
    const int bw = 420;
    const int x0 = (SCR_W - bw) / 2, x1 = x0 + bw - 1;
    const int y0 = 14, y1 = 258;
    fill_rect(fb, x0, y0, x1, y1, false);
    fill_rect(fb, x0, y0, x1, y0, true);
    fill_rect(fb, x0, y1, x1, y1, true);
    fill_rect(fb, x0, y0, x0, y1, true);
    fill_rect(fb, x1, y0, x1, y1, true);

    for (int i = 0; i < 6; i++) {
        const char *s = k_adv_menu_items[i];
        const int lw = mixed_width(s);
        draw_bracketed(fb, x0 + (bw - lw) / 2, y0 + 25 + i * 34, s,
                       i == ui->adv_menu_focus, false);
    }
}

/* 帮助页：计分规则 + 当前进度 + 称号。6 行、行距 34 拉开，
   机关名折成缩进续行（不再居中错位），"Esc 返回菜单"交给下屏。 */
#define ADV_HY0   58
#define ADV_HSTEP 34
static void adv_draw_help(uint8_t *fb, const adv_state_t *g)
{
    const char *ttl = "帮助 · 得分规则";
    draw_mixed(fb, (SCR_W - mixed_width(ttl)) / 2, 10, ttl, false, true);
    fill_rect(fb, MW, 44, SCR_W - MW - 1, 44, true);

    char cur[80], rank[48];
    snprintf(cur, sizeof(cur), "当前 %u 分 · 宝藏 %d/12 · 回合 %u",
             (unsigned)g->score, adv_treasure_stored(g), (unsigned)g->turns);
    snprintf(rank, sizeof(rank), "称号：%s", adv_rank_name((int)g->score));

    static const char *const rows[4] = {
        "满分 350：宝藏 12 件各 20（共 240）",
        "七处机关各 10（共 70）：开门 架桥",
        "　　驱蛇 杀矮人 付巨魔 屠龙 解链",
        "仓库爆破通关 +40；死亡一次 -10",
    };
    for (int i = 0; i < 4; i++)
        draw_mixed(fb, MW, ADV_HY0 + i * ADV_HSTEP, rows[i], false, true);
    draw_mixed(fb, MW, ADV_HY0 + 4 * ADV_HSTEP, cur, false, true);
    draw_mixed(fb, MW, ADV_HY0 + 5 * ADV_HSTEP, rank, false, true);
}

/* 存档位页：横排 5 个卡位——最左「自动」，一条竖线，右边 1..4。
   存档模式自动位只读（显示"只读"），光标只在 1..4 里走；读取模式光标含自动位。
   选中卡位用方框圈出。 */
static void adv_draw_slots(uint8_t *fb, const ui_t *ui)
{
    const bool load = (ui->adv_slot == 2);
    const char *ttl = load ? "读取存档" : "存档";
    draw_mixed(fb, (SCR_W - mixed_width(ttl)) / 2, 10, ttl, false, true);
    fill_rect(fb, MW, 44, SCR_W - MW - 1, 44, true);

    const int y0 = 84, y1 = 188;   /* 卡位条整体上移，落在屏幕竖直正中 */
    const int ax0 = MW, ax1 = MW + 112;         /* 自动存档卡位 */
    const int div = ax1 + 8;                    /* 竖线 */
    const int mx0 = div + 8, mx1 = SCR_W - MW - 1;
    const int cw = (mx1 - mx0 + 1) / 4;

    fill_rect(fb, div, y0 - 8, div, y1 + 8, true);   /* 自动位与手动位之间的竖线 */

    const int focus_cell = load ? ui->adv_slot_focus : ui->adv_slot_focus + 1;
    for (int i = 0; i < 5; i++) {
        int cx0, cx1;
        char label[8], stat[12];
        if (i == 0) {
            cx0 = ax0; cx1 = ax1;
            snprintf(label, sizeof(label), "自动");
            if (load) snprintf(stat, sizeof(stat), (ui->adv_slot_has & 1u) ? "有档" : "空位");
            else      snprintf(stat, sizeof(stat), "只读");
        } else {
            cx0 = mx0 + (i - 1) * cw;
            cx1 = (i == 4) ? mx1 : cx0 + cw - 1;
            snprintf(label, sizeof(label), "%d", i);
            const bool has = (ui->adv_slot_has >> i) & 1u;
            if (load) snprintf(stat, sizeof(stat), has ? "有档" : "空位");
            else      snprintf(stat, sizeof(stat), has ? "覆盖" : "存入");
        }
        draw_mixed(fb, cx0 + (cx1 - cx0 + 1 - mixed_width(label)) / 2, y0 + 16,
                   label, false, true);
        draw_mixed(fb, cx0 + (cx1 - cx0 + 1 - mixed_width(stat)) / 2, y0 + 60,
                   stat, false, true);
        if (i == focus_cell) {                  /* 选中卡位：细框圈出 */
            const int bx0 = cx0 + 4, bx1 = cx1 - 4;
            const int by0 = y0 + 2, by1 = y1 - 2;
            fill_rect(fb, bx0, by0, bx1, by0, true);
            fill_rect(fb, bx0, by1, bx1, by1, true);
            fill_rect(fb, bx0, by0, bx0, by1, true);
            fill_rect(fb, bx1, by0, bx1, by1, true);
        }
    }
}

void render_adv(uint8_t *fb, const ui_t *ui)
{
    if (cover_override(fb, ui)) {
        return;
    }
    display_fb_clear(fb, true);
    const adv_state_t *g = ui->adv;
    if (!g) return;

    if (ui->adv_slot) { adv_draw_slots(fb, ui); return; }
    if (ui->adv_menu == 2) { adv_draw_help(fb, g); return; }

    /* 顶栏：左房间名，右 分数 / 回合 / 灯油。开场说明页简化。 */
    char left[64], right[64];
    if (ui->adv_intro) {
        snprintf(left, sizeof(left), "巨洞冒险");
        snprintf(right, sizeof(right), "满分 350");
    } else {
        snprintf(left, sizeof(left), "巨洞冒险 · %s", adv_room_name(g));
        snprintf(right, sizeof(right), "%u/350  #%u  灯%u",
                 (unsigned)g->score, (unsigned)g->turns, (unsigned)g->lamp_oil);
    }
    draw_mixed(fb, MW, ADV_Y_HEAD, left, false, true);
    draw_mixed(fb, SCR_W - MW - mixed_width(right), ADV_Y_HEAD, right, false, true);
    fill_rect(fb, MW, ADV_Y_RULE1, SCR_W - MW - 1, ADV_Y_RULE1, true);

    /* 正文：折行后每屏 5 行。 */
    static const char *starts[TAROT_AI_MAX_LINES];
    static int lens[TAROT_AI_MAX_LINES];
    static char line[TAROT_AI_LINE_BUF];
    const int n = tarot_ai_wrap(g->out, starts, lens);
    int pages = (n + ADV_PAGE_LINES - 1) / ADV_PAGE_LINES;
    if (pages < 1) pages = 1;
    int pg = g->page;
    if (pg >= pages) pg = pages - 1;
    if (pg < 0) pg = 0;
    for (int k = 0; k < ADV_PAGE_LINES; k++) {
        const int i = pg * ADV_PAGE_LINES + k;
        if (i >= n) break;
        int l = lens[i] < TAROT_AI_LINE_BUF - 1 ? lens[i] : TAROT_AI_LINE_BUF - 1;
        memcpy(line, starts[i], (size_t)l);
        line[l] = '\0';
        draw_mixed(fb, MW, ADV_Y_BODY + k * ADV_LINE_H, line, false, true);
    }

    /* 命令行回显：正文与提示线之间那排的左下角（> 是提示符，不是方向箭头）；
       开场说明页这里改印"回车开始"。 */
    char cl[ADV_CMD_CAP + 10];
    if (g->cmd[0])          snprintf(cl, sizeof(cl), "> %s", g->cmd);
    else                    snprintf(cl, sizeof(cl), ">_");
    if (!ui->adv_intro)     /* 开场页不画命令行，"回车开始"留到下面提示行，避免重复 */
        draw_mixed(fb, MW, ADV_Y_CMD, cl, false, true);
    if (pages > 1) {
        char pbuf[32];
        snprintf(pbuf, sizeof(pbuf), "Tab %d/%d", pg + 1, pages);
        draw_mixed(fb, SCR_W - MW - mixed_width(pbuf), ADV_Y_CMD, pbuf, false, true);
    }

    /* 底部操作提示（左右两组，四类键位都排得下）。两条横线最后画：
       汉字字模会把格内空白反写成白，先画线会被压出一个缺口。 */
    const char *hl = ui->adv_intro ? "回车 开始冒险" : "方向键走位 回车执行";
    const char *hr = ui->adv_intro ? "字母打英文指令" : "1-4 快捷 Tab 翻页 Esc 菜单";
    if (mixed_width(hl) + mixed_width(hr) + 24 > SCR_W - 2 * MW) {
        hl = "方向键走位";
        hr = "1-4 Tab Esc 菜单";
    }
    draw_mixed(fb, MW, ADV_Y_HINT, hl, false, false);
    draw_mixed(fb, SCR_W - MW - mixed_width(hr), ADV_Y_HINT, hr, false, false);
    fill_rect(fb, MW, ADV_Y_RULE2, SCR_W - MW - 1, ADV_Y_RULE2, true);

    if (ui->adv_menu == 1) adv_draw_menu(fb, ui);
}

/* ── D505 游戏模块共用绘图原语（game_draw.h 的实现）──────────────────────
   放在 render.c 是为了复用这里的 set_pixel / fill_rect / draw_cp / 字距表，
   不另起一套位运算；游戏模块只看到语义化接口，不碰 1bpp 位偏移。 */
void gd_clear(uint8_t *fb)
{
    memset(fb, 0xFF, (size_t)(SCR_W / 8) * SCR_H);   /* 1=白，按动态屏宽算字节数 */
}

void gd_rect(uint8_t *fb, int x0, int y0, int x1, int y1, bool ink)
{
    fill_rect(fb, x0, y0, x1, y1, ink);
}

void gd_frame(uint8_t *fb, int x0, int y0, int x1, int y1, bool ink)
{
    gd_line_h(fb, x0, x1, y0, ink);
    gd_line_h(fb, x0, x1, y1, ink);
    gd_line_v(fb, x0, y0, y1, ink);
    gd_line_v(fb, x1, y0, y1, ink);
}

void gd_line_h(uint8_t *fb, int x0, int x1, int y, bool ink)
{
    if (x0 > x1) { int t = x0; x0 = x1; x1 = t; }
    fill_rect(fb, x0, y, x1, y, ink);
}

void gd_line_v(uint8_t *fb, int x, int y0, int y1, bool ink)
{
    if (y0 > y1) { int t = y0; y0 = y1; y1 = t; }
    fill_rect(fb, x, y0, x, y1, ink);
}

void gd_text(uint8_t *fb, int x, int y, const char *utf8, bool ink)
{
    if (!utf8) return;
    int i = 0;
    uint32_t cp;
    while (utf8[i]) {
        i = utf8_next(utf8, i, &cp);
        draw_cp(fb, x, y, cp, !ink, false);
        x += menu_cp_pitch(cp);
    }
}

int gd_text_w(const char *utf8)
{
    return utf8 ? mixed_width(utf8) : 0;
}

void gd_text_r(uint8_t *fb, int x_right, int y, const char *utf8, bool ink)
{
    const int w = gd_text_w(utf8);
    gd_text(fb, x_right - w + 1, y, utf8, ink);
}

void gd_text_c(uint8_t *fb, int cx, int y, const char *utf8, bool ink)
{
    const int w = gd_text_w(utf8);
    gd_text(fb, cx - w / 2, y, utf8, ink);
}


/* ── D506 快艇骰子页：上屏整体交给模块自绘 ────────────────────────────────
   模块的 render 不假设底色，所以这里先整屏擦白再让它画。 */
void render_yz(uint8_t *fb, const ui_t *ui)
{
    if (cover_override(fb, ui)) {
        return;
    }
    gd_clear(fb);
    yz_render_epd(fb);
}

/* ── D508 扫雷页：同上，模块自绘整屏 ───────────────────────────────────── */
void render_ms(uint8_t *fb, const ui_t *ui)
{
    if (cover_override(fb, ui)) {
        return;
    }
    gd_clear(fb);
    ms_render_epd(fb);
}
