#include "ime.h"
#include "dict.h"
#include "dict_sd.h"
#include "font_cjk16x24.h"
#include "poly_pinyin.h"
#include "ime_history.h"
#include "ime_adopt.h"
#include "settings_store.h"
#include <string.h>
#include <ctype.h>
#include <stdio.h>
#include "esp_log.h"

static const char *TAG = "ime";

/* cjk16_py 为合法无声调音节全集（400 个，按字母序排列）；音节合法性以它为准。
   py_index_of 返回音节下标（进 cjk16_py 取音节串），未收录返回 -1。 */
static int py_index_of(const char *s)
{
    int lo = 0, hi = CJK16_PY_COUNT;
    while (lo < hi) {
        int mid = (lo + hi) >> 1;
        int c = strcmp(cjk16_py[mid], s);
        if (c < 0) lo = mid + 1;
        else if (c > 0) hi = mid;
        else return mid;
    }
    return -1;
}

static bool syllable_valid(const char *s) { return py_index_of(s) >= 0; }

/* D348：给定一个汉字码位，返回它主读音的首字母（小写）；不在字库或没有拼音返回 0。
   书架拼音检索用——复用字库自带的 cjk16_pyid，不额外背表。
   cjk16_cp 按码位升序，直接二分。 */
char py_initial_cp(uint32_t cp)
{
    if (cp < 0x80) {
        if (cp >= 'a' && cp <= 'z') return (char)cp;
        if (cp >= 'A' && cp <= 'Z') return (char)(cp - 'A' + 'a');
        return 0;
    }
    if (cp > 0xFFFF) return 0;
    int lo = 0, hi = CJK16_COUNT - 1;
    while (lo <= hi) {
        const int mid = (lo + hi) >> 1;
        const uint16_t v = cjk16_cp[mid];
        if (v == (uint16_t)cp) {
            const uint16_t pid = cjk16_pyid[mid];
            if (pid >= CJK16_PY_COUNT) return 0;
            const char *syl = cjk16_py[pid];
            return (syl && syl[0] >= 'a' && syl[0] <= 'z') ? syl[0] : 0;
        }
        if (v < (uint16_t)cp) lo = mid + 1; else hi = mid - 1;
    }
    return 0;
}

/* D355：完整音节。同一个二分，只是把整个音节抄出去。 */
int py_syl_cp(uint32_t cp, char *out, int cap)
{
    if (!out || cap < 2) return 0;
    out[0] = '\0';
    if (cp < 0x80) {
        if ((cp >= '0' && cp <= '9') || (cp >= 'a' && cp <= 'z')) {
            out[0] = (char)cp;
        } else if (cp >= 'A' && cp <= 'Z') {
            out[0] = (char)(cp - 'A' + 'a');
        } else {
            return 0;
        }
        out[1] = '\0';
        return 1;
    }
    if (cp > 0xFFFF) return 0;
    int lo = 0, hi = CJK16_COUNT - 1;
    while (lo <= hi) {
        const int mid = (lo + hi) >> 1;
        const uint16_t v = cjk16_cp[mid];
        if (v == (uint16_t)cp) {
            const uint16_t pid = cjk16_pyid[mid];
            if (pid >= CJK16_PY_COUNT) return 0;
            const char *syl = cjk16_py[pid];
            if (!syl) return 0;
            int l = 0;
            while (syl[l] && l < cap - 1) { out[l] = syl[l]; l++; }
            out[l] = '\0';
            return l;
        }
        if (v < (uint16_t)cp) lo = mid + 1; else hi = mid - 1;
    }
    return 0;
}

/* 模糊音归一：平翘舌 zh/ch/sh 归 z/c/s；n/l/r 同归 l；f/h 同归 f；
   前后鼻音 ing→in、eng→en（an/ang 不并）。归一后等价音节得到同一键，
   用于声母/韵母混淆时的词组容错；单字链路不走此归一。 */
static void fuzzy_norm_syl(const char *s, char *out, size_t outsz)
{
    int o = 0;
    if (s[0] == 'z' && s[1] == 'h')      { out[o++] = 'z'; s += 2; }
    else if (s[0] == 'c' && s[1] == 'h') { out[o++] = 'c'; s += 2; }
    else if (s[0] == 's' && s[1] == 'h') { out[o++] = 's'; s += 2; }
    else if (s[0] == 'n' || s[0] == 'l' || s[0] == 'r') { out[o++] = 'l'; s += 1; }
    else if (s[0] == 'f' || s[0] == 'h') { out[o++] = 'f'; s += 1; }
    else                                 { out[o++] = s[0]; s += 1; }
    while (*s && o + 1 < (int)outsz) out[o++] = *s++;
    out[o] = '\0';
    int n = o;
    if (n >= 3 && strcmp(out + n - 3, "ing") == 0) out[n - 1] = '\0';
    else if (n >= 3 && strcmp(out + n - 3, "eng") == 0) out[n - 1] = '\0';
}

/* 求音节 syl 的模糊等价音节下标集合（含自身），写入 pids，返回个数。 */
static int fuzzy_equiv_pids(const char *syl, int *pids, int maxn)
{
    char key[16];
    fuzzy_norm_syl(syl, key, sizeof(key));
    int n = 0;
    for (int i = 0; i < CJK16_PY_COUNT && n < maxn; i++) {
        char k2[16];
        fuzzy_norm_syl(cjk16_py[i], k2, sizeof(k2));
        if (strcmp(key, k2) == 0) pids[n++] = i;
    }
    return n;
}

/* 同梯队内排序：先看梯队（精确词不会被前缀词挤后），再按本地学习命中次数多者在前；
   其次最近提交短时上提；再按 bigram 搭配档（强先于弱先于无）；档相同按弱上提（稳定/上下文命中）；
   同档内整词优先于单字；最后按静态 rank（小=常用）。bigram/弱上提不压过本地学习与刚提交。 */
static bool cand_before(const ime_cand_t *a, const ime_cand_t *b)
{
    if (a->tier != b->tier) return a->tier < b->tier;
    if (a->hcnt != b->hcnt) return a->hcnt > b->hcnt;
    if (a->recent != b->recent) return a->recent > b->recent;
    if (a->bg != b->bg) return a->bg < b->bg;
    if (a->weak != b->weak) return a->weak > b->weak;
    if (a->is_word != b->is_word) return a->is_word;
    return a->rank < b->rank;
}

/* 取候选首字码位：单字取自身；词组取首字（bigram 按上文→词首字搭配）。 */
static uint16_t cand_head_cp(const ime_cand_t *c)
{
    if (!c->is_word) return (uint16_t)c->cp;
    if (c->is_user) return c->ucp[0];
    dict_word_t w;
    if (c->src == SRC_SD) sd_dict_cn_at(c->word_id, &w);   /* SD 词必须查 SD 表，否则首字错位 */
    else                  dict_cn_at(c->word_id, &w);
    return w.cp[0];
}

/* 取候选完整码位序列到 out，返回字数；供稳定性/最近提交/上下文比对。
   序列缓冲按 HIST_WORD_MAX 计，超长词截断到前 HIST_WORD_MAX 字（仅用于比对键）。 */
