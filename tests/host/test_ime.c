/* Host 单元测试：输入法纯逻辑回归（不经板子、不经 NVS、不经屏幕）。
 *
 * 编译方式见 run.sh：把 main/ime.c 作为一个 TU 引入，外部依赖全部由桩替代，
 * 所以这里测的就是固件里那份 ime.c 的真实代码，不是复制品。
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "../main/ime.c"

/* ── 桩接口声明 ──────────────────────────────────────────────────── */
int  host_feed_cn(int sd, const char *py, uint16_t rank, const uint16_t *cp, uint8_t len);
void host_feed_sort(int sd);
int  host_feed_en(int sd, const char *w, uint8_t tier);
void host_feed_sd_ready(int on);
void host_feed_bigram(uint16_t prev, uint16_t head, uint8_t tier);
void host_feed_succ(uint16_t prev, const uint16_t *s, int n);
void host_reset_dict(void);
void host_hist_reset(void);
void host_hist_set(const uint16_t *cp, uint8_t len, uint8_t cnt);
int  host_hist_push_user(const uint16_t *cp, uint8_t len, const char *py, uint8_t cnt);
int  host_hist_count_of(const uint16_t *cp, uint8_t len);
int  host_chain_len(void);
uint16_t host_chain_at(int i);
void host_adopt_reset(void);
void host_adopt_all_recent(int on);
void host_adopt_all_ctx(int on);
void host_adopt_mark_recent(const uint16_t *cp, uint8_t len);

