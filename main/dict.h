/**
 * @file dict.h
 * @brief 输入法词库读取抽象层。
 *
 * 会话层（ime.c）只通过本接口取词表/搭配表数据，不直访 words.h / en_words.h /
 * bigram.h 的静态数组偏移。一期仅 Flash 常驻实现（dict_flash.c），行为与现状一致；
 * #317 在此接口下再接 SD bundle 实现，无 SD 或 bundle 校验失败时自动回退 Flash 层。
 *
 * 单字反查表（cjk16_*）与多音字表（poly_*）是出字根基，一期仍由 ime.c 直接使用，
 * 不纳入本抽象。
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>

/** 词条只读视图：返回指向板上常量/SD 读入缓冲的引用，调用方不持有可写指针。 */
typedef struct {
    const uint16_t *cp;   ///< 码位序列
    uint8_t         len;  ///< 字数
    uint16_t        rank; ///< 静态常用度（小=常用）
} dict_word_t;

/** 开机初始化词库层：Flash 常驻层就绪；尝试挂载校验 SD bundle（#317 接入）。 */
void dict_init(void);

/** SD 扩容层是否就绪可用；false 时会话层只靠 Flash 高频层。 */
bool dict_sd_ready(void);

/** 主备 bundle 均不可用/校验失败、已回退板上库（供下屏降级提示）。 */
bool dict_sd_fallback(void);

/* ── 中文静态词表（按拼音升序二分） ─────────────────────────────────────── */

/** 中文词条总数。 */
int          dict_cn_count(void);
/** 二分下界：返回第一条拼音 >= py 的词条下标。 */
int          dict_cn_lower_bound(const char *py);
/** 按下标取词条视图（码位/字数/常用度）。 */
void         dict_cn_at(int idx, dict_word_t *out);
/** 按下标取拼音串（无声调，NUL 结尾）。 */
const char  *dict_cn_py(int idx);

/* ── 中文首字母简拼索引（按首字母串升序二分） ─────────────────────────────
 * 每个词对应一条「各音节首字母连写」（shiyan→sy）。索引里存的是该词在
 * 拼音表里的序号，所以取词/取码位必须继续走 dict_cn_*（两套索引同一 id 空间），
 * 只有 jp_py 取简拼串本身。 */

/** 简拼索引条数（与中文词条数一致）。 */
int          dict_jp_count(void);
/** 二分下界：返回第一条简拼串 >= jp 的索引位。 */
int          dict_jp_lower_bound(const char *jp);
/** 按索引位取词条视图（cp/len/rank 来自拼音表，与 dict_cn_at(cn_idx) 一致）。 */
void         dict_jp_at(int idx, dict_word_t *out);
/** 按索引位取首字母串（小写，NUL 结尾）。 */
const char  *dict_jp_py(int idx);
/** 按索引位取该词在拼音表里的序号（供 fill_static_word 记 word_id）。 */
int          dict_jp_cn_idx(int idx);

/* ── 英文词表（字典序前缀二分） ───────────────────────────────────────── */

/** 英文词条总数。 */
int          dict_en_count(void);
/** 二分下界：返回第一条 >= 前缀的词下标。 */
int          dict_en_lower_bound(const char *pre);
/** 按下标取完整英文词串（小写，NUL 结尾）。 */
const char  *dict_en_at(int idx);
/** 按下标取常用度档（0=核心高频，1=常用）。 */
uint8_t      dict_en_tier(int idx);

/* ── bigram 上下文搭配档 ──────────────────────────────────────────────── */

/** 上文末字 prev → 候选首字 head 的搭配档：0 强 / 1 弱 / 2 无。无命中返回 2。 */
uint8_t      dict_bigram_tier(uint16_t prev, uint16_t head);

/** 枚举上文末字 prev 的全部后继字码位到 out（最多 max 个），返回填入条数；无命中返回 0。 */
int          dict_bigram_succ(uint16_t prev, uint16_t *out, int max);
