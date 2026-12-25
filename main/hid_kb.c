/**
 * @file hid_kb.c
 * @brief USB 有线键盘 HID Host 实现（移植自 IDF 官方 hid_host 示例，裁剪掉鼠标/
 *        ALT 码/退出按键，按键事件转为队列交付上层）。
 */
#include <string.h>
#include <stdio.h>
#include "esp_log.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"

#include "usb/usb_host.h"
#include "usb/hid_host.h"
#include "usb/hid_usage_keyboard.h"

#include "hid_kb.h"
#include "board_config.h"

static const char *TAG = "hid_kb";

static QueueHandle_t s_kb_queue = NULL;     // 按键事件 → 上层
static QueueHandle_t s_dev_queue = NULL;    // HID 设备插拔事件 → 本模块任务

/* ── 键码 → ASCII 表（照搬官方示例；第二列为 Shift 态）────────────────────── */
static const uint8_t keycode2ascii[57][2] = {
    {0, 0}, {0, 0}, {0, 0}, {0, 0},
    {'a', 'A'}, {'b', 'B'}, {'c', 'C'}, {'d', 'D'}, {'e', 'E'}, {'f', 'F'},
    {'g', 'G'}, {'h', 'H'}, {'i', 'I'}, {'j', 'J'}, {'k', 'K'}, {'l', 'L'},
    {'m', 'M'}, {'n', 'N'}, {'o', 'O'}, {'p', 'P'}, {'q', 'Q'}, {'r', 'R'},
    {'s', 'S'}, {'t', 'T'}, {'u', 'U'}, {'v', 'V'}, {'w', 'W'}, {'x', 'X'},
    {'y', 'Y'}, {'z', 'Z'},
    {'1', '!'}, {'2', '@'}, {'3', '#'}, {'4', '$'}, {'5', '%'}, {'6', '^'},
    {'7', '&'}, {'8', '*'}, {'9', '('}, {'0', ')'},
    {'\r', '\r'},   /* ENTER */
    {0, 0},         /* ESC */
    {'\b', 0},      /* BACKSPACE (DEL) */
    {0, 0},         /* TAB */
    {' ', ' '},     /* SPACE */
    {'-', '_'}, {'=', '+'}, {'[', '{'}, {']', '}'}, {'\\', '|'}, {'\\', '|'},
    {';', ':'}, {'\'', '"'}, {'`', '~'},
    {',', '<'}, {'.', '>'}, {'/', '?'}
};

static inline bool is_shift(uint8_t modifier)
{
    return ((modifier & HID_LEFT_SHIFT) == HID_LEFT_SHIFT) ||
           ((modifier & HID_RIGHT_SHIFT) == HID_RIGHT_SHIFT);
}

static inline bool is_ctrl(uint8_t modifier)
{
    /* Ctrl 位与 GUI(⌘/Win) 位等价：兼容 Mac 习惯用 ⌘ 触发编辑组合，
       ⌘+Shift 同样纳入中英切换。 */
    return ((modifier & HID_LEFT_CONTROL) == HID_LEFT_CONTROL) ||
           ((modifier & HID_RIGHT_CONTROL) == HID_RIGHT_CONTROL) ||
           ((modifier & HID_LEFT_GUI) == HID_LEFT_GUI) ||
           ((modifier & HID_RIGHT_GUI) == HID_RIGHT_GUI);
}

static inline bool is_alt(uint8_t modifier)
{
    return ((modifier & HID_LEFT_ALT) == HID_LEFT_ALT) ||
           ((modifier & HID_RIGHT_ALT) == HID_RIGHT_ALT);
}

/* ── #127-I4 Shift 轻点时序：按下武装、释放判定；按住期间按过其他键则不算轻点 ── */
#define SHIFT_TAP_MAX_MS  250
static bool s_shift_down = false;
static bool s_other_during_shift = false;
static TickType_t s_shift_tick = 0;

/* CapsLock 大写锁存（hid 层维护，供字母翻译叠加；上层查询显示用）。 */
static bool s_caps_lock = false;

/* Ctrl+Shift 同时按下沿检测（无主键修饰组合，报告级识别）。 */
static bool s_ctrlshift_down = false;

/* ── #255 空格长按时序 ────────────────────────────────────────────────
   D370：改成"按下沿立刻上屏"，不再等抬手——抬手才补字符会让每次按空格多出
   60~100ms（BLE 上报往返）的体感延迟。若继续按住到阈值判为语音，就把刚上屏
   的那个空格撤回（SPACE_UNDO），再发 VOICE_HOLD。
   D467：600ms -> 450ms。按住空格同时开口说话时，前 600ms 会被记成空格、语音头也丢了；
   正常连打空格持续时间 <150ms，450ms 仍有 3 倍余量，不至于"写稿按住空格思考"就误开录。 */
#define SPACE_HOLD_MS  1500  /* [D583] 700→1500：这台键盘不发"保持报告"，长按只能靠超时判断，
                                 而抬起报告一旦被合并/丢失，状态就永远停在"还按着"，
                                 700ms 后必被判成长按、把刚上屏的空格 SPACE_UNDO 撤掉——
                                 现场就是"明明按到了、正文里却没空格"。正常敲空格 <150ms，
                                 1500ms 有 10 倍余量；真长按语音也仍能用。 */
static bool s_space_down = false;
static bool s_space_long = false;
static bool s_space_emit = false;   /* 这次按下已在按下沿上屏过空格 */
static TickType_t s_space_tick = 0;
/* [D584] 由 BLE 事件流喂进来的"本份报告是什么事件"：
   2=不是空格（默认值，安全侧）1=空格按下 0=空格抬起 3=按 keys 状态判定（USB 全状态报告）
   默认取 2 而不是"未知"——任何忘记告知的调用最多不发空格，绝不会多发。 */
static int8_t s_space_ev = 2;

void hid_kb_space_event_hint(int ev)
{
    s_space_ev = (int8_t)ev;
}

