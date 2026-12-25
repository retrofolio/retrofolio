#include "wifi_sta.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "esp_log.h"
#include "esp_err.h"
#include "nvs_flash.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "esp_wifi.h"
#include "time_sync.h"
#include "feedback.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "ble_kb.h"     /* D323：BLE 射频让位（起射频期间放宽 BLE 连接口径） */
#include "esp_coexist.h"  /* [D573] coex 优先级随网络负载切换 */
#include "esp_timer.h"

static const char *TAG = "wifi_sta";

#define NVS_NS    "wifista"
#define NVS_KEY   "cred"
#define STA_MAX_RETRY 5

typedef struct {
    uint8_t configured;
    char    ssid[33];
    char    pass[65];
} sta_blob_t;

static wifi_sta_state_t s_state   = WIFI_STA_NONE;
static bool             s_has_ip  = false;
static int              s_retry   = 0;
static bool             s_configured = false;
static bool             s_suspend = false;   // #271 待机挂起：断线后不自动重连
static bool             s_holdConnect = false; /* [D417] 开机挂住 STA 关联，等 BLE 先连 */
static bool             s_connNotice  = false; /* [D420] WiFi 连上待播的徽标（交给 main 排序） */
/* [D426] 只在"值得说"的时候弹 WiFi 已连接：本次开机首连，或断网超过 60s 后恢复。
   键盘断联重连、coex 抢射频导致的秒级掉线重连一律静默——那时 WiFi 本来就在。 */
static bool             s_everGotIp   = false;
static TickType_t       s_downTick    = 0;
static char             s_ssid[33] = {0};

/* ── [D438] 网络按需 ───────────────────────────────────────────────────────
   开机不再无条件连路由器（PS_NONE 下射频常开 ≈ +90mA）。改成只在这些时刻抬 STA：
   进入写作/塔罗/天气/在线升级页、或模块明确 demand；离开 3 分钟无需求就断开。
   连接存在期间也分两档：取数中用 PS_NONE（保 TLS 稳），空闲落 MIN_MODEM（省 ~60mA）。
   键盘优先：断/连都会先 ble_kb_radio_guard(true)，别把正在用的键盘扫掉。 */
#define NET_IDLE_DROP_MS    180000   /* 无需求 3 分钟 → 断开 STA（AP 与凭据保留） */
#define NET_PS_HOLD_MS       30000   /* 取数结束后再维持 30s 高性能档 */
#define WIFI_HTTP_PS_HOLD_MS  3000   /* [D572] 调试模式：HTTP 请求后 3s 内保持 PS_NONE */

static bool       s_netLazy   = true;
static TickType_t s_netDemand = 0;
static bool       s_psHigh    = false;
static bool       s_netIdle   = false;
static bool       s_psBoost   = false;   /* [D439] 上传大文件期间强制 PS_NONE */
static volatile TickType_t s_httpTick = 0;  /* [D572] 最近一次 HTTP 请求时间 */

static void apply_coex_for_net(bool netHigh);   /* [D573] 前置声明 */

/* ── NVS 凭据持久化 ─────────────────────────────────────────────────────── */

static void cred_save(const char *ssid, const char *pass)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        ESP_LOGW(TAG, "nvs open rw failed");
        return;
    }
    sta_blob_t blob;
    memset(&blob, 0, sizeof(blob));
    blob.configured = 1;
    strncpy(blob.ssid, ssid, sizeof(blob.ssid) - 1);
    strncpy(blob.pass, pass, sizeof(blob.pass) - 1);
    nvs_set_blob(h, NVS_KEY, &blob, sizeof(blob));
    nvs_commit(h);
    nvs_close(h);
}

