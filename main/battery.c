/**
 * @file battery.c
 * @brief 电池电量检测模块实现（详见 battery.h）。
 *
 * 硬件：IO3 = ADC1_CH2，板载电阻 ×2 分压；官方例程口径 Vbat = Vpin × 2。
 * 校准：曲线拟合（curve fitting），与探针工程一致；校准不可用时退回 raw 线性近似。
 */
#include "battery.h"
#include "board_config.h"

#include "esp_log.h"
#include "esp_err.h"
#include "driver/gpio.h"
#include "driver/usb_serial_jtag.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_attr.h"          /* D562：RTC_NOINIT_ATTR 待机记账 */

#include <stdio.h>

static const char *TAG = "battery";

#if BAT_ADC_ENABLE

#define BAT_ADC_UNIT    ADC_UNIT_1
#define BAT_ADC_CH      ADC_CHANNEL_2
#define BAT_ADC_ATTEN   ADC_ATTEN_DB_12
#define BAT_SAMPLES     4            // 单次 poll 采样次数，取平均去抖

/* 开路电压 → SOC 分段表（mV, %）。带载时电压会偏低；满电门槛按带载口径压到
 * 4150mV（原 4200mV 空载值），避免边充边用顶不到满刻度、100 一跳就掉 99。 */
static const struct { int mv; int pct; } soc_table[] = {
    { 4150, 100 },
    { 4100,  90 },
    { 4000,  80 },
    { 3900,  68 },
    { 3800,  55 },
    { 3700,  40 },
    { 3600,  25 },
    { 3500,  12 },
    { 3400,   5 },
    { 3300,   0 },
};
#define SOC_TABLE_N (sizeof(soc_table) / sizeof(soc_table[0]))

static adc_oneshot_unit_handle_t s_adc = NULL;
static adc_cali_handle_t         s_cali = NULL;
static bool                      s_cali_ok = false;
static battery_state_t           s_state = { 0, -1, false, false };

/* 分段线性插值：输入 mV，输出 0..100。 */
static int voltage_to_soc(int mv)
{
    if (mv >= soc_table[0].mv) return soc_table[0].pct;
    if (mv <= soc_table[SOC_TABLE_N - 1].mv) return soc_table[SOC_TABLE_N - 1].pct;
    for (size_t i = 1; i < SOC_TABLE_N; i++) {
        if (mv >= soc_table[i].mv) {
            int hi_mv = soc_table[i - 1].mv, lo_mv = soc_table[i].mv;
            int hi_p  = soc_table[i - 1].pct, lo_p  = soc_table[i].pct;
            int span = hi_mv - lo_mv;
            if (span <= 0) return lo_p;
            int pct = lo_p + (hi_p - lo_p) * (mv - lo_mv) / span;
            return pct < 0 ? 0 : (pct > 100 ? 100 : pct);
        }
    }
    return 0;
}

/* 显示用 SOC 滞回（D545）：
   ① 死区按 mV 定义——SOC 表斜率不均（满电段 5mV/1%，中段约 8mV/1%），
      按 % 设死区在满电段压不住 ADC 噪声（±5mV 就是 ±1%）。
   ② 下行跟得紧、上行要门槛——电池只会缓慢放电；但插充电头/充电宝时 USJ
      收不到 SOF，charging 判不出来，不给上行口会把百分比卡死不动。
   ③ 连续 3 次确认——单次 ADC 毛刺不足以改动显示。 */
#define SOC_DEADBAND_MV   10   /* 死区：显示值对应的电压偏离 10mV 以上才考虑更新 */
#define SOC_CONFIRM_N      3   /* 连续 N 次同向越界才采纳 */
#define SOC_RISE_MIN_PCT   4   /* 非充电态：涨幅不足 4% 不许回升（防拔线回弹） */

static int s_soc_shown = -1;   /* UI 实际显示值 */
static int s_mv_shown  = 0;    /* 上次采纳时的电压 */
static int s_hits      = 0;    /* 当前方向连续命中次数 */
static int s_dir       = 0;    /* 当前候选方向：+1 升 / -1 降 */