/* ── [D578] 按键队列满丢弃计数 ────────────────────────────────────────
   主循环每取一个事件就要重绘一帧、必要时还要推墨水屏（局刷 100~400ms）。
   打字比渲染快时，事件会在队列里积压；原来所有入队都是 xQueueSend(q, &ev, 0)，
   满了就**静默丢弃**——丢掉的正好是排在最后的"这一串的最后一个字母"和紧跟的空格，
   现场就是"末字母没出来、按空格也不上屏"。这里统一走 KB_Q_SEND 记数，
   配合 /diag 的 kb: qfull 就能确认到底丢没丢。 */
static uint32_t s_st_qfull = 0;
/* [D578] 空格真正变成 TYPE ' ' 入队的次数。用户数自己按了几下空格，跟这个数比：
   差值就是"空格报告压根没到"。再跟 /diag 的 ble: rx 一对照就能分层定位。 */
static uint32_t s_st_sp_emit = 0;
#define KB_Q_SEND(q, ev) \
    do { if (xQueueSend((q), (ev), 0) != pdTRUE) s_st_qfull++; } while (0)

/* 检查空格是否已按住达长按阈值；达标标记 long 并入队 VOICE_HOLD。
   既被报告回调调用，也由主循环 poll 主动轮询——部分键盘按住期间不重复发
   报告，仅靠被动回调无法周期重判阈值（#258）。 */
static void space_check_hold(void)
{
    if (!s_space_down || s_space_long) return;
    TickType_t held = xTaskGetTickCount() - s_space_tick;
    /* [D576] 自愈：正常按键不可能按住 5 秒还不抬（700ms 就该判成长按并已置 long）。
       超过这个时长一律当作"抬起报告丢了"（BLE 报告是状态不是事件，键按下/抬起之间
       若被合并或丢失，这里就会永远停在"还按着"）。不复位的话，之后每一次按空格
       都会走"已经在按住"分支、不再上屏——现场就是"按空格偶尔完全没反应"。 */
    if (held * portTICK_PERIOD_MS > 2000) {
        ESP_LOGW(TAG, "space stuck >2s, self-heal (release report lost)");
        s_space_down = false;
        s_space_long = false;
        s_space_emit = false;
        return;
    }
    if (held * portTICK_PERIOD_MS >= SPACE_HOLD_MS) {
        s_space_long = true;
        /* [D583] 不再撤回已经上屏的空格。
           原来这里发 SPACE_UNDO 把按下沿那一个空格删掉，本意是"长按语音别在正文留空格"；
           但长按判定本身就不可靠——键盘不发保持报告，抬起报告一丢就必然误判，于是
           用户每次"按到了但抬手报告没到"的空格都会被这条逻辑删掉，表现为"按空格没反应"。
           宁可在真长按时多留一个空格（用户看得见、能删），也不能让正常空格凭空消失。 */
        kb_event_t ev;
        ev.action = KB_ACT_VOICE_HOLD; ev.ch = 0; ev.mod = 0;
        ESP_LOGD(TAG, "key: VOICE_HOLD (long space)");
        KB_Q_SEND(s_kb_queue, &ev);
    }
}

/* ── #426 左右双 Shift 组合：短按=手动 GC 全刷，长按=直接锁屏（进待机屏保）。
   与实体两键组合（key_btn.c）同一套语义，只是键源换到外接键盘。
   部分键盘按住修饰键不再重复发报告，所以阈值判定既在报告回调里做，也由
   hid_kb_poll_long_press() 周期轮询兜底（同长按空格的做法）。 */
#define DSHIFT_LONG_MS  900
static bool s_dshift_both   = false;   // 最近一次报告里左右 Shift 是否同时按住
static bool s_dshift_armed  = false;   // 已进入一次组合周期
static bool s_dshift_fired  = false;   // 本周期是否已经发过长按动作
static TickType_t s_dshift_tick = 0;

static bool both_shifts(uint8_t modifier)
{
    return ((modifier & HID_LEFT_SHIFT) == HID_LEFT_SHIFT) &&
           ((modifier & HID_RIGHT_SHIFT) == HID_RIGHT_SHIFT);
}

/* 长按达标就发 KB_ACT_SLEEP（锁屏）。回调与轮询都会调，用 fired 去重。 */
static void dshift_check_hold(void)
{
    if (!s_dshift_armed || s_dshift_fired || !s_dshift_both) return;
    TickType_t held = xTaskGetTickCount() - s_dshift_tick;
    if (held * portTICK_PERIOD_MS >= DSHIFT_LONG_MS) {
        s_dshift_fired = true;
        kb_event_t ev;
        ev.action = KB_ACT_SLEEP; ev.ch = 0; ev.mod = 0;
        ESP_LOGD(TAG, "key: SLEEP (double shift long)");
        KB_Q_SEND(s_kb_queue, &ev);
    }
}

static bool key_is_shift(uint8_t k) { return k == 0xE1 || k == 0xE5; }

/* ── [D569] 丢键诊断 ────────────────────────────────────────────────
   缺字母只有四条路：①报告压根没到（键盘/链路丢了）②到了但被上一份报告
   去重逻辑当"还按着"吞掉 ③按键队列满被 xQueueSend(...,0) 丢掉 ④上层/输入法吃掉。
   这里把 ①②③ 都记成计数，缺字时抓一次 /diag 就能分流，不必靠体感猜：
     · key 没涨、rep 也没涨      → 键盘没发或链路丢了（①）
     · dup 在涨、同一键间隔 <150ms → 快速连击的释放报告丢失（②）
     · qmax 顶到 16              → 队列满过，一定丢过键（③）
   全空报告数（empty）用来确认"释放报告到底有没有送到"：若 empty 远少于按下次数，
   就是键盘/链路在丢释放沿，②会随之升高。 */
/* [D578] 16 → 64。一次选词上屏要推一帧局刷（100~400ms），这段时间里打的字母
   和紧接着的空格全排在队列里；16 太浅，顶满就静默丢，正是"末字母+空格一起消失"。
   64 按最坏情况（推屏 400ms、每秒 8 键）留了 3 倍余量，且每个事件只有 8 字节。 */
