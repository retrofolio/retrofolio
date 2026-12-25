/**
 * @file app_game.c
 * @brief 文字对话游戏《天枢站》：剧情表 + 状态机 + NVS 存档。
 *
 * 剧情写法：一个 node = 对方一段话 + 最多 3 个回复。选项里的 wait_ms 是
 * "玩家按下之后等多久对方才回话"，用来做呼吸感；d_life/d_trust 影响结局。
 * 加新章节只需往 s_nodes[] 追加，逻辑不用动。
 */
#include "app_game.h"

#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "nvs.h"

static const char *TAG = "game";

/* ── 剧情表 ────────────────────────────────────────────────────────────────
   id 即数组下标，必须连续；target 指向别的下标，终局节点 nopt=0。 */

static const game_node_t s_nodes[] = {

/* 0 ── 开场 */
{
    .who = "陈默", .time = "03:12",
    .msg = "有人吗？这里是天枢站……我是陈默。冷却回路爆了，B 舱正在失压，全站只剩这台老电台还有电。",
    .nopt = 3,
    .opt = {
        {  1, 3500,   0,  10, "收到，我在。先说你人在哪。" },
        {  1, 3000,   0,   5, "别慌。报位置、氧气、舱门状态。" },
        {  2, 6000,   0, -10, "……" },
    },
},

/* 1 ── 报位置 */
{
    .who = "陈默", .time = "03:13",
    .msg = "实验舱。舱门卡死了，门外走廊已经失压，能听见气流在嘶嘶地漏。氧气读数，四十一分钟。",
    .nopt = 3,
    .opt = {
        {  3, 5000, -15,   0, "手动泄压开舱门，动作要快。" },
        {  4, 6500,  -5,   0, "走维护通道，从舱底绕过去。" },
        {  5, 8000,   0,  10, "先别动，我这边查图纸。" },
    },
},

/* 2 ── 沉默 */
{
    .who = "陈默", .time = "03:14",
    .msg = "……你还在吗？算了，我自己想办法。",
    .nopt = 2,
    .opt = {
        {  1, 3000,   0,   5, "在，刚才信号断了一下。报位置。" },
        {  6, 5000, -10,   0, "……" },
    },
},

/* 3 ── 泄压开门 */
{
    .who = "陈默", .time = "03:16",
    .msg = "泄完了。耳朵嗡的一声，门弹开了。左臂被门框划了一道，血在渗，不深，但止不住。",
    .nopt = 2,
    .opt = {
        {  7, 4000,  10,   5, "先压迫止血，别管伤口大小。" },
        {  8, 3000, -10,   0, "别停，直接去返回舱。" },
    },
},

/* 4 ── 维护通道 */
{
    .who = "陈默", .time = "03:17",
    .msg = "通道里全是蒸汽，什么都看不清。我扶着管壁往前挪，脚下好像是空的。",
    .nopt = 2,
    .opt = {
        {  7, 7000,   0,   8, "数法兰盘，每三节一个，跟着数走。" },
        {  5, 4000,  -5,   0, "太危险，退回去。" },
    },
},

/* 5 ── 图纸与主控 */
{
    .who = "陈默", .time = "03:18",
    .msg = "图纸在你那边？主控在 C 舱，能远程关掉泄漏阀。可我的钥匙卡还落在实验舱柜子里。",
    .nopt = 2,
    .opt = {
        {  9, 9000,  -5,   5, "先回柜子拿卡，再去 C 舱。" },
        {  8, 4000,   0,   0, "太远了，放弃主控，直接去返回舱。" },
    },
},

/* 6 ── 虚弱 */
{
    .who = "陈默", .time = "03:15",
    .msg = "信号越来越弱……你还能听到我吗？",
    .nopt = 2,
    .opt = {
        { 10, 5000,   0,  10, "听得到！撑住，别闭眼。" },
        { 12, 3000, -20,   0, "……" },
    },
},

/* 7 ── 止住血 */
{
    .who = "陈默", .time = "03:19",
    .msg = "血止住了。站体在慢慢转，结构一直在响，像有人在很远的地方敲铁皮。",
    .nopt = 2,
    .opt = {
        {  8, 3000,   0,   0, "现在去返回舱。" },
        {  9, 5000,  -5,   0, "先去 C 舱关阀，不然撑不到返回。" },
    },
},

/* 8 ── 返回舱 */
{
    .who = "陈默", .time = "03:22",
    .msg = "返回舱……座椅还在，仪表是暗的。燃料表停在零。",
    .nopt = 2,
    .opt = {
        { 11, 8000,  -5,   5, "从辅助罐手动补注，阀在座椅左下方。" },
        { 15, 6000,   0,   0, "别动了，留在站上等救援。" },
    },
},

/* 9 ── 关阀 */
{
    .who = "陈默", .time = "03:21",
    .msg = "阀关上了。压力稳住了。……我手一直在抖，刚才差一点就按错。",
    .nopt = 2,
    .opt = {
        {  8, 3500,   0,  10, "做得很好。现在去返回舱。" },
        { 13, 4000,   0,   5, "坐下，深呼吸三十秒再走。" },
    },
},

/* 10 ── 还活着 */
{
    .who = "陈默", .time = "03:16",
    .msg = "我在……我还在。谢谢你没放弃。",
    .nopt = 1,
    .opt = {
        {  8, 5000,   0,  10, "往返回舱走，我一路陪着。" },
    },
},

/* 11 ── 补注完成 */
{
    .who = "陈默", .time = "03:24",
    .msg = "补上了。倒计时九十秒。……如果我回不去，替我跟我女儿说一声，爸爸不是不想回家。",
    .nopt = 2,
    .opt = {
        { 14, 6000,   0,  10, "自己去说。点火。" },
        { 15, 4000,   0, -10, "……" },
    },
},

/* 12 ── 失联（终局 C） */
{
    .who = "—", .time = "03:31",
    .msg = "……频道里只剩静电。你喊了很久，没有回应。",
    .nopt = 0,
},

/* 13 ── 缓一缓 */
{
    .who = "陈默", .time = "03:22",
    .msg = "好。我坐下了。听着你这边的呼吸声，比什么都好。",
    .nopt = 1,
    .opt = {
        {  8, 4000,   0,   5, "走吧，我在。" },
    },
},

/* 14 ── 结局 A：返航 */
{
    .who = "陈默", .time = "03:26",
    .msg = "点火了。天枢在舷窗里变小，地球在变大。……谢谢你，地面。到站了再联系。",
    .nopt = 0,
},

/* 15 ── 结局 B：留守 */
{
    .who = "陈默", .time = "03:28",
    .msg = "我没走成。但我还活着，氧气够撑到下一班船。……别挂断，好吗。",
    .nopt = 0,
},
};