static bool cred_load(char *ssid, int ssid_len, char *pass, int pass_len)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) return false;
    sta_blob_t blob;
    size_t len = sizeof(blob);
    bool ok = false;
    if (nvs_get_blob(h, NVS_KEY, &blob, &len) == ESP_OK && blob.configured) {
        strncpy(ssid, blob.ssid, ssid_len - 1);
        ssid[ssid_len - 1] = '\0';
        strncpy(pass, blob.pass, pass_len - 1);
        pass[pass_len - 1] = '\0';
        ok = true;
    }
    nvs_close(h);
    return ok;
}

static void cred_clear(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_erase_key(h, NVS_KEY);
    nvs_commit(h);
    nvs_close(h);
}

/* ── 事件处理 ──────────────────────────────────────────────────────────── */

static void sta_event_handler(void *arg, esp_event_base_t base,
                              int32_t id, void *data)
{
    if (base == WIFI_EVENT) {
        switch (id) {
        case WIFI_EVENT_STA_START:
            ESP_LOGI(TAG, "event: STA_START");
            if (s_configured) {
                /* [D417] 开机阶段可以先"挂住"不连路由器：射频全开去关联的那 1~3 秒
                   会把 2.4G 整个抢走。挂住期间 AP/HTTP 照常可用，等 BLE 键盘连上
                   再 wifi_sta_connect_now() 放行。 */
                if (s_holdConnect) {
                    s_state = WIFI_STA_SAVED;
                    ESP_LOGI(TAG, "STA_START: connect held (waiting for BLE)");
                } else {
                    s_state = WIFI_STA_CONNECTING;
                    esp_wifi_connect();
                }
            }
            break;
        case WIFI_EVENT_STA_DISCONNECTED: {
            const wifi_event_sta_disconnected_t *e =
                (const wifi_event_sta_disconnected_t *)data;
            s_has_ip = false;
            if (s_suspend) {
                /* #271 待机挂起：主动断开后不自动重连，等 resume 再连。 */
                s_state = WIFI_STA_SAVED;
                s_downTick = 0;   /* [D426] 待机断网不算故障，醒来重连不弹提示 */
                ESP_LOGI(TAG, "STA suspended, disconnect reason=%d", e->reason);
            } else if (s_netLazy && s_holdConnect) {
                /* [D438] 按需模式下的主动断开：不重连、不弹"WiFi已连接"提示。 */
                s_state    = WIFI_STA_SAVED;
                s_downTick = 0;
                s_netIdle  = true;
                s_psHigh   = false;
                ble_kb_radio_guard(false);
                ESP_LOGI(TAG, "net idle: STA down (lazy), reason=%d", e->reason);
            } else if (s_retry < STA_MAX_RETRY) {
                s_retry++;
                s_state = WIFI_STA_CONNECTING;
                if (s_downTick == 0) s_downTick = xTaskGetTickCount();  /* [D426] 记断网起点 */
                ESP_LOGI(TAG, "STA disconnected reason=%d, retry %d",
                         e->reason, s_retry);
                /* D323：重连会走全信道扫描，先把 BLE 连接口径放宽，别把键盘扫掉。 */
                ble_kb_radio_guard(true);
                esp_wifi_connect();
            } else {
                s_state = WIFI_STA_FAILED;
                ble_kb_radio_guard(false);
                ESP_LOGW(TAG, "STA connect failed after %d retries", STA_MAX_RETRY);
            }
            break;
        }
        default:
            break;
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *e = (const ip_event_got_ip_t *)data;
        s_retry  = 0;
        s_has_ip = true;
        s_state  = WIFI_STA_CONNECTED;
        /* [D420] 徽标不再直接播：feedback 是单槽（后到覆盖先到），
           开机阶段 WiFi 若抢在键盘之前播，"键盘已连接"就看不见了。
           这里只置标志，由 main 主循环按"键盘优先"的顺序播出。 */
        /* [D427] 开机首连不再弹"WiFi 已连接"——WiFi 是后台自动连的，用户没参与，
           弹一条只在开机动画里添乱，而且排到"键盘已连接"后面就成了"两条一起蹦"。
           只有真断过一阵（>60s）再恢复，才值得说一句。 */
        {
            const bool longDown = (s_downTick != 0) &&
                ((int32_t)(xTaskGetTickCount() - s_downTick) > (int32_t)pdMS_TO_TICKS(60000));
            s_everGotIp = true;
            s_downTick  = 0;
            s_connNotice = longDown;
            if (!s_connNotice) ESP_LOGI(TAG, "STA up silently (no notice)");
        }
        ESP_LOGI(TAG, "STA got ip: " IPSTR, IP2STR(&e->ip_info.ip));
        s_netIdle = false;
        /* [D438] 拿到 IP 先进 modem sleep 档（省 ~60mA），真正发请求时由
           wifi_sta_net_policy_tick(busy) 抬到 PS_NONE —— 原来这里一上来就
           常关省电，等于整段醒着都在 90mA 收包。TLS 偶发丢包靠"取数期间
           切 NONE"覆盖，不再用全程常开换稳定。 */
        esp_err_t ps = esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
        s_psHigh = false;
        if (ps != ESP_OK) {
            ESP_LOGW(TAG, "set ps min-modem failed: %s", esp_err_to_name(ps));
        }
        /* D323：扫描/换信道/关联这段射频争用过去了，BLE 落回常态口径（25..40ms/8s）。 */
        ble_kb_radio_guard(false);
        time_sync_start();   // 拿到 IP 后启动 NTP 对时
    }
}

/* ── 对外接口 ───────────────────────────────────────────────────────────── */

/* [D417] 开机先挂住 STA 关联：只初始化 WiFi 核心与 AP，不连路由器。 */
void wifi_sta_hold_connect(bool hold)
{
    s_holdConnect = hold;
    ESP_LOGI(TAG, "hold connect = %d", (int)hold);
}

/* [D417] 放行 STA 关联（BLE 键盘连上后由 main 调用）。 */
void wifi_sta_connect_now(void)
{
    s_holdConnect = false;
    if (!s_configured || s_has_ip) return;
    s_retry = 0;
    s_state = WIFI_STA_CONNECTING;
    ble_kb_radio_guard(true);   /* 关联+全信道扫描期间放宽 BLE 口径 */
    esp_wifi_connect();
    ESP_LOGI(TAG, "connect now (released hold)");
}

/* [D420] 取走"WiFi 已连接"待播标志（true 表示这次确实刚连上）。 */
bool wifi_sta_take_conn_notice(void)
{
    if (!s_connNotice) return false;
    s_connNotice = false;
    return true;
}

/* ── [D438] 网络按需 ─────────────────────────────────────────────────────── */

void wifi_sta_net_demand(void)
{
    if (!s_netLazy) return;
    s_netDemand = xTaskGetTickCount();
    s_netIdle   = false;
    if (!s_configured || s_suspend) return;
    /* [D467] 已联网时当场抬 PS：原来只更新时间戳，等主循环下一拍 policy_tick 才切 NONE。
       如果这一拍正在推墨水屏（百毫秒级），TLS 握手的前几个包会落在 MIN_MODEM 的省电
       窗口里被拖慢。这里直接抬，回落仍交给 policy_tick 的 PS_HOLD 计时，不改变口径。 */
    if (s_has_ip && !s_psHigh) {
        esp_wifi_set_ps(WIFI_PS_NONE);
        s_psHigh = true;
        ESP_LOGI(TAG, "ps -> NONE (demand)");
    }
    if (s_has_ip || s_state == WIFI_STA_CONNECTING) return;
    s_holdConnect = false;
    s_retry  = 0;
    s_state  = WIFI_STA_CONNECTING;
    ble_kb_radio_guard(true);   /* D323：关联要扫全信道，先放宽 BLE 口径 */
    esp_wifi_connect();
    ESP_LOGI(TAG, "net demand: connect %s", s_ssid);
}

void wifi_sta_net_policy_tick(bool busy)
{
    if (s_suspend) return;
    if (!s_netLazy) {
        /* [D572] 调试模式原来是"死守 PS_NONE"，等于 WiFi 全程不休眠、射频一直占着：
           墨水屏打字时每按一个键都要跟 WiFi 抢空口，实测缺字明显多于关掉调试模式。
           现在改成"没人访问就 MIN_MODEM，有请求才抬 NONE"——/diag /fb /ota 一到，
           touch 一下就能拿到满速，打字那几秒则把射频让给 BLE。
           判据只看 /diag、上传、/fb 这些 handler 的 touch 时间戳（3 秒窗口），
           因为主循环自己不会产生 HTTP 流量。 */
        const TickType_t nowD = xTaskGetTickCount();
        const bool httpFresh = (s_httpTick != 0) &&
            ((int32_t)(nowD - s_httpTick) < (int32_t)pdMS_TO_TICKS(WIFI_HTTP_PS_HOLD_MS));
        const bool wantHighD = s_psBoost || busy || httpFresh;
        if (s_has_ip && wantHighD != s_psHigh) {
            esp_wifi_set_ps(wantHighD ? WIFI_PS_NONE : WIFI_PS_MIN_MODEM);
            s_psHigh = wantHighD;
            ESP_LOGI(TAG, "ps -> %s (debug)", wantHighD ? "NONE" : "MIN_MODEM");
        }
        apply_coex_for_net(s_has_ip && wantHighD);   /* [D573] */
        return;
    }
    const TickType_t now = xTaskGetTickCount();
    const bool fresh = (s_netDemand != 0) &&
        ((int32_t)(now - s_netDemand) < (int32_t)pdMS_TO_TICKS(NET_IDLE_DROP_MS));
    const bool wantHigh = busy || s_psBoost || ((s_netDemand != 0) &&
        ((int32_t)(now - s_netDemand) < (int32_t)pdMS_TO_TICKS(NET_PS_HOLD_MS)));

    if (!s_has_ip) return;

    if (wantHigh != s_psHigh) {
        esp_wifi_set_ps(wantHigh ? WIFI_PS_NONE : WIFI_PS_MIN_MODEM);
        s_psHigh = wantHigh;
        ESP_LOGI(TAG, "ps -> %s", wantHigh ? "NONE (busy)" : "MIN_MODEM (idle)");
    }
    apply_coex_for_net(s_has_ip && wantHigh);   /* [D573] */
    if (!fresh && !busy && !s_psBoost && !s_netIdle) {
        s_holdConnect = true;
        s_netIdle     = true;
        ble_kb_radio_guard(false);
        esp_wifi_disconnect();
        ESP_LOGI(TAG, "net idle %dms: drop STA (lazy)", NET_IDLE_DROP_MS);
    }
}

bool wifi_sta_net_idle(void) { return s_netIdle; }

/* [D439] 上传/下载大流量期间强制高性能档：MIN_MODEM 下几 MB 会拖成几分钟。 */
void wifi_sta_net_boost(bool on)
{
    s_psBoost = on;                 /* [D572] 调试模式也要能用：去掉 !s_netLazy 早退 */
    if (on) {
        s_netDemand = xTaskGetTickCount();
        s_netIdle   = false;
    }
}

/* [D572] HTTP 请求进来时打个时间戳：调试模式下靠它把 PS 从 MIN_MODEM 抬到 NONE，
   请求处理完 3 秒自动回落，避免 WiFi 长期霸占射频把 BLE 键报挤掉。 */
void wifi_sta_http_touch(void)
{
    s_httpTick = xTaskGetTickCount();
}

/* [D573] coex 偏好随"网络此刻要不要吞吐"切换。
   之前的口径是"键盘连上后一律交还 WiFi 优先"（ble_kb.cpp D423 注释：保 TLS 稳定），
   结果键盘连着、WiFi 也在常连时，射频优先给 WiFi——打字时键报被挤掉就丢字，
   实测调试模式（WiFi 常连）丢字明显多于关掉调试模式。
   现在改成：有请求（PS 已抬到 NONE / 正在上传）时才让 WiFi 优先，
   平时（含调试模式空闲）一律 BT 优先，把空口让给键盘。 */
static void apply_coex_for_net(bool netHigh)
{
    static int8_t s_lastPref = -1;
    const int8_t want = netHigh ? ESP_COEX_PREFER_WIFI : ESP_COEX_PREFER_BT;
    if (want == s_lastPref) return;
    s_lastPref = want;
    esp_coex_preference_set((esp_coex_prefer_t)want);
    ESP_LOGI(TAG, "coex -> %s", netHigh ? "WIFI" : "BT");
}

/* [D441] 调试模式：关掉"按需"这套——WiFi 一直连着，方便电脑随时访问
   /diag /fb /ota，也方便反复 OTA。关掉（false）时恢复按需与省电档。
   [D572] 但不再"一直 PS_NONE"：那等于射频永不让出，实测严重加重 BLE 缺字；
   改成空闲 MIN_MODEM、请求期间由 http_touch 抬到 NONE。 */
void wifi_sta_set_debug(bool on)
{
    s_netLazy = !on;
    if (!on) {
        s_psBoost = false;
        s_netDemand = xTaskGetTickCount();
        return;
    }
    s_netIdle = false;
    s_psBoost = false;              /* [D572] 原来置 true，等于常开 NONE */
    s_netDemand = xTaskGetTickCount();
    if (s_configured && !s_suspend && !s_has_ip) {
        s_holdConnect = false;
        s_retry = 0;
        s_state = WIFI_STA_CONNECTING;
        ble_kb_radio_guard(true);
        esp_wifi_connect();
        ESP_LOGI(TAG, "debug: connect %s", s_ssid);
    }
    ESP_LOGI(TAG, "debug mode on: WiFi stays connected (PS idle=MIN_MODEM)");
}

/* [D438b] 临时抬网：给"用户刚做了一个联网动作（语音/大模型/取天气）"用。
   按需策略下 STA 可能在空闲 3 分钟后已断，直接发请求会立刻拿到 -3。
   这里先 demand 再最多等 timeout_ms 拿 IP；超时也照原样返回 false，
   调用方的错误分支保持原状。 */
bool wifi_sta_net_ensure(uint32_t timeout_ms)
{
    wifi_sta_net_demand();
    if (s_has_ip) return true;
    if (!s_configured || s_suspend) return false;
    const TickType_t t0 = xTaskGetTickCount();
    while (!s_has_ip && !s_suspend) {
        if ((int32_t)(xTaskGetTickCount() - t0) >= (int32_t)pdMS_TO_TICKS(timeout_ms)) break;
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    return s_has_ip;
}

void wifi_sta_init(void)
{
    esp_netif_init();
    if (esp_event_loop_create_default() != ESP_OK)
        ESP_LOGD(TAG, "default event loop already exists");

    esp_netif_create_default_wifi_sta();
    esp_netif_create_default_wifi_ap();   // 供 SoftAP 导出复用

    wifi_init_config_t wcfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&wcfg));

    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        WIFI_EVENT, ESP_EVENT_ANY_ID, sta_event_handler, NULL, NULL));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        IP_EVENT, IP_EVENT_STA_GOT_IP, sta_event_handler, NULL, NULL));

    char pass[65];
    if (cred_load(s_ssid, sizeof(s_ssid), pass, sizeof(pass))) {
        s_configured = true;
        s_state = WIFI_STA_SAVED;

        wifi_config_t cfg = {0};
        strncpy((char *)cfg.sta.ssid, s_ssid, sizeof(cfg.sta.ssid) - 1);
        strncpy((char *)cfg.sta.password, pass, sizeof(cfg.sta.password) - 1);
        cfg.sta.threshold.authmode = WIFI_AUTH_OPEN;
        ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &cfg));
    } else {
        s_state = WIFI_STA_NONE;
    }

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_APSTA));
    ESP_ERROR_CHECK(esp_wifi_start());

    ESP_LOGI(TAG, "STA init, configured=%d state=%d", s_configured, (int)s_state);
}