#define KB_Q_DEPTH 64
static uint32_t s_st_rep;        /* 收到的按键报告总数（含全空报告） */
static uint32_t s_st_rep_empty;  /* 其中全空报告（纯释放沿）个数 */
static uint32_t s_st_short;      /* 长度不足、被直接丢弃的报告数 */
static uint32_t s_st_key;        /* 实际进入 dispatch 的主键数 */
static uint32_t s_st_dup;        /* 因"上一份报告里已有该键"被丢弃的次数 */
static uint32_t s_st_qmax;       /* 按键队列深度高水位 */
static uint8_t  s_st_dup_key[8]; /* 最近 8 次 dup 的键码 */
static uint16_t s_st_dup_gap[8]; /* 与上一次真正按下该键的间隔 ms（0=没记录） */
static uint8_t  s_st_dup_w;
static TickType_t s_kb_key_tick[256]; /* 各键码最近一次真正入队的时刻 */

void hid_kb_stat_report(int n_keys, bool all_empty)
{
    (void)n_keys;
    s_st_rep++;
    if (all_empty) s_st_rep_empty++;
}

void hid_kb_stat_short(void) { s_st_short++; }

/* [D570] 最近 40 个"按下"键码的环形记录。日志环会被刷掉，这个不会；
   缺字时抓 /diag 直接看"设备到底收没收到那个键"。 */
#define KB_SEQ_N 40
static uint8_t s_st_seq[KB_SEQ_N];
static uint8_t s_st_seq_w;
static uint8_t s_st_seq_n;

void hid_kb_stat_seq(uint8_t key)
{
    s_st_seq[s_st_seq_w] = key;
    s_st_seq_w = (uint8_t)((s_st_seq_w + 1) % KB_SEQ_N);
    if (s_st_seq_n < KB_SEQ_N) s_st_seq_n++;
}

void hid_kb_stat_dup(uint8_t key)
{
    s_st_dup++;
    TickType_t now = xTaskGetTickCount();
    TickType_t t0  = s_kb_key_tick[key];
    uint32_t dt = t0 ? (uint32_t)((now - t0) * portTICK_PERIOD_MS) : 0;
    if (dt > 60000) dt = 60000;
    s_st_dup_key[s_st_dup_w] = key;
    s_st_dup_gap[s_st_dup_w] = (uint16_t)dt;
    s_st_dup_w = (uint8_t)((s_st_dup_w + 1) & 7);
}

void hid_kb_stat_text(char *buf, int n)
{
    int p = snprintf(buf, n,
                     "kb: rep=%u empty=%u short=%u key=%u dup=%u qmax=%u/%d qfull=%u\n",
                     (unsigned)s_st_rep, (unsigned)s_st_rep_empty,
                     (unsigned)s_st_short, (unsigned)s_st_key,
                     (unsigned)s_st_dup, (unsigned)s_st_qmax, KB_Q_DEPTH,
                     (unsigned)s_st_qfull);
    if (p < 0 || p >= n) return;
    /* [D578] 空格入队次数：跟用户按空格的次数比，差多少就是"空格报告没到"。 */
    p += snprintf(buf + p, n - p, "kb_sp: emit=%u qfull=%u\n",
                  (unsigned)s_st_sp_emit, (unsigned)s_st_qfull);
    if (p < 0 || p >= n) return;
    /* [D570] 最近 40 个按下键码（旧的在前）。打 heng 应看到 0B 08 11 0A；
       少哪个就能确认是"没收到"还是"收到了没用上"。 */
    if (s_st_seq_n) {
        p += snprintf(buf + p, n - p, "kb_seq: ");
        uint8_t start = (uint8_t)((s_st_seq_w + KB_SEQ_N - s_st_seq_n) % KB_SEQ_N);
        for (int i = 0; i < s_st_seq_n && p < n - 4; i++) {
            uint8_t k = s_st_seq[(start + i) % KB_SEQ_N];
            p += snprintf(buf + p, n - p, "%02X ", k);
        }
        if (p < n - 1) { buf[p++] = '\n'; buf[p] = 0; }
    }
    if (!s_st_dup) return;
    p += snprintf(buf + p, n - p, "kb_dup: ");
    for (int i = 0; i < 8 && p < n; i++) {
        int idx = (s_st_dup_w + i) & 7;
        if (!s_st_dup_key[idx] && !s_st_dup_gap[idx]) continue;
        p += snprintf(buf + p, n - p, "%02X/%ums ", s_st_dup_key[idx], s_st_dup_gap[idx]);
    }
    if (p < n - 1) { buf[p++] = '\n'; buf[p] = 0; }
}

/* ── [D567] Backspace 长按连续删除 ──────────────────────────────────────
   现象：一句话 10 个字要删，就得点 10 次退格，手指扛不住。
   根因：HID 键盘长按只发一份"按下"报告，松手才发一份空报告，中间什么都不发；
   固件不做自己重复，上层永远只收到一次 BACKSPACE。
   节奏按常见桌面键盘/手机输入法的自动重复取值：
     · 首延迟 500ms —— Windows 默认重复延迟就是 500ms，手写长按误触率高，
       再短会把"按一下没删干净、手指还没抬"当成连删。
     · 起始间隔 120ms（约 8 字/秒）—— 与默认重复速率同量级，且给墨水屏留出
       一帧局刷的余量，不至于把排版队列堆爆。
     · 累计 10 次后加速到 60ms（约 16 字/秒）—— 长段落清空时后半程更快，符合
       大多数人"按住不放越删越急"的直觉，又不至于快到丢字。
   只接管"单独按住 Backspace"：带 Shift（前向删）/Ctrl（按词删）/Alt 的组合一律
   不进这条路径，各自语义不变。 */