static int cand_seq(const ime_cand_t *c, uint16_t *out)
{
    if (!c->is_word) { out[0] = (uint16_t)c->cp; return 1; }
    if (c->is_user) {
        memcpy(out, c->ucp, c->ulen * sizeof(uint16_t));
        return c->ulen;
    }
    dict_word_t w;
    if (c->src == SRC_SD) sd_dict_cn_at(c->word_id, &w);
    else                  dict_cn_at(c->word_id, &w);
    int l = w.len;
    if (l > HIST_WORD_MAX) l = HIST_WORD_MAX;
    memcpy(out, w.cp, l * sizeof(uint16_t));
    return l;
}

/* 收集定型后统一回填 ③最近提交 / ②稳定 / ④上下文 标记，并把当前屏写入稳定性快照。 */
static void adopt_refresh_marks(ime_t *im)
{
    adopt_stab_snapshot_begin();
    for (int i = 0; i < im->cand_n; i++) {
        ime_cand_t *c = &im->cand[i];
        if (c->is_en) { c->recent = 0; c->weak = 0; continue; }
        uint16_t seq[HIST_WORD_MAX];
        uint8_t len = (uint8_t)cand_seq(c, seq);
        bool stab = false;
        adopt_stab_mark(seq, len, &stab);
        bool ctx = adopt_ctx_hit(seq, len);
        c->recent = adopt_is_recent(seq, len) ? 1 : 0;
        c->weak = (stab || ctx) ? 1 : 0;
        adopt_stab_snapshot_add(seq, len);
    }
    adopt_stab_snapshot_commit();
}

/* 段内候选按上文末字 prev_cp 算 bigram 搭配档；无上文则全部记为无搭配(2)。 */
static void fill_bigram(ime_t *im, int lo, int hi)
{
    uint16_t prev = im->prev_cp;
    for (int i = lo; i < hi; i++) {
        im->cand[i].bg = prev ? dict_bigram_tier(prev, cand_head_cp(&im->cand[i])) : 2;
    }
}

static bool cand_has_cp(const ime_t *im, const uint16_t *cp, uint8_t len);
static void sort_by_rank(ime_cand_t *a, int lo, int hi);

/* 中文静态源访问适配器：Flash 高频层与 SD 扩容层复用同一套遍历/收集逻辑。 */
typedef struct {
    int         (*count)(void);
    int         (*lower)(const char *);
    void        (*at)(int, dict_word_t *);
    const char *(*py)(int);
} cn_source_t;

static const cn_source_t SRC_CN_FLASH = {
    dict_cn_count, dict_cn_lower_bound, dict_cn_at, dict_cn_py
};
static const cn_source_t SRC_CN_SD = {
    sd_dict_cn_count, sd_dict_cn_lower_bound, sd_dict_cn_at, sd_dict_cn_py
};

/* 简拼索引源适配器：表内按首字母串升序，第二字段是该词在拼音表里的序号，
   所以 at()/cn_idx() 都回到上面的拼音表访问器 —— 两套索引同一个 word_id 空间。 */
typedef struct {
    int         (*count)(void);
    int         (*lower)(const char *);
    void        (*at)(int, dict_word_t *);
    const char *(*py)(int);
    int         (*cn_idx)(int);
} jp_source_t;

static const jp_source_t SRC_JP_FLASH = {
    dict_jp_count, dict_jp_lower_bound, dict_jp_at, dict_jp_py, dict_jp_cn_idx
};
static const jp_source_t SRC_JP_SD = {
    sd_dict_jp_count, sd_dict_jp_lower_bound, sd_dict_jp_at, sd_dict_jp_py, sd_dict_jp_cn_idx
};

/* 英文静态源适配器：Flash T0 + SD T1。 */
typedef struct {
    int         (*count)(void);
    int         (*lower)(const char *);
    const char *(*at)(int);
    uint8_t     (*tier)(int);
} en_source_t;

static const en_source_t SRC_EN_FLASH = {
    dict_en_count, dict_en_lower_bound, dict_en_at, dict_en_tier
};
static const en_source_t SRC_EN_SD = {
    sd_dict_en_count, sd_dict_en_lower_bound, sd_dict_en_at, sd_dict_en_tier
};

/* 填一条静态词候选；与已有候选去重。返回 true=真的占用了一个席位，
   false=重复词早已在候选里（不占配额，避免白吃 IME_WORD_MAX）。 */
static bool fill_static_word(ime_t *im, uint8_t src, uint16_t id, const dict_word_t *r, uint8_t tier,
                             uint8_t used)
{
    if (cand_has_cp(im, r->cp, r->len)) return false;
    ime_cand_t *cd = &im->cand[im->cand_n];
    cd->is_word = true;
    cd->is_user = false;
    cd->cp = 0;
    cd->word_id = id;
    cd->src = src;
    cd->tier = tier;
    cd->rank = r->rank;
    cd->hcnt = hist_count(r->cp, r->len);
    cd->ulen = 0;
    cd->used = used;
    im->cand_n++;
    return true;
}

/* 按给定查询串 query 收集某源的「精确匹配词」；wcnt 为词组总席位，exact_cnt 为精确词跨源席位。
   精确匹配段与容错变体共用本函数（tier 区分），exact_cnt 传 NULL 表示不受精确席位限制。 */
static void collect_cn_exact_q(ime_t *im, const cn_source_t *s, uint8_t src,
                               int *wcnt, int *exact_cnt, uint8_t tier, const char *query)
{
    int lb = s->lower(query);
    int w_start = im->cand_n;
    for (int w = lb; w < s->count() && im->cand_n < IME_CAND_MAX && *wcnt < IME_WORD_MAX; w++) {
        if (exact_cnt && *exact_cnt >= IME_WORD_EXACT_MAX) break;
        dict_word_t r;
        s->at(w, &r);
        if (strcmp(s->py(w), query) != 0) break;
        if (!fill_static_word(im, src, (uint16_t)w, &r, tier, 0)) continue;
        (*wcnt)++;
        if (exact_cnt) (*exact_cnt)++;
    }
    fill_bigram(im, w_start, im->cand_n);
    sort_by_rank(im->cand, w_start, im->cand_n);
}

/* 收集某源的「前缀匹配词」（半截拼音联想）；精确相等的条目已被上一段收走，这里跳过。
   tier 由调用方给：两音节已齐时传 IME_TIER_PRE2（压在模糊音之前，niha→你好 首选），
   其余情况传 IME_TIER_PREFIX（垫底）。 */
static void collect_cn_pre_q(ime_t *im, const cn_source_t *s, uint8_t src,
                             int *wcnt, uint8_t tier, const char *query)
{
    size_t plen = strlen(query);
    int lb = s->lower(query);
    int w_start = im->cand_n;
    for (int w = lb; w < s->count() && im->cand_n < IME_CAND_MAX && *wcnt < IME_WORD_MAX; w++) {
        dict_word_t r;
        s->at(w, &r);
        const char *wp = s->py(w);
        if (strcmp(wp, query) == 0) continue;
        if (strncmp(wp, query, plen) != 0) break;
        if (!fill_static_word(im, src, (uint16_t)w, &r, tier, 0)) continue;
        (*wcnt)++;
    }
    fill_bigram(im, w_start, im->cand_n);
    sort_by_rank(im->cand, w_start, im->cand_n);
}