void wifi_sta_save_and_connect(const char *ssid, const char *pass)
{
    if (!ssid || !*ssid) return;

    cred_save(ssid, pass ? pass : "");
    s_configured = true;
    strncpy(s_ssid, ssid, sizeof(s_ssid) - 1);
    s_ssid[sizeof(s_ssid) - 1] = '\0';

    wifi_config_t cfg = {0};
    strncpy((char *)cfg.sta.ssid, ssid, sizeof(cfg.sta.ssid) - 1);
    if (pass) strncpy((char *)cfg.sta.password, pass, sizeof(cfg.sta.password) - 1);
    cfg.sta.threshold.authmode = WIFI_AUTH_OPEN;
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &cfg));

    s_retry = 0;
    s_has_ip = false;
    s_state = WIFI_STA_CONNECTING;
    ble_kb_radio_guard(true);   // D323：换 SSID 会重新扫全信道
    esp_wifi_connect();
    ESP_LOGI(TAG, "STA saved & connecting to %s", ssid);
}

void wifi_sta_forget(void)
{
    cred_clear();
    s_configured = false;
    s_has_ip = false;
    s_ssid[0] = '\0';
    esp_wifi_disconnect();
    s_state = WIFI_STA_NONE;
    ESP_LOGI(TAG, "STA credentials cleared");
}

