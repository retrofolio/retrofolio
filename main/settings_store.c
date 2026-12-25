#include "settings_store.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "nvs_flash.h"
#include "psram_guard.h"

static const char *TAG = "settings";

#define NVS_NS  "settings"
#define KEY_BOOT "boot"
#define KEY_REFRESH "rmode"
#define KEY_GHOST   "ghost"
#define KEY_FW      "fw"
#define KEY_VOICE_ON "von"
#define KEY_FUZZY    "fuz"
#define KEY_ASR_KEY  "akey"
#define KEY_ASR_SEC  "asec"
#define KEY_FONT_FAM "ffam"
#define KEY_FONT_SIZE "fsize"
#define KEY_FDSC     "fdsc"
#define KEY_FTOT      "ftot"
#define KEY_APPS      "apps"
#define KEY_APPMASK   "amask"   /* D339 应用页各条目显示掩码 */
#define KEY_GSEEN     "gseen"   /* D383 对话游戏首次上线：补 bit5 的一次性标记 */
#define KEY_GSEEN2    "gse2"    /* D385 游戏改默认关：清 bit5 的一次性标记（独立于 gseen） */
#define KEY_XSHIFT    "xshift"
#define KEY_SSIDX     "ssidx"
#define KEY_SSVER     "ssv2"    /* 屏保清单版本：缺省=1（21 场景），2=13 场景 */
#define KEY_KEYSWAP   "kswap"
#define KEY_LOCKMODE  "lkmode"  /* 锁屏内容：0=默认logo 1=综合 2=待办 3=天气 4=壁纸 */
#define KEY_WPINDEX   "wpidx"   /* 锁屏壁纸序号（/sdcard/wallpapers 升序） */
#define KEY_XZ        "xz"      /* D272 语音识别通道：0=百度 1=小智 */
/* [D565] 输入习惯三开关（默认全 0 = 与历史行为完全一致） */
#define KEY_IW_SYMPICK  "iwsym"  /* ; ' 选第 2/3 候选 */
#define KEY_IW_PUNCT    "iwpun"  /* 标点先提交候选再出标点 */
#define KEY_IW_LETTERSEL "iwltr" /* D586 候选态轻点 Shift 后用 q..o 选字 */
#define KEY_DBG       "dbg"     /* D441 调试模式：0=省电优先（默认）1=调试优先 */

static uint8_t read_u8(const char *key, uint8_t def)
{
    /* D237：PSRAM 栈读 NVS 会关 cache → 断言崩，直接给默认值。 */
    if (psram_stack_active()) return def;
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) return def;
    uint8_t v = def;
    if (nvs_get_u8(h, key, &v) != ESP_OK) v = def;
    nvs_close(h);
    return v;
}

static void write_u8(const char *tag, const char *key, uint8_t v)
{
    if (psram_stack_active()) {
        ESP_LOGW(TAG, "%s: psram stack, skip nvs write", tag);
        return;
    }
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        ESP_LOGW(TAG, "nvs open rw failed");
        return;
    }
    if (nvs_set_u8(h, key, v) != ESP_OK)
        ESP_LOGW(TAG, "nvs set %s failed", tag);
    nvs_commit(h);
    nvs_close(h);
    ESP_LOGI(TAG, "%s -> %u", tag, v);
}

uint8_t settings_get_boot(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) return 0;

    uint8_t v = 0;
    if (nvs_get_u8(h, KEY_BOOT, &v) != ESP_OK) v = 0;
    nvs_close(h);
    return v ? 1 : 0;
}

void settings_set_boot(uint8_t v)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        ESP_LOGW(TAG, "nvs open rw failed");
        return;
    }
    uint8_t val = v ? 1 : 0;
    if (nvs_set_u8(h, KEY_BOOT, val) != ESP_OK)
        ESP_LOGW(TAG, "nvs set boot failed");
    nvs_commit(h);
    nvs_close(h);
    ESP_LOGI(TAG, "boot pref -> %u", val);
}

uint8_t settings_get_refresh_mode(void)
{
    return read_u8(KEY_REFRESH, 0);
}

void settings_set_refresh_mode(uint8_t v)
{
    write_u8("refresh_mode", KEY_REFRESH, v);
}

/* ── 应用层开关（模块0）：默认关闭，关闭时首页与现状完全一致 ─────────────── */