/* [D588] 收集某源的「词是输入串前缀」候选（head 词）。
   与上面的 pre_q 方向相反：pre_q 是"词比输入长"（打半截联想整词），这里是"词比输入短"，
   词拼音恰好等于输入串的前 L 个字母，打完这个词还剩一串码要继续输入。
   典型：jintiantianqi → 「今天」(py=jintian, L=7)，nihaoma → 「你好」(L=5)。
   实现：L 从 plen-1 递减，词库按 py 升序，所以 lower_bound(py[0..L)) 命中相等即该词存在，
   取最长的非空一档后就收手 —— 短档（jint/jinti）会把 IME_WORD_MAX 席位吃光，也没意义。
   每条候选记 used=L，选中后由 ime_pick 把剩余码留在会话里接着打。 */
static int collect_cn_head_q(ime_t *im, const cn_source_t *s, uint8_t src,
                             int *wcnt, uint8_t tier, const char *query)
{
    size_t plen = strlen(query);
    if (plen < 3) return 0;             // 至少留 1 个字母给后续，词本身还得 ≥2 码
    char buf[IME_PY_LEN];
    int total = 0;
    for (size_t L = plen - 1; L >= 2; L--) {
        if (L >= sizeof(buf)) continue;
        memcpy(buf, query, L);
        buf[L] = '\0';
        int lb = s->lower(buf);
        if (lb < 0 || lb >= s->count()) continue;
        if (strcmp(s->py(lb), buf) != 0) continue;
        int w_start = im->cand_n;
        int got = 0;
        for (int w = lb; w < s->count() && im->cand_n < IME_CAND_MAX && *wcnt < IME_WORD_MAX; w++) {
            dict_word_t r;
            s->at(w, &r);
            if (strcmp(s->py(w), buf) != 0) break;
            if (!fill_static_word(im, src, (uint16_t)w, &r, tier, (uint8_t)L)) continue;
            (*wcnt)++;
            got++;
        }
        if (got > 0) {
            fill_bigram(im, w_start, im->cand_n);
            sort_by_rank(im->cand, w_start, im->cand_n);
            total += got;
            break;
        }
        im->cand_n = w_start;
    }
    return total;
}

/* 收集某源的「首字母简拼」命中词：输入串与 jp 表里的首字母串精确相等。
   独立配额 IME_JP_MAX，不吃词组总席位；同码多词按 rank（常用度）取前几条。
   注意 word_id 必须用简拼记录里的 cn_idx（拼音表序号），否则候选取词会拿到别的串。 */
static void collect_jp_exact(ime_t *im, const jp_source_t *s, uint8_t src,
                             int *jcnt, const char *query)
{
    int n = s->count();
    if (n <= 0) return;
    int lb = s->lower(query);
    int w_start = im->cand_n;
    for (int w = lb; w < n && im->cand_n < IME_CAND_MAX && *jcnt < IME_JP_MAX; w++) {
        if (strcmp(s->py(w), query) != 0) break;
        int cn = s->cn_idx(w);
        if (cn < 0) break;
        dict_word_t r;
        s->at(w, &r);
        if (!fill_static_word(im, src, (uint16_t)cn, &r, IME_TIER_JP, 0)) continue;
        (*jcnt)++;
    }
    fill_bigram(im, w_start, im->cand_n);
    sort_by_rank(im->cand, w_start, im->cand_n);
}

/* 输入串是否具备简拼候选条件：全小写字母、长度 2..8（单字母走声母字，不混简拼）。 */
static bool jp_query_ok(const char *py)
{
    size_t n = strlen(py);
    if (n < IME_JP_MIN_LEN || n > IME_JP_MAX_LEN) return false;
    for (size_t i = 0; i < n; i++) {
        if (py[i] < 'a' || py[i] > 'z') return false;
    }
    return true;
}

/* 二分字库码位，返回下标；未收录返回 -1。 */
static int cjk_index_of(uint16_t cp)
{
    int lo = 0, hi = CJK16_COUNT;
    while (lo < hi) {
        int m = (lo + hi) >> 1;
        if (cjk16_cp[m] < cp) lo = m + 1; else hi = m;
    }
    return (lo < CJK16_COUNT && cjk16_cp[lo] == cp) ? lo : -1;
}

/* 基本区汉字判断；标点/全角符号不进单字候选（标点由全角映射直接上屏）。
   字库标点 pyid/rank 占位 0，若不过滤会被并入 a 音节并以 rank=0 排到最前。 */
static inline bool is_han_cp(uint32_t cp)
{
    return cp >= 0x4E00 && cp <= 0x9FFF;
}

/* 零输入联想：按链尾末字取 bigram 后继字填充候选；无后继则退出会话。
   整词上屏后链已断（prev=0），本轮不出联想。 */
/* 清掉旧候选槽位残留的英文补全标记与词串：候选条目在会话间复用，
   上一英文会话把 is_en=true、en[] 写成英文词；中文重填同槽位若不复位，
   渲染会把残留英文词当成候选画出（中文候选被英文覆盖）。
   注意：必须遍历整个候选数组，不能只到 cand_n——切语言/退格走 ime_cancel
   时 cand_n 已被清 0，若按 cand_n 遍历会一次都不清，旧英文标记残留。 */
static void cand_clear_en(ime_t *im)
{
    for (int i = 0; i < IME_CAND_MAX; i++) {
        im->cand[i].is_en = false;
        im->cand[i].en[0] = '\0';
    }
}

static void __attribute__((unused)) refresh_assoc(ime_t *im)
{
    cand_clear_en(im);
    im->py[0] = '\0';
    im->rest[0] = '\0';
    im->sel_n = 0;
    im->cand_n = 0;
    im->page = 0;
    im->sel = 0;
    im->assoc = false;

    uint16_t prev = hist_prev_cp();
    if (prev == 0) { im->active = false; return; }

    uint16_t succ[IME_CHAR_MAX];
    int sn = dict_bigram_succ(prev, succ, IME_CHAR_MAX);
    for (int i = 0; i < sn && im->cand_n < IME_CHAR_MAX; i++) {
        uint16_t c = succ[i];
        if (cand_has_cp(im, &c, 1)) continue;
        int idx = cjk_index_of(c);
        if (idx < 0) continue;
        ime_cand_t *cd = &im->cand[im->cand_n];
        cd->is_word = false;
        cd->is_user = false;
        cd->cp = c;
        cd->word_id = 0;
        cd->tier = IME_TIER_CHAR;
        cd->rank = cjk16_rank[idx];
        cd->hcnt = hist_count(&c, 1);
        cd->pyid = cjk16_pyid[idx];
        cd->bg = 2;
        cd->ulen = 0;
        cd->used = 0;
        im->cand_n++;
    }
    if (im->cand_n == 0) { im->active = false; return; }
    im->assoc = true;
    im->active = true;
}

