/**
 * @file app_adv.c
 * @brief 《巨洞冒险》(Colossal Cave Adventure) 350 分完整汉化版核心引擎
 */
#include "app_adv.h"
#include <stdio.h>
#include <string.h>
#include <stdarg.h>
#include <ctype.h>

#define ADV_MAGIC      0x41445632u
#define LOC_INV        0xFFu
#define LOC_NONE       0xFEu
#define NO_EXIT        0xFFu
#define INV_LIMIT      7

/* 45 个经典房间 ID */
enum {
    R_ROAD = 0,        /* 0  路尽头 */
    R_HOUSE,           /* 1  红砖小屋（存宝藏点） */
    R_HILL,            /* 2  林间山丘 */
    R_VALLEY,          /* 3  溪谷 */
    R_SLIT,            /* 4  河床岩缝 */
    R_GRATE_OUT,       /* 5  铁栅门外 */
    R_GRATE_IN,        /* 6  铁栅门下 */
    R_COBBLE,          /* 7  鹅卵石通道 */
    R_DEBRIS,          /* 8  碎石室（XYZZY） */
    R_CANYON,          /* 9  倾斜峡谷 */
    R_BIRD,            /* 10 飞鸟室 */
    R_PIT,             /* 11 小坑顶 */
    R_MISTS,           /* 12 迷雾大厅（金块） */
    R_FISSURE_E,       /* 13 裂隙东岸 */
    R_FISSURE_W,       /* 14 裂隙西岸（钻石） */
    R_KING,            /* 15 王座厅（巨蛇） */
    R_SOUTH_CH,        /* 16 南侧密室（珠宝） */
    R_WEST_CH,         /* 17 西侧密室（硬币） */
    R_COMPLEX,         /* 18 复杂岔路 */
    R_SHELL,           /* 19 贝壳室（巨蚌→珍珠） */
    R_DEAD_PIRATE,     /* 20 海盗藏宝洞 */
    R_Y2,              /* 21 Y2 岩室（银条 / PLUGH / PLOVER） */
    R_JUMBLE,          /* 22 混乱岩室 */
    R_WINDOW,          /* 23 悬崖窗台 */
    R_PLOVER,          /* 24 翡翠室（翡翠 / PLOVER） */
    R_DARK,            /* 25 暗室（白金金字塔） */
    R_TROLL_SW,        /* 26 裂缝西南岸（巨魔桥） */
    R_TROLL_NE,        /* 27 裂缝东北岸 */
    R_ORIENTAL,        /* 28 东方大厅 */
    R_VOLCANO,         /* 29 火山口边缘 */
    R_DRAGON,          /* 30 龙穴（巨龙 / 波斯地毯） */
    R_SWISS,           /* 31 瑞士奶酪室 */
    R_EAST_CANYON,     /* 32 东方峡谷 */
    R_GIANT,           /* 33 巨型室（金蛋） */
    R_WATERFALL,       /* 34 瀑布洞穴（三叉戟） */
    R_SOFT,            /* 35 柔美室 */
    R_MAZE_1,          /* 36 扭曲迷宫·甲 */
    R_MAZE_2,          /* 37 扭曲迷宫·乙 */
    R_MAZE_3,          /* 38 扭曲迷宫·丙（电池售货机） */
    R_MAZE_4,          /* 39 扭曲迷宫·丁 */
    R_BARREN_OUT,      /* 40 贫瘠室外 */
    R_BARREN,          /* 41 贫瘠室（黑熊 / 黄金链条） */
    R_BEDQUILT,        /* 42 拼布洞穴 */
    R_END_NE,          /* 43 终局仓库·东北端 */
    R_END_SW,          /* 44 终局仓库·西南端（镜面墙） */
};

typedef struct {
    const char *name;
    const char *desc;
    bool        dark;
    bool        deep;   /* 矮人/海盗可能出没的深层区 */
    uint8_t     exits[ADV_DIR_COUNT]; /* N, S, E, W, U, D */
} adv_room_t;

typedef struct {
    const char *name;
    const char *key;
    const char *ground;
    bool        treasure;
    uint8_t     init_room;
} adv_item_def_t;

