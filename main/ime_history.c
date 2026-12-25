#include "ime_history.h"
#include "ime_adopt.h"
#include "nvs_async.h"

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "time_sync.h"
#include <string.h>

static const char *TAG = "ime_hist";

#define NVS_NS      "imehist"
#define KEY_BLOB    "hist"
#define BLOB_VERSION 3
#define COUNT_MAX   255

/* 序列化缓冲大小（hist_init / 异步落盘共用，必须定义在使用之前） */
#define HIST_BUF_MAX (2 + 2 + HIST_MAX * (2 + 1 + HIST_PY_MAX + 2 * HIST_WORD_MAX + 4))
#define EN_BUF_MAX   (2 + 2 + EN_HIST_MAX * (1 + 1 + 4 + EN_HIST_WORD_MAX))

typedef struct {
    uint16_t cp[HIST_WORD_MAX];
    char     py[HIST_PY_MAX];   // 空串=纯计数上提，不参与候选检索
    uint32_t last;              // 最近使用 epoch 秒；0=未对时记录，不参与衰减
    uint8_t  len;
    uint8_t  count;
} hist_entry_t;

static hist_entry_t s_hist[HIST_MAX];
static int  s_n = 0;
static bool s_dirty = false;
static int  s_records_since_flush = 0;

/* 自造词（py 非空、可被拼音检索）内部下标索引：候选循环按序号 O(1) 定位，
   不再每条线性扫整张学习表。init/learn/delete 后重建。 */
static int s_user_idx[HIST_MAX];
static int s_user_n = 0;
static void rebuild_user_index(void);

/* 连续上屏中文链（最近 CHAIN_MAX 字，尾部为最新） */
static uint16_t s_chain_cp[CHAIN_MAX];
static char     s_chain_syl[CHAIN_MAX][HIST_PY_MAX];
static int      s_chain_n = 0;

/* 英文候选本地学习表：独立键=小写 ASCII 词，不参与中文检索/自造词收录。
   复用同一套时间衰减与 NVS 持久化；单独 blob，不打乱中文表序列化布局。 */
typedef struct {
    char     word[EN_HIST_WORD_MAX + 1];
    uint32_t last;
    uint8_t  count;
} en_hist_entry_t;

static en_hist_entry_t s_en[EN_HIST_MAX];
static int  s_en_n = 0;
static bool s_en_dirty = false;
static int  s_en_records = 0;
#define EN_KEY_BLOB   "hist_en"
#define EN_BLOB_VER   1
#define EN_FLUSH_EVERY 48

static void load_en_history(void);

static int find_entry(const uint16_t *cp, uint8_t len)
{
    for (int i = 0; i < s_n; i++) {
        if (s_hist[i].len != len) continue;
        if (memcmp(s_hist[i].cp, cp, len * sizeof(uint16_t)) == 0) return i;
    }
    return -1;
}

/* 动态权重：计数按距今时长每半衰期折半一次；未对时(now=0)、条目无时间戳(last=0)
   或时钟回拨时返回裸计数。权重压到不低于 1，保留条目可被再次选中回升。 */
static uint8_t weight_of(int i)
{
    uint32_t now = time_sync_now();
    uint8_t c = s_hist[i].count;
    if (now == 0 || s_hist[i].last == 0 || now < s_hist[i].last) return c;
    uint32_t half = (uint32_t)HIST_DECAY_HALF_DAYS * 86400UL;
    uint32_t age_sec = now - s_hist[i].last;
    if (age_sec < half) return c;
    int halves = (int)(age_sec / half);
    if (halves > HIST_DECAY_MAX_SHIFT) halves = HIST_DECAY_MAX_SHIFT;
    uint16_t w = (uint16_t)c >> halves;
    return w < 1 ? 1 : (uint8_t)w;
}

/* 容量满：淘汰动态权重最低者；权重并列时优先淘汰纯计数冷条目（py 为空、
   仅作排序上提），保住带拼音、可被检索的个人自造词。 */