static void sort_by_rank(ime_cand_t *a, int lo, int hi)
{
    for (int i = lo + 1; i < hi; i++) {
        ime_cand_t k = a[i];
        int j = i - 1;
        while (j >= lo && cand_before(&k, &a[j])) {
            a[j + 1] = a[j];
            j--;
        }
        a[j + 1] = k;
    }
}

/* 候选中是否已存在同一码位序列（自造词与静态词去重）。 */
static bool cand_has_cp(const ime_t *im, const uint16_t *cp, uint8_t len)
{
    for (int i = 0; i < im->cand_n; i++) {
        const ime_cand_t *c = &im->cand[i];
        if (!c->is_word) {
            if (len == 1 && (uint16_t)c->cp == cp[0]) return true;
            continue;
        }
        dict_word_t w;
        if (!c->is_user) {
            if (c->src == SRC_SD) sd_dict_cn_at(c->word_id, &w);
            else                  dict_cn_at(c->word_id, &w);
        }
        uint8_t l = c->is_user ? c->ulen : w.len;
        if (l != len) continue;
        bool same = true;
        for (int k = 0; k < len; k++) {
            uint32_t v = c->is_user ? c->ucp[k] : w.cp[k];
            if (v != cp[k]) { same = false; break; }
        }
        if (same) return true;
    }
    return false;
}

/* 单字 Top-K 选择器：始终保持 cap 个「字频最靠前」的字，边扫边淘汰。
   旧实现是 hcp[128] 先按码位顺序塞满、再排序取前 32——码位靠后的高频字直接丢了
   （#401：18 个声母合计漏 273 个前 32 高频字）。Top-K 与扫描顺序无关，不再截断错位。
   cap 取 IME_CAND_CHAR_SHOW，去重靠码位线性比对（最多 32 项，代价可忽略）。 */
typedef struct { uint32_t cp; uint16_t rank; uint16_t pid; } ime_topk_t;

static void topk_add(ime_topk_t *b, int *n, int cap, uint32_t cp, uint16_t rank, uint16_t pid)
{
    for (int i = 0; i < *n; i++) if (b[i].cp == cp) return;   // 已在榜上（多音字补挂会重复）
    if (*n < cap) {
        int i = *n;
        (*n)++;
        while (i > 0 && b[i - 1].rank > rank) { b[i] = b[i - 1]; i--; }
        b[i].cp = cp; b[i].rank = rank; b[i].pid = pid;
    } else if (rank < b[cap - 1].rank) {
        int i = cap - 1;
        while (i > 0 && b[i - 1].rank > rank) { b[i] = b[i - 1]; i--; }
        b[i].cp = cp; b[i].rank = rank; b[i].pid = pid;
    }
}

/* 收集某音节的同音字到候选末尾（按字频 rank 排序，学过的字上提）。 */
static void collect_homophones(ime_t *im, int pid, uint8_t tier)
{
    ime_topk_t best[IME_CAND_CHAR_SHOW];
    int bn = 0;
    for (int i = 0; i < CJK16_COUNT; i++) {
        if (is_han_cp(cjk16_cp[i]) && cjk16_pyid[i] == pid) {
            topk_add(best, &bn, IME_CAND_CHAR_SHOW, cjk16_cp[i], cjk16_rank[i], (uint16_t)pid);
        }
    }
    /* 多音字次读音补挂：次读音等于当前音节 pid 的字，一并参与 Top-K。
       条目主读音在字库另挂；候选 pyid 记 pid（当前输入音节），保证选字收词音节正确。 */
    for (int k = poly_head[pid]; k < poly_head[pid + 1]; k++) {
        int i = poly_idx[k];
        if (!is_han_cp(cjk16_cp[i])) continue;
        topk_add(best, &bn, IME_CAND_CHAR_SHOW, cjk16_cp[i], cjk16_rank[i], (uint16_t)pid);
    }
    int base = im->cand_n;
    for (int k = 0; k < bn && im->cand_n < IME_CAND_MAX; k++) {
        uint16_t c = (uint16_t)best[k].cp;
        if (cand_has_cp(im, &c, 1)) continue;   // 与已有词/单字去重
        ime_cand_t *cd = &im->cand[im->cand_n];
        cd->is_word = false;
        cd->is_user = false;
        cd->cp = c;
        cd->word_id = 0;
        cd->tier = tier;
        cd->rank = best[k].rank;
        cd->hcnt = hist_count(&c, 1);
        cd->pyid = best[k].pid;
        cd->ulen = 0;
        cd->used = 0;
        im->cand_n++;
    }
    fill_bigram(im, base, im->cand_n);
    sort_by_rank(im->cand, base, im->cand_n);
}

/* 收集「前导串」下的高频单字：取所有以 pre 开头的音节所属的字，按字频 Top-K。
   一条规则同时覆盖三类输入，不再给 zh/ch/sh 写特例：
     · 单字母声母：z → za/zai/zhan/…/zuo
     · 二字母声母：zh → zha/zhe/zhi/zhan/zhang/zhao/zhou/zhong
     · 半截音节：zho → zhong/zhou，zhon → zhong
   整串已是合法音节时由 collect_homophones 负责（那是"这个音节有哪些字"，
   而这里是"这些音节合起来有哪些高频字"）。
   例："a"/"n" 这类本身也是合法音节，前导表天然包含该音节自己的字，无需特判。 */
static void collect_initial_pre(ime_t *im, const char *pre, uint8_t tier)
{
    size_t plen = strlen(pre);
    ime_topk_t best[IME_CAND_CHAR_SHOW];
    int bn = 0;
    for (int i = 0; i < CJK16_COUNT; i++) {
        int pid = cjk16_pyid[i];
        if (!is_han_cp(cjk16_cp[i]) || pid >= CJK16_PY_COUNT) continue;
        if (strncmp(cjk16_py[pid], pre, plen) != 0) continue;
        topk_add(best, &bn, IME_CAND_CHAR_SHOW, cjk16_cp[i], cjk16_rank[i], (uint16_t)pid);
    }
    /* 多音字次读音补挂：次读音所属音节也落在 pre 前缀下时一并参与 Top-K
       （如 行 háng/xíng 在 "h"/"x" 下都应出现）。 */
    for (int pid = 0; pid < CJK16_PY_COUNT; pid++) {
        if (strncmp(cjk16_py[pid], pre, plen) != 0) continue;
        for (int k = poly_head[pid]; k < poly_head[pid + 1]; k++) {
            int i = poly_idx[k];
            if (!is_han_cp(cjk16_cp[i])) continue;
            topk_add(best, &bn, IME_CAND_CHAR_SHOW, cjk16_cp[i], cjk16_rank[i], (uint16_t)pid);
        }
    }
    int base = im->cand_n;
    for (int k = 0; k < bn && im->cand_n < IME_CAND_MAX; k++) {
        uint16_t c = (uint16_t)best[k].cp;
        if (cand_has_cp(im, &c, 1)) continue;
        ime_cand_t *cd = &im->cand[im->cand_n];
        cd->is_word = false;
        cd->is_user = false;
        cd->cp = c;
        cd->word_id = 0;
        cd->tier = tier;
        cd->rank = best[k].rank;
        cd->hcnt = hist_count(&c, 1);
        cd->pyid = best[k].pid;
        cd->ulen = 0;
        cd->used = 0;
        im->cand_n++;
    }
    fill_bigram(im, base, im->cand_n);
    sort_by_rank(im->cand, base, im->cand_n);
}

