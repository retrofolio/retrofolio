/**
 * @file app_adv.h
 * @brief 《巨洞冒险》(Colossal Cave Adventure) 350 分完整汉化版 — Retrofolio 双屏引擎
 *
 * 架构口径（适配 ESP32-S3 单线程主循环）：
 *  - 纯 C99，零 malloc，零阻塞循环，单步驱动（adv_init / adv_step / adv_move）；
 *  - 45 个经典房间、12 件宝藏、矮人飞斧战、海盗劫宝、巨蚌三叉戟、巨魔桥+金蛋召回、
 *    徒手屠龙、喂熊解链、迷宫换电池、4 个魔法咒语及 350 分终局仓库爆破；
 *  - 全部状态收拢在 adv_state_t（约 1.5KB），可直接二进制读写 /sdcard/adv.sav；
 *  - 上屏（792x272 墨水屏）负责房间描述与分页正文；下屏（256x64 OLED）负责出口/状态、
 *    4 槽上下文快捷动作与零延迟命令行输入。
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ADV_ROOM_COUNT     45
#define ADV_ITEM_COUNT     21
#define ADV_TREASURE_N     12
#define ADV_OUT_CAP        1280   /* 单回合上屏输出缓冲（UTF-8） */
#define ADV_CMD_CAP        32     /* 下屏命令行缓冲 */
#define ADV_QUICK_MAX      4      /* 下屏快捷槽（对应数字键 1..4） */
#define ADV_LAMP_INIT      330    /* 初始提灯油量 */
#define ADV_LAMP_REFILL    300    /* 新电池补充油量 */
#define ADV_SCORE_MAX      350    /* 经典 350 分满分 */
#define ADV_MAX_LIVES      3      /* 老巫师复活次数上限 */

typedef enum {
    ADV_DIR_N = 0,
    ADV_DIR_S,
    ADV_DIR_E,
    ADV_DIR_W,
    ADV_DIR_U,
    ADV_DIR_D,
    ADV_DIR_COUNT
} adv_dir_t;

typedef enum {
    /* 工具与机关道具 (0..8) */
    ADV_ITEM_KEYS = 0,     /* 铜钥匙 */
    ADV_ITEM_LAMP,         /* 黄铜提灯 */
    ADV_ITEM_CAGE,         /* 柳条鸟笼 */
    ADV_ITEM_ROD,          /* 黑曜石魔杖 */
    ADV_ITEM_BIRD,         /* 小黄鸟 */
    ADV_ITEM_FOOD,         /* 探险干粮 */
    ADV_ITEM_AXE,          /* 矮人手斧 */
    ADV_ITEM_BATTERY,      /* 备用电池 */
    ADV_ITEM_BLAST_ROD,    /* 爆破魔杖（终局道具） */

    /* 12 件经典宝藏 (9..20) */
    ADV_ITEM_NUGGET,       /* 1. 狗头金块 */
    ADV_ITEM_DIAMOND,      /* 2. 璀璨钻石 */
    ADV_ITEM_JEWELRY,      /* 3. 珍贵珠宝 */
    ADV_ITEM_SILVER,       /* 4. 银条 */
    ADV_ITEM_COINS,        /* 5. 稀世硬币 */
    ADV_ITEM_PEARL,        /* 6. 巨型珍珠 */
    ADV_ITEM_EMERALD,      /* 7. 鸽血翡翠 */
    ADV_ITEM_PYRAMID,      /* 8. 白金金字塔 */
    ADV_ITEM_EGGS,         /* 9. 黄金巨蛋 */
    ADV_ITEM_TRIDENT,      /* 10. 宝石三叉戟 */
    ADV_ITEM_RUG,          /* 11. 波斯地毯 */
    ADV_ITEM_CHAIN,        /* 12. 黄金链条 */
} adv_item_id_t;

typedef struct {
    char label[24];        /* 下屏短标签，如 "1:掷手斧" */
    char cmd[24];          /* 送入 adv_step() 的指令 */
} adv_quick_t;

typedef struct {
    uint32_t magic;                      /* 0x41445632 "ADV2" */
    uint8_t  room;                       /* 当前房间 0..ADV_ROOM_COUNT-1 */
    uint8_t  item_loc[ADV_ITEM_COUNT];   /* 房间号；0xFF=背包，0xFE=已消耗/未出现 */
    uint8_t  visited[ADV_ROOM_COUNT];    /* 探索标记 */
    uint32_t rng_state;                  /* 轻量确定性 PRNG（存档一致） */

    /* 核心机关标志 */
    bool     grate_open;                 /* 铁栅门已开 (+10) */
    bool     lamp_on;                    /* 提灯点亮 */
    uint16_t lamp_oil;                   /* 剩余灯油 */
    bool     battery_used;               /* 电池已用 */
    bool     bird_caged;                 /* 小鸟在笼中 */
    bool     snake_gone;                 /* 巨蛇已驱 (+10) */
    bool     bridge_up;                  /* 水晶桥已架 (+10) */
    bool     clam_opened;                /* 巨蚌已撬开 */
    bool     troll_paid;                 /* 巨魔已收过路费 (+10) */
    bool     dragon_dead;                /* 巨龙已死 (+10) */
    bool     dragon_ask;                 /* 徒手屠龙二次确认等待态 */
    bool     bear_fed;                   /* 黑熊已喂饱 */
    bool     chain_unlocked;             /* 黄金链条已解锁 (+10) */

    /* 矮人与海盗 */
    uint8_t  dwarves_left;               /* 剩余游荡矮人数（初始 3） */
    bool     dwarf_here;                 /* 当前房间是否有矮人 */
    bool     dwarf_killed_any;           /* 击退过矮人 (+10) */
    bool     pirate_struck;              /* 海盗是否已劫宝 */
    bool     pirate_found;               /* 是否已找到海盗藏宝洞 */

    /* 生命与终局 */
    uint8_t  deaths;                     /* 死亡复活次数 0..ADV_MAX_LIVES */
    bool     endgame;                    /* 是否已进入终局仓库 */
    bool     rod_placed;                 /* 终局爆破魔杖是否已就位 */
    bool     won;                        /* 是否已达成 350 分通关 */

    /* 统计与双屏缓冲 */
    uint16_t turns;
    uint16_t score;
    uint8_t  page;
    char     cmd[ADV_CMD_CAP];
    char     out[ADV_OUT_CAP];
} adv_state_t;

void adv_init(adv_state_t *g);
bool adv_load(adv_state_t *g, const char *path);
bool adv_save(const adv_state_t *g, const char *path);

bool adv_step(adv_state_t *g, const char *cmd);
bool adv_move(adv_state_t *g, adv_dir_t dir);

const char *adv_room_name(const adv_state_t *g);
void adv_exits_str(const adv_state_t *g, char *buf, size_t cap);
int  adv_build_quicks(const adv_state_t *g, adv_quick_t out[ADV_QUICK_MAX]);
int  adv_inv_count(const adv_state_t *g);
int  adv_treasure_stored(const adv_state_t *g);
int  adv_calc_score(const adv_state_t *g);
const char *adv_rank_name(int score);

#ifdef __cplusplus
}
#endif