uint8_t settings_get_apps(void)
{
    return read_u8(KEY_APPS, 0) ? 1 : 0;
}

void settings_set_apps(uint8_t v)
{
    write_u8("apps", KEY_APPS, v ? 1 : 0);
}

/* D339 应用页条目显示掩码：bit0 天气 / bit1 词典 / bit2 待办 / bit3 塔罗 / bit4 书架 / bit5 游戏。
   默认 0x2F：天气/词典/待办/塔罗/游戏 五点显示（D386 墨铁王朝上线）；书架仍默认关。
   0 = 全关（入口收起，D340）。 */

uint8_t settings_get_app_mask(void)
{
    uint8_t v = read_u8(KEY_APPMASK, SET_APPS_MASK_DEFAULT);
    /* D386：墨铁王朝上线。旧默认 0x0F（游戏位关）自动升到新默认，
       用户自己改过的掩码不动。 */
    if (v == 0x0F) v = SET_APPS_MASK_DEFAULT;

    return v;
}

void settings_set_app_mask(uint8_t v)
{
    write_u8("app_mask", KEY_APPMASK, v);
}

/* ── 排版偏移：整屏水平平移，用来适配前后两批外壳开窗位置的差值 ──────────────
   单位 px，正数 = 画面右移；约 3.0 px/mm，所以 ±8px ≈ ±2.6mm，
   覆盖"前面那批偏 0.7~0.9mm"的量还留了余量。0 表示不偏移（默认）。 */

int8_t settings_get_xshift(void)
{
    nvs_handle_t h;
    int8_t v = 0;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) return 0;
    if (nvs_get_i8(h, KEY_XSHIFT, &v) != ESP_OK) v = 0;
    nvs_close(h);
    return v;
}

void settings_set_xshift(int8_t v)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        ESP_LOGW(TAG, "nvs open rw failed");
        return;
    }
    if (nvs_set_i8(h, KEY_XSHIFT, v) != ESP_OK)
        ESP_LOGW(TAG, "nvs set xshift failed");
    nvs_commit(h);
    nvs_close(h);
    ESP_LOGI(TAG, "xshift -> %d", (int)v);
}

/* ── 下屏屏保（#420）：0 = 关闭（下屏回恐龙跑酷），1..N = 动效场景编号 ────── */

uint8_t settings_get_ssaver(void)
{
    uint8_t v = read_u8(KEY_SSIDX, 0);
    /* D230 屏保清单瘦身：21 个场景删到 13 个（04/07/11/12/13/15/16/18 摘除），
       编号整体前移。老库里的值按 v1→v2 表换算一次并落盘，之后不再动。 */
    if (read_u8(KEY_SSVER, 1) < 2) {
        static const uint8_t remap[22] = {
             0,
             1,  2,  3,  3,          /* 1..4  (4 拜耳隧道已删 → 3) */
             4,  5,  5,              /* 5..7  (7 阶梯传送带已删 → 5) */
             6,  7,  8,              /* 8..10 */
             8,  8,  8,              /* 11..13 弹幕/磁带机/侵略者已删 → 8 */
             9,  9,  9,              /* 14 代码雨 / 15 金币 / 16 红心 已删 → 9 */
            10, 10,                 /* 17 螺旋黑洞 / 18 心形脉冲已删 → 10 */
            11, 12, 13,             /* 19..21 */
        };
        if (v < sizeof(remap)) v = remap[v];
        else                   v = 0;
        write_u8("ssaver", KEY_SSIDX, v);
        write_u8("ssaver_v", KEY_SSVER, 2);
        ESP_LOGI(TAG, "ssaver 清单迁移 v2 -> %u", (unsigned)v);
    }
    return v;
}

void settings_set_ssaver(uint8_t v)
{
    write_u8("ssaver", KEY_SSIDX, v);
}

uint8_t settings_get_ghost_mode(void)
{
    return read_u8(KEY_GHOST, 0);
}

void settings_set_ghost_mode(uint8_t v)
{
    write_u8("ghost_mode", KEY_GHOST, v);
}

/* D359：待机时长（分钟），0 = 永不。非法值按默认 10 走。 */
static bool idle_min_ok(uint8_t m)
{
    return m == 0 || m == 5 || m == 10 || m == 20 || m == 30 || m == 60;
}

