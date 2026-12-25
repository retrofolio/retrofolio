/* Host 桩：ime_adopt.h 的开关式实现。
   四个机制在 host 侧只需「能不能被触发」，真实窗口/名单逻辑属板上数据，
   测试通过 host_adopt_* 开关决定某候选是否被判定为 recent / weak，从而校验 cand_before 的排序口径。 */
#include "ime_adopt.h"
#include "ime_history.h"   /* 取 HIST_WORD_MAX 做键长上限 */
#include <string.h>

#define KEY_MAX 32

static uint16_t g_recent[KEY_MAX][HIST_WORD_MAX];
static uint8_t  g_recent_len[KEY_MAX];
static int      g_recent_n;
static int      g_all_recent;   /* 1 = 全部候选判为最近提交 */
static int      g_ctx_all;      /* 1 = 全部多字词判为上下文命中 */

void host_adopt_reset(void) { g_recent_n = 0; g_all_recent = 0; g_ctx_all = 0; }
void host_adopt_all_recent(int on) { g_all_recent = on ? 1 : 0; }
void host_adopt_all_ctx(int on) { g_ctx_all = on ? 1 : 0; }

void host_adopt_mark_recent(const uint16_t *cp, uint8_t len)
{
    if (g_recent_n >= KEY_MAX) { g_recent_n = 0; }   /* 环形，简单覆盖 */
    memcpy(g_recent[g_recent_n], cp, len * 2);
    g_recent_len[g_recent_n] = len;
    g_recent_n++;
}

void adopt_block_delete(const uint16_t *cp, uint8_t len) { (void)cp; (void)len; }
bool adopt_is_blocked(const uint16_t *cp, uint8_t len) { (void)cp; (void)len; return false; }

void adopt_note_commit(const uint16_t *cp, uint8_t len) { host_adopt_mark_recent(cp, len); }

bool adopt_is_recent(const uint16_t *cp, uint8_t len)
{
    if (g_all_recent) return true;
    for (int i = 0; i < g_recent_n; i++)
        if (g_recent_len[i] == len && memcmp(g_recent[i], cp, len * 2) == 0) return true;
    return false;
}

void adopt_stab_mark(const uint16_t *cp, uint8_t len, bool *hit) { (void)cp; (void)len; if (hit) *hit = false; }
void adopt_stab_snapshot_begin(void) {}
void adopt_stab_snapshot_add(const uint16_t *cp, uint8_t len) { (void)cp; (void)len; }
void adopt_stab_snapshot_commit(void) {}

void adopt_context_sync(const uint32_t *buf, int len, int caret) { (void)buf; (void)len; (void)caret; }

bool adopt_ctx_hit(const uint16_t *cp, uint8_t len)
{
    if (!g_ctx_all) return false;
    return len > 1;   /* 只对多字词生效，与板上口径一致 */
}

uint32_t adopt_seq_key(const uint16_t *cp, uint8_t len)
{
    uint32_t h = 2166136261u;
    for (uint8_t i = 0; i < len; i++) { h ^= cp[i]; h *= 16777619u; }
    return h;
}