wifi_sta_state_t wifi_sta_state(void)  { return s_state; }
bool             wifi_sta_has_ip(void)  { return s_has_ip; }
bool             wifi_sta_configured(void) { return s_configured; }
const char      *wifi_sta_ssid(void)    { return s_ssid; }

void wifi_sta_reconnect(void)
{
    if (!s_configured) return;
    s_retry  = 0;
    s_has_ip = false;
    s_state  = WIFI_STA_CONNECTING;
    ble_kb_radio_guard(true);   // D323
    esp_wifi_disconnect();
    esp_wifi_connect();
    ESP_LOGI(TAG, "STA reconnect to %s", s_ssid);
}

void wifi_sta_suspend(void)
{
    s_suspend = true;
    s_has_ip  = false;
    s_retry   = 0;
    esp_wifi_disconnect();
    /* #342 待机停掉整个 WiFi 射频：AP 停止 beacon 广播、STA 协议栈挂起，射频断电
       压低待机功耗；WiFi 配置与 STA 凭据保留在内存/NVS，唤醒 start 后即可恢复。 */
    esp_err_t wret = esp_wifi_stop();
    if (wret != ESP_OK)
        ESP_LOGW(TAG, "wifi radio stop on suspend failed: %s", esp_err_to_name(wret));
    s_state   = s_configured ? WIFI_STA_SAVED : WIFI_STA_NONE;
    s_netIdle = false;
    s_psHigh  = false;
    ble_kb_radio_guard(false);   // D323：射频停了，BLE 回常态口径
    ESP_LOGI(TAG, "STA suspended (standby), radio stopped");
}