#define NODE_COUNT ((int)(sizeof(s_nodes) / sizeof(s_nodes[0])))

static const char *const s_ns = "game";

/* ── 内部 ───────────────────────────────────────────────────────────────── */

static void log_push(game_state_t *g, const char *text, int mine)
{
    if (g->log_n >= GAME_LOG_MAX) {
        for (int i = 1; i < GAME_LOG_MAX; i++) g->log[i - 1] = g->log[i];
        g->log_n = GAME_LOG_MAX - 1;
    }
    g->log[g->log_n].text = text;
    g->log[g->log_n].mine = (uint8_t)(mine ? 1 : 0);
    g->log_n++;
}

/** 进入某节点：把对方消息推进 log，重置焦点，按需判结局。 */
static void enter_node(game_state_t *g, int id)
{
    /* 生命归零：不管走哪条路都收束到失联 */
    if (g->life <= 0) {
        g->life = 0;
        id = 12;
    }
    if (id < 0 || id >= NODE_COUNT) id = 12;

    g->node  = id;
    g->focus = 0;
    g->state = (s_nodes[id].nopt > 0) ? 0 : 2;
    if (g->state == 2) {
        g->ending = (id == 14) ? 1 : (id == 15) ? 2 : 3;
    }
    log_push(g, s_nodes[id].msg, 0);
    game_save(g);
    ESP_LOGI(TAG, "node %d life=%d trust=%d state=%d", g->node, g->life, g->trust, g->state);
}

/* ── 对外 ───────────────────────────────────────────────────────────────── */

void game_reset(game_state_t *g)
{
    memset(g, 0, sizeof(*g));
    g->life  = 100;
    g->trust = 30;
    g->pick  = -1;
    g->log_n = 0;
    enter_node(g, 0);
}

bool game_has_save(void)
{
    nvs_handle_t h;
    if (nvs_open(s_ns, NVS_READONLY, &h) != ESP_OK) return false;
    int32_t v = -1;
    esp_err_t e = nvs_get_i32(h, "node", &v);
    nvs_close(h);
    return (e == ESP_OK && v >= 0 && v < NODE_COUNT);
}