/* 枚举串首所有合法音节长度：长度写入 out（按长到短：2..6，再单字母），返回个数；cap 为 out 容量。
   为后续多路径切分（如 xian = xian / xi-an）预留；当前主流程仍取最长音节。 */
static int first_syllable_lens(const char *py, int *out, int cap)
{
    int n = (int)strlen(py);
    int hi = n < 6 ? n : 6;
    int cnt = 0;
    char buf[8];
    for (int L = hi; L >= 2; L--) {
        memcpy(buf, py, L); buf[L] = '\0';
        if (syllable_valid(buf) && cnt < cap) out[cnt++] = L;
    }
    if (n >= 1) {
        buf[0] = py[0]; buf[1] = '\0';
        if (syllable_valid(buf) && cnt < cap) out[cnt++] = 1;
    }
    return cnt;
}

/* 取拼音串前缀最长合法音节长度（2..6，再退到单字母 a/e/o/n）；切不出返回 0。 */
static int first_syllable_len(const char *py)
{
    int lens[6];
    int n = first_syllable_lens(py, lens, 6);
    return n > 0 ? lens[0] : 0;   // 枚举按长到短，首个即最长
}

/* ---- 整词模糊音：连写拼音逐音节求等价变体，笛卡尔积复用二分链路收集。 ---- */
#define FUZ_MAX_SYL 4
#define FUZ_MAX_VAR 8

static int fuz_split(const char *py, char syls[FUZ_MAX_SYL][IME_PY_LEN])
{
    int n = 0;
    const char *p = py;
    while (*p && n < FUZ_MAX_SYL) {
        int L = first_syllable_len(p);
        if (L <= 0) break;
        memcpy(syls[n], p, L); syls[n][L] = '\0';
        p += L; n++;
    }
    return n;
}

static int fuz_options(const char *syl, char opts[][IME_PY_LEN], int maxn)
{
    int pid = py_index_of(syl);
    if (pid < 0) {
        strncpy(opts[0], syl, IME_PY_LEN - 1); opts[0][IME_PY_LEN - 1] = '\0';
        return 1;
    }
    int eq[8];
    int en = fuzzy_equiv_pids(cjk16_py[pid], eq, 8);
    int n = 0;
    for (int e = 0; e < en && n < maxn; e++) {
        strncpy(opts[n], cjk16_py[eq[e]], IME_PY_LEN - 1);
        opts[n][IME_PY_LEN - 1] = '\0';
        n++;
    }
    return n;
}

static void collect_cn_fuzzy(ime_t *im, const cn_source_t *s, uint8_t src, int *wcnt)
{
    if (!settings_get_fuzzy()) return;   // 设置页关闭模糊音则跳过整词容错
    char syls[FUZ_MAX_SYL][IME_PY_LEN];
    int k = fuz_split(im->py, syls);
    if (k < 2) return;   // 仅多音节词组做模糊；单字走单字链路，不做容错

    char opts[FUZ_MAX_SYL][8][IME_PY_LEN];
    int on[FUZ_MAX_SYL];
    int prod = 1;
    for (int i = 0; i < k; i++) {
        on[i] = fuz_options(syls[i], opts[i], 8);
        if (on[i] <= 0) on[i] = 1;
        if (prod < FUZ_MAX_VAR) {
            prod *= on[i];
            if (prod > FUZ_MAX_VAR) prod = FUZ_MAX_VAR;
        }
    }

    for (int g = 0; g < prod; g++) {
        char var[IME_PY_LEN];
        var[0] = '\0';
        int idx = g;
        for (int i = 0; i < k; i++) {
            int oi = idx % on[i];
            idx /= on[i];
            strcat(var, opts[i][oi]);
        }
        if (strcmp(var, im->py) == 0) continue;   // 原串第一轮已收集
        collect_cn_exact_q(im, s, src, wcnt, NULL, IME_TIER_FUZZY, var);
    }
}

