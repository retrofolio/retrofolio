#pragma once
#include <stdint.h>
#include <stdbool.h>

/**
 * @file ime_adopt.h
 * @brief 借鉴 yanreader 输入法、用本机纯 C 静态结构重写的轻量候选优化。
 *
 * 四个机制，全部 RAM 静态表、零堆分配、不持久化（重启清空，符合短名单/短时窗口定位）：
 *  ① 删词防回学名单：被删的多字词本次会话内不再被连续上屏自动收录；单字不入名单。
 *  ② 候选稳定性：上一屏出现过的候选在本次小幅上提，减少相邻按键间候选乱跳。
 *  ③ 最近提交短时上提：最近提交的词在队列窗口内同码优先于普通搭配上提。
 *  ④ 文档上下文：正文尾部相邻字对频次表，多字词内部字对命中则小幅上提。
 *
 * 排序口径（在 ime.c cand_before 内落地）：
 *   hcnt(长期学习) > recent(刚提交) > bg(bigram 搭配档) > weak(稳定/上下文) > rank(静态常用度)。
 */

/* ── ① 删词防回学名单 ─────────────────────────────────────────────────── */

/** 记录一个被删除的多字词（len<2 忽略）；后续 hist_learn 命中即不再收录。 */
void adopt_block_delete(const uint16_t *cp, uint8_t len);

/** 该词是否在防回学名单中。 */
bool adopt_is_blocked(const uint16_t *cp, uint8_t len);

/* ── ③ 最近提交短时上提 ───────────────────────────────────────────────── */

/** 记录一次候选上屏（整词或单字），覆盖队列中最旧一条。 */
void adopt_note_commit(const uint16_t *cp, uint8_t len);

/** 该词是否处于最近提交队列窗口内。 */
bool adopt_is_recent(const uint16_t *cp, uint8_t len);

/* ── ② 候选稳定性（双缓冲快照） ───────────────────────────────────────── */

/** 用旧快照判断该候选是否稳定命中；命中写 *hit=true。 */
void adopt_stab_mark(const uint16_t *cp, uint8_t len, bool *hit);

/** 开启新一轮快照收集（当前屏候选写入 cur 缓冲）。 */
void adopt_stab_snapshot_begin(void);

/** 把一条当前屏候选加入 cur 缓冲。 */
void adopt_stab_snapshot_add(const uint16_t *cp, uint8_t len);

/** 收尾：cur 缓冲替换旧快照，成为下一轮的比对基准。 */
void adopt_stab_snapshot_commit(void);

/* ── ④ 文档级上下文 ──────────────────────────────────────────────────── */

/** 用光标前正文尾部重建相邻 CJK 字对频次表（自动过滤 ASCII/标点/换行）。 */
void adopt_context_sync(const uint32_t *buf, int len, int caret);

/** 多字词内部任一相邻字对是否命中上下文频次表（单字返回 false）。 */
bool adopt_ctx_hit(const uint16_t *cp, uint8_t len);

/** 码位序列 FNV-1a 哈希键（供候选记录/比对复用）。 */
uint32_t adopt_seq_key(const uint16_t *cp, uint8_t len);