static int evict_slot(void)
{
    int victim = 0;
    for (int k = 1; k < s_n; k++) {
        int wk = weight_of(k), wv = weight_of(victim);
        bool phrase_k = s_hist[k].py[0] != '\0';
        bool phrase_v = s_hist[victim].py[0] != '\0';
        if (wk < wv || (wk == wv && !phrase_k && phrase_v)) victim = k;
    }
    return victim;
}

/* D365：只记脏，不在按键路径上排落盘。落盘时机交给主循环「停手 1.5s」
   （main.c 空闲分支调 hist_flush）和删词/退页这类显式操作，打字过程中一次
   flash 写都不做——学习表丢几条只影响候选排序，不值得拿输入跟手度去换。 */
static void bump_dirty(void)
{
    s_dirty = true;
    if (s_records_since_flush < 0x7fffffff) s_records_since_flush++;
}

void hist_init(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) { ESP_LOGW(TAG, "init: nvs_open fail"); return; }

    size_t blob_len = 0;
    if (nvs_get_blob(h, KEY_BLOB, NULL, &blob_len) != ESP_OK || blob_len == 0) {
        ESP_LOGW(TAG, "init: no blob (len=%u)", (unsigned)blob_len);
        nvs_close(h);
        return;
    }
    /* D365：读缓冲改临时分配（PSRAM 优先）。原来 6KB 是 static，常驻内部 RAM，
       而内部堆总共才 20KB 上下——这块只在开机读一次，没必要占着。 */
    uint8_t *buf = heap_caps_malloc(HIST_BUF_MAX, MALLOC_CAP_SPIRAM);
    if (!buf) buf = heap_caps_malloc(HIST_BUF_MAX, MALLOC_CAP_INTERNAL);
    if (!buf) {
        ESP_LOGW(TAG, "init: alloc %u fail", (unsigned)HIST_BUF_MAX);
        nvs_close(h);
        return;
    }
    if (blob_len > HIST_BUF_MAX) {
        ESP_LOGW(TAG, "init: blob_len %u > %u", (unsigned)blob_len, (unsigned)HIST_BUF_MAX);
        nvs_close(h);
        heap_caps_free(buf);
        return;
    }
    if (nvs_get_blob(h, KEY_BLOB, buf, &blob_len) != ESP_OK) {
        ESP_LOGW(TAG, "init: read fail");
        nvs_close(h);
        heap_caps_free(buf);
        return;
    }
    nvs_close(h);

    int pos = 0;
    if (pos + 4 > (int)blob_len) goto done;
    int version = buf[pos] | (buf[pos + 1] << 8);
    int n = buf[pos + 2] | (buf[pos + 3] << 8);
    pos += 4;
    if (version != BLOB_VERSION || n > HIST_MAX) goto done;

    for (int i = 0; i < n; i++) {
        if (pos + 3 > (int)blob_len) break;
        uint8_t elen = buf[pos++];
        uint8_t ecnt = buf[pos++];
        uint8_t pylen = buf[pos++];
        if (elen < 1 || elen > HIST_WORD_MAX || pylen >= HIST_PY_MAX ||
            pos + pylen + elen * 2 + 4 > (int)blob_len) break;
        char py[HIST_PY_MAX] = {0};
        memcpy(py, buf + pos, pylen);
        pos += pylen;
        uint16_t cp[HIST_WORD_MAX];
        for (int k = 0; k < elen; k++) {
            cp[k] = buf[pos] | (buf[pos + 1] << 8);
            pos += 2;
        }
        uint32_t last = (uint32_t)buf[pos] | ((uint32_t)buf[pos + 1] << 8) |
                        ((uint32_t)buf[pos + 2] << 16) | ((uint32_t)buf[pos + 3] << 24);
        pos += 4;
        s_hist[s_n].len = elen;
        s_hist[s_n].count = ecnt;
        s_hist[s_n].last = last;
        memcpy(s_hist[s_n].cp, cp, elen * sizeof(uint16_t));
        memcpy(s_hist[s_n].py, py, pylen);
        s_hist[s_n].py[pylen] = '\0';
        s_n++;
    }
    ESP_LOGI(TAG, "loaded %d history entries", s_n);
    rebuild_user_index();