static const adv_room_t ROOMS[ADV_ROOM_COUNT] = {
    [R_ROAD] = {
        "路尽头",
        "你站在土路尽头，东边是一座红砖小屋。四周森林茂密，一道清溪从屋旁流过，向南注入溪谷。",
        false, false, { R_HILL, R_VALLEY, R_HOUSE, R_HILL, NO_EXIT, NO_EXIT }
    },
    [R_HOUSE] = {
        "红砖小屋",
        "红砖小屋是溪流的泉眼泵房，屋里整齐放着探险补给。将地下寻得的 12 件宝藏全部带回此处放下即可触发终局。",
        false, false, { NO_EXIT, NO_EXIT, NO_EXIT, R_ROAD, NO_EXIT, NO_EXIT }
    },
    [R_HILL] = {
        "林间山丘",
        "你登上路西的小山丘。东面是土路尽头和红砖小屋，南面林海绵延至溪谷。",
        false, false, { NO_EXIT, R_VALLEY, R_ROAD, NO_EXIT, NO_EXIT, NO_EXIT }
    },
    [R_VALLEY] = {
        "溪谷",
        "溪水在乱石间叮咚作响，顺着山势一路向南。北面回土路尽头。",
        false, false, { R_ROAD, R_SLIT, NO_EXIT, R_HILL, NO_EXIT, NO_EXIT }
    },
    [R_SLIT] = {
        "河床岩缝",
        "溪水流到这里全部渗入一条两寸宽的岩缝。顺着干涸河床继续向南是一处凹地。",
        false, false, { R_VALLEY, R_GRATE_OUT, NO_EXIT, NO_EXIT, NO_EXIT, NO_EXIT }
    },
    [R_GRATE_OUT] = {
        "铁栅门外",
        "你站在二十英尺深的凹地底部，脚下嵌着一扇厚重的钢铁栅门，通向庞大幽深的地下洞穴。",
        false, false, { R_SLIT, NO_EXIT, NO_EXIT, NO_EXIT, NO_EXIT, R_GRATE_IN }
    },
    [R_GRATE_IN] = {
        "铁栅门下",
        "铁栅门下方的小石室，天光从头顶铁栅洒下。西边是一条低矮的鹅卵石通道。",
        false, false, { NO_EXIT, NO_EXIT, NO_EXIT, R_COBBLE, R_GRATE_OUT, NO_EXIT }
    },
    [R_COBBLE] = {
        "鹅卵石通道",
        "你弯腰走在铺满鹅卵石的狭窄隧道里。东边透出微弱天光，西边则一片漆黑。",
        false, false, { NO_EXIT, NO_EXIT, R_GRATE_IN, R_DEBRIS, NO_EXIT, NO_EXIT }
    },
    [R_DEBRIS] = {
        "碎石室",
        "洞顶崩落的碎石堆满地面。西边有倾斜峡谷向上延伸。岩壁刻着炭字：咒语 XYZZY。",
        true, false, { NO_EXIT, NO_EXIT, R_COBBLE, R_CANYON, R_CANYON, NO_EXIT }
    },
    [R_CANYON] = {
        "倾斜峡谷",
        "陡峭的东西向石缝，东低西高。往西走能听见前方传来清脆鸟鸣。",
        true, false, { NO_EXIT, NO_EXIT, R_DEBRIS, R_BIRD, R_BIRD, R_DEBRIS }
    },
    [R_BIRD] = {
        "飞鸟室",
        "宽敞高耸的天然溶洞，岩壁回荡细微风声。东通倾斜峡谷，西通小坑顶。",
        true, false, { NO_EXIT, NO_EXIT, R_CANYON, R_PIT, NO_EXIT, NO_EXIT }
    },
    [R_PIT] = {
        "小坑顶",
        "深坑边缘，粗凿石阶盘旋向下，隐没在乳白色雾气之中。东回飞鸟室。",
        true, false, { NO_EXIT, NO_EXIT, R_BIRD, NO_EXIT, NO_EXIT, R_MISTS }
    },
    [R_MISTS] = {
        "迷雾大厅",
        "宏阔的地下厅堂！白雾从西面裂隙涌出。北通王座厅，南通迷宫入口，西去裂隙东岸，上回小坑顶。",
        true, true, { R_KING, R_MAZE_1, NO_EXIT, R_FISSURE_E, R_PIT, NO_EXIT }
    },
    [R_FISSURE_E] = {
        "裂隙东岸",
        "深不见底的漆黑裂隙横亘在西面，宽得无法跳跃。东回迷雾大厅。",
        true, true, { NO_EXIT, NO_EXIT, R_MISTS, R_FISSURE_W, NO_EXIT, NO_EXIT }
    },
    [R_FISSURE_W] = {
        "裂隙西岸",
        "深渊裂隙西岸，岩壁晶石微闪。东经水晶桥回东岸，西通瑞士奶酪室。",
        true, true, { NO_EXIT, NO_EXIT, R_FISSURE_E, R_SWISS, NO_EXIT, NO_EXIT }
    },
    [R_KING] = {
        "王座厅",
        "宏伟的山王大厅，四面拱门林立。东回迷雾大厅，南去南侧密室，西去西侧密室，北通 Y2 岩室。",
        true, true, { R_Y2, R_SOUTH_CH, R_MISTS, R_WEST_CH, NO_EXIT, NO_EXIT }
    },
    [R_SOUTH_CH] = {
        "南侧密室",
        "王座厅南侧的幽静石室，石壁雕着古老纹饰。北回王座厅。",
        true, true, { R_KING, NO_EXIT, NO_EXIT, NO_EXIT, NO_EXIT, NO_EXIT }
    },
    [R_WEST_CH] = {
        "西侧密室",
        "王座厅西侧的宽敞石室。东回王座厅，西面有一条暗道通往复杂岔路。",
        true, true, { NO_EXIT, NO_EXIT, R_KING, R_COMPLEX, NO_EXIT, NO_EXIT }
    },
    [R_COMPLEX] = {
        "复杂岔路",
        "多条通道在此交汇！东回西侧密室，北通贝壳室，西通拼布洞穴，向上可爬往柔美室。",
        true, true, { R_SHELL, R_BEDQUILT, R_WEST_CH, R_BEDQUILT, R_SOFT, NO_EXIT }
    },
    [R_SHELL] = {
        "贝壳室",
        "地面铺满远古海贝化石。南回复杂岔路，东通贫瘠室外。",
        true, true, { NO_EXIT, R_COMPLEX, R_BARREN_OUT, NO_EXIT, NO_EXIT, NO_EXIT }
    },
    [R_DEAD_PIRATE] = {
        "海盗藏宝洞",
        "迷宫深处的一处隐蔽死胡同，墙角堆着空朗姆酒桶和海盗的脏披风。南面可退回迷宫丁。",
        true, false, { NO_EXIT, R_MAZE_4, NO_EXIT, NO_EXIT, NO_EXIT, NO_EXIT }
    },
    [R_Y2] = {
        "Y2 岩室",
        "洞中巨石刻着巨大的「Y2」，旁注：念 PLUGH 可直返小屋；空手念 PLOVER 可跃往翡翠室。南回王座厅，东去混乱岩室，西去悬崖窗台。",
        true, true, { NO_EXIT, R_KING, R_JUMBLE, R_WINDOW, NO_EXIT, NO_EXIT }
    },
    [R_JUMBLE] = {
        "混乱岩室",
        "乱石嶙峋的过渡洞穴。西回 Y2 岩室，向上通往裂缝西南岸。",
        true, true, { NO_EXIT, NO_EXIT, NO_EXIT, R_Y2, R_TROLL_SW, NO_EXIT }
    },
    [R_WINDOW] = {
        "悬崖窗台",
        "岩壁开出一个天然石窗，俯瞰深渊对岸隐约可见微光。东回 Y2 岩室。",
        true, false, { NO_EXIT, NO_EXIT, R_Y2, NO_EXIT, NO_EXIT, NO_EXIT }
    },
    [R_PLOVER] = {
        "翡翠室",
        "洞壁折射出幽幽绿光的秘密洞室。东北有极窄的缝隙通往暗室，念 PLOVER 可返回 Y2 岩室（限空手或仅携翡翠）。",
        false, false, { R_DARK, NO_EXIT, R_DARK, NO_EXIT, NO_EXIT, NO_EXIT }
    },
    [R_DARK] = {
        "暗室",
        "静谧的玄武岩密室，石台上的古老符文散发出幽微银光，勉强照亮四周。南回翡翠室。",
        false, false, { NO_EXIT, R_PLOVER, NO_EXIT, R_PLOVER, NO_EXIT, NO_EXIT }
    },
    [R_TROLL_SW] = {
        "裂缝西南岸",
        "一座摇摇欲坠的石桥横跨在深邃的地下峡谷上。北过石桥到东北岸，下回混乱岩室。",
        true, true, { R_TROLL_NE, NO_EXIT, NO_EXIT, NO_EXIT, NO_EXIT, R_JUMBLE }
    },
    [R_TROLL_NE] = {
        "裂缝东北岸",
        "石桥东北端。南过桥回西南岸，东入东方大厅，北望火山口边缘。",
        true, true, { R_VOLCANO, R_TROLL_SW, R_ORIENTAL, NO_EXIT, NO_EXIT, NO_EXIT }
    },
    [R_ORIENTAL] = {
        "东方大厅",
        "岩壁上绘着褪色的古代东方壁画，气势恢宏。西回裂缝东北岸，南通龙穴，北下拼布洞穴。",
        true, true, { R_BEDQUILT, R_DRAGON, NO_EXIT, R_TROLL_NE, NO_EXIT, NO_EXIT }
    },
    [R_VOLCANO] = {
        "火山口边缘",
        "脚下是滚烫的熔岩裂谷，热浪扑面而来，壮观无比！南回裂缝东北岸。",
        false, false, { NO_EXIT, R_TROLL_NE, NO_EXIT, NO_EXIT, NO_EXIT, NO_EXIT }
    },
    [R_DRAGON] = {
        "龙穴",
        "焦黑宽阔的地下大殿，空气中弥漫着硫磺气息。北回东方大厅。",
        true, false, { R_ORIENTAL, NO_EXIT, NO_EXIT, NO_EXIT, NO_EXIT, NO_EXIT }
    },
    [R_SWISS] = {
        "瑞士奶酪室",
        "岩壁布满蜂窝般的孔洞。东回裂隙西岸，西去东方峡谷，南通拼布洞穴。",
        true, true, { NO_EXIT, R_BEDQUILT, R_FISSURE_W, R_EAST_CANYON, NO_EXIT, NO_EXIT }
    },
    [R_EAST_CANYON] = {
        "东方峡谷",
        "幽深笔直的地下峡谷，水声隆隆。东回瑞士奶酪室，北入巨型室。",
        true, true, { R_GIANT, NO_EXIT, R_SWISS, NO_EXIT, NO_EXIT, NO_EXIT }
    },
    [R_GIANT] = {
        "巨型室",
        "天花板高不可见，岩壁上刻着古老的巨人咒语「FEE FIE FOE FOO」（念 fee 可将金蛋召回此室）。南回东方峡谷，北去瀑布洞穴。",
        true, true, { R_WATERFALL, R_EAST_CANYON, NO_EXIT, NO_EXIT, NO_EXIT, NO_EXIT }
    },
    [R_WATERFALL] = {
        "瀑布洞穴",
        "一道奔腾的地下瀑布轰鸣而下，水雾氤氲。南回巨型室。",
        true, true, { NO_EXIT, R_GIANT, NO_EXIT, NO_EXIT, NO_EXIT, NO_EXIT }
    },
    [R_SOFT] = {
        "柔美室",
        "岩壁覆满厚厚的白色苔藓，脚感如地毯般柔软，角落里静静躺着一只天鹅绒靠垫。下回复杂岔路。",
        true, false, { NO_EXIT, NO_EXIT, NO_EXIT, NO_EXIT, NO_EXIT, R_COMPLEX }
    },
    [R_MAZE_1] = {
        "扭曲迷宫·甲",
        "你置身于一连串一模一样的扭曲小通道中。北回迷雾大厅，东/南/西均有岔口。",
        true, true, { R_MISTS, R_MAZE_2, R_MAZE_3, R_MAZE_2, NO_EXIT, NO_EXIT }
    },
    [R_MAZE_2] = {
        "扭曲迷宫·乙",
        "一连串一模一样的扭曲小通道。北回甲，东去丙，南去丁。",
        true, true, { R_MAZE_1, R_MAZE_4, R_MAZE_3, R_MAZE_1, NO_EXIT, NO_EXIT }
    },
    [R_MAZE_3] = {
        "扭曲迷宫·丙",
        "迷宫角落里竟然立着一台生锈的旧电池售货机！上面贴着纸条：免费试机，按按钮（get battery）即可出货。西回乙，南去丁。",
        true, true, { R_MAZE_1, R_MAZE_4, NO_EXIT, R_MAZE_2, NO_EXIT, NO_EXIT }
    },
    [R_MAZE_4] = {
        "扭曲迷宫·丁",
        "一连串扭曲小通道的深处，北面隐约有一条不起眼的暗缝通往海盗藏宝洞。东回丙，西回乙。",
        true, true, { R_DEAD_PIRATE, R_MAZE_1, R_MAZE_3, R_MAZE_2, NO_EXIT, NO_EXIT }
    },
    [R_BARREN_OUT] = {
        "贫瘠室外",
        "石门上方刻着醒目的警告：「前方贫瘠室有熊出没，切勿惊扰！」东进贫瘠室，西回贝壳室。",
        true, false, { NO_EXIT, NO_EXIT, R_BARREN, R_SHELL, NO_EXIT, NO_EXIT }
    },
    [R_BARREN] = {
        "贫瘠室",
        "空旷粗粝的岩洞，墙角钉着粗铁环。西回贫瘠室外。",
        true, false, { NO_EXIT, NO_EXIT, NO_EXIT, R_BARREN_OUT, NO_EXIT, NO_EXIT }
    },
    [R_BEDQUILT] = {
        "拼布洞穴",
        "五彩岩层如拼布般交错。北去瑞士奶酪室，东去复杂岔路，南去东方大厅。",
        true, true, { R_SWISS, R_ORIENTAL, R_COMPLEX, R_SWISS, NO_EXIT, NO_EXIT }
    },
    [R_END_NE] = {
        "终局仓库·东北端",
        "老巫师的地下宝库！货架上堆满发亮的探险道具，西面是一条长廊通往西南端的巨大镜面墙。若已在镜墙放下爆破魔杖，在此念 BLAST 即可安全引爆！",
        false, false, { NO_EXIT, NO_EXIT, NO_EXIT, R_END_SW, NO_EXIT, NO_EXIT }
    },
    [R_END_SW] = {
        "终局仓库·西南端",
        "长廊尽头是一面封死去路的巨大水晶镜墙，镜后隐约可见通往地面主宝库的密门。把爆破魔杖留在这里（drop blast），再退回东北端引爆（blast）！",
        false, false, { NO_EXIT, NO_EXIT, R_END_NE, NO_EXIT, NO_EXIT, NO_EXIT }
    },
};

