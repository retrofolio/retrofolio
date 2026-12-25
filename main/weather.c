/* 和风天气取数（#419）。参考 RLCD 工程 weather_manager.cc 的接口用法：
   先 geo 查坐标（城市名），再 /v7/weather/now 与 /v7/weather/3d。
   与那边两点不同：
     1. 请求头显式要 identity 编码，不接 gzip —— 本工程没接 zlib，明文 JSON 直接解析；
     2. 城市若是纯数字（LocationID，如 101020100）就不必查坐标，省一次请求。

   key / host / city 全走 settings_store，默认值来自 oracle154 共用凭据。 */

#include "weather.h"
#include "weather_icons.h"
#include "psram_guard.h"
#include "gz_inflate.h"
#include "settings_store.h"
#include "wifi_sta.h"
#include "ble_kb.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "nvs_async.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "cJSON.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static const char *TAG = "weather";

#define WX_TASK_CAPS   (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
#define WX_RX_CAP      6144
/* 当日 1 小时缓存：反复进天气页不再反复走三次 TLS 握手。
   跨天自然失效（记录日期），失败另有 90s 退避，避免每次进页都干等超时。 */
#define WX_TTL_US      (3600LL * 1000000)
#define WX_RETRY_GAP_US (90LL * 1000000)

#define WX_NVS_NS      "wx"
static const char *K_BLOB = "last";     /* 整份 wx_data_t 快照 */
static const char *K_LOC  = "loc";      /* geo 解析出来的 "lon,lat" */
static const char *K_CITY = "loccity";  /* 与 K_LOC 配套的城市名，换城市才重查 */

static wx_data_t s_data;
static volatile bool s_busy;
static volatile bool s_sys_ready;     /* 启动流程走完（BLE 已初始化）才允许联网 */
static int64_t s_last_us;
static int64_t s_fail_us;
static int64_t s_day;         /* 缓存所属日（time(NULL)/86400），跨天失效 */
static char s_loc[48];        /* 已解析坐标，空则下次走 geo */
static char s_loc_city[WX_CITY_MAX];
static char *s_rx;          /* 原始（可能是 gzip）响应 */
static char *s_plain;       /* 解压后的 JSON */
static int s_rx_len;
static int s_plain_len;

/* ── 缓存（NVS）：跨重启保留上次成功数据 + 已解析坐标 ─────────────────── */

static int64_t today_index(void)
{
    time_t now = time(NULL);
    if (now < 1700000000) {          /* 还没对时：退化成"不分天" */
        return 0;
    }
    return (int64_t)(now / 86400);
}

static void cache_load(void)
{
    nvs_handle_t h;
    if (nvs_open(WX_NVS_NS, NVS_READONLY, &h) != ESP_OK) {
        return;
    }
    wx_data_t tmp;
    size_t len = sizeof(tmp);
    if (nvs_get_blob(h, K_BLOB, &tmp, &len) == ESP_OK && len == sizeof(tmp) && tmp.valid) {
        s_data = tmp;
    }
    size_t l = sizeof(s_loc);
    if (nvs_get_str(h, K_LOC, s_loc, &l) != ESP_OK) {
        s_loc[0] = '\0';
    }
    l = sizeof(s_loc_city);
    if (nvs_get_str(h, K_CITY, s_loc_city, &l) != ESP_OK) {
        s_loc_city[0] = '\0';
    }
    nvs_close(h);
    if (s_data.valid) {
        s_last_us = esp_timer_get_time();
        s_day = today_index();
        /* 重启后缓存视为"用过的旧数据"，但 1 小时内不重拉：把 last 记为加载时刻，
           实际是否重拉由 s_day/时间判断——这里选择直接沿用，进页先显示再后台刷。 */
        ESP_LOGI(TAG, "cache hit: %s %s %s°C", s_data.city, s_data.text, s_data.temp);
    }
}

/* 天气任务栈在 PSRAM（内部最大块只有 8KB，放不下），PSRAM 栈上写 SPI Flash 会撞
   `spi_flash_disable_interrupts_caches_and_other_cpu` 断言重启；主循环所在的
   oled_decor 任务栈同样在 PSRAM。所以落盘统一走 nvs_async 的内部栈小任务。 */