done:
    heap_caps_free(buf);
    load_en_history();
}

void hist_record(const uint16_t *cp, uint8_t len)
{
    if (cp == 0 || len < 1 || len > HIST_WORD_MAX) return;

    uint32_t now = time_sync_now();
    int i = find_entry(cp, len);
    if (i >= 0) {
        if (s_hist[i].count < COUNT_MAX) s_hist[i].count++;
        s_hist[i].last = now;
    } else {
        i = (s_n < HIST_MAX) ? s_n++ : evict_slot();
        s_hist[i].len = len;
        s_hist[i].count = 1;
        s_hist[i].last = now;
        s_hist[i].py[0] = '\0';
        memcpy(s_hist[i].cp, cp, len * sizeof(uint16_t));
    }
    bump_dirty();
}

void hist_learn(const uint16_t *cp, uint8_t len, const char *py)
{
    if (cp == 0 || len < 2 || len > HIST_WORD_MAX || py == 0 || py[0] == '\0') return;
    if (adopt_is_blocked(cp, len)) return;   // ① 被删多字词本次会话内不再自动收录

    uint32_t now = time_sync_now();
    int i = find_entry(cp, len);
    if (i >= 0) {
        if (s_hist[i].count < COUNT_MAX) s_hist[i].count++;
        s_hist[i].last = now;
        if (s_hist[i].py[0] == '\0') {
            strncpy(s_hist[i].py, py, HIST_PY_MAX - 1);
            s_hist[i].py[HIST_PY_MAX - 1] = '\0';
        }
    } else {
        i = (s_n < HIST_MAX) ? s_n++ : evict_slot();
        s_hist[i].len = len;
        s_hist[i].count = 1;
        s_hist[i].last = now;
        memcpy(s_hist[i].cp, cp, len * sizeof(uint16_t));
        strncpy(s_hist[i].py, py, HIST_PY_MAX - 1);
        s_hist[i].py[HIST_PY_MAX - 1] = '\0';
    }
    rebuild_user_index();
    bump_dirty();
}

uint8_t hist_count(const uint16_t *cp, uint8_t len)
{
    int i = find_entry(cp, len);
    return i >= 0 ? weight_of(i) : 0;
}

/* ── D365 异步落盘 ────────────────────────────────────────────────────────
 * 表满 200 条时中文 blob 约 4–5KB，NVS 写一次要几十毫秒（跨页，可能带擦除/GC）。
 * 原来每 6 次选中就同步写一次，而单字上屏会连发 hist_record + hist_learn×2..3
 * 共 4 次 bump——等于每打一个字就把整张表重写一遍，打字路被 flash 写反复打断，
 * 表现为"按空格上屏卡一下"。并且表越大写得越久，所以体感是"用久了变慢"。
 * 现在：主任务只做序列化（µs 级），NVS 写交给 nvs_wr 任务；双缓冲保证
 * 上一块还在写时新改动攒到另一块，不会同时写同一块。 */

typedef struct {
    uint8_t *cn;
    int      cn_len;
    uint8_t *en;
    int      en_len;
} ime_snap_t;

static ime_snap_t  s_snap[2];
static int         s_snap_w = 0;          /* 主任务当前可写的槽 */
static ime_snap_t *s_snap_flight = NULL;  /* nvs_wr 正在写的槽 */
static bool        s_inflight = false;
static bool        s_buf_tried = false;   /* 分配只尝试一次，失败就永久走同步兜底 */

