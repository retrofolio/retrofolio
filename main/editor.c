#include "editor.h"
#include "display.h"
#include <string.h>
#include "esp_log.h"
#include "esp_heap_caps.h"
/* [D479] 排版循环外提字间距用（与 editor.h 里 editor_cp_pitch 引的是同一对函数）。 */
extern int font_provider_pitch_ascii(void);
extern int font_provider_pitch_cjk(void);

#define M g_display.m

/* ── 内部扁平串操作 ─────────────────────────────────────────────────────── */

/* 在 pos 处插入一个码位，其后码位后移；串满则忽略。 */
static void insert_at(editor_t *ed, int pos, uint32_t cp)
{
    if (pos < 0 || pos > ed->len) return;
    if (ed->len >= ED_BUF_CP) return;
    /* [D543] 逐元素循环改 memmove：整块搬移由 libc 做，长文中间插入不再逐字拖。 */
    if (pos < ed->len) {
        memmove(ed->buf + pos + 1, ed->buf + pos,
                (size_t)(ed->len - pos) * sizeof(uint32_t));
    }
    ed->buf[pos] = cp;
    ed->len++;
}

/* 删除 pos 处码位，其后码位前移压缩；pos 须在 [0,len)。 */
static void remove_at(editor_t *ed, int pos)
{
    if (pos < 0 || pos >= ed->len) return;
    /* [D543] 同上，整块前移。 */
    if (pos + 1 < ed->len) {
        memmove(ed->buf + pos, ed->buf + pos + 1,
                (size_t)(ed->len - pos - 1) * sizeof(uint32_t));
    }
    ed->len--;
    ed->buf[ed->len] = 0;
}

/* 选区归一化下标区间 [lo, hi)；无选区返回 false。 */
static bool sel_range(const editor_t *ed, int *lo, int *hi)

{
    if (!ed->sel_active) return false;
    *lo = ed->anchor < ed->caret ? ed->anchor : ed->caret;
    *hi = ed->anchor < ed->caret ? ed->caret  : ed->anchor;
    return true;
}

/* 保证光标所在显示行落在可视窗口内。
   D529：浏览态（view_free，PgUp/PgDn 拖动视口回看）下不抢视口；一旦光标位置变了
   （打字 / 方向键 / 撤销 …）就自动退出浏览态、恢复正常跟随——不必在每个编辑函数里
   各写一遍清除，避免漏改。 */
static void clamp_view(editor_t *ed)
{
    if (ed->view_free) {
        if (ed->caret == ed->view_free_caret) return;
        ed->view_free = false;
    }
    int cl = editor_caret_line(ed);
    if (cl - ed->view_top >= M.visible_lines)
        ed->view_top = cl - (M.visible_lines - 1);
    if (cl < ed->view_top)
        ed->view_top = cl;
    if (ed->view_top < 0)
        ed->view_top = 0;
}

/* D529：整页滚动视口回看（不动光标，不进撤销栈）。
   步长留一行重叠（visible_lines - 1），翻页后与原画面衔接得上。
   到顶/到底钳位；真滚动了才返回 true。 */
bool editor_view_page(editor_t *ed, int dir)
{
    const int vl = M.visible_lines;
    if (vl <= 1 || dir == 0) return false;

    int total = editor_line_count(ed);
    int max_top = total - vl;
    if (max_top < 0) max_top = 0;

    int top = ed->view_top + dir * (vl - 1);
    if (top < 0) top = 0;
    if (top > max_top) top = max_top;
    if (top == ed->view_top) return false;

    if (!ed->view_free) ed->view_free_caret = ed->caret;
    ed->view_top = top;
    ed->view_free = true;
    return true;
}

void editor_view_follow(editor_t *ed)
{
    ed->view_free = false;
    clamp_view(ed);
}

/* ── 生命周期 ──────────────────────────────────────────────────────────── */