#define BK_REPEAT_DELAY_MS  500
#define BK_REPEAT_FIRST_MS  120
#define BK_REPEAT_FAST_MS    60
#define BK_REPEAT_ACCEL_N    10

static bool       s_bk_down  = false;
static bool       s_bk_seen  = false;   /* 上一份报告里是否就有 Backspace（用于识别"新的按下沿"） */
static bool       s_bk_blocked = false; /* 被上层叫停：松手前不再补发 */
static TickType_t s_bk_tick  = 0;   /* 按下沿时刻 */
static TickType_t s_bk_last  = 0;   /* 上一次补发时刻 */
static int        s_bk_count = 0;   /* 已补发次数（用于加速档） */

/* [D568] 上层叫停（删到段首/文首）：立刻停补发，且松手前不再重启。
   只清 down，不清 seen——按住期间键盘不来新报告，所以不会被自己重新武装；
   真松手会来一份不含 Backspace 的报告，那里把 blocked 一并清掉。 */
void hid_kb_cancel_backspace_repeat(void)
{
    if (!s_bk_down) return;
    s_bk_down    = false;
    s_bk_count   = 0;
    s_bk_blocked = true;
    ESP_LOGD(TAG, "key: BACKSPACE repeat cancelled by ui");
}

/* 达到首延迟后按间隔补发 BACKSPACE；回调与主循环轮询都会调，靠 s_bk_last 控节奏。 */
static void bk_check_repeat(void)
{
    if (!s_bk_down) return;
    TickType_t now = xTaskGetTickCount();
    if ((now - s_bk_tick) * portTICK_PERIOD_MS < BK_REPEAT_DELAY_MS) return;
    int gap = (s_bk_count >= BK_REPEAT_ACCEL_N) ? BK_REPEAT_FAST_MS : BK_REPEAT_FIRST_MS;
    if ((now - s_bk_last) * portTICK_PERIOD_MS < (TickType_t)gap) return;
    s_bk_last = now;
    s_bk_count++;
    kb_event_t ev;
    ev.action = KB_ACT_BACKSPACE_REP;
    ev.ch = '\b';
    ev.mod = 0;
    KB_Q_SEND(s_kb_queue, &ev);
    if (s_bk_count == 1) ESP_LOGD(TAG, "key: BACKSPACE repeat start");
}

bool hid_kb_caps_lock(void) { return s_caps_lock; }

void hid_kb_toggle_caps_lock(void) { s_caps_lock = !s_caps_lock; }

/* 诊断：打印一份键盘报告的原始修饰位与键码（仅非空报告），用于核对
   新键盘在 Mac/Win 档位下 Ctrl/⌘ 是否互换、Esc 等键码是否标准。 */
void hid_kb_dump_report(uint8_t modifier, const uint8_t *keys, int key_n)
{
    bool any = (modifier != 0);
    for (int i = 0; i < key_n; i++) if (keys[i] > 0x03) { any = true; break; }
    if (!any) return;
    char buf[80];
    int p = snprintf(buf, sizeof(buf), "raw mod=0x%02X keys=[", modifier);
    for (int i = 0; i < key_n; i++) {
        if (keys[i] == 0) continue;
        p += snprintf(buf + p, sizeof(buf) - p, " %02X", keys[i]);
    }
    snprintf(buf + p, sizeof(buf) - p, " ]");
    ESP_LOGI(TAG, "%s", buf);
}