/* D359：唤醒起射频要 12KB 内部堆（hostap 每个 AP 要 752B beacon buffer，不够会
   空指针崩）。原来查一次不够就整轮放弃，得等下一次唤醒——用户合上盖子再打开，
   网络还是没起来。这里改成：堆不够就挂一条 pending，主循环每 4s 重试一次，
   最多 8 次（≈32s），内存回收上来就自动补起射频。 */
#define RESUME_NEED_BYTES  (12 * 1024)
#define RESUME_RETRY_US    (4LL * 1000000LL)
#define RESUME_RETRY_MAX   8

static int     s_resume_try;       /* 本轮唤醒已重试次数，0 = 无 pending */
static int64_t s_resume_next_us;

static size_t internal_avail(void)
{
    return heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}

static void radio_bring_up(void)
{
    esp_err_t wret = esp_wifi_start();
    if (wret != ESP_OK) {
        ESP_LOGW(TAG, "wifi radio start on resume failed: %s", esp_err_to_name(wret));
        s_state = s_configured ? WIFI_STA_SAVED : WIFI_STA_NONE;
        return;
    }
    if (s_configured) {
        if (s_netLazy) {
            /* [D438] 按需模式：radar 起来只为恢复 AP beacon，STA 等页面需求再连 */
            s_holdConnect = true;
            s_netIdle     = true;
            s_state       = WIFI_STA_SAVED;
            ble_kb_radio_guard(false);
            ESP_LOGI(TAG, "resume(poll): radio up, STA held (lazy)");
        } else {
            s_state = WIFI_STA_CONNECTING;
            esp_wifi_connect();
            ESP_LOGI(TAG, "STA resume to %s", s_ssid);
        }
    } else {
        s_state = WIFI_STA_NONE;
    }
}