void editor_init(editor_t *ed)
{
    /* 正文扁平串 PSRAM 懒分配：扩容不占内部 RAM；init 会被打开/清空多次调用，仅首次分配。 */
    if (!ed->buf) {
        ed->buf = (uint32_t *)heap_caps_malloc(
            ED_BUF_CP * sizeof(uint32_t), MALLOC_CAP_SPIRAM);
        if (ed->buf) ESP_LOGI("editor", "text buffer %d cp @ PSRAM", ED_BUF_CP);
        else         ESP_LOGE("editor", "text buffer PSRAM alloc failed");
    }
    if (!ed->clip) {
        ed->clip = (uint32_t *)heap_caps_malloc(
            CLIP_CP * sizeof(uint32_t), MALLOC_CAP_SPIRAM);
        if (ed->clip) ESP_LOGI("editor", "clip buffer %d cp @ PSRAM", CLIP_CP);
        else         ESP_LOGE("editor", "clip buffer PSRAM alloc failed");
    }
    if (!ed->undo) {
        ed->undo = (undo_snap_t *)heap_caps_malloc(
            UNDO_DEPTH * sizeof(undo_snap_t), MALLOC_CAP_SPIRAM);
        if (ed->undo) ESP_LOGI("editor", "undo stack %d x %d B @ PSRAM",
                               UNDO_DEPTH, (int)sizeof(undo_snap_t));
        else         ESP_LOGE("editor", "undo stack PSRAM alloc failed");
    }

    if (ed->buf) memset(ed->buf, 0, ED_BUF_CP * sizeof(uint32_t));
    ed->len = 0;
    ed->caret = 0;
    ed->sel_active = false;
    ed->anchor = 0;
    ed->view_top = 0;
    ed->view_free = false;
    ed->view_free_caret = 0;

    ed->clip_len = 0;
    if (ed->clip) memset(ed->clip, 0, CLIP_CP * sizeof(uint32_t));
    ed->undo_n = 0;
    ed->undo_w = 0;
}

int editor_title_end(const editor_t *ed)
{
    for (int i = 0; i < ed->len; i++)
        if (ed->buf[i] == CP_NL) return i;
    return ed->len;
}

void editor_ensure_visible(editor_t *ed)
{
    clamp_view(ed);
}

void editor_clear(editor_t *ed)
{
    /* D450：原来直接复用 editor_init()，顺手把剪贴板和撤销栈一起清了——
       结果新建一篇稿后 Ctrl+V 粘不出刚才复制的内容。这里只复位正文/视口/撤销，
       剪贴板（clip / clip_len）跨文档保留；缓冲区仍是 init 时懒分配，不重复申请。 */
    if (ed->buf) memset(ed->buf, 0, ED_BUF_CP * sizeof(uint32_t));
    ed->len = 0;
    ed->caret = 0;
    ed->sel_active = false;
    ed->anchor = 0;
    ed->view_top = 0;
    ed->view_free = false;
    ed->view_free_caret = 0;
    ed->undo_n = 0;
    ed->undo_w = 0;
}

bool editor_is_full(const editor_t *ed)
{
    return ed->len >= ED_BUF_CP;
}

void editor_sync_used(editor_t *ed)
{
    (void)ed;   /* 扁平串无“占用行”概念；保留接口供旧调用方编译。 */
}

/* ── 排版（显示层折行，只读存储） ───────────────────────────────────────── */

int editor_line_count(const editor_t *ed)
{
    if (ed->len == 0) return 1;
    int lines = 1;
    int x = 0;
    /* [D479] 字间距在循环外取一次：editor_cp_pitch 内部是两个跨编译单元的函数调用，
       长文（几千字）每次按键要跑几千次，实测是编辑态按键延迟的固定开销。 */
    const int pa = font_provider_pitch_ascii();
    const int pc = font_provider_pitch_cjk();
    for (int i = 0; i < ed->len; i++) {
        uint32_t cp = ed->buf[i];
        if (cp == CP_NL) { lines++; x = 0; continue; }
        int p = (cp < 0x80) ? pa : pc;
        if (x + p > M.line_w && x > 0) { lines++; x = p; }
        else                            { x += p; }
    }
    return lines;
}

int editor_caret_line(const editor_t *ed)
{
    if (ed->len == 0 || ed->caret == 0) return 0;
    int line = 0, x = 0;
    const int pa = font_provider_pitch_ascii();
    const int pc = font_provider_pitch_cjk();
    for (int i = 0; i < ed->caret; i++) {
        uint32_t cp = ed->buf[i];
        if (cp == CP_NL) { line++; x = 0; continue; }
        int p = (cp < 0x80) ? pa : pc;
        if (x + p > M.line_w && x > 0) { line++; x = p; }
        else                            { x += p; }
    }
    return line;
}