void hid_kb_observe_report(QueueHandle_t q, uint8_t modifier,
                           const uint8_t *keys, int key_n)
{
    bool cur = is_shift(modifier);
    bool other = false;
    /* D332 诊断：只在"双 Shift 已按下"或"组合已武装"时打一行，
   普通大小写输入不会刷屏。 */
    if (modifier & (HID_LEFT_SHIFT | HID_RIGHT_SHIFT)) {
        bool bs = both_shifts(modifier);
        if (bs || s_dshift_armed) {
            ESP_LOGI(TAG, "dshift obs mod=0x%02X both=%d armed=%d",
                     modifier, bs ? 1 : 0, s_dshift_armed ? 1 : 0);
        }
    }
    for (int i = 0; i < key_n; i++) {
        uint8_t k = keys[i];
        if (k > 0x03 && !key_is_shift(k)) { other = true; break; }
    }

    /* #426 左右双 Shift：先于单 Shift 轻点逻辑判定。
       按压沿起计时；松开沿若没到长按阈值就发 FORCE_BASE（全刷），
       到了阈值的情况在 dshift_check_hold() 里已经发过 SLEEP。 */
    bool both = both_shifts(modifier);
    if (both) {
        if (!s_dshift_armed) {
            s_dshift_armed = true;
            s_dshift_fired = false;
            s_dshift_tick  = xTaskGetTickCount();
        }
        s_dshift_both = true;
        dshift_check_hold();
        /* 双 Shift 期间不算"轻点 Shift"，否则松开会误触发临时英文态。 */
        s_other_during_shift = true;
    } else {
        if (s_dshift_armed) {
            s_dshift_both = false;
            if (!s_dshift_fired) {
                kb_event_t ev;
                ev.action = KB_ACT_FORCE_BASE; ev.ch = 0; ev.mod = 0;
                ESP_LOGD(TAG, "key: FORCE_BASE (double shift tap)");
                KB_Q_SEND(q, &ev);
            }
            s_dshift_armed = false;
            s_dshift_fired = false;
        }
        s_dshift_both = false;
    }

    /* Ctrl+Shift 同时按下沿：中/英切换（无主键，报告级识别）。 */
    bool ctrlshift = is_ctrl(modifier) && cur;
    if (ctrlshift && !s_ctrlshift_down) {
        kb_event_t ev;
        ev.action = KB_ACT_IM_TOGGLE; ev.ch = 0; ev.mod = 0;
        ESP_LOGD(TAG, "key: IM_TOGGLE (Ctrl+Shift)");
        KB_Q_SEND(q, &ev);
    }
    s_ctrlshift_down = ctrlshift;

    if (cur) {
        if (!s_shift_down) {
            s_shift_down = true;
            s_shift_tick = xTaskGetTickCount();
            s_other_during_shift = false;
        }
        if (other) s_other_during_shift = true;
        /* 配合 Ctrl/Alt 等其他修饰键时，Shift 不算轻点（如 Ctrl+Shift 切中英，
           避免释放沿被误判成轻点 Shift 而武装临时英文态）。 */
        if (is_ctrl(modifier) || is_alt(modifier)) s_other_during_shift = true;
    } else if (s_shift_down) {
        // Shift 释放沿：期间未配合其他键、且按住时长在阈值内，判为轻点。
        if (!s_other_during_shift) {
            TickType_t held = xTaskGetTickCount() - s_shift_tick;
            if (held * portTICK_PERIOD_MS <= SHIFT_TAP_MAX_MS) {
                kb_event_t ev;
                ev.action = KB_ACT_SHIFT_TAP; ev.ch = 0; ev.mod = 0;
                ESP_LOGD(TAG, "key: SHIFT_TAP");
                KB_Q_SEND(q, &ev);
            }
        }
        s_shift_down = false;
    }

    /* [D567] 单独按住 Backspace 的按下/松开跟踪。
       只认"报告里恰好只有 Backspace 一个主键"：一旦同时按下别的键（含修饰键组合），
       立刻退出连删，避免 Shift/⌘ 组合被顺带连发。
       这套键盘的 Backspace 报 HID_KEY_DEL(0x2A)。 */
    {
        /* keys 是定长 6 槽（空槽填 0），所以不能看 key_n，要数非零主键。 */
        int bk_nz = 0;
        for (int i = 0; i < key_n; i++) if (keys[i] > 0x03) bk_nz++;
        bool bk_hold = (bk_nz == 1 &&
                        memchr(keys, HID_KEY_DEL, key_n) != NULL &&
                        !is_shift(modifier) && !is_ctrl(modifier) && !is_alt(modifier));
        if (bk_hold) {
            if (!s_bk_seen) {
                /* 新的按下沿：封锁解除，重新计时。 */
                s_bk_blocked = false;
                s_bk_down    = true;
                s_bk_tick    = xTaskGetTickCount();
                s_bk_last    = s_bk_tick;
                s_bk_count   = 0;
            }
            /* 已在按住中（或已被叫停）：什么都不做，靠 seen 区分。 */
            s_bk_seen = true;
        } else if (s_bk_seen || s_bk_down) {
            s_bk_seen    = false;
            s_bk_down    = false;
            s_bk_count   = 0;
            s_bk_blocked = false;
        }
    }

    /* 空格短/长按统一在此分发（D370）：按下沿立刻补发 TYPE ' '（不再等抬手）；
       按住达阈值判为长按语音时先撤回那个空格（SPACE_UNDO）再发 VOICE_HOLD，
       释放沿只负责结束录音。Shift+空格走 IM_TOGGLE，不在此处理。 */
    /* [D584] 空格判定：优先听"这一份报告对应的事件是什么"，而不是看 s_keys 里有没有 0x2C。
       原来只按 s_keys 状态判，一旦抬起报告把 key_clear(0x2C) 漏掉（组件对空报告的键码
       解析不出来就会这样），2C 会永久留在数组里，之后**每一份**报告都被当成"空格按下"，
       一次按键能发出两三个空格，再被 700ms 判长按的 SPACE_UNDO 删掉——现场就是
       "按了有时多一个、有时干脆没有"。事件流是可靠的：键盘发没发 0x2C 这件事骗不了人。 */
    bool space;
    if (s_space_ev == 3) {
        /* USB 全状态报告：keys 就是整份按下集合，按状态判定是可靠的 */
        space = !is_shift(modifier) && memchr(keys, HID_KEY_SPACE, key_n) != NULL;
    } else if (s_space_ev == 1) {
        space = !is_shift(modifier);
    } else {
        space = false;                       /* 2=非空格 0=空格抬起 */
    }
    s_space_ev = 2;                          /* 一份报告只消费一次，复位到"非空格" */
    if (space) {
        /* [D576] 能收到空格报告就按"新按下"处理，不再用 s_space_down 守卫。
           BleKbdHost 已经用 prevKeys 做过重，键盘的保持报告不会再 emit 一次 key-down，
           所以走到这里的空格必然是新的按下沿。原来那道守卫的副作用很大：一旦抬起
           报告被合并/丢失，s_space_down 卡在 true，下一次按空格会被判成"还按着"，
           整下被吞掉——现场就是"按空格有概率完全不上屏"，而数字键没有状态机所以从不犯。
           长按语音仍由 main 的 hid_kb_poll_long_press → space_check_hold 兜底。 */
        s_space_down = true;
        s_space_long = false;
        s_space_tick = xTaskGetTickCount();
        kb_event_t ev;
        ev.action = KB_ACT_TYPE; ev.ch = ' '; ev.mod = 0;
        s_st_sp_emit++;
        KB_Q_SEND(q, &ev);
        s_space_emit = true;
    } else if (s_space_down) {
        if (s_space_long) {
            /* 长按释放沿：结束录音（识别由语音会话任务收尾）。 */
            kb_event_t ev;
            ev.action = KB_ACT_VOICE_STOP; ev.ch = 0; ev.mod = 0;
            ESP_LOGD(TAG, "key: VOICE_STOP (space release)");
            KB_Q_SEND(q, &ev);
        }
        /* 短按已在上沿上屏，释放沿静默。 */
        s_space_down = false;
        s_space_long = false;
        s_space_emit = false;
    }
}

/* 设备事件（插拔） */
typedef struct {
    hid_host_device_handle_t handle;
    hid_host_driver_event_t event;
} dev_event_t;

/* ── 按键翻译与入队（USB/BLE 共用） ──────────────────────────────────────── */

