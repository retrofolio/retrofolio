#pragma once
#include <stdint.h>
#include <stdbool.h>

/**
 * @brief 设备级设置项持久化（NVS）。
 *
 * 启动页偏好：0 = 开机进主页四图标菜单；1 = 开机直接进新建空白稿写作界面。
 */

/** 读启动页偏好；无记录或缺省返回 0（主页）。 */
uint8_t settings_get_boot(void);

/** 写启动页偏好并落 NVS；非 0 按 1 处理。 */
void settings_set_boot(uint8_t v);

/* ── 预留刷新策略档位（#125/#126，后端尚未接；默认 0 = 现状行为）────────────── */

/** 上屏刷法档位：0 = 现状全屏局刷；1 = 快差分预留。无记录返回 0。 */
uint8_t settings_get_refresh_mode(void);

/** 写上屏刷法档位并落 NVS。 */
void settings_set_refresh_mode(uint8_t v);

/** 残影时机档位：0 = 现状统一全刷预算；1 = 打字路分档预留。无记录返回 0。 */
uint8_t settings_get_ghost_mode(void);

/** 写残影时机档位并落 NVS。 */
void settings_set_ghost_mode(uint8_t v);

/* ── D359：无操作进待机的时长（分钟）──────────────────────────────────────
   0 = 永不待机；默认 10。合法值 0/5/10/20/30/60，其它一律按默认 10 处理。 */

uint8_t settings_get_idle_min(void);

void settings_set_idle_min(uint8_t m);

/* ── 应用层入口开关（模块0）──────────────────────────────────────────────── */

/** 应用入口是否显示：0 = 关闭（默认，首页仍是四图标），1 = 显示。 */
uint8_t settings_get_apps(void);

/** 写应用入口开关并落 NVS；非 0 按 1 处理。 */
void settings_set_apps(uint8_t v);

/* ── 应用页各条目显示掩码（D339）────────────────────────────────────────────
   bit0 天气 / bit1 词典 / bit2 待办 / bit3 塔罗 / bit4 书架。
   位=1 表示该应用在应用页里显示；默认 0x0F（书架未上线，默认关）。
   掩码 0 的含义是"全关" → 由 UI 侧把主页「应用」入口一并收起（D340）。 */

#define SET_APPS_MASK_DEFAULT 0x2F   /* D386：bit5 游戏（墨铁王朝）上线开 */

/** 读应用显示掩码；无记录返回 SET_APPS_MASK_DEFAULT。 */
uint8_t settings_get_app_mask(void);

/** 写应用显示掩码并落 NVS（0 表示全关，UI 侧据此收起应用入口）。 */
void settings_set_app_mask(uint8_t v);

/* ── 排版偏移（适配前后两批外壳的开窗差）────────────────────────────────── */

/** 整屏水平偏移 px（正=画面右移，范围 ±8，约 ±2.6mm）。无记录返回 0。 */
int8_t settings_get_xshift(void);

/** 写水平偏移并落 NVS。 */
void settings_set_xshift(int8_t v);

/* ── 下屏屏保（#420）────────────────────────────────────────────────────── */

/** 下屏屏保场景号：0 = 关闭（回恐龙跑酷），1..N = 动效编号。无记录返回 0。 */
uint8_t settings_get_ssaver(void);

/** 写屏保场景号并落 NVS。 */
void settings_set_ssaver(uint8_t v);

/* ── 快刷欠债计数（#413）────────────────────────────────────────────────── */

/** 自上次极化平衡以来累计的快刷面积，单位千分之一屏（约 103/帧打字局刷）。无记录返回 0。 */
/* D493 首页小恐龙最高分（跨会话保留）。 */
uint32_t settings_get_dino_hi(void);
void     settings_set_dino_hi(uint32_t v);
/* D531：巨洞冒险最高分（结算牌匾「最高」列与破纪录徽章用）。 */
uint32_t settings_get_adv_hi(void);
void     settings_set_adv_hi(uint32_t v);

uint32_t settings_get_fast_debt(void);

/** 写欠债（极化平衡完成后清零）。 */
void settings_set_fast_debt(uint32_t v);

/** 终身累计快刷局刷次数（只用于显示/评估，不参与还债）。 */
uint32_t settings_get_fast_total(void);

/** 写终身累计。 */
void settings_set_fast_total(uint32_t v);

/** 全角标点态：0 = 半角（默认），1 = 全角。无记录返回 0。 */
uint8_t settings_get_fullwidth(void);

/** 写全角标点态并落 NVS。 */
void settings_set_fullwidth(uint8_t v);

/* ── 书架阅读进度（D344）────────────────────────────────────────────────────
   一串 "文件名=页码;"，单本书一条，最多 24 条（书名 64 字节内）。按文件名而不是
   索引匹配：SD 里增删书、顺序变了也能对上。 */

/** 读进度串；无记录返回 false，buf 置空串。 */
bool settings_get_bookmarks(char *buf, int buf_len);

/** 写进度串并落 NVS；空串清空。 */
void settings_set_bookmarks(const char *v);

/* ── 书架书签（D353）────────────────────────────────────────────────────────
   每本一行 "文件名\t页;页;页\n"，书签名用带扩展名的文件名（唯一、不含制表符）。 */

/** 读书签串；无记录返回 false，buf 置空串。 */
bool settings_get_book_marks(char *buf, int buf_len);

/** 写书签串并落 NVS；空串清空。 */
void settings_set_book_marks(const char *v);

/* ── D356：塔罗历史（最近 8 次，每行 "时间戳:i,r;i,r;i,r"） ─────────────── */

bool settings_get_tarot_hist(char *buf, int buf_len);

