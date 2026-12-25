/**
 * @file app_ink.h
 * @brief 《墨铁王朝》—— Reigns 式四维平衡卡牌（上屏卡面 + 下屏四维仪表盘）。
 *
 * 规则（与 PC 原型 墨铁王朝_双屏.html 完全一致）：
 *   每幕 6 拍：开场 pool[0] + 本纪卡 1 张 + 均匀撒开的主线 4 张（step=3）；
 *   进幕前先看有没有该响的回声卡（因果 flag 命中优先于常规牌）。
 *   一局 8 幕 48 拍，一拍半年，满程约 24 年。
 *   四维：教 / 民 / 军 / 金，任一归零或满百即死，死因 8 种。
 *   死后传位下一位王，四维按新王初始 + 前任遗泽（clamp 20..80）。
 *
 * 数据在 ink_data.h（自动生成），头像位图在 ink_face.h。
 * 跨周目图鉴存 NVS "inkcx"（12 字节），进度存 "ink"。
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>

#ifndef INK_ACTS
#define INK_ACTS 8
#endif
#ifndef INK_BEATS
#define INK_BEATS 6
#endif
#ifndef INK_KING_COUNT
#define INK_KING_COUNT 12
#endif
#ifndef INK_MAIN_COUNT
#define INK_MAIN_COUNT 160
#endif
#ifndef INK_OWN_COUNT
#define INK_OWN_COUNT 72
#endif
#ifndef INK_ECHO_COUNT
#define INK_ECHO_COUNT 10
#endif
#ifndef INK_CRISIS_COUNT
#define INK_CRISIS_COUNT 16
#endif
#define INK_FACE_COUNT 10
#define INK_CARDS_PER_ACT 20

/* 卡片来源（cur 编码：主线 <160，本纪 160..231，回声 232..241） */
#define INK_CUR_OWN0  160
#define INK_CUR_ECHO0 (INK_CUR_OWN0 + INK_OWN_COUNT)
#define INK_CUR_CRISIS0 (INK_CUR_ECHO0 + INK_ECHO_COUNT)   /* 回声之后是危机卡 */
/* 危机卡之后是局部支线卡（ink_branch，手写在 ink_data.h 末尾） */
#define INK_CUR_BRANCH0 (INK_CUR_CRISIS0 + INK_CRISIS_COUNT)

typedef struct {
    const char *id, *speaker, *text, *ltext, *rtext;
    int8_t d[8];                        /* L:教民军金  R:教民军金 */
    uint8_t portrait, act, type, king;  /* type 0=主线 1=本纪 2=回声 */
} ink_card_t;

typedef struct {
    const char *r, *ep, *nm, *era, *d0, *w;
    int8_t s[4], inh[4];
} ink_king_t;

typedef struct { const char *key, *title, *desc; int8_t stat, dir; } ink_death_t;
typedef struct { uint16_t card; uint8_t slot; } ink_flag_t;

typedef struct {
    const char *id, *speaker, *text, *ltext, *rtext;
    int8_t d[8];
    uint8_t portrait, act, need_slot, need_val;
} ink_echo_t;

/** 卡面统一视图（主线/本纪/回声都投影成这个） */
typedef struct {
    const char *speaker, *text, *ltext, *rtext;
    int8_t d[8];
    uint8_t portrait, act, type;
} ink_view_t;

/** 运行态 */
typedef struct {
    int8_t   s[4];
    uint8_t  ki;          /* 当前王 0..11 */
    uint8_t  act;         /* 当前幕 1..8 */
    uint8_t  beat;        /* 当前幕已出拍数 0..6 */
    uint8_t  state;       /* 0=看卡 1=死亡 2=图鉴 3=王朝终结 */
    uint8_t  focus;       /* 0=L 1=R */
    uint8_t  death;       /* ink_deaths 下标；255=未死 */
    uint16_t yr2;         /* 半年计数，2 = 第 1 年 */
    uint16_t seen_echo;
    uint32_t used[INK_ACTS];
    uint8_t  flag[5];
    uint16_t echo_mask;
    uint8_t  crisis_at;   /* 本幕危机落在第几拍（0=无） */
    int16_t  cur;
    uint8_t  s0[INK_ACTS];/* 每幕随机起点 1..3 */
} ink_state_t;

/* ── 生命周期 ── */
/** 进页：有存档续玩，否则开新王朝。 */
void ink_enter(ink_state_t *g);
/** 重开本王朝（同一位王，四维回初始）。 */
void ink_restart(ink_state_t *g);
/** 传位下一位王（末王之后回到 I，重开王朝）。 */
void ink_next_king(ink_state_t *g);
/** 存档落盘。 */
void ink_save(const ink_state_t *g);

/* ── 交互 ── */
/** 选择：side 0=左 1=右。非看卡态忽略。 */
void ink_pick(ink_state_t *g, int side);

/* ── 查询（渲染用） ── */
const ink_view_t *ink_view(const ink_state_t *g);
const ink_king_t *ink_king(int ki);
const char *ink_act_name(int act);
/** 在位年数（向上取整，1 起）。 */
int  ink_year(const ink_state_t *g);
/** 死亡标题/描述；idx 越界返回 "—"。 */
const ink_death_t *ink_death(int idx);
/** 末幕三档终局：0=天光大亮 1=独木难支 2=长夜之后（由 ink_state.state==3 时的 death 决定） */
const char *ink_finale_title(int which);
const char *ink_finale_desc(int which);

/* ── 图鉴（跨周目，NVS inkcx） ── */
void    ink_codex_load(void);
uint8_t ink_codex_yr(int ki);          /* 0=未登基；255=在位中；其他=在位年数 */
const char *ink_codex_cause(int ki);   /* 死因短名（"破产之王"这种），无记录返回 "—" */
void    ink_codex_touch(int ki);       /* 登基时解锁 */
int     ink_codex_count(void);

/* 上机自检（临时）：开机自动跑 3 局全流程，串口打印 inkat 日志。
   发布版必须置 0。 */
#define INK_AUTOTEST 0
void ink_autotest(void);