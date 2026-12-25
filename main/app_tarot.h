/**
 * @file app_tarot.h
 * @brief 塔罗应用：三张牌（过去 / 现在 / 未来）的抽牌、解牌与 AI 解读状态。
 *
 * 牌面与牌义数据由 tools/gen_tarot_assets.py 生成（tarot_cards.h /
 * tarot_meaning.c）；本模块管「抽哪三张、正逆位、翻到第几张、处在哪个
 * 阶段、AI 解读请求走到哪一步」，渲染交给 render.c，按键解释交给 ui.c。
 *
 * 随机源 #416 起改用 rng.c 的自建熵池（移植自 oracle154）：抽牌那一刻的
 * 按键时序、环境读数都掺进池子，不再只靠单次 esp_random()。
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>

/** 一个牌阵的张数：过去 / 现在 / 未来。 */
#define TAROT_SPREAD 3

/** 牌阵阶段。 */
typedef enum {
    TAROT_STAGE_DRAW = 0,   /* 抽牌/翻牌：三张牌背横排，逐张翻开 */
    TAROT_STAGE_READ = 1,   /* 解牌：牌义页 + AI 解读页 */
} tarot_stage_t;

/** AI 解读状态。 */
typedef enum {
    TAROT_AI_IDLE = 0,      /* 还没请求（进解读页时才发） */
    TAROT_AI_RUNNING = 1,   /* 请求中，页面显示"解牌中…" */
    TAROT_AI_READY = 2,     /* 有文本，按页显示 */
    TAROT_AI_FAIL = 3,      /* 失败/取消，回车重试 */
} tarot_ai_state_t;

typedef struct {
    int     stage;                    /* tarot_stage_t */
    int8_t  idx[TAROT_SPREAD];        /* 牌序号 0..TAROT_CARD_COUNT-1，-1 = 未抽 */
    uint8_t rev[TAROT_SPREAD];        /* 1 = 逆位（牌面旋转 180°） */
    int     drawn;                    /* 已翻开张数 0..TAROT_SPREAD */

    /* ── 解牌页视图（#416）────────────────────────────────────────────── */
    int     read_page;                /* 0 = 三张牌义；1 = AI 解读；2 = 单张详解（D369） */
    int     ai_page;                  /* AI 解读页当前第几屏（0 起） */
    int     ai_state;                 /* tarot_ai_state_t，只读快照，真状态在模块内 */
    int     detail_sel;               /* D369：详解页看第几张（0..2） */
} tarot_state_t;

/** 清空牌阵并回到抽牌阶段（不抽牌）。 */
void tarot_reset(tarot_state_t *st);

/** 重新洗牌：清空三张，回到抽牌阶段；顺手作废上一轮 AI 结果。 */
void tarot_new_reading(tarot_state_t *st);

/**
 * 翻开下一张：抽一张与已有两张不重复的牌，随机定正逆位，drawn++。
 * 三张已满或状态非法时不做任何事。
 */
void tarot_reveal_next(tarot_state_t *st);

/* ── 熵注入（#416）────────────────────────────────────────────────────── */

/** 往随机池掺一份外部熵：按键码位/时刻、电池电压、环境读数都行。 */
void tarot_add_entropy(uint32_t v);

/* ── AI 解读（#416，移植自 oracle154 的塔罗解牌策略）──────────────────── */

/** 三张牌定下来后调用：后台任务发一次请求，结果落模块内缓冲。 */
void tarot_ai_start(tarot_state_t *st);

/** 有没有请求在跑（主循环据此判断"刚算完要重绘"）。 */
bool tarot_ai_busy(void);

/** 结果文本（UTF-8，可能为空串）。 */
const char *tarot_ai_text(void);

/** 失败原因/提示文案（UTF-8，可能为空串）。 */
const char *tarot_ai_status(void);

/** 状态快照，回填到 ui 侧做渲染判定。 */
int tarot_ai_state(void);

/** 作废当前请求与结果（换牌/离开塔罗页时调用，让在途结果自然丢弃）。 */
void tarot_ai_cancel(void);

/* ── D356：历史（最近 TAROT_HIST_MAX 轮，只存牌与正逆位，不存解读文本） ──── */

#define TAROT_HIST_MAX 8

typedef struct {
    uint32_t ts;                     /* 抽牌时刻（epoch 秒；未对时可能为 0） */
    int8_t   idx[TAROT_SPREAD];      /* 牌序号 */
    uint8_t  rev[TAROT_SPREAD];      /* 1 = 逆位 */
} tarot_hist_t;

/** 三张都翻开后调用：把这轮压进历史最前，并落 NVS。 */
void tarot_hist_push(const tarot_state_t *st);

/** 历史条数（首次调用读 NVS）。 */
int  tarot_hist_count(void);

/** 第 i 条历史（0 = 最近），越界返回 NULL。 */
const tarot_hist_t *tarot_hist_at(int i);

/**
 * D372：把这一轮（三张牌 + 正逆位 + 短句 + 详解 + AI 解读）写到 SD 卡
 * /sdcard/tarot/tt_NNN.txt。成功返回 true，文件名（不含目录）回填到 name_out。
 * 三张没抽满时返回 false（没什么可导的）。
 */
bool tarot_export_txt(const tarot_state_t *st, char *name_out, int cap);

/**
 * D393：把这一轮收进文库（doc_store），标题即首段「塔罗 12-20 14:30」。
 * AI 解读没生成时只存牌义。成功返回 true，标题回填 name_out。
 */
bool tarot_save_to_library(const tarot_state_t *st, char *name_out, int cap);