static int serialize_cn(uint8_t *buf)
{
    int pos = 0;
    buf[pos++] = BLOB_VERSION & 0xff;
    buf[pos++] = (BLOB_VERSION >> 8) & 0xff;
    buf[pos++] = s_n & 0xff;
    buf[pos++] = (s_n >> 8) & 0xff;
    for (int i = 0; i < s_n; i++) {
        uint8_t pylen = (uint8_t)strlen(s_hist[i].py);
        buf[pos++] = s_hist[i].len;
        buf[pos++] = s_hist[i].count;
        buf[pos++] = pylen;
        memcpy(buf + pos, s_hist[i].py, pylen);
        pos += pylen;
        for (int k = 0; k < s_hist[i].len; k++) {
            uint16_t c = s_hist[i].cp[k];
            buf[pos++] = c & 0xff;
            buf[pos++] = (c >> 8) & 0xff;
        }
        uint32_t last = s_hist[i].last;
        buf[pos++] = last & 0xff;
        buf[pos++] = (last >> 8) & 0xff;
        buf[pos++] = (last >> 16) & 0xff;
        buf[pos++] = (last >> 24) & 0xff;
    }
    return pos;
}

static int serialize_en(uint8_t *buf)
{
    int pos = 0;
    buf[pos++] = EN_BLOB_VER & 0xff;
    buf[pos++] = (EN_BLOB_VER >> 8) & 0xff;
    buf[pos++] = s_en_n & 0xff;
    buf[pos++] = (s_en_n >> 8) & 0xff;
    for (int i = 0; i < s_en_n; i++) {
        uint8_t wlen = (uint8_t)strlen(s_en[i].word);
        buf[pos++] = wlen;
        buf[pos++] = s_en[i].count;
        uint32_t last = s_en[i].last;
        buf[pos++] = last & 0xff;
        buf[pos++] = (last >> 8) & 0xff;
        buf[pos++] = (last >> 16) & 0xff;
        buf[pos++] = (last >> 24) & 0xff;
        memcpy(buf + pos, s_en[i].word, wlen);
        pos += wlen;
    }
    return pos;
}

/* 跑在 nvs_wr 任务（内部 RAM 栈，优先级 2）上，只做 NVS 写。 */
static void ime_save_task(void)
{
    ime_snap_t *s = s_snap_flight;
    if (s) {
        nvs_handle_t h;
        if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
            ESP_LOGW(TAG, "async nvs open rw failed");
        } else {
            if (s->cn_len > 0 && nvs_set_blob(h, KEY_BLOB, s->cn, s->cn_len) != ESP_OK)
                ESP_LOGW(TAG, "async set blob failed");
            if (s->en_len > 0 && nvs_set_blob(h, EN_KEY_BLOB, s->en, s->en_len) != ESP_OK)
                ESP_LOGW(TAG, "async set en blob failed");
            nvs_commit(h);
            nvs_close(h);
        }
    }
    s_inflight = false;
}

