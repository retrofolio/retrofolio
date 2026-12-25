/**
 * @file app_game.h
 * @brief 文字对话游戏（天枢站）：上屏信息框 + 下屏仪表板。
 *
 * 数据驱动：剧情写在 app_game.c 的 s_nodes[] 里，一个节点 = 一段对方消息 +
 * 最多 3 个回复选项。选项带延迟（毫秒）与生命/信任增减，选完进入"等待回应"，
 * 倒计时到点才把对方下一句推上来——这是 Lifeline 那种"对面真的在打字"的节奏。
 *
 * 存档：NVS namespace "game"，只存 节点/生命/信任/结局/上次选项，
 * 消息历史不落盘（重启后从当前节点的正文重新显示，观感一致）。
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>

#define GAME_OPT_MAX 3
#define GAME_LOG_MAX 4

/** 对话里的一条消息（对方说的 / 自己选的）。 */
typedef struct {
    const char *text;   /* UTF-8；指向静态剧情表或选项文案，不拥有内存 */
    uint8_t     mine;   /* 1 = 玩家自己说的（显示时加前缀与缩进） */
} game_line_t;

/** 一个回复选项。 */
typedef struct {
    int16_t     target;  /* 跳转节点；-1 = 按当前状态判定结局 */
    int16_t     wait_ms; /* 玩家选完 → 对方回话的等待 */
    int8_t      d_life;  /* 生命增减（-100..100） */
    int8_t      d_trust; /* 信任增减 */
    const char *label;   /* 选项文案（UTF-8） */
} game_opt_t;

/** 一个剧情节点。 */
typedef struct {
    const char *who;              /* 对方呼号 */
    const char *time;             /* 故事内时间 "03:12" */
    const char *msg;              /* 对方消息正文 */
    uint8_t     nopt;             /* 选项数 0..GAME_OPT_MAX（0 = 终局页） */
    game_opt_t  opt[GAME_OPT_MAX];
} game_node_t;

/** 运行态（放在 ui_t 里）。 */
typedef struct {
    int         node;         /* 当前节点 id */
    int         life;         /* 0..100 */
    int         trust;        /* 0..100 */
    int         focus;        /* 选项焦点 0..nopt-1 */
    int         state;        /* 0=待选 1=等待回应 2=结局 */
    int64_t     wait_end_us;  /* 等待结束时刻（esp_timer_get_time） */
    int         ending;       /* 0=无 1=返航 2=留守 3=失联 */
    int         pick;         /* 等待/结局页显示的玩家上一句（log 下标，-1 无） */
    int         opt_sel;      /* 已选选项下标：等待到点后按它跳节点 */
    game_line_t log[GAME_LOG_MAX];
    int         log_n;
} game_state_t;

/** 从第一节点重开（清空进度，不立刻落盘）。 */
void game_reset(game_state_t *g);

/** 读档续玩；没有存档则等价于 game_reset。 */
void game_resume(game_state_t *g);

/** 是否有可续的存档。 */
bool game_has_save(void);

/** 落盘当前进度（节点/生命/信任/结局）。 */
void game_save(const game_state_t *g);

/** 当前节点。 */
const game_node_t *game_cur(const game_state_t *g);

/** 选择一个选项：立即把玩家这句话推进 log，进入等待。越界忽略。 */
void game_pick(game_state_t *g, int idx);

/** 每拍推进：等待到点则切到目标节点（或判结局）。返回 true 表示画面有变化。 */
bool game_tick(game_state_t *g, int64_t now_us);

/** 等待剩余毫秒；<=0 表示已到点或不在等待态。 */
int game_wait_left_ms(const game_state_t *g, int64_t now_us);

/** 等待进度 0..100（不在等待态返回 0）。 */
int game_wait_pct(const game_state_t *g, int64_t now_us);

/** 结局标题（中文），ending=0 返回 "—"。 */
const char *game_ending_title(int ending);