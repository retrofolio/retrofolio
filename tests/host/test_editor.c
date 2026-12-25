/* 编辑器 host 回归：成对标点 / 空对退格 / 跳过重复右符号 / 选区包裹。
 *
 * 手法与 test_ime.c 一致：把固件真源码 main/editor.c 当单 TU 引入，
 * 静态函数（insert_at / remove_at / pair_close_of / sel_range）直接可调。
 * 唯一外部依赖是 g_display（排版 metrics）与 font provider 的两条字宽查询，
 * 这里用固定值桩掉；正文缓冲走 shim 的 malloc。
 */
#include <stdio.h>
#include <string.h>

#include "shim/esp_err.h"

/* 字体宽度桩：半角 12px、全角 24px（只影响折行，不影响本组断言）。 */
int font_provider_pitch_ascii(void) { return 12; }
int font_provider_pitch_cjk(void)   { return 24; }

#include "../../main/editor.c"

display_t g_display;   /* 由 main 在真机填充；测试里给一套够用的 metrics */

/* shim/esp_log.h 的日志开关定义在 test_ime 的 stub_dict.c 里；本 TU 独立编译，这里自带一份。 */
int g_host_log_on = 0;

static int g_pass, g_fail;

#define CHECK(cond, fmt, ...) do {                                   \
    if (cond) { g_pass++; }                                          \
    else { g_fail++; printf("  FAIL %s:%d  ", __FILE__, __LINE__);   \
           printf(fmt "\n", ##__VA_ARGS__); }                        \
} while (0)

/* 把正文比较成 ASCII 串（只用于本测试里的纯 ASCII / 全角引号场景）。 */
static const char *dump_ascii(const editor_t *ed, char *out, int cap)
{
    int n = 0;
    for (int i = 0; i < ed->len && n < cap - 1; i++) {
        uint32_t c = ed->buf[i];
        out[n++] = (c < 0x80) ? (char)c : '?';
    }
    out[n] = '\0';
    return out;
}

static void reset(editor_t *ed)
{
    memset(ed, 0, sizeof(*ed));
    editor_init(ed);
}

/* 1. 左符号自动补右符号，光标停在中间 */
static void test_autopair(void)
{
    printf("[1 自动成对]\n");
    editor_t ed; reset(&ed);

    editor_type_cp(&ed, '(');
    CHECK(ed.len == 2 && ed.buf[0] == '(' && ed.buf[1] == ')' && ed.caret == 1,
          "打 ( 应得 () 且光标在中间（len=%d caret=%d）", ed.len, ed.caret);

    editor_type_cp(&ed, 'a');
    CHECK(ed.len == 3 && ed.buf[1] == 'a' && ed.caret == 2, "在中间打 a 应插入左符号后");

    /* 再按 ) ：右边已经是自动补出的 )，应只跳过，不插第二个 */
    editor_type_cp(&ed, ')');
    CHECK(ed.len == 3 && ed.caret == 3, "已有右符号时按 ) 应跳过（len=%d caret=%d）", ed.len, ed.caret);

    /* 空对中间的再按一次左符号 → 跳过右符号 */
    reset(&ed);
    editor_type_cp(&ed, '(');
    editor_type_cp(&ed, '(');
    CHECK(ed.len == 2 && ed.caret == 2, "空对中再按 ( 应跳过右符号（len=%d caret=%d）", ed.len, ed.caret);

    /* 全角引号：左右不同码位，再按一次应跳过而不是再插一个左引号 */
    reset(&ed);
    editor_type_cp(&ed, 0x201C);
    CHECK(ed.len == 2 && ed.buf[0] == 0x201C && ed.buf[1] == 0x201D && ed.caret == 1,
          "打“ 应得 “” 且光标在中间");
    editor_type_cp(&ed, 0x201C);
    CHECK(ed.len == 2 && ed.caret == 2, "空对中再按“ 应跳过”（len=%d caret=%d）", ed.len, ed.caret);

    /* 全角引号里已经有字，再按引号键（全角态 `"` 仍是左引号）也要跳过 ” */
    reset(&ed);
    editor_type_cp(&ed, 0x201C);
    editor_type_cp(&ed, 'x');
    editor_type_cp(&ed, 0x201C);
    CHECK(ed.len == 3 && ed.caret == 3, "“x 后再按“ 应跳过”（len=%d caret=%d）", ed.len, ed.caret);
}

/* 2. 空对退格一次删整对 */
static void test_backspace_pair(void)
{
    printf("[2 空对退格]\n");
    editor_t ed; reset(&ed);

    editor_type_cp(&ed, 0x300A);          /* 《 */
    CHECK(ed.len == 2 && ed.caret == 1, "打《 应得《》");
    editor_backspace(&ed);
    CHECK(ed.len == 0 && ed.caret == 0, "空对退格应删整对（len=%d）", ed.len);

    /* 有内容时不整对删：删的是最后一个字 */
    reset(&ed);
    editor_type_cp(&ed, '(');
    editor_type_cp(&ed, 'x');
    editor_backspace(&ed);
    CHECK(ed.len == 2 && ed.buf[0] == '(' && ed.buf[1] == ')', "对内有字时退格只删字");

    /* Del 落在空对左符号上 → 整对删 */
    reset(&ed);
    editor_type_cp(&ed, 0xFF08);          /* （ */
    ed.caret = 0;
    editor_delete_forward(&ed);
    CHECK(ed.len == 0, "Del 在空对左符号上应整对删（len=%d）", ed.len);
}

/* 3. 选区包裹 */
static void test_wrap_selection(void)
{
    printf("[3 选区包裹]\n");
    editor_t ed; reset(&ed);

    for (const char *p = "hello"; *p; p++) editor_type_cp(&ed, (uint32_t)*p);
    ed.anchor = 0; ed.caret = 5; ed.sel_active = true;

    editor_type_cp(&ed, 0x201C);
    char out[32];
    dump_ascii(&ed, out, sizeof(out));
    /* 全角引号在 ASCII 视图里显示成 ?，这里按码位核对 */
    CHECK(ed.len == 7, "包裹后长度应为 7（len=%d）", ed.len);
    CHECK(ed.buf[0] == 0x201C && ed.buf[6] == 0x201D, "引号应在两端");
    CHECK(ed.buf[1] == 'h' && ed.buf[5] == 'o', "原文应完整保留在中间");
    CHECK(!ed.sel_active, "包裹后选区应清空");

    /* 括号同理 */
    reset(&ed);
    for (const char *p = "ab"; *p; p++) editor_type_cp(&ed, (uint32_t)*p);
    ed.anchor = 0; ed.caret = 2; ed.sel_active = true;
    editor_type_cp(&ed, '(');
    CHECK(ed.len == 4 && ed.buf[0] == '(' && ed.buf[3] == ')',
          "选区包裹成 (ab)（len=%d）", ed.len);
}

/* 4. 右符号不该被当成左符号配对 */
static void test_close_symbol(void)
{
    printf("[4 右符号不配对]\n");
    editor_t ed; reset(&ed);

    editor_type_cp(&ed, ')');
    CHECK(ed.len == 1, "单打 ) 不应补 (（len=%d）", ed.len);

    editor_type_cp(&ed, 'x');
    CHECK(ed.len == 2 && ed.buf[1] == 'x', "普通字符序列正常");
}

/* 5. 撤销栈环形：超过深度后仍按 LIFO 回退，且不再整栈搬移 */
static void test_undo_ring(void)
{
    printf("[5 撤销栈环形]\n");
    editor_t ed; reset(&ed);
    if (!ed.undo) { printf("  SKIP undo stack 未分配\n"); return; }

    const int N = UNDO_DEPTH + 4;
    for (int k = 0; k < N; k++) {
        editor_undo_push(&ed);              /* 第 k 条快照的 len 应为 k */
        editor_type_cp(&ed, (uint32_t)('a' + (k % 26)));
    }
    CHECK(ed.len == N, "打 N 字后 len 应为 %d（实际 %d）", N, ed.len);
    CHECK(ed.undo_n == UNDO_DEPTH, "有效条目应封顶在 %d（实际 %d）", UNDO_DEPTH, ed.undo_n);

    int bad = 0;
    for (int i = 0; i < UNDO_DEPTH; i++) {
        int want = N - 1 - i;
        if (!editor_undo_pop(&ed)) { bad++; break; }
        if (ed.len != want) { bad++; printf("  第 %d 次回退 len=%d 期望 %d\n", i + 1, ed.len, want); }
    }
    CHECK(bad == 0, "回退顺序应为最近优先且连续（错 %d 处）", bad);
    CHECK(ed.len == N - UNDO_DEPTH, "回退 %d 步后 len 应为 %d（实际 %d）",
          UNDO_DEPTH, N - UNDO_DEPTH, ed.len);
    CHECK(!editor_undo_pop(&ed), "栈空后回退应返回 false");
    CHECK(ed.undo_n == 0, "栈空后 undo_n 应为 0（实际 %d）", ed.undo_n);

    /* 回退后再压栈应正常接上（写指针回到已消费槽位） */
    editor_undo_push(&ed);
    CHECK(ed.undo_n == 1, "回退后再压栈 undo_n 应为 1（实际 %d）", ed.undo_n);
    CHECK(editor_undo_pop(&ed), "再回退应成功");
}

/* 6. 粘贴（D543 把 editor_paste 从逐字 insert_at 改成 memmove+memcpy，这里钉住边界） */
static void fill(editor_t *ed, const char *s)
{
    ed->len = 0; ed->caret = 0;
    for (const char *p = s; *p; p++) editor_type_cp(ed, (uint32_t)*p);
}

static void set_clip(editor_t *ed, const char *s)
{
    int n = (int)strlen(s);
    if (n > CLIP_CP) n = CLIP_CP;
    for (int i = 0; i < n; i++) ed->clip[i] = (uint32_t)s[i];
    ed->clip_len = n;
}

static void test_paste(void)
{
    printf("[6 粘贴]\n");
    editor_t ed; reset(&ed);
    if (!ed.clip) { printf("  SKIP clip 缓冲未分配\n"); return; }
    char out[64];

    /* 6a 空文档粘贴 */
    set_clip(&ed, "abc");
    editor_paste(&ed);
    dump_ascii(&ed, out, sizeof(out));
    CHECK(ed.len == 3 && ed.caret == 3, "空文档粘贴 len=%d caret=%d", ed.len, ed.caret);
    CHECK(strcmp(out, "abc") == 0, "空文档粘贴内容=\"%s\"", out);

    /* 6b 正文中间粘贴：后续内容要整体后移 n 位且不丢 */
    reset(&ed);
    if (!ed.clip) return;
    fill(&ed, "hello");
    ed.caret = 2;
    set_clip(&ed, "XY");
    editor_paste(&ed);
    dump_ascii(&ed, out, sizeof(out));
    CHECK(ed.len == 7 && strcmp(out, "heXYllo") == 0,
          "中间粘贴结果=\"%s\" len=%d", out, ed.len);
    CHECK(ed.caret == 4, "中间粘贴后光标应落在插入块之后（caret=%d）", ed.caret);

    /* 6c 末尾粘贴 */
    reset(&ed);
    if (!ed.clip) return;
    fill(&ed, "ab");
    ed.caret = ed.len;
    set_clip(&ed, "cd");
    editor_paste(&ed);
    dump_ascii(&ed, out, sizeof(out));
    CHECK(ed.len == 4 && strcmp(out, "abcd") == 0, "末尾粘贴结果=\"%s\"", out);

    /* 6d 超出容量：只填满到 ED_BUF_CP，不越界、不丢原有正文 */
    reset(&ed);
    if (!ed.clip) return;
    ed.len = ED_BUF_CP - 2;
    for (int i = 0; i < ed.len; i++) ed.buf[i] = 'z';
    ed.buf[ed.len] = 0;
    ed.caret = ed.len;
    set_clip(&ed, "0123456789");
    editor_paste(&ed);
    CHECK(ed.len == ED_BUF_CP, "超容量粘贴应截断到 ED_BUF_CP（len=%d）", ed.len);
    CHECK(ed.buf[ED_BUF_CP - 2] == '0' && ed.buf[ED_BUF_CP - 1] == '1',
          "只应插入前 2 个字符（尾二=%c%c）",
          (char)ed.buf[ED_BUF_CP - 2], (char)ed.buf[ED_BUF_CP - 1]);
    CHECK(ed.caret == ED_BUF_CP, "截断后光标应在末尾（caret=%d）", ed.caret);

    /* 6e 已满文档：room<=0，应原样不动 */
    reset(&ed);
    if (!ed.clip) return;
    ed.len = ED_BUF_CP;
    ed.caret = 0;
    set_clip(&ed, "q");
    editor_paste(&ed);
    CHECK(ed.len == ED_BUF_CP && ed.caret == 0, "满文档粘贴应无变化（len=%d caret=%d）",
          ed.len, ed.caret);

    /* 6f 有选区：先删选区再插 */
    reset(&ed);
    if (!ed.clip) return;
    fill(&ed, "hello");
    ed.anchor = 1; ed.caret = 4; ed.sel_active = true;   /* 选中 "ell" */
    set_clip(&ed, "Z");
    editor_paste(&ed);
    dump_ascii(&ed, out, sizeof(out));
    CHECK(ed.len == 3 && strcmp(out, "hZo") == 0,
          "有选区粘贴应替换选区（\"%s\" len=%d）", out, ed.len);
    CHECK(!ed.sel_active, "粘贴后选区应清空");

    /* 6g 已满文档 + 有选区：必须先删选区腾出 room，否则会被 room<=0 提前挡掉。
       这条钉的是 editor_paste 里 delete_selection 与 room 计算的先后顺序。 */
    reset(&ed);
    if (!ed.clip) return;
    ed.len = ED_BUF_CP;
    for (int i = 0; i < ed.len; i++) ed.buf[i] = 'z';
    ed.buf[ed.len] = 0;
    ed.anchor = 1000; ed.caret = 1005; ed.sel_active = true;   /* 满文里选 5 个 */
    set_clip(&ed, "ABC");
    editor_paste(&ed);
    CHECK(ed.len == ED_BUF_CP - 5 + 3,
          "满文档+选区粘贴应替换而非丢弃（len=%d 期望 %d）", ed.len, ED_BUF_CP - 2);
    CHECK(ed.buf[1000] == 'A' && ed.buf[1001] == 'B' && ed.buf[1002] == 'C',
          "插入内容应落在原选区起点");
    CHECK(ed.caret == 1003, "光标应在插入块之后（caret=%d）", ed.caret);
}

int main(void)
{
    g_display.m.width = 792;
    g_display.m.height = 272;
    g_display.m.margin_x = 8;
    g_display.m.margin_y = 8;
    g_display.m.pitch_x = 12;
    g_display.m.pitch_y = 30;
    g_display.m.visible_lines = 8;
    g_display.m.line_w = 776;
    g_display.m.line_max_cp = 64;

    printf("=== editor host tests ===\n");
    test_autopair();
    test_backspace_pair();
    test_wrap_selection();
    test_close_symbol();
    test_undo_ring();
    test_paste();
    printf("=== %d passed, %d failed ===\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}