static int soc_with_hysteresis(int mv, bool charging)
{
    if (s_soc_shown < 0) {          /* 首帧直接落位 */
        s_soc_shown = voltage_to_soc(mv);
        s_mv_shown  = mv;
        return s_soc_shown;
    }
    if (charging) return s_soc_shown;   /* 充电期冻结显示，沿用原口径 */

    int d = mv - s_mv_shown;
    if (d > -SOC_DEADBAND_MV && d < SOC_DEADBAND_MV) {
        s_hits = 0;
        s_dir  = 0;
        return s_soc_shown;
    }
    int dir     = (d > 0) ? 1 : -1;
    int soc_raw = voltage_to_soc(mv);

    /* 非充电态上行门槛：涨不到 4% 且没到满电，不许回升 */
    if (dir > 0 && soc_raw < s_soc_shown + SOC_RISE_MIN_PCT && soc_raw < 100) {
        s_hits = 0;
        s_dir  = 0;
        return s_soc_shown;
    }
    if (dir != s_dir) {             /* 方向变了，重新计数 */
        s_dir  = dir;
        s_hits = 1;
        return s_soc_shown;
    }
    if (++s_hits < SOC_CONFIRM_N) return s_soc_shown;

    s_soc_shown = soc_raw;
    s_mv_shown  = mv;
    s_hits      = 0;
    s_dir       = 0;
    return s_soc_shown;
}

static void init_chrg_pin(void)
{
#if BAT_CHRG_PIN >= 0
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << BAT_CHRG_PIN,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,     // 开漏状态脚，内部上拉
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    esp_err_t err = gpio_config(&io);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "CHRG pin GPIO%d config failed: %s", BAT_CHRG_PIN, esp_err_to_name(err));
    }
#else
    /* 板上未引出充电状态脚；预留飞线位，当前不初始化 GPIO。 */
#endif
}

static bool read_chrg(void)
{
#if BAT_CHRG_PIN >= 0
    int level = gpio_get_level(BAT_CHRG_PIN);
#if BAT_CHRG_ACTIVE_LOW
    return level == 0;
#else
    return level == 1;
#endif
#else
    return false;
#endif
}