void game_resume(game_state_t *g)
{
    nvs_handle_t h;
    if (nvs_open(s_ns, NVS_READONLY, &h) != ESP_OK) { game_reset(g); return; }

    int32_t node = 0, life = 100, trust = 30, end = 0;
    if (nvs_get_i32(h, "node",  &node)  != ESP_OK ||
        nvs_get_i32(h, "life",  &life)  != ESP_OK ||
        nvs_get_i32(h, "trust", &trust) != ESP_OK) {
        nvs_close(h);
        game_reset(g);
        return;
    }
    nvs_get_i32(h, "end", &end);
    nvs_close(h);

    memset(g, 0, sizeof(*g));
    g->pick  = -1;
    g->log_n = 0;
    g->life  = (int)life;
    g->trust = (int)trust;
    if (node < 0 || node >= NODE_COUNT) node = 0;

    g->node  = (int)node;
    g->focus = 0;
    g->state = (s_nodes[g->node].nopt > 0) ? 0 : 2;
    g->ending = (int)end;
    if (g->state == 2 && g->ending == 0)
        g->ending = (g->node == 14) ? 1 : (g->node == 15) ? 2 : 3;
    log_push(g, s_nodes[g->node].msg, 0);
    ESP_LOGI(TAG, "resume node %d life=%d trust=%d end=%d", g->node, g->life, g->trust, g->ending);
}

void game_save(const game_state_t *g)
{
    nvs_handle_t h;
    if (nvs_open(s_ns, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_i32(h, "node",  g->node);
    nvs_set_i32(h, "life",  g->life);
    nvs_set_i32(h, "trust", g->trust);
    nvs_set_i32(h, "end",   g->ending);
    nvs_commit(h);
    nvs_close(h);
}

const game_node_t *game_cur(const game_state_t *g)
{
    int id = g->node;
    if (id < 0 || id >= NODE_COUNT) id = 0;
    return &s_nodes[id];
}

void game_pick(game_state_t *g, int idx)
{
    if (g->state != 0) return;
    const game_node_t *n = game_cur(g);
    if (idx < 0 || idx >= n->nopt) return;

    const game_opt_t *o = &n->opt[idx];

    /* 玩家这句话立刻上屏，然后进入等待 */
    log_push(g, o->label, 1);
    g->pick = g->log_n - 1;

    g->life  += o->d_life;
    g->trust += o->d_trust;
    if (g->life > 100)  g->life = 100;
    if (g->life < 0)    g->life = 0;
    if (g->trust > 100) g->trust = 100;
    if (g->trust < 0)   g->trust = 0;

    g->state = 1;
    g->opt_sel = idx;
    g->wait_end_us = esp_timer_get_time() + (int64_t)o->wait_ms * 1000;
    ESP_LOGI(TAG, "pick %d -> node %d in %dms (life=%d trust=%d)",
             idx, o->target, o->wait_ms, g->life, g->trust);
}

bool game_tick(game_state_t *g, int64_t now_us)
{
    if (g->state != 1) return false;
    if (now_us < g->wait_end_us) return false;

    const game_node_t *n = game_cur(g);
    int idx = g->opt_sel;
    if (idx < 0 || idx >= n->nopt) idx = 0;

    enter_node(g, n->opt[idx].target);
    return true;
}

int game_wait_left_ms(const game_state_t *g, int64_t now_us)
{
    if (g->state != 1) return 0;
    int64_t d = (g->wait_end_us - now_us) / 1000;
    return d > 0 ? (int)d : 0;
}

int game_wait_pct(const game_state_t *g, int64_t now_us)
{
    if (g->state != 1) return 0;
    const game_node_t *n = game_cur(g);
    int idx = (g->opt_sel >= 0 && g->opt_sel < n->nopt) ? g->opt_sel : 0;
    int total = n->opt[idx].wait_ms > 0 ? n->opt[idx].wait_ms : 1;
    int left  = game_wait_left_ms(g, now_us);
    int done  = total - left;
    if (done < 0) done = 0;
    if (done > total) done = total;
    return done * 100 / total;
}

const char *game_ending_title(int ending)
{
    switch (ending) {
    case 1:  return "返航";
    case 2:  return "留守";
    case 3:  return "失联";
    default: return "—";
    }
}