static void ime_refresh(ime_t *im)
{
    cand_clear_en(im);
    im->cand_n = 0;
    im->page = 0;
    im->sel = 0;
    im->rest[0] = '\0';
    im->prev_cp = hist_prev_cp();

    if (im->py[0] == '\0') return;
    size_t plen = strlen(im->py);
    int pid = py_index_of(im->py);

    // 梯队 0：单字。整串是合法音节（且多字母）→ 同音字（打全拼以选单字为主，单字档必须
    // 排最前——旧实现单字与词同池按 rank 混排，导致"打 shi 想选是"要先翻过一堆词）。
    // 其余一律走前导串音节表：单字母声母（z）、二字母声母（zh/ch/sh）、半截音节
    // （zho/zhon）。zh 以前只走前缀词、一个单字都不出，就是"只看 plen==1"造成的。
    /* D586 半截拼音"两音节已齐"时把首音节同音字降档。
       像 henha（hen+ha）、xihua（xi+hua）、niha 这种：首音节是完整音节、余下也是完整音节，
       用户想选的几乎一定是那个两字词（很好 / 喜欢 / 你好），不是首音节的单字。
       原来首音节同音字占 IME_TIER_CHAR（最高档），前缀词在 IME_TIER_PREFIX（垫底），
       首选永远是「很」，要按两次空格才出「很好」——这是"打长词总要多按一次"的主因。
       降档后同处 PREFIX，档内第二排序键是"词>字"，前缀词自然顶到首位。
       边界：plen>=4 且余下串本身是合法音节才算；zh / zho / zhon 这类半截音节
       （余下不是完整音节，或长度不足 4）保持同音字优先，不破坏"打 shi 选是"的手感。
       [D587] 两音节已齐这一档单独编号 IME_TIER_PRE2（介于精确词与模糊音之间）：
       niha 会被模糊音展开成 liha→lifa（立法 等），原来模糊音(FUZZY=2)压在前缀词(4)之前，
       "你好"只能排第二。现在"两音节前缀词"排在模糊音之前，niha 首选就是「你好」。 */
    bool two_syl = false;
    if (plen > 1 && pid < 0 && plen >= 4) {
        int L0 = first_syllable_len(im->py);
        if (L0 > 0 && L0 < (int)plen && py_index_of(im->py + L0) >= 0)
            two_syl = true;
    }
    uint8_t char_tier = two_syl ? IME_TIER_PRE2 : IME_TIER_CHAR;
    if (plen > 1 && pid >= 0) {
        collect_homophones(im, pid, IME_TIER_CHAR);
    } else {
        collect_initial_pre(im, im->py, char_tier);
    }

    // 梯队 1：精确词——Flash 与 SD 一起先收，共享 IME_WORD_EXACT_MAX 席。
    // 旧顺序是 Flash 精确→Flash 前缀→SD 精确→SD 前缀，Flash 前缀词多时能把 SD 精确词
    // 直接挤出 IME_WORD_MAX（host 测试第 3 组可复现），这是截断缺陷而不是排序问题。
    int wcnt = 0, exact_cnt = 0;
    collect_cn_exact_q(im, &SRC_CN_FLASH, SRC_FLASH, &wcnt, &exact_cnt, IME_TIER_EXACT, im->py);
    if (sd_dict_ready()) {
        collect_cn_exact_q(im, &SRC_CN_SD, SRC_SD, &wcnt, &exact_cnt, IME_TIER_EXACT, im->py);
    }

    /* [D588] 梯队 1.5：词是输入串前缀（长句一次输入的关键能力）。
       jintiantianqi 这种整串没有现成词时，老实现直接掉到单字（进/金/今），用户只能一个字
       一个字选；现在先按最长前缀找词 —— jintian 命中「今天」，选中后剩 tianqi 继续留在
       会话里接着打/选，等于一次输入吃掉半个句子。只在整串无精确词时收，避免与精确词抢档。 */
    if (exact_cnt == 0 && plen >= 4) {
        collect_cn_head_q(im, &SRC_CN_FLASH, SRC_FLASH, &wcnt, IME_TIER_EXACT, im->py);
        if (sd_dict_ready()) {
            collect_cn_head_q(im, &SRC_CN_SD, SRC_SD, &wcnt, IME_TIER_EXACT, im->py);
        }
    }

    // 梯队 2：整词模糊音变体的精确命中（平翘舌/n·l/f·h/前后鼻音），只在多音节串展开。
    // 变体串与原串不等，天然不会重复收原串的精确词；受词组总席位约束，不占精确席位。
    /* [D587] 两音节已齐的前缀词必须抢在模糊音之前收：niha 的模糊变体会展开出
       liha/lifa… 一大串精确词，等走到梯队 4 再收前缀词时 IME_WORD_MAX=16 席已被吃满，
       「你好」连榜都上不去（实测只剩自造词那一条 tier=4）。提前收，并给它独立档位。 */
    if (two_syl) {
        collect_cn_pre_q(im, &SRC_CN_FLASH, SRC_FLASH, &wcnt, IME_TIER_PRE2, im->py);
        if (sd_dict_ready()) {
            collect_cn_pre_q(im, &SRC_CN_SD, SRC_SD, &wcnt, IME_TIER_PRE2, im->py);
        }
    }
    if (plen > 1) {
        collect_cn_fuzzy(im, &SRC_CN_FLASH, SRC_FLASH, &wcnt);
        if (sd_dict_ready()) {
            collect_cn_fuzzy(im, &SRC_CN_SD, SRC_SD, &wcnt);
        }
    }

    // 梯队 3：个人自造词（精确 + 前缀），与已收集候选去重
    int u_start = im->cand_n;
    int un = hist_user_count();
    for (int u = 0; u < un && im->cand_n < IME_CAND_MAX && wcnt < IME_WORD_MAX; u++) {
        uint8_t ulen = 0;
        const uint16_t *ucp = 0;
        const char *upy = "";
        uint8_t hc = 0;
        if (hist_user_get(u, &ucp, &ulen, &upy, &hc) < 0) continue;
        bool exact = strcmp(upy, im->py) == 0;
        if (!exact && strncmp(upy, im->py, plen) != 0) continue;
        if (cand_has_cp(im, ucp, ulen)) continue;
        ime_cand_t *cd = &im->cand[im->cand_n];
        cd->is_word = true;
        cd->is_user = true;
        cd->cp = 0;
        cd->word_id = 0;
        cd->tier = IME_TIER_USER;
        cd->rank = 0xffff;          // 自造词静态兜底靠后，排序主要看 hcnt
        cd->hcnt = hc;
        cd->pyid = 0;
        cd->ulen = ulen;
        memcpy(cd->ucp, ucp, ulen * sizeof(uint16_t));
        im->cand_n++;
        wcnt++;
    }
    fill_bigram(im, u_start, im->cand_n);
    sort_by_rank(im->cand, u_start, im->cand_n);

    // 梯队 4：前缀词（半截拼音联想）+ 逐音节兜底单字，整体垫底。
    // 兜底：整串非完整音节时，按最长合法音节补首音节同音字，供逐字选择；选字后缓冲保留
    // 剩余音节继续逐字选，连续上屏的 2..4 字由字链链路自动收录为自造词。
    // [D587] 两音节已齐时前缀词已在梯队 2 之前按 PRE2 收过，这里不再重复占席位。
    if (!two_syl) {
        collect_cn_pre_q(im, &SRC_CN_FLASH, SRC_FLASH, &wcnt, IME_TIER_PREFIX, im->py);
        if (sd_dict_ready()) {
            collect_cn_pre_q(im, &SRC_CN_SD, SRC_SD, &wcnt, IME_TIER_PREFIX, im->py);
        }
    }
    if (pid < 0) {
        int L = first_syllable_len(im->py);
        if (L > 0) {
            char syl[8];
            memcpy(syl, im->py, L); syl[L] = '\0';
            int spid = py_index_of(syl);
            if (spid >= 0) {
                int before = im->cand_n;
                collect_homophones(im, spid, IME_TIER_PREFIX);
                if (im->cand_n > before) {
                    strncpy(im->rest, im->py + L, IME_PY_LEN - 1);
                    im->rest[IME_PY_LEN - 1] = '\0';
                }
            }
        }
    }

    // 梯队 5：首字母简拼（sy → 所以/实验，kx → 开心）。放在最后收集、tier 垫底：
    // 全拼/前缀能出词时它们都在简拼之前，只有纯声母串（sy/zh/bj）才靠这一段出词。
    if (jp_query_ok(im->py)) {
        int jcnt = 0;
        collect_jp_exact(im, &SRC_JP_FLASH, SRC_FLASH, &jcnt, im->py);
        if (sd_dict_ready()) {
            collect_jp_exact(im, &SRC_JP_SD, SRC_SD, &jcnt, im->py);
        }
    }

    // 回填 ③最近提交 / ②稳定 / ④上下文 标记，并按梯队口径整体重排一次。
    adopt_refresh_marks(im);
    sort_by_rank(im->cand, 0, im->cand_n);
}

void ime_init(ime_t *im)
{
    dict_init();
    hist_init();
    memset(im, 0, sizeof(*im));
    im->cn_mode = true;   // 默认中文拼音；Ctrl+Shift 切到英文，再按切回中文
}

void ime_toggle_mode(ime_t *im)
{
    im->cn_mode = !im->cn_mode;
    im->temp_en = false;   // 持久切语言：解除临时英文武装，不带进目标语言
    ime_cancel(im);
}

bool ime_is_cn(const ime_t *im)
{
    return im->cn_mode;
}

bool ime_in_assoc(const ime_t *im)
{
    return im->assoc;
}

bool ime_is_fullwidth(const ime_t *im)
{
    /* 全角跟随语言：中文态全角标点，英文态/临时英文半角；不再有独立全半角开关。 */
    return im->cn_mode && !im->temp_en;
}

bool ime_is_temp_en(const ime_t *im)
{
    return im->temp_en;
}

void ime_set_temp_en(ime_t *im, bool on)
{
    im->temp_en = on;
}

