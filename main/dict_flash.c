/**
 * @file dict_flash.c
 * @brief dict 抽象的 Flash 常驻实现：直接包装 words.h / en_words.h / bigram.h
 *        现有静态数组。一期行为与重构前完全一致；SD bundle 实现见 #317。
 */
#include "dict.h"
#include "dict_sd.h"
#include "words.h"
#include "en_words.h"
#include "bigram.h"
#include <string.h>

void dict_init(void)
{
    /* Flash 常量编译进固件，无需运行期初始化；尝试加载 SD 扩容 bundle。 */
    sd_dict_load();
}

bool dict_sd_ready(void)
{
    return sd_dict_ready();
}

bool dict_sd_fallback(void)
{
    return sd_dict_fallback();
}

int dict_cn_count(void)
{
    return WORD_COUNT;
}

int dict_cn_lower_bound(const char *s)
{
    int lo = 0, hi = WORD_COUNT;
    while (lo < hi) {
        int mid = (lo + hi) >> 1;
        if (strcmp(word_py + word_rec[mid].py_off, s) < 0) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

void dict_cn_at(int idx, dict_word_t *out)
{
    const word_rec_t *r = &word_rec[idx];
    out->cp   = word_cp + r->cp_off;
    out->len  = r->len;
    out->rank = r->rank;
}

const char *dict_cn_py(int idx)
{
    return word_py + word_rec[idx].py_off;
}

/* ── 简拼索引（words.h 的 word_jp / word_jp_rec） ─────────────────────── */

int dict_jp_count(void)
{
    return WORD_COUNT;
}

int dict_jp_lower_bound(const char *jp)
{
    int lo = 0, hi = WORD_COUNT;
    while (lo < hi) {
        int mid = (lo + hi) >> 1;
        if (strcmp(word_jp + word_jp_rec[mid].py_off, jp) < 0) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

const char *dict_jp_py(int idx)
{
    if (idx < 0 || idx >= WORD_COUNT) return "";
    return word_jp + word_jp_rec[idx].py_off;
}

int dict_jp_cn_idx(int idx)
{
    if (idx < 0 || idx >= WORD_COUNT) return -1;
    return (int)word_jp_rec[idx].cp_off;   /* 简拼索引第二字段=拼音表序号 */
}

void dict_jp_at(int idx, dict_word_t *out)
{
    int cn = dict_jp_cn_idx(idx);
    if (cn < 0) {
        out->cp = 0; out->len = 0; out->rank = 0xFFFF;
        return;
    }
    dict_cn_at(cn, out);
}

int dict_en_count(void)
{
    return EN_WORD_COUNT;
}

int dict_en_lower_bound(const char *pre)
{
    int lo = 0, hi = EN_WORD_COUNT;
    while (lo < hi) {
        int m = (lo + hi) >> 1;
        if (strcmp(en_words[m], pre) < 0) lo = m + 1;
        else hi = m;
    }
    return lo;
}

const char *dict_en_at(int idx)
{
    return en_words[idx];
}

uint8_t dict_en_tier(int idx)
{
    return en_tier[idx];
}

uint8_t dict_bigram_tier(uint16_t prev, uint16_t head)
{
    return (uint8_t)bigram_tier(prev, head);
}

int dict_bigram_succ(uint16_t prev, uint16_t *out, int max)
{
    int lo = 0, hi = BIGRAM_HEAD_N;
    while (lo < hi) {
        int m = (lo + hi) >> 1;
        if (bigram_head_cp[m] < prev) lo = m + 1; else hi = m;
    }
    if (lo >= BIGRAM_HEAD_N || bigram_head_cp[lo] != prev) return 0;
    int a = bigram_head_off[lo];
    int b = (lo + 1 < BIGRAM_HEAD_N) ? bigram_head_off[lo + 1] : BIGRAM_SUCC_N;
    int n = 0;
    for (int i = a; i < b && n < max; i++) {
        out[n++] = bigram_succ_cp[i];
    }
    return n;
}