void editor_line_bounds(const editor_t *ed, int line, int *start, int *end)
{
    int n = ed->len;
    if (n == 0) { *start = 0; *end = 0; return; }

    int cur = 0, s = 0, x = 0;
    int i = 0;
    const int pa = font_provider_pitch_ascii();
    const int pc = font_provider_pitch_cjk();
    while (i < n) {
        uint32_t cp = ed->buf[i];
        if (cp == CP_NL) {
            if (cur == line) { *start = s; *end = i; return; }
            cur++; s = i + 1; x = 0; i++; continue;
        }
        int p = (cp < 0x80) ? pa : pc;
        if (x + p > M.line_w && x > 0) {
            /* 当前字归下一行，上一行在 i 处结束。 */
            if (cur == line) { *start = s; *end = i; return; }
            cur++; s = i; x = p; i++;
        } else {
            x += p; i++;
        }
    }
    /* 末行 / 越界兜底：回到末行边界。 */
    *start = s; *end = n;
}

/* ── 基本编辑 ──────────────────────────────────────────────────────────── */

/* 成对标点：左符号 → 右符号；0 表示不是左符号（不参与成对）。
   全角引号分左右（“” ‘’ 「」 『』 《》 【】），ASCII 的 " 与 ' 同一码位前后通用。 */
static uint32_t pair_close_of(uint32_t cp)
{
    switch (cp) {
    case 0x201C: return 0x201D;   /* “ ” */
    case 0x2018: return 0x2019;   /* ‘ ’ */
    case 0x300C: return 0x300D;   /* 「 」 */
    case 0x300E: return 0x300F;   /* 『 』 */
    case 0x300A: return 0x300B;   /* 《 》 */
    case 0x3010: return 0x3011;   /* 【 】 */
    case 0xFF08: return 0xFF09;   /* （ ） */
    case '(':    return ')';
    case '[':    return ']';
    case '{':    return '}';
    case '"':    return '"';
    case '\'':   return '\'';
    default:     return 0;
    }
}

/* 右符号表：用于「已有自动补出的右符号时，再按同一个右符号只跳过不重复插入」。 */
static bool is_close_symbol(uint32_t cp)
{
    switch (cp) {
    case 0x201D: case 0x2019: case 0x300D: case 0x300F:
    case 0x300B: case 0x3011: case 0xFF09:
    case ')': case ']': case '}': case '"': case '\'':
        return true;
    default:
        return false;
    }
}

void editor_type_cp(editor_t *ed, uint32_t cp)
{
    /* ① 跳过重复右符号：光标右边已经是这一对的右符号（自动补出来的），又按了
       引号/右括号（`(a|)` 里按 `)`、空对里按 `”`），只把光标推过去，不插第二个。 */
    if (!ed->sel_active && ed->caret > 0 && ed->caret < ed->len) {
        uint32_t next = ed->buf[ed->caret];
        uint32_t prev = ed->buf[ed->caret - 1];
        uint32_t want = pair_close_of(cp);
        bool hit = (next == cp) || (want && next == want);
        if (hit && (pair_close_of(prev) == next || is_close_symbol(cp) || (want && next == want))) {
            ed->caret++;
            clamp_view(ed);
            return;
        }
    }

    /* ② 有选区且打的是左符号：包住选区内容，不再额外补右符号，光标落到右符号后。 */
    int lo = 0, hi = 0;
    bool has_sel = sel_range(ed, &lo, &hi);
    uint32_t rc = pair_close_of(cp);
    if (has_sel && rc && ed->len + 2 <= ED_BUF_CP) {
        insert_at(ed, hi, rc);
        insert_at(ed, lo, cp);
        ed->caret = hi + 2;
        ed->sel_active = false;
        clamp_view(ed);
        return;
    }

    if (has_sel) editor_delete_selection(ed);
    if (editor_is_full(ed)) { clamp_view(ed); return; }

    /* ③ 左符号：成对插入，光标停在中间。 */
    if (rc && ed->len + 2 <= ED_BUF_CP) {
        insert_at(ed, ed->caret, cp);
        insert_at(ed, ed->caret + 1, rc);
        ed->caret++;              /* 停在左符号与右符号之间 */
        clamp_view(ed);
        return;
    }

    insert_at(ed, ed->caret, cp);
    ed->caret++;
    clamp_view(ed);
}