static const adv_item_def_t ITEMS[ADV_ITEM_COUNT] = {
    [ADV_ITEM_KEYS]      = { "铜钥匙",     "keys",    "地上有一串沉甸甸的铜钥匙。",               false, R_HOUSE },
    [ADV_ITEM_LAMP]      = { "黄铜提灯",   "lamp",    "角落放着一盏擦得锃亮的黄铜提灯。",         false, R_HOUSE },
    [ADV_ITEM_CAGE]      = { "柳条鸟笼",   "cage",    "通道边丢着一只编织精巧的柳条鸟笼。",       false, R_COBBLE },
    [ADV_ITEM_ROD]       = { "黑曜石魔杖", "rod",     "碎石堆里斜插着一根带星纹的黑曜石魔杖。",   false, R_DEBRIS },
    [ADV_ITEM_BIRD]      = { "小黄鸟",     "bird",    "一只活泼的小黄鸟正站在石笋上啁啾鸣叫。",   false, R_BIRD },
    [ADV_ITEM_FOOD]      = { "探险干粮",   "food",    "木桌上留着一份包装完好的探险干粮。",       false, R_HOUSE },
    [ADV_ITEM_AXE]       = { "矮人手斧",   "axe",     "地上插着一把寒光闪闪的矮人手斧！",         false, LOC_NONE },
    [ADV_ITEM_BATTERY]   = { "备用电池",   "battery", "售货机出货口亮着一节崭新的备用电池。",     false, R_MAZE_3 },
    [ADV_ITEM_BLAST_ROD] = { "爆破魔杖",   "blast",   "货架上放着一根刻着烈焰符文的爆破魔杖。",   false, LOC_NONE },

    [ADV_ITEM_NUGGET]    = { "狗头金块",   "nugget",  "地上闪耀着一块拳头大的纯金狗头金块！",     true,  R_MISTS },
    [ADV_ITEM_DIAMOND]   = { "璀璨钻石",   "diamond", "岩缝里散落着几颗耀眼的璀璨钻石！",         true,  R_FISSURE_W },
    [ADV_ITEM_JEWELRY]   = { "珍贵珠宝",   "jewelry", "石台之上静静躺着一匣珍贵珠宝！",           true,  R_SOUTH_CH },
    [ADV_ITEM_SILVER]    = { "银条",       "silver",  "Y2 巨石旁整齐码放着一摞亮闪闪的银条！",    true,  R_Y2 },
    [ADV_ITEM_COINS]     = { "稀世硬币",   "coins",   "墙角散落着一袋叮当作响的古稀世硬币！",     true,  R_WEST_CH },
    [ADV_ITEM_PEARL]     = { "巨型珍珠",   "pearl",   "一颗鸽蛋般大小的莹白巨型珍珠滚落在地！",   true,  LOC_NONE },
    [ADV_ITEM_EMERALD]   = { "鸽血翡翠",   "emerald", "石座上安放着一块拳头大的无瑕鸽血翡翠！",   true,  R_PLOVER },
    [ADV_ITEM_PYRAMID]   = { "白金金字塔", "pyramid", "石台正中矗立着一座精致的白金金字塔！",     true,  R_DARK },
    [ADV_ITEM_EGGS]      = { "黄金巨蛋",   "eggs",    "鸟巢里安静卧着一窝耀眼的黄金巨蛋！",       true,  R_GIANT },
    [ADV_ITEM_TRIDENT]   = { "宝石三叉戟", "trident", "水潭边斜倚着一柄镶满宝石的三叉戟！",       true,  R_WATERFALL },
    [ADV_ITEM_RUG]       = { "波斯地毯",   "rug",     "地面铺着一张华丽无双的古代波斯地毯！",     true,  R_DRAGON },
    [ADV_ITEM_CHAIN]     = { "黄金链条",   "chain",   "一条沉甸甸的纯黄金链条盘在石地上！",       true,  R_BARREN },
};

/* ── 基础工具 ──────────────────────────────────────────────────────────── */

static uint32_t adv_rand(adv_state_t *g)
{
    uint32_t x = g->rng_state ? g->rng_state : 0x19770401u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    g->rng_state = x;
    return x;
}

static void out_clear(adv_state_t *g)
{
    g->out[0] = '\0';
    g->page = 0;
}

static void out_add(adv_state_t *g, const char *fmt, ...)
{
    size_t len = strlen(g->out);
    if (len + 1 >= ADV_OUT_CAP) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g->out + len, ADV_OUT_CAP - len, fmt, ap);
    va_end(ap);
}

static bool has_item(const adv_state_t *g, int id)
{
    return id >= 0 && id < ADV_ITEM_COUNT && g->item_loc[id] == LOC_INV;
}

static bool item_here(const adv_state_t *g, int id)
{
    return id >= 0 && id < ADV_ITEM_COUNT && g->item_loc[id] == g->room;
}

int adv_inv_count(const adv_state_t *g)
{
    int c = 0;
    for (int i = 0; i < ADV_ITEM_COUNT; i++) if (has_item(g, i)) c++;
    return c;
}

int adv_treasure_stored(const adv_state_t *g)
{
    int c = 0;
    for (int i = 0; i < ADV_ITEM_COUNT; i++) {
        if (ITEMS[i].treasure && g->item_loc[i] == R_HOUSE) c++;
    }
    return c;
}