void hid_kb_dispatch_key(QueueHandle_t q, uint8_t modifier, uint8_t key_code)
{
    s_st_key++;
    s_kb_key_tick[key_code & 0xFF] = xTaskGetTickCount();
    kb_event_t ev;
    ev.mod = 0;
    if (is_shift(modifier)) ev.mod |= KB_MOD_SHIFT;
    if (is_ctrl(modifier))  ev.mod |= KB_MOD_CTRL;
    if (is_alt(modifier))   ev.mod |= KB_MOD_ALT;

    /* Ctrl 组合：全选 / 复制 / 粘贴；其余 Ctrl+字母不输入字符。 */
    if (is_ctrl(modifier)) {
        if (key_code == HID_KEY_A) {
            ev.action = KB_ACT_SELECT_ALL; ev.ch = 0;
            ESP_LOGD(TAG, "key: SELECT_ALL");
            KB_Q_SEND(q, &ev);
            return;
        }
        if (key_code == HID_KEY_C) {
            ev.action = KB_ACT_COPY; ev.ch = 0;
            ESP_LOGD(TAG, "key: COPY");
            KB_Q_SEND(q, &ev);
            return;
        }
        if (key_code == HID_KEY_V) {
            ev.action = KB_ACT_PASTE; ev.ch = 0;
            ESP_LOGD(TAG, "key: PASTE");
            KB_Q_SEND(q, &ev);
            return;
        }
        if (key_code == HID_KEY_X) {
            ev.action = KB_ACT_CUT; ev.ch = 0;
            ESP_LOGD(TAG, "key: CUT");
            KB_Q_SEND(q, &ev);
            return;
        }
        if (key_code == HID_KEY_Z) {
            ev.action = KB_ACT_UNDO; ev.ch = 0;
            ESP_LOGD(TAG, "key: UNDO");
            KB_Q_SEND(q, &ev);
            return;
        }
        /* [D565] Ctrl+Backspace：按词退格。紧凑键盘上长句改错不必逐字狂按退格。
           这套键盘的 Backspace 报的是 HID_KEY_DEL(0x2A)，必须先于下面的普通键映射截住。 */
        if (key_code == HID_KEY_DEL) {
            ev.action = KB_ACT_DEL_WORD; ev.ch = 0;
            ESP_LOGD(TAG, "key: DEL_WORD (Ctrl+Backspace)");
            KB_Q_SEND(q, &ev);
            return;
        }
        /* #424 Ctrl+S：手动存盘。只落盘、不改正文、不退出写作页。 */
        if (key_code == HID_KEY_S) {
            ev.action = KB_ACT_SAVE; ev.ch = 0;
            ESP_LOGD(TAG, "key: SAVE");
            KB_Q_SEND(q, &ev);
            return;
        }
        /* D348 Ctrl+F：书架拼音检索入口。 */
        if (key_code == HID_KEY_F) {
            ev.action = KB_ACT_FIND; ev.ch = 0;
            ESP_LOGD(TAG, "key: FIND");
            KB_Q_SEND(q, &ev);
            return;
        }
        /* D353 Ctrl+D：阅读页翻转书签。 */
        if (key_code == HID_KEY_D) {
            ev.action = KB_ACT_MARK; ev.ch = 0;
            ESP_LOGD(TAG, "key: MARK");
            KB_Q_SEND(q, &ev);
            return;
        }
        /* D355 Ctrl+O：书架切换排序。 */
        if (key_code == HID_KEY_O) {
            ev.action = KB_ACT_SORT; ev.ch = 0;
            ESP_LOGD(TAG, "key: SORT");
            KB_Q_SEND(q, &ev);
            return;
        }
        /* D356 Ctrl+H：塔罗历史记录。 */
        if (key_code == HID_KEY_H) {
            ev.action = KB_ACT_HIST; ev.ch = 0;
            ESP_LOGD(TAG, "key: HIST");
            KB_Q_SEND(q, &ev);
            return;
        }
        /* D371 Ctrl+G：阅读页跳到指定页。 */
        if (key_code == HID_KEY_G) {
            ev.action = KB_ACT_GOTO; ev.ch = 0;
            ESP_LOGD(TAG, "key: GOTO");
            KB_Q_SEND(q, &ev);
            return;
        }
        return;
    }

    /* Shift+空格：中/英切换。该新键盘 Control+Shift 复合时键盘不上报 Shift 位
       （仅发 Control 修饰位），固件无法识别；改用 Shift+空格主键组合——
       报告 mod 带 Shift 位、主键空格 0x2C。无 Shift 的普通空格仍走选候选/打空格。 */
    if (is_shift(modifier) && key_code == HID_KEY_SPACE) {
        ev.action = KB_ACT_IM_TOGGLE; ev.ch = 0;
        ESP_LOGD(TAG, "key: IM_TOGGLE (Shift+Space)");
        KB_Q_SEND(q, &ev);
        return;
    }
    /* 普通空格短/长按由 observe_report 统一分发（短按释放沿补发 TYPE，长按 VOICE_HOLD）。 */
    if (key_code == HID_KEY_SPACE) return;

    if (key_code == HID_KEY_ENTER) {
        ev.action = KB_ACT_NEWLINE; ev.ch = '\r';
        ESP_LOGD(TAG, "key: NEWLINE");
        KB_Q_SEND(q, &ev);
        return;
    }
    if (key_code == HID_KEY_DEL) {
        /* D393：这套键盘没有独立 Delete，Shift+Backspace 顶上来当前向删除。 */
        if (is_shift(modifier)) {
            ev.action = KB_ACT_DEL;
            ev.ch = 0;
            ESP_LOGD(TAG, "key: DEL (Shift+Backspace)");
        } else {
            ev.action = KB_ACT_BACKSPACE;
            ev.ch = '\b';
            ESP_LOGD(TAG, "key: BACKSPACE");
        }
        KB_Q_SEND(q, &ev);
        return;
    }
    if (key_code == HID_KEY_DELETE) {
        ev.action = KB_ACT_DEL; ev.ch = 0;
        ESP_LOGD(TAG, "key: DEL");
        KB_Q_SEND(q, &ev);
        return;
    }
    if (key_code == HID_KEY_TAB) {
        ev.action = KB_ACT_TAB; ev.ch = '\t';
        ESP_LOGD(TAG, "key: TAB");
        KB_Q_SEND(q, &ev);
        return;
    }
    if (key_code == HID_KEY_ESC) {
        ev.action = KB_ACT_ESC; ev.ch = 0;
        ESP_LOGD(TAG, "key: ESC");
        KB_Q_SEND(q, &ev);
        return;
    }
    if (key_code == HID_KEY_CAPS_LOCK) {
        ev.action = KB_ACT_CAPS_LOCK; ev.ch = 0;
        ESP_LOGD(TAG, "key: CAPS_LOCK");
        KB_Q_SEND(q, &ev);
        return;
    }
    if (key_code == HID_KEY_UP || key_code == HID_KEY_DOWN ||
        key_code == HID_KEY_LEFT || key_code == HID_KEY_RIGHT) {
        if      (key_code == HID_KEY_UP)    ev.action = KB_ACT_UP;
        else if (key_code == HID_KEY_DOWN)  ev.action = KB_ACT_DOWN;
        else if (key_code == HID_KEY_LEFT)  ev.action = KB_ACT_LEFT;
        else                                 ev.action = KB_ACT_RIGHT;
        ev.ch = 0;
        ESP_LOGD(TAG, "key: DIR 0x%02X mod 0x%02X", key_code, ev.mod);
        KB_Q_SEND(q, &ev);
        return;
    }

    if (key_code == HID_KEY_HOME) {
        ev.action = KB_ACT_HOME; ev.ch = 0;
        ESP_LOGD(TAG, "key: HOME");
        KB_Q_SEND(q, &ev);
        return;
    }
    if (key_code == HID_KEY_END) {
        ev.action = KB_ACT_END; ev.ch = 0;
        ESP_LOGD(TAG, "key: END");
        KB_Q_SEND(q, &ev);
        return;
    }

    /* D529：PageUp / PageDown —— 写作页整页回看。 */
    if (key_code == HID_KEY_PAGEUP) {
        ev.action = KB_ACT_PAGE_UP; ev.ch = 0;
        ESP_LOGD(TAG, "key: PAGE_UP");
        KB_Q_SEND(q, &ev);
        return;
    }
    if (key_code == HID_KEY_PAGEDOWN) {
        ev.action = KB_ACT_PAGE_DOWN; ev.ch = 0;
        ESP_LOGD(TAG, "key: PAGE_DOWN");
        KB_Q_SEND(q, &ev);
        return;
    }

    if (key_code < HID_KEY_A || key_code > HID_KEY_SLASH) return;  // 功能键忽略

    /* 大写 = Shift 临时态 XOR Caps 锁存；仅字母受 Caps 影响，数字/标点仍按 Shift。 */
    bool is_letter = key_code >= HID_KEY_A && key_code <= HID_KEY_Z;
    bool upper = is_shift(modifier) ^ (is_letter && s_caps_lock);
    unsigned char ch = keycode2ascii[key_code][upper ? 1 : 0];
    if (!ch) return;

    ev.action = KB_ACT_TYPE;
    ev.ch = (char)ch;
    ESP_LOGD(TAG, "key: TYPE '%c' (0x%02X) mod=0x%02X shift=%d caps=%d upper=%d",
             ch, ch, modifier, is_shift(modifier), s_caps_lock, upper);
    KB_Q_SEND(q, &ev);
}