static volatile bool s_save_pending;

static void cache_save_now(void)
{
    nvs_handle_t h;
    if (nvs_open(WX_NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    if (s_data.valid) {
        nvs_set_blob(h, K_BLOB, &s_data, sizeof(s_data));
    }
    if (s_loc[0]) {
        nvs_set_str(h, K_LOC, s_loc);
        nvs_set_str(h, K_CITY, s_loc_city);
    }
    nvs_commit(h);
    nvs_close(h);
}

static void cache_save(void)
{
    s_save_pending = true;
    weather_flush_cache();
}

void weather_flush_cache(void)
{
    if (!s_save_pending) {
        return;
    }
    s_save_pending = false;
    if (!nvs_async_post(cache_save_now)) {
        s_save_pending = true;          /* 队列满：留到下一拍再试 */
    }
}

/* BLE 扫描（2s）会把 WiFi 空口抢走，TLS 正在读写时被扫到就直接 read error 断连。
   所以每次发请求前先等扫描结束（最多 3.5s），把两类时序岔开。 */
static void wait_ble_scan_idle(void)
{
    for (int i = 0; i < 35 && ble_kb_scan_busy(); i++) {
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}

/* ── HTTP ──────────────────────────────────────────────────────────────── */

static esp_err_t on_data(esp_http_client_event_t *e)
{
    if (e->event_id == HTTP_EVENT_ON_DATA && s_rx) {
        if (s_rx_len + e->data_len < WX_RX_CAP - 1) {
            memcpy(s_rx + s_rx_len, e->data, e->data_len);
            s_rx_len += e->data_len;
        }
    }
    return ESP_OK;
}

static const char *http_get(const char *url, int timeout_ms)
{
    if (!s_rx || !s_plain) {
        return NULL;
    }
    /* 网络不稳时重试：和风这台 host 在短时间内被连续请求时会直接掐连接
       （esp_http_client 报 ESP_ERR_HTTP_FETCH_HEADER / -1），所以退避要拉开，
       不能 1.2s 后立刻重来。每次都是全新连接，不复用 keep-alive。 */
    static const int backoff_ms[] = { 900, 2600, 5000 };
    const int attempts = (int)(sizeof(backoff_ms) / sizeof(backoff_ms[0]));
    for (int attempt = 0; attempt < attempts; attempt++) {
        wait_ble_scan_idle();
        s_rx_len = 0;
        s_rx[0] = '\0';
        s_plain[0] = '\0';
        s_plain_len = 0;

        esp_http_client_config_t cfg = {
            .url = url,
            .event_handler = on_data,
            .timeout_ms = timeout_ms,
            .crt_bundle_attach = esp_crt_bundle_attach,
            .buffer_size = 1024,
            .keep_alive_enable = false,
        };
        esp_http_client_handle_t cli = esp_http_client_init(&cfg);
        if (!cli) {
            continue;
        }
        esp_http_client_set_header(cli, "Accept-Encoding", "identity");
        esp_err_t err = esp_http_client_perform(cli);
        int status = esp_http_client_get_status_code(cli);
        esp_http_client_cleanup(cli);

        if (err != ESP_OK || status != 200 || s_rx_len <= 0) {
            ESP_LOGW(TAG, "GET try%d %d/%d: %s", attempt + 1, (int)err, status, url);
            if (attempt + 1 < attempts) {
                vTaskDelay(pdMS_TO_TICKS(backoff_ms[attempt]));
                continue;
            }
            return NULL;
        }
        /* 和风这台 API Host 无视 Accept-Encoding: identity，一律回 gzip
           （PC 端 HTTP/1.1 裸请求也复现），所以这里自己解压。 */
        if ((uint8_t)s_rx[0] == 0x1f && (uint8_t)s_rx[1] == 0x8b) {
            s_plain_len = gz_gunzip((const uint8_t *)s_rx, s_rx_len, (uint8_t *)s_plain,
                                    WX_RX_CAP - 1);
            if (s_plain_len <= 0) {
                ESP_LOGW(TAG, "gunzip 失败，原始 %d B：%s", s_rx_len, url);
                return NULL;
            }
            s_plain[s_plain_len] = '\0';
            return s_plain;
        }
        if (s_rx_len >= WX_RX_CAP - 1) {
            ESP_LOGW(TAG, "响应超长 %d B: %s", s_rx_len, url);
            return NULL;
        }
        s_rx[s_rx_len] = '\0';
        s_plain_len = s_rx_len;
        return s_rx;
    }
    return NULL;
}

/* ── JSON 小工具 ───────────────────────────────────────────────────────── */

static const char *jstr(const cJSON *o, const char *k)
{
    const cJSON *it = o ? cJSON_GetObjectItem(o, k) : NULL;
    return (it && cJSON_IsString(it)) ? it->valuestring : "";
}

static void copy_str(char *dst, int cap, const char *src)
{
    if (!dst || cap <= 0) return;
    snprintf(dst, (size_t)cap, "%s", src ? src : "");
}

/* ── 三次请求 ──────────────────────────────────────────────────────────── */

/* 城市名 → "lon,lat"；失败返回 false（调用方回落 LocationID 直查）。 */
static bool geo_lookup(const char *host, const char *key, const char *city, char *out, int cap)
{
    char enc[96];
    int o = 0;
    for (const unsigned char *p = (const unsigned char *)city; *p && o < (int)sizeof(enc) - 4; p++) {
        if ((*p >= '0' && *p <= '9') || (*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') ||
            *p == '-' || *p == '_' || *p == '.' || *p == '~') {
            enc[o++] = (char)*p;
        } else {
            o += snprintf(enc + o, sizeof(enc) - o, "%%%02X", *p);
        }
    }
    enc[o] = '\0';

    char url[320];
    snprintf(url, sizeof(url), "https://%s/geo/v2/city/lookup?location=%s&key=%s&lang=zh",
             host, enc, key);
    const char *js = http_get(url, 8000);
    if (!js) return false;

    bool ok = false;
    cJSON *r = cJSON_Parse(js);
    if (r) {
        if (strcmp(jstr(r, "code"), "200") == 0) {
            const cJSON *loc = cJSON_GetObjectItem(r, "location");
            const cJSON *first = (loc && cJSON_IsArray(loc)) ? cJSON_GetArrayItem(loc, 0) : NULL;
            const char *la = jstr(first, "lat");
            const char *lo = jstr(first, "lon");
            const char *nm = jstr(first, "name");
            if (la[0] && lo[0]) {
                snprintf(out, (size_t)cap, "%s,%s", lo, la);
                if (nm[0]) copy_str(s_data.city, sizeof(s_data.city), nm);
                ok = true;
            }
        }
        cJSON_Delete(r);
    }
    return ok;
}

static int parse_now(const char *js)
{
    cJSON *r = cJSON_Parse(js);
    if (!r) return -10;
    int rc = -10;
    if (strcmp(jstr(r, "code"), "200") == 0) {
        const cJSON *now = cJSON_GetObjectItem(r, "now");
        if (now) {
            copy_str(s_data.temp, sizeof(s_data.temp), jstr(now, "temp"));
            copy_str(s_data.text, sizeof(s_data.text), jstr(now, "text"));
            copy_str(s_data.icon, sizeof(s_data.icon), jstr(now, "icon"));
            copy_str(s_data.humidity, sizeof(s_data.humidity), jstr(now, "humidity"));
            copy_str(s_data.wind_dir, sizeof(s_data.wind_dir), jstr(now, "windDir"));
            copy_str(s_data.wind_scale, sizeof(s_data.wind_scale), jstr(now, "windScale"));
            /* "2026-12-16T14:00+08:00" → "14:00" */
            const char *ot = jstr(now, "obsTime");
            if (strlen(ot) >= 16) {
                snprintf(s_data.upd, sizeof(s_data.upd), "%.5s", ot + 11);
            }
            rc = 0;
        }
    } else {
        rc = -11;                        /* 接口业务码非 200（key 无效 / 超配额） */
    }
    cJSON_Delete(r);
    return rc;
}

static int parse_daily(const char *js)
{
    cJSON *r = cJSON_Parse(js);
    if (!r) return -10;
    int rc = -10;
    if (strcmp(jstr(r, "code"), "200") == 0) {
        const cJSON *dl = cJSON_GetObjectItem(r, "daily");
        int n = (dl && cJSON_IsArray(dl)) ? cJSON_GetArraySize(dl) : 0;
        for (int i = 0; i < WX_DAY_N && i < n; i++) {
            const cJSON *d = cJSON_GetArrayItem(dl, i);
            wx_day_t *day = &s_data.days[i];
            const char *fx = jstr(d, "fxDate");
            copy_str(day->date, sizeof(day->date), strlen(fx) >= 10 ? fx + 5 : fx);
            copy_str(day->text, sizeof(day->text), jstr(d, "textDay"));
            copy_str(day->icon, sizeof(day->icon), jstr(d, "iconDay"));
            copy_str(day->tmin, sizeof(day->tmin), jstr(d, "tempMin"));
            copy_str(day->tmax, sizeof(day->tmax), jstr(d, "tempMax"));
            if (i == 0) {
                copy_str(s_data.sunrise, sizeof(s_data.sunrise), jstr(d, "sunrise"));
                copy_str(s_data.sunset, sizeof(s_data.sunset), jstr(d, "sunset"));
            }
        }
        rc = 0;
        ESP_LOGI(TAG, "daily: n=%d (want %d)", n, WX_DAY_N);
    } else {
        rc = -11;
    }
    cJSON_Delete(r);
    return rc;
}

/* D237：wx_task 栈在 PSRAM，任务里读 NVS 会断言崩（实测 /wx 直接重启）。
   在内部栈的调用方先把 Key/Host/城市 预热进 RAM，任务里只读副本。 */
static char s_cfg_key[64];
static char s_cfg_host[96];
static char s_cfg_city[24];
static bool s_cfg_ok;

void weather_preload_cfg(void)
{
    if (psram_stack_active()) return;
    settings_get_wx(s_cfg_key, sizeof(s_cfg_key), s_cfg_host, sizeof(s_cfg_host),
                    s_cfg_city, sizeof(s_cfg_city));
    s_cfg_ok = true;
    ESP_LOGI(TAG, "cfg preloaded: key=%d host=%d city=%d",
             s_cfg_key[0] ? 1 : 0, s_cfg_host[0] ? 1 : 0, s_cfg_city[0] ? 1 : 0);
}

static int fetch_all(void)
{
    char key[64], host[96], city[24];
    if (!s_cfg_ok) weather_preload_cfg();
    snprintf(key, sizeof(key), "%s", s_cfg_key);
    snprintf(host, sizeof(host), "%s", s_cfg_host);
    snprintf(city, sizeof(city), "%s", s_cfg_city);
    if (!key[0] || !host[0] || !city[0]) {
        return -2;
    }
    if (!wifi_sta_has_ip()) {
        return -3;
    }

    /* 坐标解析结果缓存到 NVS：城市没改就不再走 geo（省一次 TLS 握手，
       这是进页慢的大头）。改城市/首次开机才重查。 */
    char loc[48];
    bool numeric = true;
    for (const char *p = city; *p; p++) {
        if (*p < '0' || *p > '9') { numeric = false; break; }
    }
    if (s_loc[0] && strcmp(s_loc_city, city) == 0) {
        copy_str(loc, sizeof(loc), s_loc);
        /* 坐标有缓存但显示名没有（老固件只存了坐标）：补一次 geo 把名字拿回来，
           之后随快照一起落盘，不会再走。 */
        if (!s_data.city[0]) {
            char tmp[48];
            (void)geo_lookup(host, key, city, tmp, sizeof(tmp));
        }
    } else if (geo_lookup(host, key, city, loc, sizeof(loc))) {
        copy_str(s_loc, sizeof(s_loc), loc);
        copy_str(s_loc_city, sizeof(s_loc_city), city);
    } else {
        if (!numeric) {
            return -12;                   /* 城市名查不到坐标 */
        }
        copy_str(loc, sizeof(loc), city);
        copy_str(s_data.city, sizeof(s_data.city), city);
    }

    char url[360];
    snprintf(url, sizeof(url), "https://%s/v7/weather/now?location=%s&key=%s&lang=zh",
             host, loc, key);
    const char *js = http_get(url, 12000);
    if (!js) return -13;
    int rc = parse_now(js);
    if (rc != 0) return rc;

    /* 先要 7 天（免费额度内就有），拿不到再退 3 天，别把整页判失败。 */
    snprintf(url, sizeof(url), "https://%s/v7/weather/7d?location=%s&key=%s&lang=zh",
             host, loc, key);
    js = http_get(url, 12000);
    rc = js ? parse_daily(js) : -13;
    if (rc != 0) {
        ESP_LOGW(TAG, "7d rc=%d body=%.72s", rc, js ? js : "(null)");
        snprintf(url, sizeof(url), "https://%s/v7/weather/3d?location=%s&key=%s&lang=zh",
                 host, loc, key);
        js = http_get(url, 12000);
        if (!js) return -13;
        rc = parse_daily(js);
        ESP_LOGW(TAG, "3d rc=%d body=%.72s", rc, js ? js : "(null)");
    }
    return rc;
}

/* ── 任务 ──────────────────────────────────────────────────────────────── */

static void wx_task(void *arg)
{
    (void)arg;
    /* [D438b] 网络按需后 WiFi 可能没连：取数前先声明需求，再等 IP（原来只等）。 */
    wifi_sta_net_demand();
    /* D242：等 STA 拿到 IP 再取数。原来只等 6s，开机后台预取经常在关联完成前就
       跑完，直接落 err=-3「WiFi 没连上」，用户看到的就是"进天气页容易失败"。 */
    for (int w = 0; w < 100 && !wifi_sta_has_ip(); w++) {
        vTaskDelay(pdMS_TO_TICKS(300));
    }
    int err = fetch_all();
    s_data.err = err;
    if (err == 0) {
        s_data.valid = true;
        s_last_us = esp_timer_get_time();
        s_day = today_index();
        s_fail_us = 0;
        cache_save();
        ESP_LOGI(TAG, "ok: %s %s %s°C %s%s级 湿度%s%%", s_data.city, s_data.text,
                 s_data.temp, s_data.wind_dir, s_data.wind_scale, s_data.humidity);
    } else {
        s_fail_us = esp_timer_get_time();
        ESP_LOGW(TAG, "fail err=%d (%s)", err, wx_err_text(err));
        cache_save();          /* 至少把新解析到的坐标落盘 */
    }
    s_busy = false;
    vTaskDeleteWithCaps(NULL);
}

bool weather_fresh(void)
{
    if (!s_data.valid) {
        return false;
    }
    if (s_day && today_index() && s_day != today_index()) {
        return false;
    }
    return s_last_us && (esp_timer_get_time() - s_last_us) < WX_TTL_US;
}

bool weather_start(bool force)
{
    weather_preload_cfg();
    static bool s_loaded;
    if (!s_loaded) {
        s_loaded = true;
        cache_load();
    }
    /* 开机早期 BLE 控制器初始化还要一大块内部堆（~68KB）。这时候跑 TLS 会把堆吃光，
       BLE_INIT 直接 malloc 失败 → 断言重启（实测复现多次）。启动完成前一律不联网取数。 */
    if (!s_sys_ready) {
        s_data.err = -3;
        return false;
    }
    if (s_busy) {
        return true;
    }
    if (!force) {
        if (weather_fresh()) {
            return false;                       /* 当日 1 小时内：直接用缓存 */
        }
        /* 刚失败过：90s 内不再扎堆重试，进页立刻可看错误提示而不是干等超时 */
        if (s_fail_us && esp_timer_get_time() - s_fail_us < WX_RETRY_GAP_US) {
            return false;
        }
    }
    if (!s_rx) {
        s_rx = heap_caps_malloc(WX_RX_CAP, WX_TASK_CAPS);
        if (!s_rx) {
            s_rx = malloc(WX_RX_CAP);
        }
        if (!s_rx) {
            ESP_LOGW(TAG, "no rx buf (%u B)", (unsigned)WX_RX_CAP);
            s_data.err = -5;
            return false;
        }
    }
    if (!s_plain) {
        s_plain = heap_caps_malloc(WX_RX_CAP, WX_TASK_CAPS);
        if (!s_plain) {
            s_plain = malloc(WX_RX_CAP);
        }
        if (!s_plain) {
            free(s_rx);
            s_rx = NULL;
            ESP_LOGW(TAG, "no plain buf (%u B)", (unsigned)WX_RX_CAP);
            s_data.err = -5;
            return false;
        }
    }
    s_busy = true;
    s_data.err = 0;
    /* 任务栈必须放内部 RAM：mbedtls 握手的栈用量很大，栈放 PSRAM 会握手超时/踩栈，
       表现就是「联网取数时好时坏」。大块缓冲（s_rx/s_plain）仍走 PSRAM。 */
    if (xTaskCreateWithCaps(wx_task, "weather", 10240, NULL, 4, NULL, WX_TASK_CAPS) != pdPASS) {
        s_busy = false;
        s_data.err = -5;
        ESP_LOGW(TAG, "task create fail, internal free=%u largest=%u",
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
        return false;
    }
    return true;
}

bool weather_busy(void)
{
    return s_busy;
}

void weather_set_ready(bool on)
{
    s_sys_ready = on;
    if (on) s_fail_us = 0;      /* 启动期的「不拉」不算失败，别带进 90s 退避 */
}

const wx_data_t *weather_data(void)
{
    return &s_data;
}

const char *wx_err_text(int err)
{
    switch (err) {
    case 0:   return "";
    case -2:  return "没填和风 key";
    case -3:  return "WiFi 没连上";
    case -5:  return "内存不足";
    case -10: return "返回内容解析失败";
    case -11: return "key 无效或超配额";
    case -12: return "城市名查不到坐标";
    case -13: return "请求失败";
    default:  return "请求失败";
    }
}

/* 和风 icon code → 图标索引。夜间档（15x / 35x）用月亮系列；
   沙尘（503/504/507/508）没有专用图标，用风代替。 */
int weather_icon_index(const char *code)
{
    int c = code ? atoi(code) : 0;

    if (c == 100 || c == 900) return WX_ICON_SUN;
    if (c == 150) return WX_ICON_MOON;
    if (c == 101 || c == 102 || c == 103) return WX_ICON_CLOUD_SUN;
    if (c == 151 || c == 152 || c == 153) return WX_ICON_CLOUD_MOON;
    if (c == 104) return WX_ICON_CLOUDY;

    if (c == 300 || c == 301) return WX_ICON_CLOUD_SUN_RAIN;
    if (c == 350 || c == 351) return WX_ICON_CLOUD_MOON_RAIN;
    if (c == 302 || c == 303 || c == 304) return WX_ICON_CLOUD_LIGHTNING;
    if (c == 313) return WX_ICON_CLOUD_HAIL;
    if ((c >= 305 && c <= 312) || c == 399) return WX_ICON_CLOUD_RAIN;

    /* 雨夹雪一档统一用「云+雪」；纯雪一档统一用雪花（原来 408~410 走太阳+雪，
       画面上是一片糊的黑点，与 407 的雪花也不一致）。 */
    if (c == 404 || c == 405 || c == 406 || c == 456 || c == 457) return WX_ICON_CLOUD_SNOW;
    if ((c >= 400 && c <= 403) || (c >= 407 && c <= 410) || c == 499 || c == 901) {
        return WX_ICON_SNOWFLAKE;
    }

    if (c == 503 || c == 504 || c == 507 || c == 508) return WX_ICON_WIND;
    if (c >= 500 && c <= 515) return WX_ICON_CLOUD_FOG;

    if (c == 999) return WX_ICON_CLOUD;
    return WX_ICON_CLOUD_SUN;
}