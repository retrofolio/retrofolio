#pragma once
#include <stdint.h>
#include <stdbool.h>

/**
 * @brief 输入法本地学习 + 个人自造词库（NVS 持久化）。
 *
 * 两类条目共用一张表：
 *  - 纯计数条目：静态词/单字被选中后累计次数，仅用于候选排序上提，无拼音、不参与检索；
 *  - 自造词条目：连续手动上屏的中文 2..4 字自动收录，带拼音，可被拼音检索为新候选。
 *
 * 稳定键用词面码位序列（cp 数组），不依赖词表下标——扩词库重排 word_id 后记录仍有效。
 * 容量上限 HIST_MAX；满员淘汰动态权重最低者。每条记最近使用时间戳，按半衰期折半衰减；
 * 未对时时钟不可信，退化为裸计数（不衰减）。
 */

#define HIST_MAX        200     // 最多记忆条目数
#define HIST_WORD_MAX   4       // 单条最多字数（与词表长度上限一致）
#define HIST_PY_MAX     16      // 词条拼音串最大长度（含终止符）
#define HIST_FLUSH_EVERY 48     // 每累计多少次选中排一次异步落盘（D365：6→48，落盘已异步）
#define CHAIN_MAX       4       // 跟踪的连续上屏中文最大字数

/* 老化衰减：每过 HIST_DECAY_HALF_DAYS 天，动态权重在原计数基础上折半一次（位移）。 */
#define HIST_DECAY_HALF_DAYS 30
#define HIST_DECAY_MAX_SHIFT 7  // 最多右移 7 位（权重压到 1/128），不为 0

/** 开机从 NVS 读回学习表；无记录或读取失败则为空表。须在 NVS 初始化后调用。 */
void hist_init(void);

/** 记录一次静态词/单字选中：命中计数 +1（封顶），否则新增；无拼音，仅用于排序上提。 */
void hist_record(const uint16_t *cp, uint8_t len);

/** 收录/累加一个个人自造词（带拼音连写）；已存在则计数 +1，否则新增。 */
void hist_learn(const uint16_t *cp, uint8_t len, const char *py);

/** 查询某字/词的动态权重（计数经时间衰减后）；未学过返回 0。 */
uint8_t hist_count(const uint16_t *cp, uint8_t len);

/** 排一次异步落盘（把 RAM 学习表交给 nvs_wr 任务写 NVS，主任务只做 µs 级序列化）；
 *  dirty 时才真正生效，已有一份在写时不重复排。 */
void hist_flush(void);

/* ── 连续上屏中文链（用于自动切出自造词） ────────────────────────────── */

/** 追加一个手动上屏的中文字及其音节；凑够 2 字以上即用滑动窗口收录自造词。 */
void hist_push_char(uint16_t cp, const char *syl);

/** 打断连续中文链：ASCII 上屏、回车、退格、粘贴、光标移动时调用。 */
void hist_reset_chain(void);

/** 取连续链尾末字码位；链空返回 0。供 bigram 上下文打分。 */
uint16_t hist_prev_cp(void);

/* ── 自造词候选检索（供输入法按拼音遍历） ────────────────────────────── */

/** 自造词条目总数（仅带拼音的条目）。 */
int hist_user_count(void);

/** 取第 i 条自造词码位序列；len 传出字数。越界返回 NULL。 */
const uint16_t *hist_user_cp(int i, uint8_t *len);

/** 取第 i 条自造词拼音串；越界返回空串。 */
const char *hist_user_py(int i);

/** 取第 i 条自造词动态权重（衰减后）。 */
uint8_t hist_user_cnt(int i);

/** 一次定位第 i 条自造词并取全字段（码位/字数/拼音/权重）；越界返回 -1，出参置空。 */
int hist_user_get(int i, const uint16_t **cp, uint8_t *len, const char **py, uint8_t *cnt);

/** 删除第 idx 条自造词（按自造词序号，0 起）；越界忽略。纯计数条目不受影响。 */
void hist_user_delete(int idx);

/* ── 英文候选本地学习（独立小表，不参与中文检索/自造词收录） ─────────────── */

#define EN_HIST_MAX        128   /* 最多记忆英文词数 */
#define EN_HIST_WORD_MAX   12    /* 英文词最大字母数 */

/** 记录一次英文词选中：命中计数 +1（封顶），否则新增；NVS 持久化、时间衰减同中文表。 */
void hist_record_en(const char *word);

/** 查询某英文词的动态权重（计数经时间衰减后）；未学过返回 0。 */
uint8_t hist_count_en(const char *word);