void wifi_sta_resume_poll(void)
{
    if (s_resume_try <= 0) return;
    if (s_suspend) { s_resume_try = 0; return; }
    const int64_t now = esp_timer_get_time();
    if (now < s_resume_next_us) return;
    if (s_resume_try >= RESUME_RETRY_MAX) {
        ESP_LOGW(TAG, "resume give up after %d retries (heap %u B)",
                 s_resume_try, (unsigned)internal_avail());
        s_resume_try = 0;
        return;
    }
    s_resume_try++;
    s_resume_next_us = now + RESUME_RETRY_US;
    const size_t avail = internal_avail();
    if (avail < RESUME_NEED_BYTES) {
        ESP_LOGI(TAG, "resume retry %d/%d: heap %u B still short",
                 s_resume_try, RESUME_RETRY_MAX, (unsigned)avail);
        return;
    }
    ESP_LOGI(TAG, "resume retry %d/%d: heap %u B ok, bringing radio up",
             s_resume_try, RESUME_RETRY_MAX, (unsigned)avail);
    s_resume_try = 0;
    ble_kb_radio_guard(true);
    vTaskDelay(pdMS_TO_TICKS(150));
    radio_bring_up();
}

void wifi_sta_resume(void)
{
    s_suspend = false;
    s_retry  = 0;
    s_has_ip = false;
    /* D323：待机把 WiFi 整个 stop 了，这里 start + 回连要做全信道扫描、换信道、
       关联一整套动作，射频会被 WiFi 长时间占住。先把 BLE 口径放宽（40..60ms/12s），
       拿到 IP 后再落回常态，否则一唤醒就把正在连的键盘 supervision timeout 掉。 */
    ble_kb_radio_guard(true);
    /* 连接参数更新要走 LL_CONNECTION_UPDATE 握手（6 个连接事件才生效），
       ~25ms 间隔约 150ms；先让 BLE 把口径落定再开 WiFi，否则扫描头一秒就白让位了。 */
    vTaskDelay(pdMS_TO_TICKS(250));
    /* 先重启射频：无论有无 STA 凭据都要 start，才能恢复 SoftAP 热点（文稿导出/
       语音凭证页复用）；有凭据再按 NVS 配置回连路由器。 */
    /* 内部堆不够就先别开射频：hostap 每起一个 AP 要 752B 的 beacon buffer，分配失败时
       驱动在 ieee80211_hostap_attach 里直接空指针崩（实测 LoadProhibited @0x2c，
       后台录到过）。宁可这一轮不开，等下次唤醒重试，也不能把设备打重启。 */
    {
        size_t avail = 0;
        for (int i = 0; i < 12; i++) {
            avail = internal_avail();
            if (avail >= RESUME_NEED_BYTES) break;
            vTaskDelay(pdMS_TO_TICKS(120));
        }
        if (avail < RESUME_NEED_BYTES) {
            ESP_LOGW(TAG, "resume deferred: internal heap %u B < %u B, retry by poll",
                     (unsigned)avail, (unsigned)RESUME_NEED_BYTES);
            ble_kb_radio_guard(false);
            s_state = s_configured ? WIFI_STA_SAVED : WIFI_STA_NONE;
            s_resume_try     = 1;
            s_resume_next_us = esp_timer_get_time() + RESUME_RETRY_US;
            return;
        }
    }
    esp_err_t wret = esp_wifi_start();
    if (wret != ESP_OK)
        ESP_LOGW(TAG, "wifi radio start on resume failed: %s", esp_err_to_name(wret));
    if (s_configured) {
        if (s_netLazy) {
            /* [D438] 按需模式：唤醒只把射频拉起来（AP 要发 beacon），
               STA 不自动连；回到联网页由 wifi_sta_net_demand() 抬起来。 */
            s_holdConnect = true;
            s_netIdle     = true;
            s_state       = WIFI_STA_SAVED;
            ble_kb_radio_guard(false);
            ESP_LOGI(TAG, "resume: radio up, STA held (lazy)");
        } else {
            s_state = WIFI_STA_CONNECTING;
            esp_wifi_connect();
            ESP_LOGI(TAG, "STA resume to %s", s_ssid);
        }
    } else {
        s_state = WIFI_STA_NONE;
    }
}

