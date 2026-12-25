#include "ime_adopt.h"
#include <string.h>

/* ── 容量（静态小表，IRAM/DRAM 占用可忽略） ────────────────────────────── */
#define BLOCK_SLOTS   24    // ① 防回学名单槽位
#define RECENT_SLOTS  12    // ③ 最近提交环形队列
#define RECENT_CP     4     // 队列内单条最多字数
#define STAB_SLOTS    24    // ② 候选稳定性快照槽位
#define CTX_SLOTS     48    // ④ 上下文字对哈希槽位
#define CTX_TAIL      24    // ④ 扫描光标前尾部 CJK 字上限

typedef struct {
    uint32_t key;
    uint16_t cp[RECENT_CP];
    uint8_t  len;
    bool     used;
} adopt_slot_t;

uint32_t adopt_seq_key(const uint16_t *cp, uint8_t len)
{
    uint32_t h = 2166136261u;
    for (int i = 0; i < len; i++) {
        h ^= cp[i];
        h *= 16777619u;
    }
    return h;
}

static bool slot_match(const adopt_slot_t *s, const uint16_t *cp, uint8_t len)
{
    if (!s->used || s->len != len) return false;
    if (s->key != adopt_seq_key(cp, len)) return false;
    return memcmp(s->cp, cp, len * sizeof(uint16_t)) == 0;
}

/* ── ① 删词防回学名单（轮转覆盖最旧，不持久化） ────────────────────────── */
static adopt_slot_t s_block[BLOCK_SLOTS];
static int s_block_pos = 0;

void adopt_block_delete(const uint16_t *cp, uint8_t len)
{
    if (cp == 0 || len < 2 || len > RECENT_CP) return;
    // 已在名单则刷新位置，不重复占槽。
    for (int i = 0; i < BLOCK_SLOTS; i++) {
        if (slot_match(&s_block[i], cp, len)) return;
    }
    adopt_slot_t *s = &s_block[s_block_pos];
    s_block_pos = (s_block_pos + 1) % BLOCK_SLOTS;
    s->used = true;
    s->len = len;
    s->key = adopt_seq_key(cp, len);
    memcpy(s->cp, cp, len * sizeof(uint16_t));
}

bool adopt_is_blocked(const uint16_t *cp, uint8_t len)
{
    if (cp == 0 || len < 2) return false;
    for (int i = 0; i < BLOCK_SLOTS; i++) {
        if (slot_match(&s_block[i], cp, len)) return true;
    }
    return false;
}

/* ── ③ 最近提交短时上提（环形覆盖最旧） ────────────────────────────────── */
static adopt_slot_t s_recent[RECENT_SLOTS];
static int s_recent_pos = 0;

void adopt_note_commit(const uint16_t *cp, uint8_t len)
{
    if (cp == 0 || len < 1 || len > RECENT_CP) return;
    // 已在队列则前移到最新位，避免重复条目占两槽。
    int drop = -1;
    for (int i = 0; i < RECENT_SLOTS; i++) {
        if (slot_match(&s_recent[i], cp, len)) { drop = i; break; }
    }
    if (drop >= 0) {
        adopt_slot_t t = s_recent[drop];
        for (int i = drop; i < RECENT_SLOTS - 1; i++) s_recent[i] = s_recent[i + 1];
        s_recent[RECENT_SLOTS - 1] = t;
        return;
    }
    adopt_slot_t *s = &s_recent[s_recent_pos];
    s_recent_pos = (s_recent_pos + 1) % RECENT_SLOTS;
    s->used = true;
    s->len = len;
    s->key = adopt_seq_key(cp, len);
    memcpy(s->cp, cp, len * sizeof(uint16_t));
}

bool adopt_is_recent(const uint16_t *cp, uint8_t len)
{
    if (cp == 0 || len < 1) return false;
    for (int i = 0; i < RECENT_SLOTS; i++) {
        if (slot_match(&s_recent[i], cp, len)) return true;
    }
    return false;
}