uint8_t settings_get_idle_min(void)
{
    const uint8_t m = read_u8("idlemin", 10);
    return idle_min_ok(m) ? m : 10;
}

void settings_set_idle_min(uint8_t m)
{
    write_u8("idle_min", "idlemin", idle_min_ok(m) ? m : 10);
}

/* 快刷累计欠债（#413/#414）：自上次极化平衡以来累计的快刷**面积**，
   单位千分之一屏（1 帧打字局刷 28/272 ≈ 103）。终身累计帧数单独存。
   断电不清零——就是为了让"欠债"跨会话累积，够量才提示洗屏。 */
/* D493：首页小恐龙跑酷最高分。 */
uint32_t settings_get_dino_hi(void)
{
    nvs_handle_t h;
    uint32_t v = 0;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) return 0;
    if (nvs_get_u32(h, "dinohi", &v) != ESP_OK) v = 0;
    nvs_close(h);
    return v;
}

void settings_set_dino_hi(uint32_t v)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        ESP_LOGW(TAG, "nvs open failed (dinohi)");
        return;
    }
    nvs_set_u32(h, "dinohi", v);
    nvs_commit(h);
    nvs_close(h);
}

/* D531：巨洞冒险最高分，口径同 dinohi。 */
uint32_t settings_get_adv_hi(void)
{
    nvs_handle_t h;
    uint32_t v = 0;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) return 0;
    if (nvs_get_u32(h, "advhi", &v) != ESP_OK) v = 0;
    nvs_close(h);
    return v;
}

void settings_set_adv_hi(uint32_t v)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        ESP_LOGW(TAG, "nvs open failed (advhi)");
        return;
    }
    nvs_set_u32(h, "advhi", v);
    nvs_commit(h);
    nvs_close(h);
}

uint32_t settings_get_fast_debt(void)
{
    nvs_handle_t h;
    uint32_t v = 0;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) return 0;
    if (nvs_get_u32(h, KEY_FDSC, &v) != ESP_OK) v = 0;
    nvs_close(h);
    return v;
}

void settings_set_fast_debt(uint32_t v)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        ESP_LOGW(TAG, "nvs open failed (fast_debt)");
        return;
    }
    nvs_set_u32(h, KEY_FDSC, v);
    nvs_commit(h);
    nvs_close(h);
}

uint32_t settings_get_fast_total(void)
{
    nvs_handle_t h;
    uint32_t v = 0;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) return 0;
    if (nvs_get_u32(h, KEY_FTOT, &v) != ESP_OK) v = 0;
    nvs_close(h);
    return v;
}

void settings_set_fast_total(uint32_t v)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        ESP_LOGW(TAG, "nvs open failed (fast_total)");
        return;
    }
    nvs_set_u32(h, KEY_FTOT, v);
    nvs_commit(h);
    nvs_close(h);
}

uint8_t settings_get_fullwidth(void)
{
    return read_u8(KEY_FW, 0);
}

void settings_set_fullwidth(uint8_t v)
{
    write_u8("fullwidth", KEY_FW, v ? 1 : 0);
}

/* ── 字符串项（语音 Key/Secret）─────────────────────────────────────────── */

static bool read_str(const char *key, char *buf, int buf_len)
{
    if (psram_stack_active()) return false;
    if (!buf || buf_len <= 0) return false;
    buf[0] = '\0';
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) return false;
    size_t required = 0;
    if (nvs_get_str(h, key, NULL, &required) != ESP_OK) {
        nvs_close(h);
        return false;
    }
    bool ok = false;
    if (required < (size_t)buf_len) {
        if (nvs_get_str(h, key, buf, &required) == ESP_OK) ok = true;
    }
    nvs_close(h);
    if (!ok) buf[0] = '\0';
    return ok;
}

static void write_str(const char *tag, const char *key, const char *v)
{
    if (psram_stack_active()) {
        ESP_LOGW(TAG, "%s: psram stack, skip nvs write", tag);
        return;
    }
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        ESP_LOGW(TAG, "nvs open rw failed");
        return;
    }
    if (!v || !*v) {
        nvs_erase_key(h, key);
    } else if (nvs_set_str(h, key, v) != ESP_OK) {
        ESP_LOGW(TAG, "nvs set %s failed", tag);
    }
    nvs_commit(h);
    nvs_close(h);
    ESP_LOGI(TAG, "%s -> %s", tag, (v && *v) ? "set" : "cleared");
}