void editor_backspace(editor_t *ed)
{
    if (ed->sel_active) { editor_delete_selection(ed); return; }
    /* 空对（左符号紧跟右符号，光标夹在中间）：一次退格删整对，不留孤儿符号。 */
    if (ed->caret > 0 && ed->caret < ed->len &&
        pair_close_of(ed->buf[ed->caret - 1]) == ed->buf[ed->caret]) {
        remove_at(ed, ed->caret);       /* 先删右，下标不位移 */
        remove_at(ed, ed->caret - 1);   /* 再删左 */
        ed->caret--;
        clamp_view(ed);
        return;
    }
    if (ed->caret > 0) {
        remove_at(ed, ed->caret - 1);
        ed->caret--;
    }
    clamp_view(ed);
}

/* [D565] 汉字判定：CJK 统一表意文字（基本区 + 扩展 A + 兼容表意）。
   全角标点（U+3000–303F、U+FF00–FFEF）不在内，用作"词"的分界。 */
static bool cp_is_cjk(uint32_t cp)
{
    return (cp >= 0x3400 && cp <= 0x4DBF) ||
           (cp >= 0x4E00 && cp <= 0x9FFF) ||
           (cp >= 0xF900 && cp <= 0xFAFF);
}

/* [D565] 按词退格（Ctrl+Backspace）：先吃掉尾部连续空格，再吃掉一整"词"。
   口径（中文没有词边界，用标点当分界，避免一次删掉整句）：
     · 汉字（CJK）      → 连续删到非汉字（全角标点/空格/英文/数字）为止
     · 可打印 ASCII     → 连续删到空格或非 ASCII 为止
     · 全角标点 / 换行  → 只删一个
   删不动或只够删一个码位时退回 editor_backspace，让空对符号整对删、换行合并段落
   这些既有规则继续生效。 */
void editor_backspace_word(editor_t *ed)
{
    if (ed->sel_active) { editor_delete_selection(ed); return; }

    int n = 0;
    /* ① 尾部连续空格 */
    while (ed->caret - n > 0 && ed->buf[ed->caret - n - 1] == 0x20) n++;

    /* ② 一整"词" */
    if (ed->caret - n > 0) {
        uint32_t c = ed->buf[ed->caret - n - 1];
        if (cp_is_cjk(c)) {
            while (ed->caret - n > 0 && cp_is_cjk(ed->buf[ed->caret - n - 1])) n++;
        } else if (editor_is_printable_ascii(c)) {
            while (ed->caret - n > 0) {
                uint32_t p = ed->buf[ed->caret - n - 1];
                if (p == 0x20 || !editor_is_printable_ascii(p)) break;
                n++;
            }
        } else {
            n++;                       /* 标点 / 换行：单删一个 */
        }
    }

    if (n <= 1) { editor_backspace(ed); return; }

    if (n > ed->caret) n = ed->caret;
    for (int i = 0; i < n; i++) remove_at(ed, ed->caret - 1);
    ed->caret -= n;
    clamp_view(ed);
}

void editor_delete_forward(editor_t *ed)
{
    if (ed->sel_active) { editor_delete_selection(ed); return; }
    /* Del 落在空对左符号上：整对删除，与退格口径一致。 */
    if (ed->caret + 1 < ed->len &&
        pair_close_of(ed->buf[ed->caret]) == ed->buf[ed->caret + 1]) {
        remove_at(ed, ed->caret);
        remove_at(ed, ed->caret);
        clamp_view(ed);
        return;
    }
    if (ed->caret < ed->len) remove_at(ed, ed->caret);
    clamp_view(ed);
}

void editor_newline(editor_t *ed)
{
    if (editor_is_full(ed)) { clamp_view(ed); return; }
    if (ed->sel_active) editor_delete_selection(ed);
    insert_at(ed, ed->caret, CP_NL);
    ed->caret++;
    clamp_view(ed);
}

/* ── 光标移动 ──────────────────────────────────────────────────────────── */

void editor_clear_sel(editor_t *ed)
{
    ed->sel_active = false;
}