void settings_set_tarot_hist(const char *v);

/* ── D357：词典查词历史（每行一个词头） ─────────────────────────────────── */

bool settings_get_dict_hist(char *buf, int buf_len);

void settings_set_dict_hist(const char *v);

/* ── 语音输入（#250 在线 ASR）───────────────────────────────────────────── */

/** 语音输入总开关：0 = 关（默认），1 = 开。无记录返回 0。 */
uint8_t settings_get_voice_on(void);

/** 写语音开关并落 NVS；非 0 按 1 处理。 */
void settings_set_voice_on(uint8_t v);

/* ── 小智语音通道（D272）──────────────────────────────────────────────────
   0 = 走百度短语音识别（默认，现状行为）；1 = 走小智（Opus 上行 + 大模型 ASR，
   中英混合更准，上行体积约为百度的 1/10）。 */

/** 语音识别通道：0 = 百度（默认），1 = 小智。无记录返回 0。 */
uint8_t settings_get_xz(void);

/** 写语音识别通道并落 NVS；非 0 按 1 处理。 */
void settings_set_xz(uint8_t v);

/** 词组拼音模糊音容错：0 = 关，1 = 开（默认）。无记录返回 1。 */
uint8_t settings_get_fuzzy(void);

/** 写模糊音开关并落 NVS；非 0 按 1 处理。 */
void settings_set_fuzzy(uint8_t v);

/* ── [D565] 输入习惯（设置 → 输入 → 输入习惯），默认全 0 = 历史行为不变 ────── */

/** 符号选重：1 = 有候选时 ; 选第 2、' 选第 3 候选（无候选仍出全角标点）。默认 0。 */
uint8_t settings_get_ime_sympick(void);
void    settings_set_ime_sympick(uint8_t v);

/** 标点先上屏：1 = 打 , . ! ? 时先提交当前高亮候选再出标点。默认 0。 */
uint8_t settings_get_ime_punctfirst(void);
void    settings_set_ime_punctfirst(uint8_t v);

/* [D586] 字母选字：候选态轻点 Shift 后 q..o 选第 1..9 个候选。默认关。 */
uint8_t settings_get_ime_lettersel(void);
void    settings_set_ime_lettersel(uint8_t v);

/** 屏保内容：0=默认 logo，1=综合（天气+待办），2=只待办，3=只天气。无记录返回 0。 */
uint8_t settings_get_lockmode(void);

/** 写屏保内容并落 NVS；越界按 0 处理。 */
void settings_set_lockmode(uint8_t v);
uint8_t settings_get_wp_index(void);
void settings_set_wp_index(uint8_t v);

/** 反转实体按键：0 = 关（左确认 / 右下一项，默认），1 = 两键动作对调。 */
uint8_t settings_get_keyswap(void);

/** 写反转实体按键开关并落 NVS；非 0 按 1 处理。 */
void settings_set_keyswap(uint8_t v);

/** [D441] 调试模式：1 = WiFi 常连不按需断、不自动待机、BLE 不因待机停射频。
 *  出厂默认 0（省电优先）；只在工程模式页手动打开。 */
uint8_t settings_get_dbg(void);

/** [D441] 写调试模式开关并落 NVS；非 0 按 1 处理。 */
void settings_set_dbg(uint8_t v);

/** 读百度 API Key（字符串）；无记录或缓冲不足返回 false，buf 置空串。 */
bool settings_get_asr_key(char *buf, int buf_len);

/** 写百度 API Key 并落 NVS；空串清空。 */
void settings_set_asr_key(const char *v);

/** 读百度 Secret Key（字符串）；无记录或缓冲不足返回 false，buf 置空串。 */
bool settings_get_asr_secret(char *buf, int buf_len);

/** 写百度 Secret Key 并落 NVS；空串清空。 */
void settings_set_asr_secret(const char *v);

/* ── 大模型接口（三家）与和风天气 key（#416 塔罗 AI 解牌 / 天气预留）──────────
   沿用 oracle154 的键名与默认值：第 1 家智谱、第 2 家硅基流动、第 3 家留空待填。
   prov 0 = 智谱（url/key/主模型/备用模型），1 = 硅基流动（url/key/模型列表），
   2 = 备用家（url/key/模型列表）。空 key 记为空串。 */

#define SET_LLM_PROV_N 3

/** 读某一家配置；缺项用内置默认值。四项缓冲都置空串起始。返回 key 是否非空。 */
bool settings_get_llm(int prov, char *url, int url_len, char *key, int key_len,
                      char *model, int model_len, char *alt, int alt_len);

/** 写某一家配置；空串清空该项（读时自动回填默认值）。 */
void settings_set_llm(int prov, const char *url, const char *key,
                      const char *model, const char *alt);

/** 读和风天气 key / host / 城市 LocationID；缺项用内置默认（上海）。 */
void settings_get_wx(char *key, int key_len, char *host, int host_len, char *city, int city_len);

/** 写和风天气三项；空串清空并回填默认。 */
void settings_set_wx(const char *key, const char *host, const char *city);

/* ── 写作页字体偏好（#字体字号；仅作用主屏写作页，菜单/OLED 不变）────────────── */

/** 字体族序号：0=方正点阵(默认)，1..4 见 font_provider.h 枚举；无记录返回 0。 */
uint8_t settings_get_font_family(void);

/** 写字体族序号并落 NVS。 */
void settings_set_font_family(uint8_t v);

/** 字号档序号：0=20 1=24(默认) 2=28。无记录返回 1。 */
uint8_t settings_get_font_size(void);

/** 写字号档序号并落 NVS。 */
void settings_set_font_size(uint8_t v);