void ime_feed_letter(ime_t *im, char ch)
{
    if (!isalpha((unsigned char)ch)) return;
    if (im->assoc) {  // 联想态转正常拼音输入：清掉残留缓冲
        im->assoc = false;
        im->py[0] = '\0';
        im->rest[0] = '\0';
        im->sel_n = 0;
        im->cand_n = 0;
    }
    int len = (int)strlen(im->py);
    if (len >= IME_PY_LEN - 1) return;
    im->py[len] = (char)tolower((unsigned char)ch);
    im->py[len + 1] = '\0';
    im->active = true;
    ime_refresh(im);
}

bool ime_backspace_ex(ime_t *im, bool *undo_char)
{
    if (undo_char) *undo_char = false;

    // 拆字会话：撤回临时序列末尾已上屏字，音节拼回缓冲头部重新出候选
    if (im->sel_n > 0) {
        im->sel_n--;
        const char *syl = im->sel_syl[im->sel_n];
        char newpy[IME_PY_LEN];
        newpy[0] = '\0';
        strncat(newpy, syl, IME_PY_LEN - 1);
        strncat(newpy, im->py, IME_PY_LEN - 1 - strlen(newpy));
        strncpy(im->py, newpy, IME_PY_LEN - 1);
        im->py[IME_PY_LEN - 1] = '\0';
        if (undo_char) *undo_char = true;
        ime_refresh(im);
        return false;   // 会话继续
    }

    int len = (int)strlen(im->py);
    if (len > 0) {
        im->py[len - 1] = '\0';
        ime_refresh(im);
    }
    if (im->py[0] == '\0') {
        im->active = false;
        return true;
    }
    return false;
}

bool ime_backspace(ime_t *im)
{
    bool undo = false;
    return ime_backspace_ex(im, &undo);
}

void ime_cancel(ime_t *im)
{
    im->py[0] = '\0';
    im->en_raw[0] = '\0';
    im->rest[0] = '\0';
    im->sel_n = 0;
    im->cand_n = 0;
    im->page = 0;
    im->sel = 0;
    im->assoc = false;
    im->en_sess = false;
    im->en_plain = false;
    im->active = false;
    cand_clear_en(im);
}

int ime_cand_count(const ime_t *im)
{
    return im->cand_n;
}

int ime_page_count(const ime_t *im)
{
    int start = im->page * IME_PAGE;
    int n = im->cand_n - start;
    return n > IME_PAGE ? IME_PAGE : (n < 0 ? 0 : n);
}

void ime_page(ime_t *im, int dir)
{
    int max_page = (im->cand_n - 1) / IME_PAGE;
    if (max_page < 0) return;
    im->page += dir;
    if (im->page < 0) im->page = 0;
    if (im->page > max_page) im->page = max_page;
    im->sel = 0;
}

void ime_move_sel(ime_t *im, int dir)
{
    int cnt = ime_page_count(im);
    if (cnt <= 0) return;
    im->sel += dir;
    if (im->sel < 0) im->sel = cnt - 1;
    if (im->sel >= cnt) im->sel = 0;
}

int ime_page_start(const ime_t *im)
{
    return im->page * IME_PAGE;
}

bool ime_cand_is_word(const ime_t *im, int slot)
{
    if (slot < 0 || slot >= im->cand_n) return false;
    return im->cand[slot].is_word;
}

uint32_t ime_cand_at(const ime_t *im, int slot)
{
    if (slot < 0 || slot >= im->cand_n) return 0;
    return im->cand[slot].is_word ? 0 : im->cand[slot].cp;
}

/* 按候选来源取静态词面视图（Flash / SD）。 */
static void cand_word_view(const ime_cand_t *c, dict_word_t *w)
{
    if (c->src == SRC_SD) sd_dict_cn_at(c->word_id, w);
    else dict_cn_at(c->word_id, w);
}

int ime_cand_word_len(const ime_t *im, int slot)
{
    if (slot < 0 || slot >= im->cand_n || !im->cand[slot].is_word) return 0;
    const ime_cand_t *c = &im->cand[slot];
    if (c->is_user) return c->ulen;
    dict_word_t w;
    cand_word_view(c, &w);
    return w.len;
}

uint32_t ime_cand_word_cp(const ime_t *im, int slot, int i)
{
    if (slot < 0 || slot >= im->cand_n || !im->cand[slot].is_word) return 0;
    const ime_cand_t *c = &im->cand[slot];
    if (c->is_user) return (i >= 0 && i < c->ulen) ? c->ucp[i] : 0;
    dict_word_t w;
    cand_word_view(c, &w);
    if (i < 0 || i >= w.len) return 0;
    return w.cp[i];
}

int ime_pick(ime_t *im, int slot)
{
    if (slot < 0 || slot >= im->cand_n) return 0;
    const ime_cand_t *c = &im->cand[slot];
    // 记录本地学习（稳定键=词面码位序列，不依赖 word_id）
    if (c->is_word) {
        dict_word_t w;
        uint8_t used = c->used;
        int n;
        if (c->is_user) {
            hist_record(c->ucp, c->ulen);
            adopt_note_commit(c->ucp, c->ulen);
            n = (int)c->ulen;
        } else {
            cand_word_view(c, &w);
            hist_record(w.cp, w.len);
            adopt_note_commit(w.cp, w.len);
            n = (int)w.len;
        }
        hist_reset_chain();   // 整词上屏，连续单字链断开、新开一段
        /* [D588] 词只吃掉输入串的前 used 个码（jintiantianqi 里「今天」吃 jintian 七码）：
           剩余码留在会话里继续打/继续选，不再无条件 cancel。整串吃完才结束会话。 */
        size_t plen = strlen(im->py);
        if (used > 0 && used < (int)plen) {
            memmove(im->py, im->py + used, plen - used + 1);
            ime_refresh(im);
            return n;
        }
        ime_cancel(im);
        return n;
    }

    uint16_t cp = (uint16_t)c->cp;
    hist_record(&cp, 1);
    const char *syl = (c->pyid < CJK16_PY_COUNT) ? cjk16_py[c->pyid] : "";

    bool middle = (im->rest[0] != '\0');
    if (im->sel_n > 0 || middle) {
        if (middle) {
            // 中间字：挂本次会话临时序列，不立即收录；会话继续选下一字。
            if (im->sel_n == HIST_WORD_MAX) {
                for (int k = 1; k < HIST_WORD_MAX; k++) {
                    im->sel_cp[k - 1] = im->sel_cp[k];
                    strcpy(im->sel_syl[k - 1], im->sel_syl[k]);
                }
                im->sel_n--;
            }
            im->sel_cp[im->sel_n] = cp;
            strncpy(im->sel_syl[im->sel_n], syl, HIST_PY_MAX - 1);
            im->sel_syl[im->sel_n][HIST_PY_MAX - 1] = '\0';
            im->sel_n++;
            strncpy(im->py, im->rest, IME_PY_LEN - 1);
            im->py[IME_PY_LEN - 1] = '\0';
            im->rest[0] = '\0';
            ime_refresh(im);
            return 1;
        }
        // 收尾字：临时序列 + 本字依次入链，滑动窗口收录 2..4 字词。
        uint16_t whole[HIST_WORD_MAX];
        int wl = 0;
        for (int k = 0; k < im->sel_n; k++) {
            hist_push_char(im->sel_cp[k], im->sel_syl[k]);
            whole[wl++] = im->sel_cp[k];
        }
        hist_push_char(cp, syl);
        whole[wl++] = cp;
        adopt_note_commit(whole, (uint8_t)wl);
        im->sel_n = 0;
        ime_cancel(im);
        return 1;
    }

    // 普通单字会话（非拆字）：字入链供后续收词/上文搭配；上屏即结束会话，
    // 不再自动弹出后继字联想候选（贴近电脑输入法：上屏后停止联想，继续敲拼音才出新候选）。
    hist_push_char(cp, syl);
    adopt_note_commit(&cp, 1);
    ime_cancel(im);
    return 1;
}