static bool is_lit(const adv_state_t *g)
{
    if (!ROOMS[g->room].dark) return true;
    return g->lamp_on && g->lamp_oil > 0 &&
           (has_item(g, ADV_ITEM_LAMP) || item_here(g, ADV_ITEM_LAMP));
}

static int find_item_by_word(const char *w)
{
    if (!w || !w[0]) return -1;
    for (int i = 0; i < ADV_ITEM_COUNT; i++) {
        if (strcmp(w, ITEMS[i].key) == 0) return i;
    }
    if (strcmp(w, "key") == 0) return ADV_ITEM_KEYS;
    if (strcmp(w, "lantern") == 0 || strcmp(w, "light") == 0) return ADV_ITEM_LAMP;
    if (strcmp(w, "gold") == 0) return ADV_ITEM_NUGGET;
    if (strcmp(w, "diamonds") == 0) return ADV_ITEM_DIAMOND;
    if (strcmp(w, "jewel") == 0 || strcmp(w, "jewels") == 0) return ADV_ITEM_JEWELRY;
    if (strcmp(w, "bars") == 0) return ADV_ITEM_SILVER;
    if (strcmp(w, "coin") == 0) return ADV_ITEM_COINS;
    if (strcmp(w, "egg") == 0) return ADV_ITEM_EGGS;
    if (strcmp(w, "batteries") == 0) return ADV_ITEM_BATTERY;
    return -1;
}

int adv_calc_score(const adv_state_t *g)
{
    int s = 0;
    if (g->grate_open)       s += 10;
    if (g->bridge_up)        s += 10;
    if (g->snake_gone)       s += 10;
    if (g->dwarf_killed_any) s += 10;
    if (g->troll_paid)       s += 10;
    if (g->dragon_dead)      s += 10;
    if (g->chain_unlocked)   s += 10;
    s += adv_treasure_stored(g) * 20;   /* 12 * 20 = 240 */
    if (g->won)              s += 40;
    s -= (int)g->deaths * 10;
    if (s < 0) s = 0;
    if (s > ADV_SCORE_MAX) s = ADV_SCORE_MAX;
    return s;
}

const char *adv_rank_name(int score)
{
    if (score >= 350) return "巨洞大宗师";
    if (score >= 300) return "传奇探险大师";
    if (score >= 220) return "资深洞穴家";
    if (score >= 130) return "地下寻宝专家";
    if (score >= 50)  return "见习探险者";
    return "门外汉";
}

static void describe_room(adv_state_t *g)
{
    if (!is_lit(g)) {
        out_add(g, "四周漆黑一片！在黑暗中前行极易坠坑。请先点亮提灯（on），或退回光亮处。");
        return;
    }
    out_add(g, "%s", ROOMS[g->room].desc);

    if (g->room == R_GRATE_OUT) {
        out_add(g, g->grate_open ? "铁栅门已敞开，可向下入洞。" : "铁栅门上着一把厚重的大锁。");
    }
    if (g->room == R_KING && !g->snake_gone) {
        out_add(g, "\n一条碗口粗的巨型绿蛇盘踞在厅堂中央，死死封住南、北、西三道拱门！");
    }
    if ((g->room == R_FISSURE_E || g->room == R_FISSURE_W) && g->bridge_up) {
        out_add(g, "\n一道晶莹的水晶桥凌空横跨在裂隙之上。");
    }
    if (g->room == R_SHELL && !g->clam_opened) {
        out_add(g, "\n沙地上合着一只脸盆大小的巨型海蚌，壳缝紧闭（需要锋利的长柄武器撬开）。");
    }
    if (g->room == R_TROLL_SW && !g->troll_paid) {
        out_add(g, "\n桥头站着一只满脸横肉的巨魔，伸手拦路：「想过桥？交一件像样的宝藏当过路费（give）！」");
    }
    if (g->room == R_DRAGON) {
        if (!g->dragon_dead) {
            out_add(g, "\n一条体型庞大的赤红巨龙正盘卧在华丽的波斯地毯上打盹！");
        } else {
            out_add(g, "\n赤红巨龙已被你徒手制服，静静躺在殿角。");
        }
    }
    if (g->room == R_BARREN) {
        if (!g->bear_fed) {
            out_add(g, "\n一只被黄金链条锁在墙角的饥饿大黑熊正冲你低吼！（手里有干粮吗？）");
        } else if (!g->chain_unlocked) {
            out_add(g, "\n吃饱的大黑熊正乖巧地舔着爪子，墙角锁着黄金链条的铜锁已可以靠近打开（unlock）。");
        } else {
            out_add(g, "\n温顺的大黑熊在洞里悠闲踱步。");
        }
    }
    if (g->dwarf_here) {
        out_add(g, "\n★ 危险！一名凶悍的地下矮人挡在面前，正举起飞刀瞄准你！");
    }

    bool first = true;
    for (int i = 0; i < ADV_ITEM_COUNT; i++) {
        if (g->item_loc[i] == g->room) {
            if (i == ADV_ITEM_RUG && !g->dragon_dead) continue;     /* 龙压着地毯 */
            if (i == ADV_ITEM_CHAIN && !g->chain_unlocked) continue;/* 锁着链条 */
            out_add(g, first ? "\n" : " ");
            out_add(g, "%s", ITEMS[i].ground);
            first = false;
        }
    }
}

/* 玩家死亡后由老巫师复活 */
static void handle_death(adv_state_t *g, const char *cause)
{
    g->dwarf_here = false;
    g->deaths++;
    out_add(g, "\n%s 你眼前一黑倒了下去……", cause);
    if (g->deaths <= ADV_MAX_LIVES) {
        g->room = R_HOUSE;
        g->lamp_on = false;
        out_add(g, "\n一阵橘色烟雾散去，老巫师叹着气把你复活在红砖小屋（复活 %u/%u，-10 分）。",
                (unsigned)g->deaths, (unsigned)ADV_MAX_LIVES);
    } else {
        out_add(g, "\n复活次数已耗尽，本局探险结束！输入 restart 重新开始。");
    }
}

/* 触发 350 分终局仓库 */
static void check_endgame_trigger(adv_state_t *g)
{
    if (g->endgame || g->won) return;
    if (adv_treasure_stored(g) >= ADV_TREASURE_N && g->room == R_HOUSE) {
        g->endgame = true;
        g->dwarf_here = false;
        g->room = R_END_NE;
        g->visited[R_END_NE] = 1;
        g->item_loc[ADV_ITEM_BLAST_ROD] = R_END_NE;
        out_add(g, "\n=== 洞穴即将关闭！===\n远处传来低沉号角，12 件宝藏已尽数归位！一道金光将你传入老巫师的「终局仓库」——拿上爆破魔杖，去西南端镜面墙放下后再退回东北端引爆（blast），即可夺取最终 40 分！");
    }
}