/* 缓冲分配失败时的兜底：老路径，主任务同步写（临时分配，不常驻内部 RAM）。 */
static void hist_write_sync(void)
{
    if (s_dirty) {
        uint8_t *buf = heap_caps_malloc(HIST_BUF_MAX, MALLOC_CAP_SPIRAM);
        if (!buf) buf = heap_caps_malloc(HIST_BUF_MAX, MALLOC_CAP_INTERNAL);
        if (!buf) {
            ESP_LOGW(TAG, "sync save skipped: no buffer");
        } else {
            int n = serialize_cn(buf);
            nvs_handle_t h;
            if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
                ESP_LOGW(TAG, "nvs open rw failed");
            } else {
                if (nvs_set_blob(h, KEY_BLOB, buf, n) != ESP_OK) {
                    ESP_LOGW(TAG, "nvs set blob failed");
                } else {
                    nvs_commit(h);
                    s_dirty = false;
                    s_records_since_flush = 0;
                }
                nvs_close(h);
            }
            heap_caps_free(buf);
        }
    }
    if (s_en_dirty) {
        uint8_t *buf = heap_caps_malloc(EN_BUF_MAX, MALLOC_CAP_SPIRAM);
        if (!buf) buf = heap_caps_malloc(EN_BUF_MAX, MALLOC_CAP_INTERNAL);
        if (!buf) {
            ESP_LOGW(TAG, "sync en save skipped: no buffer");
            return;
        }
        int n = serialize_en(buf);
        nvs_handle_t h;
        if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
            ESP_LOGW(TAG, "nvs open rw failed (en)");
            heap_caps_free(buf);
            return;
        }
        if (nvs_set_blob(h, EN_KEY_BLOB, buf, n) != ESP_OK) {
            ESP_LOGW(TAG, "nvs set en blob failed");
        } else {
            nvs_commit(h);
            s_en_dirty = false;
            s_en_records = 0;
        }
        nvs_close(h);
        heap_caps_free(buf);
    }
}

void hist_flush(void)
{
    if (!s_dirty && !s_en_dirty) return;
    /* 已有一份快照在写：数据没丢（那份还是最新），等它写完下一轮再排。 */
    if (s_inflight) return;

    if (!s_buf_tried) {
        s_buf_tried = true;
        s_snap[0].cn = heap_caps_malloc(HIST_BUF_MAX, MALLOC_CAP_SPIRAM);
        s_snap[0].en = heap_caps_malloc(EN_BUF_MAX, MALLOC_CAP_SPIRAM);
        s_snap[1].cn = heap_caps_malloc(HIST_BUF_MAX, MALLOC_CAP_SPIRAM);
        s_snap[1].en = heap_caps_malloc(EN_BUF_MAX, MALLOC_CAP_SPIRAM);
        if (!s_snap[0].cn || !s_snap[0].en || !s_snap[1].cn || !s_snap[1].en) {
            heap_caps_free(s_snap[0].cn);
            heap_caps_free(s_snap[0].en);
            heap_caps_free(s_snap[1].cn);
            heap_caps_free(s_snap[1].en);
            s_snap[0].cn = s_snap[0].en = s_snap[1].cn = s_snap[1].en = NULL;
        }
    }
    if (!s_snap[0].cn) {
        hist_write_sync();
        return;
    }

    ime_snap_t *s = &s_snap[s_snap_w];
    s->cn_len = s_dirty ? serialize_cn(s->cn) : 0;
    s->en_len = s_en_dirty ? serialize_en(s->en) : 0;
    if (s->cn_len == 0 && s->en_len == 0) return;

    /* 快照已冻结，主任务这边清标记，之后的改动攒到下一轮。 */
    s_dirty = false;
    s_records_since_flush = 0;
    s_en_dirty = false;
    s_en_records = 0;

    s_snap_flight = s;
    s_inflight = true;
    if (nvs_async_post(ime_save_task)) {
        s_snap_w ^= 1;
    } else {
        /* 队列满/任务没起来：退回同步写，别把学习数据丢了。 */
        s_inflight = false;
        s_snap_flight = NULL;
        s_dirty = (s->cn_len > 0);
        s_en_dirty = (s->en_len > 0);
        hist_write_sync();
    }
}