/* ── 断言框架 ────────────────────────────────────────────────────── */
static int g_pass, g_fail, g_known;
#define CHECK(cond, ...) do { \
    if (cond) { g_pass++; } \
    else { g_fail++; printf("  FAIL  %s:%d  ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } \
} while (0)

/* 已知缺陷：当前必然不通过，但已登记在待办里。失败记 KNOWN-BUG，修好后提示转 CHECK。 */
#define XCHECK(cond, ...) do { \
    if (cond) { g_pass++; printf("  KNOWN-FIXED  %s:%d  该已知缺陷已修复，请把 XCHECK 改成 CHECK\n", __FILE__, __LINE__); } \
    else { g_known++; printf("  KNOWN-BUG    %s:%d  ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } \
} while (0)

#define SECTION(name) do { printf("\n[%s]\n", name); } while (0)

static void reset_all(ime_t *im)
{
    host_reset_dict();
    host_hist_reset();
    host_adopt_reset();
    memset(im, 0, sizeof(*im));
    im->cn_mode = true;
}

static ime_cand_t mk_cand(bool word, uint16_t rank, uint8_t hcnt, uint8_t bg,
                          uint8_t recent, uint8_t weak)
{
    ime_cand_t c;
    memset(&c, 0, sizeof(c));
    c.is_word = word;
    c.rank = rank;
    c.hcnt = hcnt;
    c.bg = bg;
    c.recent = recent;
    c.weak = weak;
    c.tier = word ? IME_TIER_EXACT : IME_TIER_CHAR;
    return c;
}

/* 把拼音串直接塞进会话并重建候选（跳过逐键 feed，测收集逻辑本身） */
static void set_py(ime_t *im, const char *py)
{
    snprintf(im->py, sizeof(im->py), "%s", py);
    im->active = true;
    ime_refresh(im);
}

static int find_word_slot(const ime_t *im, uint32_t first_cp)
{
    for (int i = 0; i < im->cand_n; i++) {
        if (im->cand[i].is_word &&
            ime_cand_word_cp(im, i, 0) == first_cp) return i;
    }
    return -1;
}

static int find_char_slot(const ime_t *im, uint32_t cp)
{
    for (int i = 0; i < im->cand_n; i++) {
        if (!im->cand[i].is_word && im->cand[i].cp == cp) return i;
    }
    return -1;
}

/* ══════════════════════════════════════════════════════════════════ */
/* 1. 排序口径：hcnt > recent > bg > weak > 词>字 > rank              */
/* ══════════════════════════════════════════════════════════════════ */
static void test_comparator(void)
{
    SECTION("1 cand_before 全序");

    ime_cand_t a = mk_cand(false, 999, 1, 2, 0, 0);
    ime_cand_t b = mk_cand(true, 1, 0, 0, 1, 1);
    CHECK(cand_before(&a, &b) && !cand_before(&b, &a),
          "hcnt 必须压过 recent/bg/weak/词/rank");

    a = mk_cand(false, 999, 0, 2, 1, 0);
    b = mk_cand(true, 1, 0, 0, 0, 1);
    CHECK(cand_before(&a, &b) && !cand_before(&b, &a),
          "recent 必须压过 bg/weak/词/rank");

    a = mk_cand(false, 999, 0, 0, 0, 0);
    b = mk_cand(true, 1, 0, 1, 0, 1);
    CHECK(cand_before(&a, &b), "bg=0（强搭配）必须压过 bg=1");

    a = mk_cand(false, 999, 0, 1, 0, 0);
    b = mk_cand(true, 1, 0, 2, 0, 1);
    CHECK(cand_before(&a, &b), "bg=1 必须压过 bg=2");

    a = mk_cand(false, 999, 0, 2, 0, 1);
    b = mk_cand(true, 1, 0, 2, 0, 0);
    CHECK(cand_before(&a, &b), "weak=1 必须压过 weak=0");

    a = mk_cand(true, 999, 0, 2, 0, 0);
    b = mk_cand(false, 1, 0, 2, 0, 0);
    a.tier = b.tier = IME_TIER_PREFIX;   /* 同梯队内才比较词/字，跨梯队由 tier 决定 */
    CHECK(cand_before(&a, &b), "同档内整词优先于单字");

    a = mk_cand(false, 3, 0, 2, 0, 0);
    b = mk_cand(false, 7, 0, 2, 0, 0);
    CHECK(cand_before(&a, &b), "同档同类型按 rank 小者前（小=常用）");

    /* 全等时不应判定前者在前（避免排序不稳定导致候选抖） */
    a = mk_cand(false, 5, 0, 2, 0, 0);
    b = a;
    CHECK(!cand_before(&a, &b) && !cand_before(&b, &a), "完全相等必须互不优先");
}

/* ══════════════════════════════════════════════════════════════════ */
/* 1b. 梯队优先：精确词不被前缀词挤后，自造词夹在中间，兜底单字垫底     */
/* ══════════════════════════════════════════════════════════════════ */
static void test_tier(void)
{
    SECTION("1b 梯队顺序");

    ime_cand_t pre = mk_cand(true, 1, 0, 2, 0, 0);
    pre.tier = IME_TIER_PREFIX;
    ime_cand_t exact = mk_cand(true, 999, 0, 2, 0, 0);
    exact.tier = IME_TIER_EXACT;
    CHECK(cand_before(&exact, &pre), "精确词必须压过 rank 更靠前的前缀词");

    ime_cand_t user = mk_cand(true, 0xFFFF, 0, 2, 0, 0);
    user.tier = IME_TIER_USER;
    CHECK(cand_before(&user, &pre), "自造词应排在最后的前缀词之前");
    CHECK(cand_before(&exact, &user), "精确词应排在自造词之前");

    ime_cand_t fuzzy = mk_cand(true, 500, 0, 2, 0, 0);
    fuzzy.tier = IME_TIER_FUZZY;
    CHECK(cand_before(&exact, &fuzzy), "精确词应排在模糊音命中之前");
    CHECK(cand_before(&fuzzy, &user), "模糊音命中应排在自造词之前");

    ime_cand_t chr = mk_cand(false, 3, 0, 2, 0, 0);
    chr.tier = IME_TIER_CHAR;
    CHECK(cand_before(&chr, &exact), "完整音节时单字档排最前");
}

/* ══════════════════════════════════════════════════════════════════ */
/* 2. 静态词去重与配额                                                */
/* ══════════════════════════════════════════════════════════════════ */
static void test_word_collect(void)
{
    SECTION("2 静态词收集 / 去重 / 配额");
    ime_t im;

    /* 去重：同一个词面写两次，候选只能有一条 */
    reset_all(&im);
    uint16_t zw[] = { 0x4E2D, 0x6587 };      /* 中文 */
    host_feed_cn(0, "zhongwen", 5, zw, 2);
    host_feed_cn(0, "zhongwen", 5, zw, 2);
    host_feed_sort(0);
    set_py(&im, "zhongwen");
    int n = 0;
    for (int i = 0; i < im.cand_n; i++) if (im.cand[i].is_word) n++;
    CHECK(n == 1, "同词面重复注入只应留一条候选（实际 %d 条）", n);

    /* 前缀段：只在 py 以 query 开头时命中，失配即止 */
    reset_all(&im);
    uint16_t w1[] = { 0x4E2D, 0x6587, 0x5B57 };  /* 中文字 */
    uint16_t w2[] = { 0x4E2D, 0x5348 };          /* 中午 */
    host_feed_cn(0, "zhongwenzi", 9, w1, 3);
    host_feed_cn(0, "zhongwu", 3, w2, 2);
    host_feed_sort(0);
    set_py(&im, "zhongwen");
    CHECK(find_word_slot(&im, 0x4E2D) >= 0, "前缀 zhongwenzi 应命中 query=zhongwen");

    /* 配额：词组候选不得超过 IME_WORD_MAX */
    reset_all(&im);
    uint16_t cp[2];
    for (int i = 0; i < 40; i++) {
        cp[0] = (uint16_t)(0x4E00 + i * 2);
        cp[1] = (uint16_t)(0x4E01 + i * 2);
        char py[24];
        snprintf(py, sizeof(py), "zhang%c%c", 'a' + i % 26, 'a' + (i / 26) % 26);
        host_feed_cn(0, py, (uint16_t)i, cp, 2);
    }
    host_feed_sort(0);
    set_py(&im, "zhang");
    int words = 0;
    for (int i = 0; i < im.cand_n; i++) if (im.cand[i].is_word) words++;
    CHECK(words <= IME_WORD_MAX, "词组候选 %d 条超配额 %d", words, IME_WORD_MAX);
    CHECK(im.cand_n <= IME_CAND_MAX, "候选总数 %d 超上限 %d", im.cand_n, IME_CAND_MAX);
}

/* ══════════════════════════════════════════════════════════════════ */
/* 3. 跨源配额：Flash 前缀词会不会把 SD 精确词挤掉（49 版要修的点）   */
/* ══════════════════════════════════════════════════════════════════ */
static void test_cross_source_quota(void)
{
    SECTION("3 跨源配额：Flash 前缀 vs SD 精确");
    ime_t im;
    uint16_t cp2[2];
    uint16_t zh[] = { 0x4E2D, 0x534E };   /* 中华（SD 精确词，py=zhonghua） */

    /* 控制组：Flash 只有 3 条前缀词，SD 的精确词应能进候选 */
    reset_all(&im);
    for (int i = 0; i < 3; i++) {
        cp2[0] = (uint16_t)(0x5000 + i); cp2[1] = 0x6587;
        char py[24]; snprintf(py, sizeof(py), "zhonghuax%d", i);
        host_feed_cn(0, py, (uint16_t)i, cp2, 2);
    }
    host_feed_sort(0);
    host_feed_cn(1, "zhonghua", 1, zh, 2);      /* SD：中华，与 query 精确相等 */
    host_feed_sort(1);
    host_feed_sd_ready(1);
    set_py(&im, "zhonghua");
    CHECK(find_word_slot(&im, 0x4E2D) >= 0,
          "控制组：Flash 只占 3 席时，SD 精确词「中华」必须进候选");

    /* 对照组：Flash 前缀词塞满 16 席，SD 精确词被挤掉 —— 这是 49 版修掉的截断缺陷 */
    reset_all(&im);
    for (int i = 0; i < 24; i++) {
        cp2[0] = (uint16_t)(0x5000 + i); cp2[1] = 0x6587;
        char py[24]; snprintf(py, sizeof(py), "zhonghuax%c", 'a' + i);
        host_feed_cn(0, py, (uint16_t)i, cp2, 2);
    }
    host_feed_sort(0);
    host_feed_cn(1, "zhonghua", 1, zh, 2);
    host_feed_sort(1);
    host_feed_sd_ready(1);
    set_py(&im, "zhonghua");
    int sd_word = find_word_slot(&im, 0x4E2D);
    int words = 0;
    for (int i = 0; i < im.cand_n; i++) if (im.cand[i].is_word) words++;
    printf("  INFO  Flash 前缀 24 条占满 %d 席后，SD 精确词 slot=%d\n", words, sd_word);
    CHECK(sd_word >= 0,
          "精确词与前缀词分段收集 + 共享 %d 席后，SD 精确词必须进候选（现 slot=%d）",
          IME_WORD_EXACT_MAX, sd_word);
    CHECK(im.cand[sd_word].tier == IME_TIER_EXACT, "SD 精确词的梯队应为 EXACT");
}

/* ══════════════════════════════════════════════════════════════════ */
/* 4. 单字档：同音字排序与 32 条截断                                  */
/* ══════════════════════════════════════════════════════════════════ */
static void test_homophones(void)
{
    SECTION("4 同音字排序与截断");
    ime_t im;

    reset_all(&im);
    set_py(&im, "shi");
    int chars = 0, prev_rank = -1, mono = 1;
    for (int i = 0; i < im.cand_n; i++) {
        if (im.cand[i].is_word) continue;
        chars++;
        if ((int)im.cand[i].rank < prev_rank) mono = 0;
        prev_rank = (int)im.cand[i].rank;
    }
    CHECK(chars > 0, "shi 应有同音字候选");
    CHECK(chars <= IME_CAND_CHAR_SHOW, "同音字 %d 条超 IME_CAND_CHAR_SHOW=%d", chars, IME_CAND_CHAR_SHOW);
    CHECK(mono, "同音字块内 rank 必须单调不增（小=常用在前）");

    int slot = find_char_slot(&im, 0x662F);   /* 是 */
    printf("  INFO  shi 第 %d 位候选里 是 的下标 = %d（-1=不在前 32）\n", chars, slot);
    CHECK(slot >= 0, "高频字 是 必须在 shi 的候选里");

    /* 单字母声母：只出前 32 高频字 */
    reset_all(&im);
    set_py(&im, "s");
    int sc = 0;
    for (int i = 0; i < im.cand_n; i++) if (!im.cand[i].is_word) sc++;
    CHECK(sc > 0 && sc <= IME_CAND_CHAR_SHOW, "声母 s 单字候选数 %d 越界（应 1..32）", sc);
    printf("  INFO  声母 s 候选单字数 = %d，候选总数 = %d\n", sc, im.cand_n);
}

/* ══════════════════════════════════════════════════════════════════ */
/* 5. 声母单字母截断审计（F1）：各声母 32 席漏了哪些字                 */
/* ══════════════════════════════════════════════════════════════════ */
static void cp_to_utf8(uint32_t cp, char *out, int cap)
{
    int n = 0;
    if (cp < 0x80) { out[n++] = (char)cp; }
    else if (cp < 0x800) { out[n++] = (char)(0xC0 | (cp >> 6)); out[n++] = (char)(0x80 | (cp & 0x3F)); }
    else { out[n++] = (char)(0xE0 | (cp >> 12)); out[n++] = (char)(0x80 | ((cp >> 6) & 0x3F)); out[n++] = (char)(0x80 | (cp & 0x3F)); }
    if (n < cap) out[n] = 0;
}

/* 单字母声母：拿「全表按字频取前 32」作为真值，比对 collect_initial 实际给的结果。
   两者不一致 = 截断发生在排序之前（F1：hcp[128] 先塞满，再排序取 32）。 */
static void test_initial_audit(void)
{
    SECTION("5 声母单字母截断审计（F1 复现，信息项）");
    const char *probe = "szyjbdqtlhmgrwcfnpk";

    int total_missing = 0;
    for (const char *p = probe; *p; p++) {
        char ch = *p;

        /* 真值：该声母全部字的排名前 32（含多音字次读音挂到该声母下的字，
           固化后 collect_initial_pre 也会把它们收进来，真值口径必须一致） */
        static uint32_t tc_cp[1024]; static uint16_t tc_rk[1024];
        int tn = 0, total = 0;
        for (int i = 0; i < CJK16_COUNT; i++) {
            int pid = cjk16_pyid[i];
            if (!(is_han_cp(cjk16_cp[i]) && pid < CJK16_PY_COUNT && cjk16_py[pid][0] == ch)) continue;
            total++;
            if (tn < 1024) { tc_cp[tn] = cjk16_cp[i]; tc_rk[tn] = cjk16_rank[i]; tn++; }
        }
        for (int pid = 0; pid < CJK16_PY_COUNT; pid++) {
            if (cjk16_py[pid][0] != ch) continue;
            for (int k = poly_head[pid]; k < poly_head[pid + 1]; k++) {
                int i = poly_idx[k];
                if (!is_han_cp(cjk16_cp[i])) continue;
                bool dup = false;
                for (int t = 0; t < tn; t++) if (tc_cp[t] == cjk16_cp[i]) { dup = true; break; }
                if (dup) continue;
                total++;
                if (tn < 1024) { tc_cp[tn] = cjk16_cp[i]; tc_rk[tn] = cjk16_rank[i]; tn++; }
            }
        }
        /* 选择排序取前 32（表不大，简单稳定） */
        for (int i = 0; i < tn && i < IME_CAND_CHAR_SHOW; i++) {
            int mi = i;
            for (int j = i + 1; j < tn; j++) if (tc_rk[j] < tc_rk[mi]) mi = j;
            if (mi != i) { uint32_t c = tc_cp[i]; tc_cp[i] = tc_cp[mi]; tc_cp[mi] = c;
                           uint16_t r = tc_rk[i]; tc_rk[i] = tc_rk[mi]; tc_rk[mi] = r; }
        }

        ime_t im;
        reset_all(&im);
        char q[2] = { ch, 0 };
        set_py(&im, q);

        int shown = 0, missing = 0;
        char miss_txt[96] = {0};
        for (int t = 0; t < tn && t < IME_CAND_CHAR_SHOW; t++) {
            if (find_char_slot(&im, tc_cp[t]) < 0) {
                missing++;
                if (missing <= 8) {
                    char u8[8]; cp_to_utf8(tc_cp[t], u8, sizeof(u8));
                    strncat(miss_txt, u8, sizeof(miss_txt) - strlen(miss_txt) - 1);
                }
            }
        }
        for (int i = 0; i < im.cand_n; i++) if (!im.cand[i].is_word) shown++;
        total_missing += missing;
        printf("  INFO  声母 '%c'：字库 %d 字，列出 %d 字，漏掉的高频字 %d 个%s%s\n",
               ch, total, shown, missing, missing ? "  →" : "", miss_txt);
    }
    CHECK(total_missing == 0,
          "声母单字母漏高频字（F1）：18 个声母合计漏 %d 个前 32 高频字", total_missing);
}

/* ══════════════════════════════════════════════════════════════════ */
/* 6. 模糊音：词组容错                                                */
/* ══════════════════════════════════════════════════════════════════ */
static void test_fuzzy(void)
{
    SECTION("6 模糊音词组容错");
    ime_t im;
    uint16_t zgw[] = { 0x4E2D, 0x56FD };   /* 中国 */

    reset_all(&im);
    host_feed_cn(0, "zhongguo", 3, zgw, 2);
    host_feed_sort(0);
    settings_set_fuzzy(1);
    set_py(&im, "zongguo");                 /* 平翘舌混淆 */
    int s1 = find_word_slot(&im, 0x4E2D);
    CHECK(s1 >= 0, "开启模糊音时 zongguo 应能命中 中国(zhongguo)");

    reset_all(&im);
    host_feed_cn(0, "zhongguo", 3, zgw, 2);
    host_feed_sort(0);
    settings_set_fuzzy(0);
    set_py(&im, "zongguo");
    int s2 = find_word_slot(&im, 0x4E2D);
    CHECK(s2 < 0, "关闭模糊音时 zongguo 不应命中 中国");
    settings_set_fuzzy(1);
}

/* ══════════════════════════════════════════════════════════════════ */
/* 7. 拆字逐字选：rest 推进 / 退格撤回 / 收词链                        */
/* ══════════════════════════════════════════════════════════════════ */
static void test_split_select(void)
{
    SECTION("7 拆字会话：rest / 撤回 / 字链");
    ime_t im;
    reset_all(&im);
    memset(&im, 0, sizeof(im));
    im.cn_mode = true;

    const char *keys = "zhongguo";
    for (const char *k = keys; *k; k++) ime_feed_letter(&im, *k);
    CHECK(strcmp(ime_raw(&im), "zhongguo") == 0, "拼音缓冲应为 zhongguo（实际 %s）", ime_raw(&im));
    CHECK(strcmp(im.rest, "guo") == 0, "非完整音节时 rest 应为 guo（实际 '%s'）", im.rest);

    int first = -1;
    for (int i = 0; i < im.cand_n; i++) if (!im.cand[i].is_word) { first = i; break; }
    CHECK(first >= 0, "zhongguo 应给出首音节单字兜底候选");

    uint32_t picked = ime_cand_at(&im, first);
    int ret = ime_pick(&im, first);
    CHECK(ret == 1, "中间字上屏返回 1（实际 %d）", ret);
    CHECK(im.sel_n == 1, "中间字应挂进临时序列 sel_n=1（实际 %d）", im.sel_n);
    CHECK(strcmp(ime_raw(&im), "guo") == 0, "上屏后缓冲应推进到 guo（实际 %s）", ime_raw(&im));
    CHECK(host_chain_len() == 0, "中间字不应立即入链（实际 %d）", host_chain_len());

    bool undo = false;
    ime_backspace_ex(&im, &undo);
    CHECK(undo, "拆字态退格应报告撤回了已上屏字");
    CHECK(im.sel_n == 0, "撤回后 sel_n 归零（实际 %d）", im.sel_n);
    CHECK(strcmp(ime_raw(&im), "zhongguo") == 0, "撤回后音节应拼回 zhongguo（实际 %s）", ime_raw(&im));

    /* 重新选完：两字依次入链 */
    first = -1;
    for (int i = 0; i < im.cand_n; i++) if (!im.cand[i].is_word) { first = i; break; }
    ime_pick(&im, first);
    first = -1;
    for (int i = 0; i < im.cand_n; i++) if (!im.cand[i].is_word) { first = i; break; }
    CHECK(first >= 0, "第二音节 guo 应给出候选");
    ret = ime_pick(&im, first);
    CHECK(ret == 1, "收尾字上屏返回 1（实际 %d）", ret);
    CHECK(im.sel_n == 0 && !im.active, "收尾后会话应结束");
    CHECK(host_chain_len() == 2, "收尾应把 2 个字推入字链（实际 %d）", host_chain_len());
    CHECK(host_chain_at(0) == (uint16_t)picked, "字链首字应等于第一次选的字");
}

/* ══════════════════════════════════════════════════════════════════ */
/* 8. 英文预测：排序 / 大小写跟随 / 纯前缀回显                         */
/* ══════════════════════════════════════════════════════════════════ */
static void test_english(void)
{
    SECTION("8 英文预测补全");
    ime_t im;
    reset_all(&im);
    memset(&im, 0, sizeof(im));

    host_feed_en(0, "effect", 1);
    host_feed_en(0, "efficiency", 0);
    host_feed_en(0, "effort", 1);
    host_feed_en(0, "eff", 1);

    ime_en_feed(&im, 'e');
    ime_en_feed(&im, 'f');
    ime_en_feed(&im, 'f');
    CHECK(ime_en_active(&im), "eff 应进入补全会话");
    const char *w0 = ime_en_word(&im, 0);
    CHECK(w0 && strcmp(w0, "eff") == 0, "精确匹配必须排第一（实际 %s）", w0 ? w0 : "(null)");

    /* 学过的词上提：effect 学 3 次后应压过 tier 更高的 efficiency */
    ime_cancel(&im);
    host_hist_reset();
    for (int i = 0; i < 3; i++) hist_record_en("effect");
    ime_en_feed(&im, 'e'); ime_en_feed(&im, 'f'); ime_en_feed(&im, 'f');
    const char *w1 = ime_en_word(&im, 1);
    CHECK(w1 && strcmp(w1, "effect") == 0, "学过的 effect 应排到第二位（实际 %s）", w1 ? w1 : "(null)");

    /* 大小写跟随：前缀全大写 → 后缀大写 */
    int slot = -1;
    for (int i = 0; i < ime_cand_count(&im); i++)
        if (ime_en_word(&im, i) && strcmp(ime_en_word(&im, i), "effort") == 0) slot = i;
    CHECK(slot >= 0, "effort 应在候选里");
    ime_cancel(&im);
    ime_en_feed(&im, 'E'); ime_en_feed(&im, 'F'); ime_en_feed(&im, 'F');
    slot = -1;
    for (int i = 0; i < ime_cand_count(&im); i++)
        if (ime_en_word(&im, i) && strcmp(ime_en_word(&im, i), "effort") == 0) slot = i;
    char out[16];
    int n = ime_en_commit(&im, slot, out, sizeof(out));
    CHECK(n == 3 && strcmp(out, "ORT") == 0, "全大写前缀应补大写后缀（得到 '%s'，n=%d）", out, n);

    /* 首字母大写按 Title 处理：后缀保持小写 */
    ime_cancel(&im);
    ime_en_feed(&im, 'E'); ime_en_feed(&im, 'f'); ime_en_feed(&im, 'f');
    slot = -1;
    for (int i = 0; i < ime_cand_count(&im); i++)
        if (ime_en_word(&im, i) && strcmp(ime_en_word(&im, i), "effort") == 0) slot = i;
    n = ime_en_commit(&im, slot, out, sizeof(out));
    CHECK(strcmp(out, "ort") == 0, "Title 态应补小写后缀（得到 '%s'）", out);

    /* 无匹配前缀 → 纯前缀回显态，不列候选 */
    ime_cancel(&im);
    ime_en_feed(&im, 'q'); ime_en_feed(&im, 'z'); ime_en_feed(&im, 'z');
    CHECK(ime_en_plain(&im) && ime_cand_count(&im) == 0, "无匹配时应为 en_plain 且候选为 0");

    /* 候选上限 */
    ime_cancel(&im);
    char buf[64][8];
    for (int i = 0; i < 64; i++) {
        snprintf(buf[i], sizeof(buf[i]), "ab%c%c%c", 'a' + i / 26, 'a' + i % 26, 'a' + (i / 10));
        host_feed_en(0, buf[i], 1);
    }
    ime_cancel(&im);
    ime_en_feed(&im, 'a'); ime_en_feed(&im, 'b');
    CHECK(ime_cand_count(&im) <= IME_CAND_MAX, "英文候选超 IME_CAND_MAX");
}

/* ══════════════════════════════════════════════════════════════════ */
/* 9. 自造词检索与上提                                                */
/* ══════════════════════════════════════════════════════════════════ */
static void test_user_words(void)
{
    SECTION("9 自造词检索");
    ime_t im;
    uint16_t ucp[] = { 0x9F99, 0x867E };    /* 龙虾（造一个库里没有的词） */

    reset_all(&im);
    host_hist_push_user(ucp, 2, "longxia", 7);
    set_py(&im, "longxia");
    int slot = find_word_slot(&im, 0x9F99);
    CHECK(slot >= 0, "自造词 longxia 应按全拼进候选");
    if (slot >= 0) {
        CHECK(ime_cand_word_len(&im, slot) == 2, "自造词字数应为 2");
        CHECK(im.cand[slot].is_user, "自造词条目应带 is_user 标记");
    }

    /* 前缀也能命中 */
    reset_all(&im);
    host_hist_push_user(ucp, 2, "longxia", 7);
    set_py(&im, "long");
    CHECK(find_word_slot(&im, 0x9F99) >= 0, "自造词应支持前缀命中（long）");

    /* 已上屏过的自造词应因 hcnt 上提到自造词块首位 */
    reset_all(&im);
    uint16_t a[] = { 0x7532, 0x4E59 };      /* 甲乙 */
    uint16_t b[] = { 0x4E19, 0x4E01 };      /* 丙丁 */
    host_hist_push_user(a, 2, "jiayi", 1);
    host_hist_push_user(b, 2, "jiayi", 9);
    set_py(&im, "jiayi");
    int sa = find_word_slot(&im, 0x7532), sb = find_word_slot(&im, 0x4E19);
    CHECK(sa >= 0 && sb >= 0, "两个自造词都应在候选里");
    if (sa >= 0 && sb >= 0) CHECK(sb < sa, "hcnt 高的自造词应排在前面");
}

/* ══════════════════════════════════════════════════════════════════ */
/* 10. 翻页与高亮边界                                                 */
/* ══════════════════════════════════════════════════════════════════ */
static void test_paging(void)
{
    SECTION("10 翻页与高亮");
    ime_t im;
    reset_all(&im);
    set_py(&im, "shi");

    int pages = (im.cand_n + IME_PAGE - 1) / IME_PAGE;
    ime_page(&im, -1);
    CHECK(im.page == 0, "首页再上一页应停在 0");
    for (int i = 0; i < pages + 3; i++) ime_page(&im, +1);
    CHECK(im.page == pages - 1, "末页再下一页应停在 %d（实际 %d）", pages - 1, im.page);

    im.page = 0; im.sel = 0;
    ime_move_sel(&im, -1);
    int pc = ime_page_count(&im);
    CHECK(im.sel == pc - 1, "首页左移应回卷到本页末位（sel=%d, pc=%d）", im.sel, pc);
    ime_move_sel(&im, +1);
    CHECK(im.sel == 0, "末位右移应回卷到 0");
}

/* ══════════════════════════════════════════════════════════════════ */
/* 12. 前导串单字档：zh/ch/sh 与 z/c/s 同一逻辑，半截音节也出字          */
/* ══════════════════════════════════════════════════════════════════ */
static int char_count(const ime_t *im)
{
    int n = 0;
    for (int i = 0; i < im->cand_n; i++) if (!im->cand[i].is_word) n++;
    return n;
}

static void test_initial_pre(void)
{
    SECTION("12 前导串单字档（zh/ch/sh + 半截音节）");
    ime_t im;

    /* zh：以前一个单字都不出，现在应与 z 同一路径出 32 席 */
    reset_all(&im);
    set_py(&im, "zh");
    int nz = char_count(&im);
    CHECK(nz > 0 && nz <= IME_CAND_CHAR_SHOW, "zh 单字候选数 %d 越界（应 1..32）", nz);
    CHECK(find_char_slot(&im, 0x8FD9) >= 0, "zh 应含 这(zhe)");
    CHECK(find_char_slot(&im, 0x4E2D) >= 0, "zh 应含 中(zhong)");
    CHECK(find_char_slot(&im, 0x53EA) >= 0, "zh 应含 只(zhi)");

    /* zh 不得混入 z 开头的非 zh 音节（za/zi/zuo…） */
    CHECK(find_char_slot(&im, 0x5728) < 0, "zh 不应含 在(zai)");
    CHECK(find_char_slot(&im, 0x505A) < 0, "zh 不应含 做(zuo)");
    CHECK(find_char_slot(&im, 0x81EA) < 0, "zh 不应含 自(zi)");

    /* 单字候选必须记真实音节 pid，否则选字后自造词的拼音是错的 */
    int slot = find_char_slot(&im, 0x4E2D);
    if (slot >= 0) {
        CHECK(im.cand[slot].pyid == py_index_of("zhong"),
              "zh 下「中」的 pyid 应记 zhong（实得 %s）",
              im.cand[slot].pyid < CJK16_PY_COUNT ? cjk16_py[im.cand[slot].pyid] : "?");
    }

    /* z：声母表口径不变，且在、做 必须还在 */
    reset_all(&im);
    set_py(&im, "z");
    CHECK(char_count(&im) > 0, "z 应有单字候选");
    CHECK(find_char_slot(&im, 0x5728) >= 0, "z 应含 在(zai)");
    CHECK(find_char_slot(&im, 0x505A) >= 0, "z 应含 做(zuo)");

    /* ch / sh 与 c / s 对称 */
    reset_all(&im);
    set_py(&im, "ch");
    CHECK(char_count(&im) > 0, "ch 应有单字候选");
    CHECK(find_char_slot(&im, 0x5403) >= 0, "ch 应含 吃(chi)");
    CHECK(find_char_slot(&im, 0x8FD9) < 0, "ch 不应含 这(zhe)");

    reset_all(&im);
    set_py(&im, "sh");
    CHECK(char_count(&im) > 0, "sh 应有单字候选");
    CHECK(find_char_slot(&im, 0x662F) >= 0, "sh 应含 是(shi)");
    CHECK(find_char_slot(&im, 0x4E0A) >= 0, "sh 应含 上(shang)");

    /* 半截音节：zho / zhon 都应收敛到 zhong、zhou */
    const char *mid[] = { "zho", "zhon" };
    for (int k = 0; k < 2; k++) {
        reset_all(&im);
        set_py(&im, mid[k]);
        CHECK(char_count(&im) > 0, "%s 应有单字候选", mid[k]);
        CHECK(find_char_slot(&im, 0x4E2D) >= 0, "%s 应含 中(zhong)", mid[k]);
        CHECK(find_char_slot(&im, 0x79CD) >= 0, "%s 应含 种(zhong)", mid[k]);
        CHECK(find_char_slot(&im, 0x5728) < 0, "%s 不应含 在(zai)", mid[k]);
    }

    /* 合法音节仍按同音字走，不受前导串规则影响 */
    reset_all(&im);
    set_py(&im, "zhong");
    CHECK(find_char_slot(&im, 0x4E2D) >= 0, "zhong 应含 中(zhong)");
    CHECK(find_char_slot(&im, 0x5468) < 0, "zhong 不应含 周(zhou，属 zhou 音节)");

    /* 无任何音节以此为前缀时不出字（不该凭空造候选） */
    reset_all(&im);
    set_py(&im, "zhx");
    CHECK(char_count(&im) == 0, "zhx 无前导音节，单字候选应为 0（实得 %d）", char_count(&im));
}

/* ══════════════════════════════════════════════════════════════════ */
int main(void)
{
    g_host_log_on = getenv("IME_LOG") ? atoi(getenv("IME_LOG")) : 0;
    printf("=== ime.c host unit tests ===\n");

    test_comparator();
    test_tier();
    test_word_collect();
    test_cross_source_quota();
    test_homophones();
    test_initial_audit();
    test_fuzzy();
    test_split_select();
    test_english();
    test_user_words();
    test_paging();
    test_initial_pre();

    printf("\n=== %d passed, %d failed, %d known-bug ===\n", g_pass, g_fail, g_known);
    return g_fail ? 1 : 0;
}