/* ── ② 候选稳定性（旧/当前双缓冲） ────────────────────────────────────── */
static adopt_slot_t s_stab_old[STAB_SLOTS];
static int          s_stab_old_n = 0;
static adopt_slot_t s_stab_cur[STAB_SLOTS];
static int          s_stab_cur_n = 0;

void adopt_stab_mark(const uint16_t *cp, uint8_t len, bool *hit)
{
    if (hit) *hit = false;
    if (cp == 0 || len < 1) return;
    for (int i = 0; i < s_stab_old_n; i++) {
        if (slot_match(&s_stab_old[i], cp, len)) { if (hit) *hit = true; return; }
    }
}

void adopt_stab_snapshot_begin(void)
{
    s_stab_cur_n = 0;
}

void adopt_stab_snapshot_add(const uint16_t *cp, uint8_t len)
{
    if (cp == 0 || len < 1 || s_stab_cur_n >= STAB_SLOTS) return;
    // 去重：同一屏内不重复记同一候选。
    for (int i = 0; i < s_stab_cur_n; i++) {
        if (slot_match(&s_stab_cur[i], cp, len)) return;
    }
    adopt_slot_t *s = &s_stab_cur[s_stab_cur_n++];
    s->used = true;
    s->len = len;
    s->key = adopt_seq_key(cp, len);
    memcpy(s->cp, cp, len * sizeof(uint16_t));
}

void adopt_stab_snapshot_commit(void)
{
    memcpy(s_stab_old, s_stab_cur, s_stab_cur_n * sizeof(adopt_slot_t));
    s_stab_old_n = s_stab_cur_n;
}

/* ── ④ 文档级上下文：尾部 CJK 相邻字对频次表 ──────────────────────────── */
typedef struct {
    uint32_t pair;
    uint8_t  cnt;
    bool     used;
} ctx_slot_t;

static ctx_slot_t s_ctx[CTX_SLOTS];

static inline bool ctx_is_han(uint32_t cp)
{
    return cp >= 0x4E00 && cp <= 0x9FFF;
}

static uint32_t ctx_pair_key(uint16_t a, uint16_t b)
{
    return ((uint32_t)a << 16) | b;
}

static int ctx_find(uint32_t pair, bool create)
{
    uint32_t h = pair % CTX_SLOTS;
    for (int probe = 0; probe < CTX_SLOTS; probe++) {
        int i = (h + probe) % CTX_SLOTS;
        if (!s_ctx[i].used) {
            if (create) return i;
            return -1;
        }
        if (s_ctx[i].pair == pair) return i;
    }
    return -1;
}

void adopt_context_sync(const uint32_t *buf, int len, int caret)
{
    memset(s_ctx, 0, sizeof(s_ctx));
    if (buf == 0 || len <= 0 || caret <= 0) return;

    uint16_t tail[CTX_TAIL];
    int tn = 0;
    int start = caret - 1;
    for (int i = start; i >= 0 && tn < CTX_TAIL; i--) {
        if (ctx_is_han(buf[i])) tail[tn++] = (uint16_t)buf[i];
    }
    // tail[0] 为最近字，反转为正序便于取相邻对。
    for (int i = 0, j = tn - 1; i < j; i++, j--) {
        uint16_t t = tail[i]; tail[i] = tail[j]; tail[j] = t;
    }
    for (int i = 0; i + 1 < tn; i++) {
        uint32_t pair = ctx_pair_key(tail[i], tail[i + 1]);
        int k = ctx_find(pair, true);
        if (k < 0) continue;
        s_ctx[k].used = true;
        s_ctx[k].pair = pair;
        if (s_ctx[k].cnt < 255) s_ctx[k].cnt++;
    }
}

bool adopt_ctx_hit(const uint16_t *cp, uint8_t len)
{
    if (cp == 0 || len < 2) return false;
    for (int i = 0; i + 1 < len; i++) {
        uint32_t pair = ctx_pair_key(cp[i], cp[i + 1]);
        if (ctx_find(pair, false) >= 0) return true;
    }
    return false;
}