void hist_push_char(uint16_t cp, const char *syl)
{
    if (syl == 0 || syl[0] == '\0') {
        hist_reset_chain();
        return;
    }
    if (s_chain_n == CHAIN_MAX) {
        for (int i = 1; i < CHAIN_MAX; i++) {
            s_chain_cp[i - 1] = s_chain_cp[i];
            strcpy(s_chain_syl[i - 1], s_chain_syl[i]);
        }
        s_chain_n--;
    }
    s_chain_cp[s_chain_n] = cp;
    strncpy(s_chain_syl[s_chain_n], syl, HIST_PY_MAX - 1);
    s_chain_syl[s_chain_n][HIST_PY_MAX - 1] = '\0';
    s_chain_n++;

    // 滑动窗口：末尾 2、3、4 字词分别收录
    for (int wl = 2; wl <= CHAIN_MAX && wl <= s_chain_n; wl++) {
        int start = s_chain_n - wl;
        char py[HIST_PY_MAX];
        py[0] = '\0';
        uint16_t wcp[HIST_WORD_MAX];
        bool ok = true;
        for (int k = 0; k < wl; k++) {
            wcp[k] = s_chain_cp[start + k];
            if (strlen(py) + strlen(s_chain_syl[start + k]) >= HIST_PY_MAX - 1) { ok = false; break; }
            strcat(py, s_chain_syl[start + k]);
        }
        if (ok) hist_learn(wcp, (uint8_t)wl, py);
    }
}

void hist_reset_chain(void)
{
    s_chain_n = 0;
}

uint16_t hist_prev_cp(void)
{
    return s_chain_n > 0 ? s_chain_cp[s_chain_n - 1] : 0;
}

static void rebuild_user_index(void)
{
    s_user_n = 0;
    for (int k = 0; k < s_n; k++) {
        if (s_hist[k].py[0] != '\0') {
            s_user_idx[s_user_n++] = k;
        }
    }
}

int hist_user_count(void)
{
    return s_user_n;
}

static int user_slot(int i)
{
    return (i >= 0 && i < s_user_n) ? s_user_idx[i] : -1;
}

const uint16_t *hist_user_cp(int i, uint8_t *len)
{
    int k = user_slot(i);
    if (k < 0) { if (len) *len = 0; return 0; }
    if (len) *len = s_hist[k].len;
    return s_hist[k].cp;
}

const char *hist_user_py(int i)
{
    int k = user_slot(i);
    return k < 0 ? "" : s_hist[k].py;
}

uint8_t hist_user_cnt(int i)
{
    int k = user_slot(i);
    return k < 0 ? 0 : weight_of(k);
}

/* 一次定位自造词条目并取全字段（cp/len/py/权重），避免候选循环里反复 user_slot 线性扫表。
   返回内部 slot；越界返回 -1，出参置空。 */
int hist_user_get(int i, const uint16_t **cp, uint8_t *len, const char **py, uint8_t *cnt)
{
    int k = user_slot(i);
    if (k < 0) {
        if (cp) *cp = 0;
        if (len) *len = 0;
        if (py) *py = "";
        if (cnt) *cnt = 0;
        return -1;
    }
    if (cp) *cp = s_hist[k].cp;
    if (len) *len = s_hist[k].len;
    if (py) *py = s_hist[k].py;
    if (cnt) *cnt = weight_of(k);
    return k;
}

void hist_user_delete(int idx)
{
    int k = user_slot(idx);
    if (k < 0) return;
    adopt_block_delete(s_hist[k].cp, s_hist[k].len);   // ① 记入防回学名单
    for (int i = k; i < s_n - 1; i++) s_hist[i] = s_hist[i + 1];
    s_n--;
    memset(&s_hist[s_n], 0, sizeof(hist_entry_t));
    rebuild_user_index();
    bump_dirty();
    hist_flush();
}

/* ── 英文候选本地学习 ─────────────────────────────────────────────────────── */

static int find_en(const char *w)
{
    for (int i = 0; i < s_en_n; i++)
        if (strcmp(s_en[i].word, w) == 0) return i;
    return -1;
}