esp_err_t battery_init(void)
{
    adc_oneshot_unit_init_cfg_t init_cfg = {
        .unit_id = BAT_ADC_UNIT,
        .ulp_mode = ADC_ULP_MODE_DISABLE,
    };
    esp_err_t err = adc_oneshot_new_unit(&init_cfg, &s_adc);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "ADC1 unit init failed: %s; battery skipped", esp_err_to_name(err));
        s_state.valid = false;
        return err;
    }

    adc_oneshot_chan_cfg_t chan_cfg = {
        .atten = BAT_ADC_ATTEN,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    adc_oneshot_config_channel(s_adc, BAT_ADC_CH, &chan_cfg);

    adc_cali_curve_fitting_config_t cali_cfg = {
        .unit_id = BAT_ADC_UNIT,
        .chan = BAT_ADC_CH,
        .atten = BAT_ADC_ATTEN,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    s_cali_ok = (adc_cali_create_scheme_curve_fitting(&cali_cfg, &s_cali) == ESP_OK);
    if (!s_cali_ok) {
        ESP_LOGW(TAG, "ADC calibration unavailable; raw linear approx only");
    }

    init_chrg_pin();
    ESP_LOGI(TAG, "battery ADC ready: IO%d/ADC1_CH%d, ratio x%d, CHRG pin=%d",
             BAT_ADC_PIN, BAT_ADC_CHANNEL, BAT_DIVIDER_RATIO, BAT_CHRG_PIN);
    return ESP_OK;
}

void battery_poll(void)
{
    if (s_adc == NULL) {
        s_state.valid = false;
        return;
    }

    int raw_sum = 0;
    int samples = 0;
    for (int i = 0; i < BAT_SAMPLES; i++) {
        int raw = 0;
        if (adc_oneshot_read(s_adc, BAT_ADC_CH, &raw) == ESP_OK) {
            raw_sum += raw;
            samples++;
        }
    }
    if (samples == 0) {
        ESP_LOGW(TAG, "ADC read failed");
        s_state.valid = false;
        return;
    }
    int raw_avg = raw_sum / samples;

    int pin_mv = 0;
    if (s_cali_ok) {
        adc_cali_raw_to_voltage(s_cali, raw_avg, &pin_mv);
    } else {
        /* 无校准：12bit 满幅 ~3.3V 线性近似（DB_12 实际量程略宽，仅兜底）。 */
        pin_mv = raw_avg * 3300 / 4095;
    }
    int bat_mv = pin_mv * BAT_DIVIDER_RATIO;

    /* 一阶低通平滑：首次直接取，之后 3:1 加权，抑制带载压降抖动。 */
    if (!s_state.valid) {
        s_state.voltage_mv = bat_mv;
    } else {
        s_state.voltage_mv = (s_state.voltage_mv * 3 + bat_mv) / 4;
    }

    /* 外接 USB 主机判定：USJ 收到主机 SOF 帧视为已接电脑。板上 CHRG/STDBY 未引到
       主控 GPIO（见 board_config.h），纯软件用此判据；纯充电器/充电宝无枚举时
       识别不到，属已知局限。 */
    bool usb_host = usb_serial_jtag_is_connected();

    if (usb_host) {
        /* 接 USB 供电/充电期间，电池端电压被充电回路抬高，套 SOC 表会顶到 100、
           拔电又回落。此期间冻结上次显示电量，不随抬高电压上跳。 */
        s_state.charging = true;
        s_state.soc = soc_with_hysteresis(s_state.voltage_mv, true);
    } else {
        s_state.charging = false;
        s_state.soc = soc_with_hysteresis(s_state.voltage_mv, false);
    }
    /* 预留：若将来 CHRG 飞线接入，充电标识与软件判据相或。 */
    if (read_chrg()) s_state.charging = true;
    s_state.valid   = true;

    /* 日志降噪：这行原本每 500ms 打一次，两行/秒把串口与 /diag 的日志环刷满，
       蓝牙断连（reason=）、PANIC 这类关键事件几秒内就被挤出去，没法回溯。
       改成只在 SOC/充电态变化时打，另加 60s 心跳。 */
    static int last_soc = -1, last_chg = -1;
    static int32_t last_log_ms = -60000;
    int32_t now_ms = (int32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
    /* D430：SOC 在 72/73/74 之间逐帧抖动，一度变化就打仍然 2 行/秒，128 条的
       /diag 日志环 1 分钟就被冲干净，USB 起停、蓝牙断连这类关键事件根本留不住。
       改成 ≥2 度才打（另加充电态变化与 60s 心跳）。 */
    int soc_delta = (last_soc < 0) ? 99 : (s_state.soc > last_soc ? s_state.soc - last_soc
                                                                : last_soc - s_state.soc);
    if (soc_delta >= 2 || (int)s_state.charging != last_chg ||
        (int32_t)(now_ms - last_log_ms) >= 60000) {
        last_soc = s_state.soc;
        last_chg = (int)s_state.charging;
        last_log_ms = now_ms;
        ESP_LOGI(TAG, "bat: raw=%d pin=%dmV vbat=%dmV soc=%d%% chg=%d",
                 raw_avg, pin_mv, s_state.voltage_mv, s_state.soc, (int)s_state.charging);
    }
}

const battery_state_t *battery_get_state(void)
{
    return &s_state;
}

void battery_debug(int *soc_shown, int *mv_shown, int *hits, int *dir, bool *chrg_pin)
{
    if (soc_shown) *soc_shown = s_soc_shown;
    if (mv_shown)  *mv_shown  = s_mv_shown;
    if (hits)      *hits      = s_hits;
    if (dir)       *dir       = s_dir;
    if (chrg_pin)  *chrg_pin  = read_chrg();
}

/* ---- D562：待机前后电压记账（RTC 保留内存，重启不丢、断网也能读） ----
   待机时 WiFi 被 esp_wifi_stop()，唤醒后按需模式又不自动连，所以靠 /diag 日志
   捎带这条路在"没人联网"时走不通。改用一块 RTC_NOINIT 结构存两点电压：
   软重启（OTA）、整夜待机都保留，只断电才丢；联网后一次 /bat 就能读全账。 */
#define SB_MAGIC 0x42415431u   /* 'BAT1'，未初始化垃圾数据靠它挡掉 */

typedef struct {
    uint32_t magic;
    int      mv_in;
    int      soc_in;
    int      mv_out;
    int      soc_out;
    uint32_t has_in;
    uint32_t has_out;
} sb_store_t;

RTC_NOINIT_ATTR static sb_store_t s_sb;

static sb_store_t *sb_get(void)
{
    if (s_sb.magic != SB_MAGIC) {     /* 首次上电 / 断电后：整块作废 */
        s_sb.magic   = SB_MAGIC;
        s_sb.mv_in   = 0;
        s_sb.mv_out  = 0;
        s_sb.soc_in  = -1;
        s_sb.soc_out = -1;
        s_sb.has_in  = 0;
        s_sb.has_out = 0;
    }
    return &s_sb;
}

void battery_mark_standby_in(void)
{
    sb_store_t *p = sb_get();
    p->mv_in   = s_state.voltage_mv;
    p->soc_in  = s_state.soc;
    p->has_in  = 1;
    p->has_out = 0;          /* 新一轮开始，旧终点作废 */
    p->mv_out  = 0;
    p->soc_out = -1;
    ESP_LOGI(TAG, "sb in: vbat=%dmV soc=%d%% (RTC kept)", p->mv_in, p->soc_in);
}

void battery_mark_standby_out(void)
{
    sb_store_t *p = sb_get();
    p->mv_out  = s_state.voltage_mv;
    p->soc_out = s_state.soc;
    p->has_out = 1;
    if (p->has_in) {
        ESP_LOGI(TAG, "sb out: vbat=%dmV soc=%d%% (in %dmV/%d%% -> d=%dmV)",
                 p->mv_out, p->soc_out, p->mv_in, p->soc_in, p->mv_in - p->mv_out);
    } else {
        ESP_LOGI(TAG, "sb out: vbat=%dmV soc=%d%% (no in-point)", p->mv_out, p->soc_out);
    }
}

const battery_standby_t *battery_standby(void)
{
    static battery_standby_t out;
    sb_store_t *p = sb_get();
    out.mv_in   = p->mv_in;
    out.soc_in  = p->soc_in;
    out.mv_out  = p->mv_out;
    out.soc_out = p->soc_out;
    out.has_in  = p->has_in != 0;
    out.has_out = p->has_out != 0;
    return &out;
}

#else /* !BAT_ADC_ENABLE */

esp_err_t battery_init(void)  { return ESP_OK; }
void battery_poll(void)       { }
const battery_state_t *battery_get_state(void)
{
    static const battery_state_t none = { 0, -1, false, false };
    return &none;
}

void battery_debug(int *soc_shown, int *mv_shown, int *hits, int *dir, bool *chrg_pin)
{
    if (soc_shown) *soc_shown = -1;
    if (mv_shown)  *mv_shown  = 0;
    if (hits)      *hits      = 0;
    if (dir)       *dir       = 0;
    if (chrg_pin)  *chrg_pin  = false;
}

/* D562 空桩：无 ADC 时没有可记账的电压。 */
void battery_mark_standby_in(void)  { }
void battery_mark_standby_out(void) { }
const battery_standby_t *battery_standby(void)
{
    static const battery_standby_t none = { 0, -1, 0, -1, false, false };
    return &none;
}

#endif /* BAT_ADC_ENABLE */