/* 锁屏内容：0=默认（retrofolio logo）1=信息综合（天气+待办）2=只待办 3=只天气
   4=壁纸（SD 卡 /wallpapers 里的 1bit PNG）。
   默认 0——不再按"有没有待办"自动切屏，用户手动选（需求见 D241）。 */
uint8_t settings_get_lockmode(void)
{
    return read_u8(KEY_LOCKMODE, 0);
}

void settings_set_lockmode(uint8_t v)
{
    write_u8("lockmode", KEY_LOCKMODE, v > 4 ? 0 : v);
}

/* 锁屏壁纸序号（按 /sdcard/wallpapers 目录文件名的升序）。 */
uint8_t settings_get_wp_index(void)
{
    return read_u8(KEY_WPINDEX, 0);
}

void settings_set_wp_index(uint8_t v)
{
    write_u8("wpindex", KEY_WPINDEX, v);
}

uint8_t settings_get_voice_on(void)
{
    /* D240：默认改为开。原来默认 0，写作页长按空格被这个开关拦住，
       而待办页不受它约束——现场就是「待办能录、写作页按了没反应」。 */
    return read_u8(KEY_VOICE_ON, 1);
}

void settings_set_voice_on(uint8_t v)
{
    write_u8("voice_on", KEY_VOICE_ON, v ? 1 : 0);
}

/* 词组拼音模糊音容错：默认开（1）；无记录返回 1。 */
uint8_t settings_get_fuzzy(void)
{
    return read_u8(KEY_FUZZY, 1);
}

void settings_set_fuzzy(uint8_t v)
{
    write_u8("fuzzy", KEY_FUZZY, v ? 1 : 0);
}

/* [D565] 符号选重：有候选时 ; 选第 2、' 选第 3。默认关（0）——关着时 ; ' 仍是全角标点，
   保持历史手感；开了才接管，无候选时依然出标点。 */
uint8_t settings_get_ime_sympick(void)
{
    return read_u8(KEY_IW_SYMPICK, 0);
}

void settings_set_ime_sympick(uint8_t v)
{
    write_u8("ime_sympick", KEY_IW_SYMPICK, v ? 1 : 0);
}

/* [D565] 标点先上屏：打 , . ! ? 时先把当前高亮候选上屏，再跟标点。
   默认关（0）——关着时仍旧直接丢弃半截拼音只出标点，即历史行为。 */
uint8_t settings_get_ime_punctfirst(void)
{
    return read_u8(KEY_IW_PUNCT, 0);
}

void settings_set_ime_punctfirst(uint8_t v)
{
    write_u8("ime_punctfirst", KEY_IW_PUNCT, v ? 1 : 0);
}

/* [D586] 字母选字：候选态轻点 Shift 后 q..o 依次选第 1..9 个候选。
   默认关（0）——关着时轻点 Shift 仍是临时英文武装，手感不变。 */
uint8_t settings_get_ime_lettersel(void)
{
    return read_u8(KEY_IW_LETTERSEL, 0);
}

void settings_set_ime_lettersel(uint8_t v)
{
    write_u8("ime_lettersel", KEY_IW_LETTERSEL, v ? 1 : 0);
}

/* 反转实体按键：默认关（0）＝左边确认、右边下一项；开（1）＝两键动作对调。 */
uint8_t settings_get_keyswap(void)
{
    return read_u8(KEY_KEYSWAP, 0);
}

void settings_set_keyswap(uint8_t v)
{
    write_u8("keyswap", KEY_KEYSWAP, v ? 1 : 0);
}

/* [D441] 调试模式：1 = WiFi 常连、不自动待机、待机不停 BLE 射频（方便远程调试）。 */
uint8_t settings_get_dbg(void)
{
    return read_u8(KEY_DBG, 0);
}

void settings_set_dbg(uint8_t v)
{
    write_u8("dbg", KEY_DBG, v ? 1 : 0);
}

bool settings_get_asr_key(char *buf, int buf_len)
{
    return read_str(KEY_ASR_KEY, buf, buf_len);
}

void settings_set_asr_key(const char *v)
{
    write_str("asr_key", KEY_ASR_KEY, v);
}