/* 与中文表同一套半衰期衰减；未对时/无时间戳/时钟回拨返回裸计数。 */
static uint8_t weight_en(int i)
{
    uint32_t now = time_sync_now();
    uint8_t c = s_en[i].count;
    if (now == 0 || s_en[i].last == 0 || now < s_en[i].last) return c;
    uint32_t half = (uint32_t)HIST_DECAY_HALF_DAYS * 86400UL;
    uint32_t age_sec = now - s_en[i].last;
    if (age_sec < half) return c;
    int halves = (int)(age_sec / half);
    if (halves > HIST_DECAY_MAX_SHIFT) halves = HIST_DECAY_MAX_SHIFT;
    uint16_t w = (uint16_t)c >> halves;
    return w < 1 ? 1 : (uint8_t)w;
}

static int evict_en(void)
{
    int victim = 0;
    for (int k = 1; k < s_en_n; k++)
        if (weight_en(k) < weight_en(victim)) victim = k;
    return victim;
}

static bool en_word_valid(const char *w)
{
    if (!w || w[0] == '\0' || strlen(w) > EN_HIST_WORD_MAX) return false;
    for (const char *p = w; *p; p++) {
        if (!((*p >= 'a' && *p <= 'z') || *p == '\'' || *p == '-')) return false;
    }
    return true;
}

void hist_record_en(const char *word)
{
    if (!en_word_valid(word)) return;

    uint32_t now = time_sync_now();
    int i = find_en(word);
    if (i >= 0) {
        if (s_en[i].count < COUNT_MAX) s_en[i].count++;
        s_en[i].last = now;
    } else {
        i = (s_en_n < EN_HIST_MAX) ? s_en_n++ : evict_en();
        s_en[i].count = 1;
        s_en[i].last = now;
        strncpy(s_en[i].word, word, EN_HIST_WORD_MAX);
        s_en[i].word[EN_HIST_WORD_MAX] = '\0';
    }
    s_en_dirty = true;
    if (s_en_records < 0x7fffffff) s_en_records++;   /* D365：同上，不在按键路径落盘 */
}

uint8_t hist_count_en(const char *word)
{
    if (!en_word_valid(word)) return 0;
    int i = find_en(word);
    return i >= 0 ? weight_en(i) : 0;
}

/* D365：flush_en 已并入 hist_flush 的统一异步落盘，见文件上部。 */

static void load_en_history(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) return;

    size_t blob_len = 0;
    if (nvs_get_blob(h, EN_KEY_BLOB, NULL, &blob_len) != ESP_OK || blob_len == 0) {
        nvs_close(h);
        return;
    }
    static uint8_t buf[2 + 2 + EN_HIST_MAX * (1 + 1 + 4 + EN_HIST_WORD_MAX)];
    if (blob_len > sizeof(buf)) { nvs_close(h); return; }
    if (nvs_get_blob(h, EN_KEY_BLOB, buf, &blob_len) != ESP_OK) {
        nvs_close(h);
        return;
    }
    nvs_close(h);

    int pos = 0;
    if (pos + 4 > (int)blob_len) return;
    int version = buf[pos] | (buf[pos + 1] << 8);
    int n = buf[pos + 2] | (buf[pos + 3] << 8);
    pos += 4;
    if (version != EN_BLOB_VER || n > EN_HIST_MAX) return;

    for (int i = 0; i < n; i++) {
        if (pos + 6 > (int)blob_len) break;
        uint8_t wlen = buf[pos++];
        uint8_t ecnt = buf[pos++];
        uint32_t last = (uint32_t)buf[pos] | ((uint32_t)buf[pos + 1] << 8) |
                        ((uint32_t)buf[pos + 2] << 16) | ((uint32_t)buf[pos + 3] << 24);
        pos += 4;
        if (wlen < 1 || wlen > EN_HIST_WORD_MAX ||
            pos + wlen > (int)blob_len) break;
        memcpy(s_en[s_en_n].word, buf + pos, wlen);
        s_en[s_en_n].word[wlen] = '\0';
        pos += wlen;
        s_en[s_en_n].count = ecnt;
        s_en[s_en_n].last = last;
        s_en_n++;
    }
    ESP_LOGI(TAG, "loaded %d english history entries", s_en_n);
}