static void keyboard_report_cb(const uint8_t *data, int length)
{
    hid_keyboard_input_report_boot_t *rep = (hid_keyboard_input_report_boot_t *)data;
    if (length < sizeof(hid_keyboard_input_report_boot_t)) return;

    static uint8_t prev_keys[HID_KEYBOARD_KEY_MAX] = {0};

    hid_kb_dump_report(rep->modifier.val, rep->key, HID_KEYBOARD_KEY_MAX);
    hid_kb_space_event_hint(3);   /* [D585] USB 是整份状态报告，按 keys 判定 */
    hid_kb_observe_report(s_kb_queue, rep->modifier.val, rep->key, HID_KEYBOARD_KEY_MAX);

    /* [D569] 同 BLE 路径的丢键计数（USB 档也用同一套统计）。 */
    {
        bool all_empty = true;
        for (int i = 0; i < HID_KEYBOARD_KEY_MAX; i++) {
            if (rep->key[i] > 0x03) { all_empty = false; break; }
        }
        hid_kb_stat_report(HID_KEYBOARD_KEY_MAX, all_empty);
    }

    for (int i = 0; i < HID_KEYBOARD_KEY_MAX; i++) {
        // 释放：旧键不在新报告里
        if (prev_keys[i] > HID_KEY_ERROR_UNDEFINED &&
            !memchr(rep->key, prev_keys[i], HID_KEYBOARD_KEY_MAX)) {
            // 首版不处理释放事件
        }
        // 新按下：新键不在旧报告里
        if (rep->key[i] > HID_KEY_ERROR_UNDEFINED &&
            !memchr(prev_keys, rep->key[i], HID_KEYBOARD_KEY_MAX)) {
            hid_kb_dispatch_key(s_kb_queue, rep->modifier.val, rep->key[i]);
        } else if (rep->key[i] > HID_KEY_ERROR_UNDEFINED) {
            hid_kb_stat_dup(rep->key[i]);   // [D569] 被判为"还按着"而丢的那一下
        }
    }
    memcpy(prev_keys, rep->key, HID_KEYBOARD_KEY_MAX);
}

/* ── HID 接口 / 设备事件回调 ─────────────────────────────────────────────── */