void editor_move_left(editor_t *ed)
{
    editor_clear_sel(ed);
    if (ed->caret > 0) ed->caret--;
    clamp_view(ed);
}

void editor_move_right(editor_t *ed)
{
    editor_clear_sel(ed);
    if (ed->caret < ed->len) ed->caret++;
    clamp_view(ed);
}

void editor_move_up(editor_t *ed)
{
    editor_clear_sel(ed);
    int cl = editor_caret_line(ed);
    if (cl <= 0) return;
    int s0, e0; editor_line_bounds(ed, cl, &s0, &e0);
    int col = ed->caret - s0;
    int s1, e1; editor_line_bounds(ed, cl - 1, &s1, &e1);
    int n1 = e1 - s1;
    ed->caret = n1 > 0 ? s1 + (col < n1 ? col : n1 - 1) : s1;
    clamp_view(ed);
}

void editor_move_down(editor_t *ed)
{
    editor_clear_sel(ed);
    int cl = editor_caret_line(ed);
    int total = editor_line_count(ed);
    if (cl >= total - 1) return;
    int s0, e0; editor_line_bounds(ed, cl, &s0, &e0);
    int col = ed->caret - s0;
    int s1, e1; editor_line_bounds(ed, cl + 1, &s1, &e1);
    int n1 = e1 - s1;
    ed->caret = n1 > 0 ? s1 + (col < n1 ? col : n1 - 1) : s1;
    clamp_view(ed);
}

void editor_move_home(editor_t *ed)
{
    editor_clear_sel(ed);
    int s, e; editor_line_bounds(ed, editor_caret_line(ed), &s, &e);
    ed->caret = s;
    clamp_view(ed);
}

void editor_move_end(editor_t *ed)
{
    editor_clear_sel(ed);
    int s, e; editor_line_bounds(ed, editor_caret_line(ed), &s, &e);
    ed->caret = e;
    clamp_view(ed);
}

/* ── 选区 ─────────────────────────────────────────────────────────────── */

void editor_sel_left(editor_t *ed)
{
    if (!ed->sel_active) {
        ed->anchor = ed->caret;
        ed->sel_active = true;
    }
    if (ed->caret > 0) ed->caret--;
}

void editor_sel_right(editor_t *ed)
{
    if (!ed->sel_active) {
        ed->anchor = ed->caret;
        ed->sel_active = true;
    }
    if (ed->caret < ed->len) ed->caret++;
}

bool editor_has_sel(const editor_t *ed)
{
    return ed->sel_active;
}

bool editor_sel_range(const editor_t *ed, int *i1, int *i2)
{
    return sel_range(ed, i1, i2);
}

void editor_select_all(editor_t *ed)
{
    if (ed->len == 0) { ed->sel_active = false; return; }
    ed->anchor = 0;
    ed->caret = ed->len;
    ed->sel_active = true;
}

bool editor_delete_selection(editor_t *ed)
{
    int lo, hi;
    if (!sel_range(ed, &lo, &hi)) return false;

    int removed = hi - lo;
    for (int i = lo; i < ed->len - removed; i++)
        ed->buf[i] = ed->buf[i + removed];
    ed->len -= removed;
    memset(ed->buf + ed->len, 0, removed * sizeof(uint32_t));

    ed->caret = lo;
    ed->sel_active = false;
    clamp_view(ed);
    return true;
}

/* ── 剪贴板 ─────────────────────────────────────────────────────────────── */

void editor_copy(editor_t *ed)
{
    int lo, hi;
    if (!sel_range(ed, &lo, &hi)) return;
    if (!ed->clip) return;
    int n = hi - lo;
    if (n > CLIP_CP) n = CLIP_CP;
    memcpy(ed->clip, ed->buf + lo, n * sizeof(uint32_t));
    ed->clip_len = n;
}

void editor_cut(editor_t *ed)
{
    if (!ed->sel_active) return;
    editor_copy(ed);
    editor_delete_selection(ed);
}