int ime_pending_count(const ime_t *im)
{
    return (int)im->sel_n;
}

const char *ime_raw(const ime_t *im)
{
    return im->py;
}

/* ── 英文预测补全：前缀在 im->py（小写），候选为词表前缀匹配的完整英文词。 ── */

static bool en_already(ime_t *im, const char *wd)
{
    for (int i = 0; i < im->cand_n; i++) {
        if (im->cand[i].is_en && strcmp(im->cand[i].en, wd) == 0) return true;
    }
    return false;
}

static void collect_en_source(ime_t *im, const en_source_t *s, const char *pre, size_t plen)
{
    int lo = s->lower(pre);
    for (int w = lo; w < s->count() && im->cand_n < IME_CAND_MAX; w++) {
        const char *wd = s->at(w);
        if (strncmp(wd, pre, plen) != 0) break;   // 前缀段连续，失配即止
        if (en_already(im, wd)) continue;
        ime_cand_t *cd = &im->cand[im->cand_n];
        memset(cd, 0, sizeof(*cd));
        cd->is_en = true;
        cd->rank = s->tier(w);
        cd->hcnt = hist_count_en(wd);
        strncpy(cd->en, wd, sizeof(cd->en) - 1);
        cd->en[sizeof(cd->en) - 1] = '\0';
        im->cand_n++;
    }
}

static void refresh_en(ime_t *im)
{
    im->cand_n = 0;
    im->page = 0;
    im->sel = 0;
    im->en_plain = false;

    const char *pre = im->py;
    size_t plen = strlen(pre);
    if (plen == 0) { im->active = false; im->en_sess = false; im->en_plain = false; return; }

    collect_en_source(im, &SRC_EN_FLASH, pre, plen);
    if (sd_dict_ready()) {
        collect_en_source(im, &SRC_EN_SD, pre, plen);
    }
    /* 段内排序：精确匹配优先；同档内本地学习 hcnt 大者在前，其次常用度档（rank 小=常用），
       再字典序；不再按词长排序。 */
    for (int i = 0; i < im->cand_n; i++) {
        for (int j = i + 1; j < im->cand_n; j++) {
            const ime_cand_t *ca = &im->cand[i], *cb = &im->cand[j];
            const char *a = ca->en, *b = cb->en;
            int ra = (strlen(a) == plen) ? 0 : 1;
            int rb = (strlen(b) == plen) ? 0 : 1;
            bool sw = false;
            if (rb < ra) sw = true;
            else if (rb == ra) {
                if (cb->hcnt != ca->hcnt) sw = cb->hcnt > ca->hcnt;
                else if (cb->rank < ca->rank) sw = true;
                else if (cb->rank == ca->rank && strcmp(b, a) < 0) sw = true;
            }
            if (sw) { ime_cand_t t = im->cand[i]; im->cand[i] = im->cand[j]; im->cand[j] = t; }
        }
    }
    if (im->cand_n == 0) {
        /* 词表无前缀匹配：进入纯前缀回显态——保留 py 供下屏回显，不列候选。 */
        im->en_sess = false;
        im->en_plain = true;
        im->active = true;
    } else {
        im->en_sess = true;
        im->en_plain = false;
        im->active = true;
    }
    ESP_LOGD(TAG, "refresh_en pre='%s' cand_n=%d active=%d en_sess=%d",
             pre, im->cand_n, im->active, im->en_sess);
}

bool ime_en_active(const ime_t *im)
{
    return im->en_sess;
}

bool ime_en_plain(const ime_t *im)
{
    return im->en_plain;
}

void ime_en_feed(ime_t *im, char ch)
{
    if (!isalpha((unsigned char)ch)) return;
    if (!im->en_sess && !im->en_plain) { im->py[0] = '\0'; im->en_raw[0] = '\0'; }  // 新会话：清残留前缀
    int len = (int)strlen(im->py);
    if (len >= IME_PY_LEN - 1) return;
    im->py[len] = (char)tolower((unsigned char)ch);
    im->en_raw[len] = ch;                       // 原始大小写，供 commit 后缀跟随
    im->py[len + 1] = '\0';
    im->en_raw[len + 1] = '\0';
    im->active = true;
    refresh_en(im);
}

bool ime_en_backspace(ime_t *im)
{
    int len = (int)strlen(im->py);
    if (len > 0) {
        im->py[len - 1] = '\0';
        im->en_raw[len - 1] = '\0';
        refresh_en(im);
    }
    if (im->py[0] == '\0') {
        ime_cancel(im);
        return true;
    }
    return false;
}

const char *ime_en_word(const ime_t *im, int slot)
{
    if (slot < 0 || slot >= im->cand_n || !im->cand[slot].is_en) return NULL;
    return im->cand[slot].en;
}

int ime_en_commit(ime_t *im, int slot, char *out, int cap)
{
    if (slot < 0 || slot >= im->cand_n) { ESP_LOGW(TAG, "en_commit slot %d OOR cand_n=%d", slot, im->cand_n); return 0; }
    const ime_cand_t *c = &im->cand[slot];
    if (!c->is_en) { ESP_LOGW(TAG, "en_commit slot %d not is_en", slot); return 0; }

    size_t plen = strlen(im->py);
    const char *wd = c->en;
    hist_record_en(wd);   // 本地学习：该英文词累计频次，后续段内上提

    /* 后缀大小写跟随前缀：前缀多字母且全大写（CapsLock 锁态）→ 后缀转大写；
       首字母大写/全小写（Title/普通）→ 后缀保持小写。单字母大写按 Title 处理。 */
    size_t rlen = strlen(im->en_raw);
    bool all_upper = (rlen >= 2);
    for (size_t i = 0; i < rlen && all_upper; i++)
        if (!isupper((unsigned char)im->en_raw[i])) all_upper = false;

    int n = 0;
    for (size_t i = plen; wd[i] && n < cap - 1; i++) {
        char s = wd[i];
        if (all_upper) s = (char)toupper((unsigned char)s);
        out[n++] = s;
    }
    out[n] = '\0';
    ESP_LOGD(TAG, "en_commit slot=%d word='%s' pre='%s' raw='%s' upper=%d suffix='%s' n=%d",
             slot, wd, im->py, im->en_raw, all_upper, out, n);
    ime_cancel(im);
    im->en_sess = false;
    return n;
}