static void interface_cb(hid_host_device_handle_t handle,
                         const hid_host_interface_event_t event, void *arg)
{
    hid_host_dev_params_t params;
    ESP_ERROR_CHECK(hid_host_device_get_params(handle, &params));

    switch (event) {
    case HID_HOST_INTERFACE_EVENT_INPUT_REPORT: {
        uint8_t data[64];
        size_t len = 0;
        ESP_ERROR_CHECK(hid_host_device_get_raw_input_report_data(handle, data, 64, &len));
        if (HID_SUBCLASS_BOOT_INTERFACE == params.sub_class &&
            HID_PROTOCOL_KEYBOARD == params.proto) {
            keyboard_report_cb(data, len);
        }
        break;
    }
    case HID_HOST_INTERFACE_EVENT_DISCONNECTED:
        ESP_LOGI(TAG, "keyboard disconnected");
        ESP_ERROR_CHECK(hid_host_device_close(handle));
        break;
    default:
        break;
    }
}

static void device_event(hid_host_device_handle_t handle, hid_host_driver_event_t event)
{
    if (event != HID_HOST_DRIVER_EVENT_CONNECTED) return;

    hid_host_dev_params_t params;
    ESP_ERROR_CHECK(hid_host_device_get_params(handle, &params));
    ESP_LOGI(TAG, "HID device connected, proto=%d", params.proto);

    const hid_host_device_config_t cfg = {
        .callback = interface_cb,
        .callback_arg = NULL,
    };
    ESP_ERROR_CHECK(hid_host_device_open(handle, &cfg));

    if (HID_SUBCLASS_BOOT_INTERFACE == params.sub_class) {
        ESP_ERROR_CHECK(hid_class_request_set_protocol(handle, HID_REPORT_PROTOCOL_BOOT));
        if (HID_PROTOCOL_KEYBOARD == params.proto) {
            ESP_ERROR_CHECK(hid_class_request_set_idle(handle, 0, 0));
        }
    }
    ESP_ERROR_CHECK(hid_host_device_start(handle));
}

static void device_callback(hid_host_device_handle_t handle,
                            const hid_host_driver_event_t event, void *arg)
{
    dev_event_t dev = { .handle = handle, .event = event };
    xQueueSend(s_dev_queue, &dev, 0);
}

/* ── USB Host 事件任务 ───────────────────────────────────────────────────── */

static void usb_lib_task(void *arg)
{
    const usb_host_config_t host_config = {
        .skip_phy_setup = false,
        .intr_flags = ESP_INTR_FLAG_LEVEL1,
    };
    ESP_ERROR_CHECK(usb_host_install(&host_config));
    xTaskNotifyGive(arg);

    while (true) {
        uint32_t flags;
        usb_host_lib_handle_events(portMAX_DELAY, &flags);
        if (flags & USB_HOST_LIB_EVENT_FLAGS_NO_CLIENTS) {
            usb_host_device_free_all();
        }
    }
}

/* 设备事件分发任务 */
static void dev_task(void *arg)
{
    dev_event_t dev;
    while (true) {
        if (xQueueReceive(s_dev_queue, &dev, portMAX_DELAY)) {
            device_event(dev.handle, dev.event);
        }
    }
}

esp_err_t hid_kb_start(void)
{
    s_kb_queue = xQueueCreate(KB_Q_DEPTH, sizeof(kb_event_t));
    if (!s_kb_queue) return ESP_ERR_NO_MEM;

#if USB_HOST_ENABLE
    s_dev_queue = xQueueCreate(10, sizeof(dev_event_t));
    if (!s_dev_queue) return ESP_ERR_NO_MEM;

    BaseType_t ok = xTaskCreatePinnedToCore(usb_lib_task, "usb_events", 4096,
                                             xTaskGetCurrentTaskHandle(), 2, NULL, 0);
    if (!ok) return ESP_FAIL;
    ulTaskNotifyTake(false, pdMS_TO_TICKS(1000));

    const hid_host_driver_config_t hid_cfg = {
        .create_background_task = true,
        .task_priority = 5,
        .stack_size = 4096,
        .core_id = 0,
        .callback = device_callback,
        .callback_arg = NULL,
    };
    esp_err_t err = hid_host_install(&hid_cfg);
    if (err != ESP_OK) return err;

    ok = xTaskCreate(dev_task, "hid_dev", 4096, NULL, 5, NULL);
    if (!ok) return ESP_FAIL;

    // 已知限制（#122，待硬件/配件到位后处理）：设备先于 Host 栈上电挂在总线上时，
    // HCD 错过连接边沿、Host 库不扫描存量设备，开机后需手动拨一次有线档才识别。
    // 本板 VBUS 不受 S3 端口电源开关控制，软件 root port power toggle 无法产生
    // detach/attach 沿；纯软件在公开 Host 库内无重扫接口。
    ESP_LOGI(TAG, "USB HID host started, waiting for keyboard...");
#else
    /* USB_HOST_ENABLE=0：console 走 USJ 占用 19/20 PHY，Host 不安装；
     * s_kb_queue 仍建好，供 BLE 键盘 / 板载按键复用同一事件队列。 */
    ESP_LOGI(TAG, "USB HID host disabled (USJ console owns PHY); BLE/key-btn only");
#endif
    return ESP_OK;
}

void hid_kb_poll_long_press(void)
{
    space_check_hold();
    dshift_check_hold();   // #426 双 Shift 长按锁屏：按住不发新报告时靠轮询兜底
    bk_check_repeat();     // [D567] Backspace 长按连删：按住期间键盘不重发报告，靠轮询补发
    /* [D569] 队列高水位：主循环阻塞（推屏）期间 BLE 报告仍会进队，
       一旦顶到 16 就该怀疑丢键；这里每拍取一次深度记最大值。 */
    if (s_kb_queue) {
        UBaseType_t d = uxQueueMessagesWaiting(s_kb_queue);
        if ((uint32_t)d > s_st_qmax) s_st_qmax = (uint32_t)d;
    }
}

bool hid_kb_get_event(kb_event_t *ev, TickType_t timeout)
{
    return xQueueReceive(s_kb_queue, ev, timeout) == pdTRUE;
}

QueueHandle_t hid_kb_event_queue(void)
{
    return s_kb_queue;
}