bool settings_get_asr_secret(char *buf, int buf_len)
{
    return read_str(KEY_ASR_SEC, buf, buf_len);
}

void settings_set_asr_secret(const char *v)
{
    write_str("asr_secret", KEY_ASR_SEC, v);
}

/* ── 书架阅读进度（D344）：整串存成一个 NVS 字符串 ───────────────────────────── */

#define KEY_BOOKMARK  "bkmk"

bool settings_get_bookmarks(char *buf, int buf_len)
{
    return read_str(KEY_BOOKMARK, buf, buf_len);
}

void settings_set_bookmarks(const char *v)
{
    write_str("bookmark", KEY_BOOKMARK, v);
}

/* ── 书架书签（D353）：每本一行 "文件名\t页;页\n" ─────────────────────────── */

#define KEY_BOOKMARK2 "bkmark"

bool settings_get_book_marks(char *buf, int buf_len)
{
    return read_str(KEY_BOOKMARK2, buf, buf_len);
}

void settings_set_book_marks(const char *v)
{
    write_str("bookmark2", KEY_BOOKMARK2, v);
}

/* D356：塔罗历史（最近 8 次，见 app_tarot.c）。键名 "thist"。 */
#define KEY_TAROT_HIST "thist"

bool settings_get_tarot_hist(char *buf, int buf_len)
{
    return read_str(KEY_TAROT_HIST, buf, buf_len);
}

void settings_set_tarot_hist(const char *v)
{
    write_str("tarothist", KEY_TAROT_HIST, v);
}

/* D357：词典查词历史。键名 "dhist"。 */
#define KEY_DICT_HIST "dhist"

bool settings_get_dict_hist(char *buf, int buf_len)
{
    return read_str(KEY_DICT_HIST, buf, buf_len);
}

void settings_set_dict_hist(const char *v)
{
    write_str("dicthist", KEY_DICT_HIST, v);
}

/* ── 大模型接口：三家服务商，键名与 oracle154 netcfg 完全一致 ────────────────
   默认值就是那边实测过的免费档：第 1 家智谱（主 glm-4-flash，备用 4.5/4.7），
   第 2 家硅基流动（9B 以下永久免费档），第 3 家留空。
   硅基/智谱两家 key 都已内置为默认值（PC 端各测 200），开箱即用；换 key 走 /cfg 或设置页。 */

static const char *const k_llm_url_def[SET_LLM_PROV_N] = {
    "https://open.bigmodel.cn/api/paas/v4",
    "https://api.siliconflow.cn/v1",
    "",
};
static const char *const k_llm_model_def[SET_LLM_PROV_N] = {
    "glm-4-flash",
    "THUDM/GLM-4-9B-0414,Qwen/Qwen3-8B,Qwen/Qwen2.5-7B-Instruct",
    "",
};
/* key 默认值：智谱 + 硅基各内置一版可用的，第 3 家留空由用户填。
   顺序沿用 llm_client：硅基（实测最快）优先，智谱兜底。 */
static const char *const k_llm_key_def[SET_LLM_PROV_N] = {
    "ca8ad190b50a47189cd516a904743033.DMxwwOZeGF0vRhOw",
    "pk-intcrkmnhuyvcrislwvchpmzgbsudjhurekbcyqpyuyimwpx",
    "",
};
/* 只有第 1 家有"备用模型"这一档（同一家换型号躲限流）；第 2/3 家的模型列表就在 model 里。 */
static const char *const k_llm_alt_def[SET_LLM_PROV_N] = {
    "glm-4.5-flash,glm-4.7-flash",
    "",
    "",
};

static const char *const k_llm_url_key[SET_LLM_PROV_N]   = { "llmurl", "llmurl2", "llmurl3" };
static const char *const k_llm_key_key[SET_LLM_PROV_N]   = { "llmkey", "llmkey2", "llmkey3" };
static const char *const k_llm_model_key[SET_LLM_PROV_N] = { "llmmodel", "llmmod2", "llmmod3" };
static const char *const k_llm_alt_key[SET_LLM_PROV_N]   = { "llmalt", "", "" };