/* 回合推进：灯油 + 矮人/海盗事件 + 终局判定 */
static void tick_turn(adv_state_t *g)
{
    g->turns++;

    /* 1. 提灯耗油与自动提示 */
    if (g->lamp_on && g->lamp_oil > 0) {
        g->lamp_oil--;
        if (g->lamp_oil == 30) {
            out_add(g, "\n[提示] 提灯火苗渐暗，只剩 30 回合油量。");
        } else if (g->lamp_oil == 0) {
            if (has_item(g, ADV_ITEM_BATTERY) && !g->battery_used) {
                g->battery_used = true;
                g->item_loc[ADV_ITEM_BATTERY] = LOC_NONE;
                g->lamp_oil = ADV_LAMP_REFILL;
                out_add(g, "\n[自动换电] 提灯即将熄灭，你迅速换上备用电池，灯火重明（+300 油）！");
            } else {
                g->lamp_on = false;
                out_add(g, "\n[警告] 提灯油尽熄灭了！");
            }
        }
    }

    /* 2. 矮人攻击或刷新（仅深层且非终局） */
    if (!g->endgame && !g->won && ROOMS[g->room].deep) {
        if (g->dwarf_here) {
            /* 已在面前且玩家没解决他：投掷飞刀 */
            if (g->item_loc[ADV_ITEM_AXE] == LOC_NONE) {
                g->item_loc[ADV_ITEM_AXE] = g->room;
                out_add(g, "\n矮人朝你甩出一把小手斧，擦着耳边钉在地上！快捡起来反击（get axe）！");
            } else if ((adv_rand(g) % 100) < 35) {
                handle_death(g, "矮人掷出的飞刀正中要害！");
            } else {
                out_add(g, "\n矮人又掷出一把飞刀，险之又险地落空了！");
            }
        } else if (g->dwarves_left > 0 && (adv_rand(g) % 100) < 16) {
            g->dwarf_here = true;
            if (g->item_loc[ADV_ITEM_AXE] == LOC_NONE) {
                g->item_loc[ADV_ITEM_AXE] = g->room;
                out_add(g, "\n阴影里突然跳出一名暴躁的矮人！他甩出一把矮人手斧落在你脚边！");
            } else {
                out_add(g, "\n一名手持飞刀的矮人悄无声息地拦住了你的去路！");
            }
        } else if (!g->pirate_struck && (adv_rand(g) % 100) < 10) {
            /* 海盗偶遇：如果身上带了宝藏，偷走 1 件藏去海盗藏宝洞 */
            for (int i = 0; i < ADV_ITEM_COUNT; i++) {
                if (ITEMS[i].treasure && has_item(g, i)) {
                    g->pirate_struck = true;
                    g->item_loc[i] = R_DEAD_PIRATE;
                    out_add(g, "\n阴影中窜出一名大胡子海盗，狂笑着顺走了你的%s：「哈哈！这宝贝归我藏在迷宫深处的老巢啦！」",
                            ITEMS[i].name);
                    break;
                }
            }
        }
    }

    check_endgame_trigger(g);
    g->score = (uint16_t)adv_calc_score(g);
}

void adv_init(adv_state_t *g)
{
    memset(g, 0, sizeof(*g));
    g->magic        = ADV_MAGIC;
    g->room         = R_ROAD;
    g->rng_state    = 0x19770401u;
    g->lamp_oil     = ADV_LAMP_INIT;
    g->dwarves_left = 3;
    for (int i = 0; i < ADV_ITEM_COUNT; i++) {
        g->item_loc[i] = ITEMS[i].init_room;
    }
    g->visited[R_ROAD] = 1;
    out_clear(g);
    out_add(g, "欢迎来到《巨洞冒险》350 分完整汉化版！寻回 12 件宝藏存入红砖小屋并破译终局。\n");
    describe_room(g);
    g->score = (uint16_t)adv_calc_score(g);
}

bool adv_load(adv_state_t *g, const char *path)
{
    if (!g || !path) return false;
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    adv_state_t tmp;
    size_t n = fread(&tmp, 1, sizeof(tmp), f);
    fclose(f);
    if (n != sizeof(tmp) || tmp.magic != ADV_MAGIC || tmp.room >= ADV_ROOM_COUNT) return false;
    *g = tmp;
    return true;
}

bool adv_save(const adv_state_t *g, const char *path)
{
    if (!g || !path) return false;
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    size_t n = fwrite(g, 1, sizeof(*g), f);
    fclose(f);
    return n == sizeof(*g);
}

bool adv_move(adv_state_t *g, adv_dir_t dir)
{
    if (!g || dir >= ADV_DIR_COUNT) return false;
    g->dragon_ask = false;
    out_clear(g);

    uint8_t dst = ROOMS[g->room].exits[dir];

    if (g->room == R_GRATE_OUT && dir == ADV_DIR_D && !g->grate_open) {
        out_add(g, "铁栅门锁着，先用铜钥匙打开（open）。");
        return true;
    }
    if (g->room == R_KING && !g->snake_gone && (dir == ADV_DIR_N || dir == ADV_DIR_S || dir == ADV_DIR_W)) {
        out_add(g, "巨型绿蛇猛地扑来挡住去路！（提示：小黄鸟不怕蛇，试试放鸟 free）");
        return true;
    }
    if (((g->room == R_FISSURE_E && dir == ADV_DIR_W) ||
         (g->room == R_FISSURE_W && dir == ADV_DIR_E)) && !g->bridge_up) {
        out_add(g, "裂隙深不见底，没有桥过不去（挥舞黑曜石魔杖 wave 试试）。");
        return true;
    }
    if (g->room == R_TROLL_SW && dir == ADV_DIR_N && !g->troll_paid) {
        out_add(g, "巨魔挥舞木棒拦住石桥：「想过去？拿一件宝藏来换（give <宝藏>）！」");
        return true;
    }
    if (dst == NO_EXIT) {
        out_add(g, "那个方向没有路。\n");
        describe_room(g);
        return true;
    }
    if (!is_lit(g) && ROOMS[dst].dark) {
        out_add(g, "太黑了！摸索前行极易坠坑。请先点亮提灯（on），或退回光亮处。");
        return true;
    }

    g->room = dst;
    g->visited[dst] = 1;
    g->dwarf_here = false;  /* 离开房间暂甩开面前矮人 */
    if (dst == R_DEAD_PIRATE && !g->pirate_found) {
        g->pirate_found = true;
    }
    describe_room(g);
    tick_turn(g);
    return true;
}

static void str_lower_trim(const char *src, char *dst, size_t cap)
{
    while (*src && isspace((unsigned char)*src)) src++;
    size_t n = 0;
    while (*src && n + 1 < cap) dst[n++] = (char)tolower((unsigned char)*src++);
    while (n > 0 && isspace((unsigned char)dst[n - 1])) n--;
    dst[n] = '\0';
}