void editor_paste(editor_t *ed)
{
    if (ed->clip_len <= 0 || !ed->clip) return;
    if (ed->sel_active) editor_delete_selection(ed);

    /* [D543] 原来逐字 insert_at → O(clip_len × len)，长文中间粘贴几千字要反复搬整块
       PSRAM 数组。改成一次 memmove 腾位 + 一次 memcpy 落料。 */
    int room = ED_BUF_CP - ed->len;
    if (room <= 0) { clamp_view(ed); return; }
    int n = (ed->clip_len < room) ? ed->clip_len : room;

    if (ed->caret < ed->len) {
        memmove(ed->buf + ed->caret + n, ed->buf + ed->caret,
                (size_t)(ed->len - ed->caret) * sizeof(uint32_t));
    }
    memcpy(ed->buf + ed->caret, ed->clip, (size_t)n * sizeof(uint32_t));
    ed->len    += n;
    ed->caret  += n;
    clamp_view(ed);
}

/* ── 撤销栈 ────────────────────────────────────────────────────────────── */

void editor_undo_push(editor_t *ed)
{
    if (!ed->undo) return;
    /* 环形写入：不再 memmove 整栈（16×83KB=1.25MB，单次 ≈120ms）。 */
    int idx = ed->undo_w;
    ed->undo_w = (ed->undo_w + 1) % UNDO_DEPTH;
    if (ed->undo_n < UNDO_DEPTH) ed->undo_n++;
    editor_snap_save(ed, &ed->undo[idx]);
}

bool editor_undo_pop(editor_t *ed)
{
    if (!ed->undo || ed->undo_n <= 0) return false;
    /* 最近一条 = 写指针前一位 */
    ed->undo_w = (ed->undo_w + UNDO_DEPTH - 1) % UNDO_DEPTH;
    ed->undo_n--;
    editor_snap_restore(ed, &ed->undo[ed->undo_w]);
    return true;
}

void editor_undo_clear(editor_t *ed)
{
    ed->undo_n = 0;
    ed->undo_w = 0;
}

/* ── 整文快照 ──────────────────────────────────────────────────────────── */

void editor_snap_save(const editor_t *ed, undo_snap_t *s)
{
    if (!s) return;
    s->len    = ed->len;
    s->caret  = ed->caret;
    s->anchor = ed->anchor;
    memcpy(s->buf, ed->buf, ed->len * sizeof(uint32_t));
}

void editor_snap_restore(editor_t *ed, const undo_snap_t *s)
{
    if (!s) return;
    ed->len    = s->len;
    ed->caret  = s->caret;
    ed->anchor = s->anchor;
    memcpy(ed->buf, s->buf, s->len * sizeof(uint32_t));
    ed->sel_active = false;
    clamp_view(ed);
}

bool editor_snap_equal(const editor_t *ed, const undo_snap_t *s)
{
    if (!s) return false;
    if (ed->len != s->len) return false;
    return memcmp(ed->buf, s->buf, ed->len * sizeof(uint32_t)) == 0;
}

/* ── 字数统计 ──────────────────────────────────────────────────────────── */

static inline bool cp_is_alnum(uint32_t cp)
{
    return (cp >= '0' && cp <= '9') ||
           (cp >= 'A' && cp <= 'Z') ||
           (cp >= 'a' && cp <= 'z');
}

static inline bool cp_is_cjk_ideograph(uint32_t cp)
{
    return (cp >= 0x4E00 && cp <= 0x9FFF) ||
           (cp >= 0x3400 && cp <= 0x4DBF) ||
           (cp >= 0xF900 && cp <= 0xFAFF);
}

int editor_count_words(const editor_t *ed)
{
    if (!ed) return 0;
    int total = 0;
    bool in_word = false;   /* 本行是否处于连续 ASCII 词中；NL 断开 */
    /* 口径：统计全文总字数（含首段标题），中文按字、英文/数字按词；标点/空白不计。 */
    for (int i = 0; i < ed->len; i++) {
        uint32_t cp = ed->buf[i];
        if (cp == CP_NL) { in_word = false; continue; }
        if (cp < 0x80) {
            if (cp_is_alnum(cp)) {
                if (!in_word) { total++; in_word = true; }
            } else {
                in_word = false;   /* 空格 / 标点分隔，不计 */
            }
        } else if (cp_is_cjk_ideograph(cp)) {
            in_word = false;
            total++;
        } else {
            in_word = false;   /* 全角标点 / 符号不计 */
        }
    }
    return total;
}