/** 读一项：有小值用值，没有就落回默认值。 */
static void read_str_or(const char *key, char *buf, int buf_len, const char *def)
{
    if (psram_stack_active()) {
        snprintf(buf, buf_len, "%s", def);
        return;
    }
    if (!buf || buf_len <= 0) return;
    buf[0] = '\0';
    if (key && *key && read_str(key, buf, buf_len)) {
        if (buf[0]) return;   /* 读到非空值，用值 */
    }
    /* 没读到、读到空串、或该家没有这一项：写默认值（可能是空串） */
    snprintf(buf, (size_t)buf_len, "%s", def ? def : "");
}

bool settings_get_llm(int prov, char *url, int url_len, char *key, int key_len,
                      char *model, int model_len, char *alt, int alt_len)
{
    if (prov < 0 || prov >= SET_LLM_PROV_N) {
        if (url && url_len > 0) url[0] = '\0';
        if (key && key_len > 0) key[0] = '\0';
        if (model && model_len > 0) model[0] = '\0';
        if (alt && alt_len > 0) alt[0] = '\0';
        return false;
    }
    read_str_or(k_llm_url_key[prov], url, url_len, k_llm_url_def[prov]);
    read_str_or(k_llm_key_key[prov], key, key_len, k_llm_key_def[prov]);
    read_str_or(k_llm_model_key[prov], model, model_len, k_llm_model_def[prov]);
    read_str_or(k_llm_alt_key[prov], alt, alt_len, k_llm_alt_def[prov]);
    return key && key[0];
}

void settings_set_llm(int prov, const char *url, const char *key,
                      const char *model, const char *alt)
{
    if (prov < 0 || prov >= SET_LLM_PROV_N) return;
    write_str(k_llm_url_key[prov], k_llm_url_key[prov], url);
    write_str(k_llm_key_key[prov], k_llm_key_key[prov], key);
    write_str(k_llm_model_key[prov], k_llm_model_key[prov], model);
    if (k_llm_alt_key[prov][0]) {
        write_str(k_llm_alt_key[prov], k_llm_alt_key[prov], alt);
    }
    ESP_LOGI(TAG, "llm%d saved: url=%d key=%d model=%d",
             prov + 1, (url && *url) ? 1 : 0, (key && *key) ? 1 : 0, (model && *model) ? 1 : 0);
}

/* ── 和风天气：key/host/city 三项，默认值沿用 RLCD / oracle154 那套可用凭据 ──
   用户填了就写 NVS 覆盖；清空则回落到这里的默认，方便以后天气页直接开用。 */
#define WX_KEY_DEF  "e67db2e5ee924f5cb5af7cd361d51d83"
#define WX_HOST_DEF "m45cty562j.re.qweatherapi.com"
#define WX_CITY_DEF "101020100"   /* 上海 */

void settings_get_wx(char *key, int key_len, char *host, int host_len, char *city, int city_len)
{
    read_str_or("wxkey", key, key_len, WX_KEY_DEF);
    read_str_or("wxhost", host, host_len, WX_HOST_DEF);
    read_str_or("wxcity", city, city_len, WX_CITY_DEF);
}

void settings_set_wx(const char *key, const char *host, const char *city)
{
    write_str("wxkey", "wxkey", key);
    write_str("wxhost", "wxhost", host);
    write_str("wxcity", "wxcity", city);
    ESP_LOGI(TAG, "wx saved: key=%d host=%d city=%d",
             (key && *key) ? 1 : 0, (host && *host) ? 1 : 0, (city && *city) ? 1 : 0);
}

/* ── 写作页字体偏好 ──────────────────────────────────────────────────────── */

uint8_t settings_get_font_family(void)
{
    return read_u8(KEY_FONT_FAM, 0);   // 默认方正点阵
}

void settings_set_font_family(uint8_t v)
{
    write_u8("font_family", KEY_FONT_FAM, v);
}

uint8_t settings_get_font_size(void)
{
    return read_u8(KEY_FONT_SIZE, 1);  // 默认 24 档
}

void settings_set_font_size(uint8_t v)
{
    write_u8("font_size", KEY_FONT_SIZE, v);
}

/* ── D272 语音识别通道：0=百度 1=小智 ─────────────────────────────────────── */

uint8_t settings_get_xz(void)
{
    return read_u8(KEY_XZ, 1);         // D272：默认走小智（上行只有百度的十分之一）
}

void settings_set_xz(uint8_t v)
{
    write_u8("xz", KEY_XZ, v ? 1 : 0);
}