bool adv_step(adv_state_t *g, const char *raw_cmd)
{
    if (!g || !raw_cmd) return false;
    char buf[64];
    str_lower_trim(raw_cmd, buf, sizeof(buf));
    if (!buf[0]) return false;

    char v[24] = {0}, obj[24] = {0};
    sscanf(buf, "%23s %23s", v, obj);

    if (strcmp(v, "restart") == 0) {
        adv_init(g);
        return true;
    }

    /* 徒手屠龙二次确认态 */
    if (g->dragon_ask) {
        g->dragon_ask = false;
        out_clear(g);
        if (strcmp(v, "y") == 0 || strcmp(v, "yes") == 0) {
            g->dragon_dead = true;
            out_add(g, "难以置信！你竟然真的赤手空拳制服了庞大的赤红巨龙！（+10 分）\n巨龙身下露出了华丽的波斯地毯，快拿走它！");
            tick_turn(g);
            return true;
        }
        out_add(g, "你明智地退后了一步，巨龙继续呼呼大睡。");
        return true;
    }

    /* 1. 方向 */
    if (strcmp(v, "n") == 0 || strcmp(v, "north") == 0) return adv_move(g, ADV_DIR_N);
    if (strcmp(v, "s") == 0 || strcmp(v, "south") == 0) return adv_move(g, ADV_DIR_S);
    if (strcmp(v, "e") == 0 || strcmp(v, "east")  == 0) return adv_move(g, ADV_DIR_E);
    if (strcmp(v, "w") == 0 || strcmp(v, "west")  == 0) return adv_move(g, ADV_DIR_W);
    if (strcmp(v, "u") == 0 || strcmp(v, "up")    == 0) return adv_move(g, ADV_DIR_U);
    if (strcmp(v, "d") == 0 || strcmp(v, "down")  == 0) return adv_move(g, ADV_DIR_D);

    out_clear(g);

    /* 2. 基础信息 */
    if (strcmp(v, "l") == 0 || strcmp(v, "look") == 0) {
        describe_room(g);
        return true;
    }
    if (strcmp(v, "i") == 0 || strcmp(v, "inv") == 0 || strcmp(v, "inventory") == 0) {
        out_add(g, "随身背包（%d/%d）：", adv_inv_count(g), INV_LIMIT);
        int cnt = 0;
        for (int i = 0; i < ADV_ITEM_COUNT; i++) {
            if (has_item(g, i)) {
                out_add(g, cnt ? "、" : "");
                out_add(g, "%s", ITEMS[i].name);
                if (i == ADV_ITEM_LAMP) out_add(g, "(%s,油%u)", g->lamp_on ? "亮" : "灭", (unsigned)g->lamp_oil);
                if (i == ADV_ITEM_BIRD && g->bird_caged) out_add(g, "(笼中)");
                cnt++;
            }
        }
        if (cnt == 0) out_add(g, "空空如也。");
        else out_add(g, "。");
        return true;
    }
    if (strcmp(v, "score") == 0) {
        int s = adv_calc_score(g);
        out_add(g, "得分：%d / %d 分（%s）｜已存宝藏：%d/%d 件｜回合：%u｜复活：%u 次。",
                s, ADV_SCORE_MAX, adv_rank_name(s), adv_treasure_stored(g),
                ADV_TREASURE_N, (unsigned)g->turns, (unsigned)g->deaths);
        return true;
    }
    if (strcmp(v, "help") == 0 || strcmp(v, "?") == 0) {
        out_add(g, "方向键移动，1~4 触发下屏快捷动作，Tab 翻页。\n"
                   "指令：look/inv/score、get/drop、on/off、open/unlock、wave、free、throw axe、give <宝藏>、kill dragon、feed bear、blast、咒语 xyzzy/plugh/plover/fee。");
        return true;
    }

    /* 3. 四大经典咒语 */
    if (strcmp(v, "xyzzy") == 0) {
        if (g->room == R_HOUSE || g->room == R_DEBRIS) {
            g->room = (g->room == R_HOUSE) ? R_DEBRIS : R_HOUSE;
            g->visited[g->room] = 1;
            g->dwarf_here = false;
            out_add(g, "眼前光影流转，空间瞬间切换！\n");
            describe_room(g);
            tick_turn(g);
        } else out_add(g, "什么也没有发生。");
        return true;
    }
    if (strcmp(v, "plugh") == 0) {
        if (g->room == R_HOUSE || g->room == R_Y2) {
            g->room = (g->room == R_HOUSE) ? R_Y2 : R_HOUSE;
            g->visited[g->room] = 1;
            g->dwarf_here = false;
            out_add(g, "空洞的咒语回声将你瞬间传送！\n");
            describe_room(g);
            tick_turn(g);
        } else out_add(g, "什么也没有发生。");
        return true;
    }
    if (strcmp(v, "plover") == 0) {
        if (g->room == R_Y2 || g->room == R_PLOVER) {
            int ic = adv_inv_count(g);
            bool ok = (ic == 0) || (ic == 1 && (has_item(g, ADV_ITEM_EMERALD) || has_item(g, ADV_ITEM_PYRAMID)));
            if (!ok) {
                out_add(g, "翡翠咒语的力量受限！只能空手或仅携带「鸽血翡翠/白金金字塔」其中之一时念 PLOVER（输入 drop other 可暂存杂物）。");
                return true;
            }
            g->room = (g->room == R_Y2) ? R_PLOVER : R_Y2;
            g->visited[g->room] = 1;
            g->dwarf_here = false;
            out_add(g, "翠绿微光闪过，你穿越狭窄岩缝到达了另一端！\n");
            describe_room(g);
            tick_turn(g);
        } else out_add(g, "什么也没有发生。");
        return true;
    }
    if (strcmp(v, "fee") == 0) {
        /* 经典金蛋召回咒语（连带解决给巨魔交金蛋后拿回来的问题） */
        if (g->item_loc[ADV_ITEM_EGGS] == LOC_NONE || g->item_loc[ADV_ITEM_EGGS] != R_HOUSE) {
            g->item_loc[ADV_ITEM_EGGS] = R_GIANT;
            out_add(g, "你念出巨人咒语「FEE FIE FOE FOO」——远处传来微光回响，黄金巨蛋已瞬间传回「巨型室」的鸟巢中！");
            tick_turn(g);
        } else {
            out_add(g, "黄金巨蛋已经安稳存在红砖小屋里了，无需召回。");
        }
        return true;
    }

    /* 4. 提灯与电池 */
    if (strcmp(v, "on") == 0 || strcmp(v, "light") == 0) {
        if (!has_item(g, ADV_ITEM_LAMP) && !item_here(g, ADV_ITEM_LAMP)) {
            out_add(g, "身边没有提灯。");
        } else if (g->lamp_oil == 0) {
            out_add(g, "提灯已没油，需要去迷宫丙找备用电池。");
        } else if (g->lamp_on) {
            out_add(g, "提灯已经亮着。");
        } else {
            g->lamp_on = true;
            out_add(g, "咔嗒一声，黄铜提灯亮起温暖火焰。\n");
            describe_room(g);
            tick_turn(g);
        }
        return true;
    }
    if (strcmp(v, "off") == 0) {
        if (!g->lamp_on) out_add(g, "提灯本就是灭的。");
        else { g->lamp_on = false; out_add(g, "你熄灭了黄铜提灯以节省灯油。"); tick_turn(g); }
        return true;
    }
    if (strcmp(v, "replace") == 0) {
        if (!has_item(g, ADV_ITEM_BATTERY)) {
            out_add(g, "你身上没有备用电池。");
        } else {
            g->battery_used = true;
            g->item_loc[ADV_ITEM_BATTERY] = LOC_NONE;
            g->lamp_oil = (uint16_t)(g->lamp_oil + ADV_LAMP_REFILL);
            out_add(g, "你给黄铜提灯换上了新电池，油量充沛（当前 %u 回合）！", (unsigned)g->lamp_oil);
            tick_turn(g);
        }
        return true;
    }

    /* 5. 开锁 / 撬巨蚌 */
    if (strcmp(v, "open") == 0 || strcmp(v, "unlock") == 0) {
        if (g->room == R_GRATE_OUT || g->room == R_GRATE_IN) {
            if (g->grate_open) out_add(g, "铁栅门已经开着。");
            else if (!has_item(g, ADV_ITEM_KEYS)) out_add(g, "没有铜钥匙，打不开铁栅门。");
            else {
                g->grate_open = true;
                out_add(g, "铜钥匙咔哒一转，铁栅门敞开了！（+10 分）按 d 可下洞。");
                tick_turn(g);
            }
            return true;
        }
        if (g->room == R_SHELL) {
            if (g->clam_opened) out_add(g, "巨型海蚌已经撬开了。");
            else if (!has_item(g, ADV_ITEM_TRIDENT)) out_add(g, "壳缝太紧，徒手掰不开！需要一柄坚硬的「宝石三叉戟」。");
            else {
                g->clam_opened = true;
                g->item_loc[ADV_ITEM_PEARL] = R_SHELL;
                out_add(g, "你用宝石三叉戟发力一撬，巨蚌轰然张开，一颗鸽蛋大的「巨型珍珠」滚落在地！");
                tick_turn(g);
            }
            return true;
        }
        if (g->room == R_BARREN) {
            if (g->chain_unlocked) out_add(g, "链条已经解开了。");
            else if (!g->bear_fed) out_add(g, "饥饿的大黑熊咆哮着不让你靠近！先给它点吃的（feed bear）。");
            else if (!has_item(g, ADV_ITEM_KEYS)) out_add(g, "需要铜钥匙才能解开链条锁。");
            else {
                g->chain_unlocked = true;
                out_add(g, "铜钥匙打开了铁环铜锁，温顺的大黑熊甩开链子，你可以拿走「黄金链条」了！（+10 分）");
                tick_turn(g);
            }
            return true;
        }
        out_add(g, "这里没有可以打开或撬开的东西。");
        return true;
    }

    /* 6. 挥魔杖 / 放小鸟 / 喂黑熊 / 掷手斧 / 贿赂巨魔 / 屠龙 / 终局爆破 */
    if (strcmp(v, "wave") == 0) {
        if (!has_item(g, ADV_ITEM_ROD)) out_add(g, "手里没有黑曜石魔杖。");
        else if (g->room == R_FISSURE_E || g->room == R_FISSURE_W) {
            g->bridge_up = !g->bridge_up;
            out_add(g, g->bridge_up
                    ? "星纹蓝光大盛！一道晶莹的水晶桥凭空架起，连通裂隙东西两岸！（+10 分）"
                    : "水晶桥化作星尘消散了。");
            tick_turn(g);
        } else out_add(g, "你挥了挥黑曜石魔杖，四周静悄悄的。");
        return true;
    }

    if (strcmp(v, "free") == 0 || strcmp(v, "release") == 0) {
        if (!has_item(g, ADV_ITEM_BIRD)) out_add(g, "身上没有小黄鸟。");
        else {
            g->item_loc[ADV_ITEM_BIRD] = g->room;
            g->bird_caged = false;
            if (g->room == R_KING && !g->snake_gone) {
                g->snake_gone = true;
                out_add(g, "小黄鸟冲出鸟笼，凌厉地扑向巨型绿蛇！巨蛇被啄得惊慌失措，嘶叫着钻进岩缝逃跑了！（+10 分）");
            } else {
                out_add(g, "你打开鸟笼，小黄鸟欢快地飞出来停在岩壁上。");
            }
            tick_turn(g);
        }
        return true;
    }

    if (strcmp(v, "feed") == 0) {
        if (g->room != R_BARREN || g->bear_fed) {
            out_add(g, "这里没有需要喂食的动物。");
        } else if (!has_item(g, ADV_ITEM_FOOD)) {
            out_add(g, "你身上没有探险干粮（红砖小屋桌上有一份）。");
        } else {
            g->bear_fed = true;
            g->item_loc[ADV_ITEM_FOOD] = LOC_NONE;
            out_add(g, "大黑熊一口吞下探险干粮，顿时变得温顺无比！现在可以用铜钥匙解开它的黄金链条了（unlock）。");
            tick_turn(g);
        }
        return true;
    }

    if (strcmp(v, "throw") == 0 || strcmp(v, "attack") == 0) {
        if (!g->dwarf_here) {
            out_add(g, "面前没有敌人。");
        } else if (!has_item(g, ADV_ITEM_AXE)) {
            out_add(g, "你手里没有矮人手斧！先捡起地上的手斧（get axe）再掷出去。");
        } else {
            g->item_loc[ADV_ITEM_AXE] = g->room; /* 斧头落地可再捡 */
            g->dwarf_here = false;
            if (g->dwarves_left > 0) g->dwarves_left--;
            bool first = !g->dwarf_killed_any;
            g->dwarf_killed_any = true;
            out_add(g, "你奋力掷出矮人手斧，正中目标！矮人化作一缕青烟消失，手斧当啷落回地上。%s",
                    first ? "（首胜 +10 分）" : "");
            tick_turn(g);
        }
        return true;
    }

    if (strcmp(v, "give") == 0 || strcmp(v, "pay") == 0) {
        if (g->room != R_TROLL_SW || g->troll_paid) {
            out_add(g, "这里没人向你收过路费。");
            return true;
        }
        int id = find_item_by_word(obj);
        if (id < 0) {
            /* 未指定物品时，优先自动选金蛋，否则选身上第一件宝藏 */
            if (has_item(g, ADV_ITEM_EGGS)) id = ADV_ITEM_EGGS;
            else {
                for (int i = 0; i < ADV_ITEM_COUNT; i++) {
                    if (ITEMS[i].treasure && has_item(g, i)) { id = i; break; }
                }
            }
        }
        if (id < 0 || !has_item(g, id) || !ITEMS[id].treasure) {
            out_add(g, "巨魔撇嘴道：「我只要真正的宝藏！推荐拿「黄金巨蛋」来，以后还能用巨人咒语 fee 召回！」");
            return true;
        }
        g->item_loc[id] = LOC_NONE;
        g->troll_paid = true;
        out_add(g, "巨魔眉开眼笑地收下%s，侧身让出了石桥！（+10 分）%s",
                ITEMS[id].name,
                (id == ADV_ITEM_EGGS) ? "\n提示：过桥后随时念 fee 即可把黄金巨蛋召回巨型室！" : "");
        tick_turn(g);
        return true;
    }

    if (strcmp(v, "kill") == 0) {
        if (g->room == R_DRAGON && !g->dragon_dead) {
            g->dragon_ask = true;
            out_add(g, "什么？你确定要用你光秃秃的双手去屠杀一条赤红巨龙吗？（输入 yes 或按 1 确认）");
            return true;
        }
        if (g->dwarf_here) return adv_step(g, "throw axe");
        out_add(g, "这里没有可以攻击的目标。");
        return true;
    }

    if (strcmp(v, "blast") == 0) {
        if (!g->endgame) {
            out_add(g, "你现在还没有引爆的条件。");
        } else if (!g->rod_placed) {
            out_add(g, "爆破魔杖还没放到西南端镜面墙下！先拿上爆破魔杖，去西南端 drop blast，再退回东北端引爆。");
        } else if (g->room == R_END_SW) {
            handle_death(g, "你离爆破魔杖太近了，剧烈冲击波震碎了整条长廊！");
        } else if (g->room == R_END_NE) {
            g->won = true;
            g->score = (uint16_t)adv_calc_score(g);
            out_add(g, "轰隆巨响！西南端镜面墙在烈焰中轰然洞开，耀眼金光涌入仓库，通往主宝库的最后一道门彻底敞开！\n"
                       "★★★ 恭喜通关《巨洞冒险》完整版！最终得分：%d / 350 分（头衔：%s），共 %u 回合！★★★",
                    g->score, adv_rank_name(g->score), (unsigned)g->turns);
        }
        return true;
    }

    /* 7. 拾取与放下 */
    if (strcmp(v, "get") == 0 || strcmp(v, "take") == 0 || strcmp(v, "g") == 0) {
        int id = find_item_by_word(obj);
        if (id < 0) {
            out_add(g, "没听懂想拿什么，试试按 1~4 下屏快捷拾取。");
            return true;
        }
        if (has_item(g, id)) {
            out_add(g, "你已经拿着%s了。", ITEMS[id].name);
            return true;
        }
        if (!item_here(g, id)) {
            out_add(g, "这里看不到%s。", ITEMS[id].name);
            return true;
        }
        if (id == ADV_ITEM_RUG && !g->dragon_dead) {
            out_add(g, "赤红巨龙正压在波斯地毯上！得先解决巨龙（kill dragon）。");
            return true;
        }
        if (id == ADV_ITEM_CHAIN && !g->chain_unlocked) {
            out_add(g, "黄金链条还锁在墙角，先喂饱黑熊（feed）再开锁（unlock）。");
            return true;
        }
        if (adv_inv_count(g) >= INV_LIMIT) {
            out_add(g, "背包已满（上限 %d 件），先放下一些东西（drop）或回小屋存宝藏。", INV_LIMIT);
            return true;
        }
        if (id == ADV_ITEM_BIRD) {
            if (has_item(g, ADV_ITEM_ROD)) {
                out_add(g, "小黄鸟害怕你手里的黑曜石魔杖，一靠近就躲开！（先 drop rod 再抓）");
                return true;
            }
            if (!has_item(g, ADV_ITEM_CAGE)) {
                out_add(g, "徒手抓不住小黄鸟，先去鹅卵石通道拿柳条鸟笼。");
                return true;
            }
            g->item_loc[ADV_ITEM_BIRD] = LOC_INV;
            g->bird_caged = true;
            out_add(g, "你轻轻打开柳条鸟笼，小黄鸟乖乖跳了进去。");
            tick_turn(g);
            return true;
        }
        g->item_loc[id] = LOC_INV;
        if (id == ADV_ITEM_BLAST_ROD) g->rod_placed = false;
        out_add(g, "已拾取：%s。", ITEMS[id].name);
        if (id == ADV_ITEM_AXE && g->dwarf_here) {
            out_add(g, "快按 1 或输入 throw axe 反击！");
            return true; /* 捡斧头不触发同回合矮人致命飞刀 */
        }
        tick_turn(g);
        return true;
    }

    if (strcmp(v, "drop") == 0 || strcmp(v, "put") == 0) {
        if (strcmp(obj, "all") == 0) {
            int cnt = 0;
            for (int i = 0; i < ADV_ITEM_COUNT; i++) {
                if (has_item(g, i) && ITEMS[i].treasure) {
                    g->item_loc[i] = g->room;
                    cnt++;
                }
            }
            if (cnt == 0) out_add(g, "身上没有可放下的宝藏。");
            else {
                out_add(g, "你放下了 %d 件宝藏。%s", cnt,
                        (g->room == R_HOUSE) ? "已安全存入红砖小屋！" : "");
                tick_turn(g);
            }
            return true;
        }
        if (strcmp(obj, "other") == 0) {
            /* 为 Plover 传送准备的贴心指令：放下除翡翠外的所有物品 */
            int cnt = 0;
            for (int i = 0; i < ADV_ITEM_COUNT; i++) {
                if (has_item(g, i) && i != ADV_ITEM_EMERALD && i != ADV_ITEM_PYRAMID) {
                    g->item_loc[i] = g->room;
                    if (i == ADV_ITEM_BIRD) g->bird_caged = false;
                    cnt++;
                }
            }
            out_add(g, cnt ? "已将随身杂物暂存在此地，现在可以念 plover 传送了！" : "你已经空手了。");
            return true;
        }
        int id = find_item_by_word(obj);
        if (id < 0 || !has_item(g, id)) {
            out_add(g, "身上没有这件物品。");
            return true;
        }
        if (id == ADV_ITEM_BIRD) return adv_step(g, "free");
        g->item_loc[id] = g->room;
        if (id == ADV_ITEM_BLAST_ROD && g->room == R_END_SW) {
            g->rod_placed = true;
            out_add(g, "你将爆破魔杖安放在镜面墙下！现在快向东退回东北端，然后输入 blast 引爆！");
        } else {
            out_add(g, "已放下：%s。%s", ITEMS[id].name,
                    (ITEMS[id].treasure && g->room == R_HOUSE) ? "宝藏入库（+20 分）！" : "");
        }
        tick_turn(g);
        return true;
    }

    out_add(g, "不明白指令「%s」。输入 help 查看说明，或按 1~4 触发下屏快捷动作。", buf);
    return true;
}