int wifi_sta_scan(wifi_scan_item_t *items, int max)
{
    if (!items || max <= 0) return -1;

    wifi_scan_config_t scan_cfg = {0};
    scan_cfg.scan_type = WIFI_SCAN_TYPE_ACTIVE;
    if (esp_wifi_scan_start(&scan_cfg, true) != ESP_OK) {
        ESP_LOGW(TAG, "scan start failed");
        return -1;
    }

    uint16_t num = 0;
    esp_wifi_scan_get_ap_num(&num);
    if (num == 0) {
        esp_wifi_scan_stop();
        return 0;
    }

    wifi_ap_record_t *records = calloc(num, sizeof(wifi_ap_record_t));
    if (!records) {
        esp_wifi_scan_stop();
        return -1;
    }
    uint16_t got = num;
    if (esp_wifi_scan_get_ap_records(&got, records) != ESP_OK) {
        free(records);
        esp_wifi_scan_stop();
        return -1;
    }

    int n = 0;
    for (uint16_t i = 0; i < got && n < max; i++) {
        /* 去重同名 SSID（取信号更强者）。 */
        int dup = -1;
        for (int k = 0; k < n; k++) {
            if (strcmp(items[k].ssid, (const char *)records[i].ssid) == 0) {
                dup = k;
                break;
            }
        }
        if (dup >= 0) {
            if (records[i].rssi > items[dup].rssi) {
                items[dup].rssi = records[i].rssi;
                items[dup].authmode = records[i].authmode;
            }
            continue;
        }
        strncpy(items[n].ssid, (const char *)records[i].ssid, sizeof(items[n].ssid) - 1);
        items[n].ssid[sizeof(items[n].ssid) - 1] = '\0';
        items[n].rssi    = records[i].rssi;
        items[n].authmode = records[i].authmode;
        n++;
    }
    free(records);
    esp_wifi_scan_stop();

    /* 按信号强度降序。 */
    for (int i = 0; i < n - 1; i++)
        for (int k = i + 1; k < n; k++)
            if (items[k].rssi > items[i].rssi) {
                wifi_scan_item_t t = items[i]; items[i] = items[k]; items[k] = t;
            }

    ESP_LOGI(TAG, "scan: %d network(s)", n);
    return n;
}