const char *adv_room_name(const adv_state_t *g)
{
    if (!g || g->room >= ADV_ROOM_COUNT) return "?";
    return ROOMS[g->room].name;
}

void adv_exits_str(const adv_state_t *g, char *buf, size_t cap)
{
    static const char *const DN[ADV_DIR_COUNT] = { "北", "南", "东", "西", "上", "下" };
    buf[0] = '\0';
    if (!g || g->room >= ADV_ROOM_COUNT) return;
    size_t pos = 0;
    for (int d = 0; d < ADV_DIR_COUNT; d++) {
        if (ROOMS[g->room].exits[d] != NO_EXIT) {
            pos += (size_t)snprintf(buf + pos, cap - pos, "%s%s", pos ? "/" : "", DN[d]);
            if (pos + 1 >= cap) break;
        }
    }
    if (!buf[0]) snprintf(buf, cap, "无");
}

static void push_quick(adv_quick_t out[ADV_QUICK_MAX], int *n, const char *label, const char *cmd)
{
    if (*n >= ADV_QUICK_MAX) return;
    snprintf(out[*n].label, sizeof(out[*n].label), "%d:%s", *n + 1, label);
    snprintf(out[*n].cmd, sizeof(out[*n].cmd), "%s", cmd);
    (*n)++;
}

int adv_build_quicks(const adv_state_t *g, adv_quick_t out[ADV_QUICK_MAX])
{
    int n = 0;
    if (!g) return 0;

    /* 0. 最高优先级：二次确认 / 紧急战斗 / 黑暗点灯 */
    if (g->dragon_ask) {
        push_quick(out, &n, "确认徒手!", "yes");
        push_quick(out, &n, "算了", "no");
        return n;
    }
    if (g->dwarf_here) {
        if (has_item(g, ADV_ITEM_AXE)) push_quick(out, &n, "掷手斧", "throw axe");
        else if (item_here(g, ADV_ITEM_AXE)) push_quick(out, &n, "捡手斧", "get axe");
    }
    if (!is_lit(g) && (has_item(g, ADV_ITEM_LAMP) || item_here(g, ADV_ITEM_LAMP)) && g->lamp_oil > 0) {
        push_quick(out, &n, "点提灯", "on");
    }

    /* 1. 终局专属 */
    if (g->room == R_END_NE && g->rod_placed && !g->won) push_quick(out, &n, "引爆镜墙", "blast");
    if (g->room == R_END_SW && has_item(g, ADV_ITEM_BLAST_ROD)) push_quick(out, &n, "放爆破杖", "drop blast");

    /* 2. 房间专属机关与上下梯 */
    if (g->room == R_GRATE_OUT && !g->grate_open && has_item(g, ADV_ITEM_KEYS)) push_quick(out, &n, "开栅门", "open");
    if (g->room == R_GRATE_OUT && g->grate_open) push_quick(out, &n, "下洞穴", "d");
    if (g->room == R_GRATE_IN) push_quick(out, &n, "出洞口", "u");
    if (g->room == R_PIT) push_quick(out, &n, "下迷雾", "d");
    if (g->room == R_MISTS) push_quick(out, &n, "上小坑", "u");
    if (g->room == R_JUMBLE) push_quick(out, &n, "上巨魔桥", "u");
    if (g->room == R_TROLL_SW) push_quick(out, &n, "下混乱室", "d");
    if (g->room == R_COMPLEX) push_quick(out, &n, "上柔美室", "u");
    if (g->room == R_SOFT) push_quick(out, &n, "下岔路", "d");

    if ((g->room == R_FISSURE_E || g->room == R_FISSURE_W) && has_item(g, ADV_ITEM_ROD))
        push_quick(out, &n, g->bridge_up ? "收晶桥" : "召晶桥", "wave");
    if (g->room == R_KING && !g->snake_gone && has_item(g, ADV_ITEM_BIRD)) push_quick(out, &n, "放小鸟", "free");
    if (g->room == R_BIRD && item_here(g, ADV_ITEM_BIRD) && has_item(g, ADV_ITEM_ROD)) push_quick(out, &n, "放魔杖", "drop rod");
    if (g->room == R_SHELL && !g->clam_opened && has_item(g, ADV_ITEM_TRIDENT)) push_quick(out, &n, "撬巨蚌", "open");
    if (g->room == R_TROLL_SW && !g->troll_paid) push_quick(out, &n, "交过路费", "give");
    if (g->room == R_DRAGON && !g->dragon_dead) push_quick(out, &n, "屠龙", "kill dragon");
    if (g->room == R_BARREN && !g->bear_fed && has_item(g, ADV_ITEM_FOOD)) push_quick(out, &n, "喂黑熊", "feed");
    if (g->room == R_BARREN && g->bear_fed && !g->chain_unlocked && has_item(g, ADV_ITEM_KEYS)) push_quick(out, &n, "解链锁", "unlock");

    if (g->room == R_HOUSE) {
        bool has_tr = false;
        for (int i = 0; i < ADV_ITEM_COUNT; i++) if (ITEMS[i].treasure && has_item(g, i)) { has_tr = true; break; }
        if (has_tr) push_quick(out, &n, "存宝藏", "drop all");
    }
    if (g->room == R_DEBRIS) push_quick(out, &n, "念XYZZY", "xyzzy");
    if (g->room == R_Y2) {
        push_quick(out, &n, "念PLUGH", "plugh");
        push_quick(out, &n, "念PLOVER", "plover");
    }
    if (g->room == R_PLOVER) push_quick(out, &n, "念PLOVER", "plover");

    /* 3. 地上物品拾取 */
    if (is_lit(g)) {
        for (int i = 0; i < ADV_ITEM_COUNT && n < ADV_QUICK_MAX - 1; i++) {
            if (!item_here(g, i)) continue;
            if (i == ADV_ITEM_RUG && !g->dragon_dead) continue;
            if (i == ADV_ITEM_CHAIN && !g->chain_unlocked) continue;
            char lb[24], cm[24];
            /* D503：原来是 "拿%.9s"，%.9s 卡的是**字节**不是字，中文 3 字节/字，
               于是「拿探险干粮」被砍成「拿探险干」——下屏看着像半个指令。
               物品名最长 5 字（黑曜石魔杖/白金金字塔），3+15+1=19B，lb[24] 够。 */
            snprintf(lb, sizeof(lb), "拿%s", ITEMS[i].name);
            snprintf(cm, sizeof(cm), "get %s", ITEMS[i].key);
            push_quick(out, &n, lb, cm);
        }
    }

    /* 4. 兜底 */
    if (n < ADV_QUICK_MAX) push_quick(out, &n, "背包", "inv");
    if (n < ADV_QUICK_MAX) push_quick(out, &n, "环顾", "look");
    return n;
}
