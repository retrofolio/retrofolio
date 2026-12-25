/**
 * @file xz_client.c
 * @brief 小智语音识别通道实现。详见 xz_client.h。
 *
 * 一趟识别的时序：
 *   OTA(换 ws 地址/Token，按需) → ws 握手(hello) → listen start
 *   → 整段 PCM 按 60ms 一帧 Opus 编码后连续上行 → listen stop
 *   → 等 {"type":"stt"} 文本 → abort → 关连接
 *
 * 为什么不是"边录边传"：本工程录音在 voice_sess 任务里整段收完才进识别，
 * 先按"收完一口气推"落地，延迟仍在 1 秒级（编码 0.3s + 上行 0.3s + 服务端 0.7s），
 * 相比原来 310KB / 72KB/s 的 5.7 秒上行已经不是一个量级。后续要再压，
 * 把 mic_capture 的块回调接进来就能变成真流式。
 */
#include "xz_client.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "settings_store.h"
#include "asr_client.h"
#include "wifi_sta.h"
#include "xz_opus.h"
#include "xz_ws.h"

static const char *TAG = "xz";

/* 官方服务端；自建服务只要协议一致，改这里或让 /cfg 写入都可。 */
#define XZ_OTA_URL "https://api.tenclass.net/xiaozhi/ota/"
#define XZ_UA      "Retrofolio/1.0"

#define XZ_STT_MAX 512

static bool s_en;
static char s_url[192];
static char s_token[160];
static char s_sess[64];

static volatile bool s_hello;
static char s_stt[XZ_STT_MAX];
static volatile int  s_stt_len;

/* ── 极简 JSON 取值（够用就行，不引 cJSON） ─────────────────────────────── */
static bool jget(const char *s, const char *key, char *out, size_t n)
{
    char pat[40];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(s, pat);
    if (!p) return false;
    p += strlen(pat);
    while (*p && *p != ':') p++;
    if (*p++ != ':') return false;
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') p++;
    if (*p != '"') return false;
    p++;
    size_t i = 0;
    while (*p && *p != '"' && i + 1 < n) {
        if (*p == '\\' && p[1]) {           /* \" \\ \/ \n \t 这类转义 */
            p++;
            char c = *p++;
            out[i++] = (c == 'n') ? '\n' : (c == 't') ? '\t' : c;
            continue;
        }
        out[i++] = *p++;
    }
    out[i] = 0;
    return i > 0;
}

/* ── 配置 ───────────────────────────────────────────────────────────────── */
void xz_cfg_refresh(void)
{
    s_en = settings_get_xz() != 0;
    ESP_LOGI(TAG, "cfg enabled=%d", (int)s_en);
}

bool xz_cfg_enabled(void) { return s_en; }

void xz_cache_clear(void)
{
    s_url[0] = 0;
    s_token[0] = 0;
    s_sess[0] = 0;
}

static bool s_force;    /* 诊断用：临时当开关为开 */

void xz_force_enable(bool on) { s_force = on; }

/* ── OTA：拿 websocket 地址 / Token / 激活码 ────────────────────────────── */
static char s_ota_body[1536];

static void mac_str(char *out, size_t n)
{
    uint8_t m[6];
    esp_read_mac(m, ESP_MAC_WIFI_STA);
    snprintf(out, n, "%02x:%02x:%02x:%02x:%02x:%02x", m[0], m[1], m[2], m[3], m[4], m[5]);
}

/* 官方固件用一个随机 UUID 当 Client-Id，服务端会校验格式（拿 MAC 直接怼、或者长度
   不对，都判 "Invalid client ID"）。这里按 MAC 派生一个稳定的 UUID v4 形态字符串
   8-4-4-4-12：每次开机都一样，不占 NVS，也不会和别的设备撞。 */
static void client_id_str(char *out, size_t n)
{
    uint8_t m[6];
    esp_read_mac(m, ESP_MAC_WIFI_STA);
    snprintf(out, n, "%02x%02x%02x%02x-%02x%02x-4%01x%02x-8%01x%02x-%02x%02x%02x%02x%02x%02x",
             m[0], m[1], m[2], m[3],
             m[4], m[5],
             m[0] & 0x0f, m[1],
             m[2] & 0x0f, m[3],
             m[4], m[5], m[0], m[1], m[2], m[3]);
}

static bool xz_ota(void)
{
    char mac[20], cid[40];
    mac_str(mac, sizeof(mac));
    client_id_str(cid, sizeof(cid));

    char body[512];
    snprintf(body, sizeof(body),
             "{\"version\":2,\"flash_size\":%d,\"psram_size\":%d,"
             "\"minimum_free_heap_size\":%u,\"mac_address\":\"%s\",\"uuid\":\"%s\","
             "\"chip_model_name\":\"esp32s3\","
             "\"chip_info\":{\"model\":%d,\"cores\":2,\"revision\":0,\"features\":0},"
             "\"application\":{\"name\":\"retrofolio\",\"version\":\"1.0.0\"},"
             "\"board\":{\"type\":\"retrofolio-typewriter\",\"mac\":\"%s\"}}",
             16 * 1024 * 1024, 8 * 1024 * 1024,
             (unsigned)esp_get_free_heap_size(), mac, cid, 9, mac);

    esp_http_client_config_t cc = {
        .url = XZ_OTA_URL,
        .method = HTTP_METHOD_POST,
        .timeout_ms = 12000,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .keep_alive_enable = false,
    };
    esp_http_client_handle_t h = esp_http_client_init(&cc);
    if (!h) return false;
    esp_http_client_set_header(h, "Content-Type", "application/json");
    esp_http_client_set_header(h, "Device-Id", mac);
    esp_http_client_set_header(h, "Client-Id", cid);
    esp_http_client_set_header(h, "User-Agent", XZ_UA);
    esp_http_client_set_header(h, "Accept-Language", "zh-CN");
    esp_http_client_set_header(h, "Activation-Version", "1");

    s_ota_body[0] = 0;
    int64_t t0 = esp_timer_get_time();
    esp_err_t e = esp_http_client_open(h, strlen(body));
    if (e == ESP_OK) {
        esp_http_client_write(h, body, strlen(body));
        esp_http_client_fetch_headers(h);
        int n = esp_http_client_read(h, s_ota_body, sizeof(s_ota_body) - 1);
        s_ota_body[n > 0 ? n : 0] = 0;
        ESP_LOGI(TAG, "ota %d in %lld ms body=%.200s",
                 esp_http_client_get_status_code(h),
                 (long long)((esp_timer_get_time() - t0) / 1000), s_ota_body);
    } else {
        ESP_LOGE(TAG, "ota connect fail %s", esp_err_to_name(e));
    }
    esp_http_client_cleanup(h);

    char url[192] = {0}, token[160] = {0};
    const char *wsp = strstr(s_ota_body, "\"websocket\"");
    if (wsp) {
        jget(wsp, "url", url, sizeof(url));
        jget(wsp, "token", token, sizeof(token));
    }
    if (!url[0] || !token[0]) {
        /* 没地址多半是还没绑定：把激活码带出去，界面/日志要看得到 */
        char code[16] = {0};
        const char *acp = strstr(s_ota_body, "\"activation\"");
        if (acp) jget(acp, "code", code, sizeof(code));
        ESP_LOGW(TAG, "ota no ws url, activation code=%s", code[0] ? code : "-");
        return false;
    }
    snprintf(s_url, sizeof(s_url), "%s", url);
    snprintf(s_token, sizeof(s_token), "%s", token);
    ESP_LOGI(TAG, "ota ok url_len=%d tok_len=%d", (int)strlen(s_url), (int)strlen(s_token));
    return true;
}

/* ── ws 回调 ────────────────────────────────────────────────────────────── */
static void on_text(const char *data, int len)
{
    (void)len;
    char type[24] = {0};
    jget(data, "type", type, sizeof(type));
    if (strcmp(type, "hello") == 0) {
        jget(data, "session_id", s_sess, sizeof(s_sess));
        s_hello = true;
        ESP_LOGI(TAG, "hello session=%s", s_sess);
        return;
    }
    if (strcmp(type, "stt") == 0) {
        if (s_stt_len == 0) {
            char text[XZ_STT_MAX];
            text[0] = 0;
            if (jget(data, "text", text, sizeof(text))) {
                snprintf(s_stt, sizeof(s_stt), "%s", text);
                s_stt_len = (int)strlen(s_stt);
                ESP_LOGI(TAG, "stt \"%s\"", s_stt);
            }
        }
        return;
    }
    if (strcmp(type, "tts") == 0) {
        /* 只要文字，不要语音：一开播就把这轮掐掉，别让服务端白念 */
        char st[16] = {0};
        if (jget(data, "state", st, sizeof(st)) && strcmp(st, "start") == 0) {
            char msg[160];
            if (s_sess[0]) {
                snprintf(msg, sizeof(msg),
                         "{\"session_id\":\"%s\",\"type\":\"abort\",\"reason\":\"stt_only\"}",
                         s_sess);
            } else {
                snprintf(msg, sizeof(msg), "{\"type\":\"abort\",\"reason\":\"stt_only\"}");
            }
            xzws_send_text(msg);
        }
        return;
    }
}

static void on_bin(const uint8_t *data, int len)
{
    /* TTS 音频一律丢弃：本工程没有解码器，也从来不播 */
    (void)data;
    (void)len;
}

static void on_close(void)
{
    ESP_LOGW(TAG, "ws closed by peer");
}

/* ── 主流程 ─────────────────────────────────────────────────────────────── */
int xz_transcribe(const int16_t *pcm, size_t bytes, char *out, int out_len)
{
    if (!s_en && !s_force) return XZ_ERR_OFF;
    if (!wifi_sta_has_ip()) return XZ_ERR_NET;

    /* D272：先用百度那条链路的 VAD 裁掉首尾静音并做峰值归一。小智按 24kbps 编码，
       静音段照样占码率、还拉低服务端的信噪比；实测不裁剪的一整段说话里，
       前后静音常常比人声长。裁完再编码，体积和识别质量两头都受益。 */
    size_t use_bytes = 0;
    int peak = 0, gain = 1;
    const int16_t *use = asr_client_prepare(pcm, bytes, &use_bytes, &peak, &gain);
    if (!use || use_bytes < sizeof(int16_t) * 320) {
        ESP_LOGW(TAG, "no speech: peak=%d bytes=%u", peak, (unsigned)bytes);
        return XZ_ERR_EMPTY;
    }
    pcm = use;
    bytes = use_bytes;

    s_hello = false;
    s_stt_len = 0;
    s_stt[0] = 0;
    s_sess[0] = 0;

    if (!s_url[0] || !s_token[0]) {
        if (!xz_ota()) return XZ_ERR_OTA;
    }

    char mac[20], cid[40];
    mac_str(mac, sizeof(mac));
    client_id_str(cid, sizeof(cid));

    int64_t t_c0 = esp_timer_get_time();
    if (!xzws_open(s_url, s_token, mac, cid, XZ_UA, on_text, on_bin, on_close)) {
        xz_cache_clear();                   /* 地址过期就下次重问 OTA */
        return XZ_ERR_WS;
    }
    int conn_ms = (int)((esp_timer_get_time() - t_c0) / 1000);

    char hello[220];
    snprintf(hello, sizeof(hello),
             "{\"type\":\"hello\",\"version\":1,\"transport\":\"websocket\","
             "\"audio_params\":{\"format\":\"opus\",\"sample_rate\":%d,\"channels\":1,"
             "\"frame_duration\":%d}}", XZ_OPUS_SR, XZ_OPUS_FRAME_MS);
    xzws_send_text(hello);

    for (int i = 0; i < 40 && !s_hello && xzws_is_open(); i++) {
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    if (!s_hello) {
        ESP_LOGE(TAG, "hello timeout");
        xzws_close();
        return XZ_ERR_WS;
    }

    char msg[160];
    if (s_sess[0]) {
        snprintf(msg, sizeof(msg),
                 "{\"session_id\":\"%s\",\"type\":\"listen\",\"state\":\"start\",\"mode\":\"manual\"}",
                 s_sess);
    } else {
        snprintf(msg, sizeof(msg),
                 "{\"type\":\"listen\",\"state\":\"start\",\"mode\":\"manual\"}");
    }
    xzws_send_text(msg);

    if (!xzopus_init()) {
        xzws_close();
        return XZ_ERR_MEM;
    }

    /* 整段按 60ms 一帧推上去。960 采样/帧 = 1920 字节 PCM。 */
    int64_t t_u0 = esp_timer_get_time();
    const int frame_bytes = XZ_OPUS_SAMPLES * 2;
    int frames = (int)(bytes / frame_bytes);
    uint8_t opus[400];
    int sent = 0;
    size_t total = 0;
    for (int i = 0; i < frames; i++) {
        int n = xzopus_encode(pcm + (size_t)i * XZ_OPUS_SAMPLES, opus, sizeof(opus));
        if (n <= 0) continue;
        if (!xzws_send_bin(opus, n)) {
            ESP_LOGE(TAG, "send frame %d fail", i);
            xzopus_deinit();
            xzws_close();
            return XZ_ERR_SEND;
        }
        sent++;
        total += (size_t)n;
        if ((i & 31) == 0) vTaskDelay(1);   /* 每 32 帧让一下，别把 WiFi 任务饿死 */
    }
    int up_ms = (int)((esp_timer_get_time() - t_u0) / 1000);

    if (s_sess[0]) {
        snprintf(msg, sizeof(msg),
                 "{\"session_id\":\"%s\",\"type\":\"listen\",\"state\":\"stop\"}", s_sess);
    } else {
        snprintf(msg, sizeof(msg), "{\"type\":\"listen\",\"state\":\"stop\"}");
    }
    xzws_send_text(msg);

    /* 等 stt：服务端边收边识别，收完 stop 之后通常几百毫秒出结果 */
    int64_t t_w0 = esp_timer_get_time();
    int waited = 0;
    while (s_stt_len == 0 && xzws_is_open() && waited < 8000) {
        vTaskDelay(pdMS_TO_TICKS(50));
        waited += 50;
    }
    int wait_ms = (int)((esp_timer_get_time() - t_w0) / 1000);
    ESP_LOGI(TAG, "session: frames=%d/%d up=%dms wait=%dms conn=%dms bytes=%u hwm=%u",
             sent, frames, up_ms, wait_ms, conn_ms, (unsigned)total, (unsigned)uxTaskGetStackHighWaterMark(NULL));

    int rc;
    if (s_stt_len > 0) {
        snprintf(out, out_len, "%s", s_stt);
        rc = XZ_OK;
    } else {
        rc = xzws_is_open() ? XZ_ERR_TIMEOUT : XZ_ERR_SEND;
    }

    xzopus_deinit();
    xzws_close();
    return rc;
}

/* ── D274：流式（边录边发）──────────────────────────────────────────────── */
static bool    s_str_open;
static int     s_str_gain = 1;
static int     s_str_peak;
static int     s_str_frames;
static size_t  s_str_bytes;
static int     s_str_conn_ms;
static int64_t s_str_tconn;

/* 与 xz_transcribe 里那段握手同构，只是单独抽出来给流式用（旧路径保持原样不动）。 */
static int xz_session_open(void)
{
    s_hello = false;
    s_stt_len = 0;
    s_stt[0] = 0;
    s_sess[0] = 0;

    if (!s_url[0] || !s_token[0]) {
        if (!xz_ota()) return XZ_ERR_OTA;
    }

    char mac[20], cid[40];
    mac_str(mac, sizeof(mac));
    client_id_str(cid, sizeof(cid));

    int64_t t_c0 = esp_timer_get_time();
    if (!xzws_open(s_url, s_token, mac, cid, XZ_UA, on_text, on_bin, on_close)) {
        xz_cache_clear();
        return XZ_ERR_WS;
    }
    s_str_conn_ms = (int)((esp_timer_get_time() - t_c0) / 1000);
    s_str_tconn = esp_timer_get_time();

    char hello[220];
    snprintf(hello, sizeof(hello),
             "{\"type\":\"hello\",\"version\":1,\"transport\":\"websocket\","
             "\"audio_params\":{\"format\":\"opus\",\"sample_rate\":%d,\"channels\":1,"
             "\"frame_duration\":%d}}", XZ_OPUS_SR, XZ_OPUS_FRAME_MS);
    xzws_send_text(hello);

    for (int i = 0; i < 40 && !s_hello && xzws_is_open(); i++) {
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    if (!s_hello) {
        ESP_LOGE(TAG, "stream hello timeout");
        xzws_close();
        return XZ_ERR_WS;
    }

    char msg[160];
    if (s_sess[0]) {
        snprintf(msg, sizeof(msg),
                 "{\"session_id\":\"%s\",\"type\":\"listen\",\"state\":\"start\",\"mode\":\"manual\"}",
                 s_sess);
    } else {
        snprintf(msg, sizeof(msg),
                 "{\"type\":\"listen\",\"state\":\"start\",\"mode\":\"manual\"}");
    }
    xzws_send_text(msg);

    if (!xzopus_init()) {
        xzws_close();
        return XZ_ERR_MEM;
    }
    return XZ_OK;
}

int xz_stream_begin(void)
{
    if (!s_en && !s_force) return XZ_ERR_OFF;
    if (!wifi_sta_has_ip()) return XZ_ERR_NET;
    if (s_str_open) return XZ_OK;

    int rc = xz_session_open();
    if (rc != XZ_OK) return rc;

    s_str_open = true;
    s_str_gain = 1;
    s_str_peak = 0;
    s_str_frames = 0;
    s_str_bytes = 0;
    ESP_LOGI(TAG, "stream: open conn=%dms int=%u lg=%u",
             s_str_conn_ms,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    return XZ_OK;
}

int xz_stream_feed(const int16_t *pcm, int samples)
{
    if (!s_str_open) return XZ_ERR_WS;
    if (!pcm || samples <= 0) return XZ_OK;
    if (samples > XZ_OPUS_SAMPLES) samples = XZ_OPUS_SAMPLES;

    /* 峰值归一：跟着历史最大峰值走，只降不升，中途不会忽大忽小；
       底噪级别（<900）不放大，免得把静音也拉起来。目标 12000 与整段路径一致。 */
    for (int i = 0; i < samples; i++) {
        int v = pcm[i] < 0 ? -pcm[i] : pcm[i];
        if (v > s_str_peak) s_str_peak = v;
    }
    int g = 1;
    if (s_str_peak >= 900) {
        g = 12000 / s_str_peak;
        if (g < 1) g = 1;
        if (g > 8) g = 8;
    }
    s_str_gain = g;

    static int16_t frame[XZ_OPUS_SAMPLES];
    for (int i = 0; i < XZ_OPUS_SAMPLES; i++) {
        int v = (i < samples) ? (int)pcm[i] * g : 0;
        if (v > 32767) v = 32767;
        else if (v < -32768) v = -32768;
        frame[i] = (int16_t)v;
    }

    uint8_t opus[400];
    int n = xzopus_encode(frame, opus, sizeof(opus));
    if (n <= 0) return XZ_OK;              /* 编码失败只丢这一帧，不判整段失败 */
    if (!xzws_send_bin(opus, n)) {
        ESP_LOGE(TAG, "stream send fail at frame %d", s_str_frames);
        xz_stream_abort();                 /* 断链就整段收摊，别留半开连接给回落路径 */
        return XZ_ERR_SEND;
    }
    s_str_frames++;
    s_str_bytes += (size_t)n;
    if ((s_str_frames & 31) == 0) vTaskDelay(1);
    return XZ_OK;
}

int  xz_stream_frames(void)   { return s_str_frames; }
bool xz_stream_is_open(void)  { return s_str_open; }

int xz_stream_end(char *out, int out_len)
{
    if (!s_str_open) {
        xzopus_deinit();
        return XZ_ERR_WS;
    }

    char msg[160];
    if (s_sess[0]) {
        snprintf(msg, sizeof(msg),
                 "{\"session_id\":\"%s\",\"type\":\"listen\",\"state\":\"stop\"}", s_sess);
    } else {
        snprintf(msg, sizeof(msg), "{\"type\":\"listen\",\"state\":\"stop\"}");
    }
    xzws_send_text(msg);

    int64_t t_w0 = esp_timer_get_time();
    int waited = 0;
    while (s_stt_len == 0 && xzws_is_open() && waited < 8000) {
        vTaskDelay(pdMS_TO_TICKS(50));
        waited += 50;
    }
    int wait_ms = (int)((esp_timer_get_time() - t_w0) / 1000);
    int span_ms = (int)((esp_timer_get_time() - s_str_tconn) / 1000);

    int rc;
    if (s_stt_len > 0) {
        snprintf(out, out_len, "%s", s_stt);
        rc = XZ_OK;
    } else {
        rc = xzws_is_open() ? XZ_ERR_TIMEOUT : XZ_ERR_SEND;
    }

    ESP_LOGI(TAG, "stream: frames=%d bytes=%u conn=%dms wait=%dms span=%dms gain=%d hwm=%u",
             s_str_frames, (unsigned)s_str_bytes, s_str_conn_ms, wait_ms, span_ms,
             s_str_gain, (unsigned)uxTaskGetStackHighWaterMark(NULL));

    xzopus_deinit();
    xzws_close();
    s_str_open = false;
    return rc;
}

void xz_stream_abort(void)
{
    if (!s_str_open) return;
    ESP_LOGW(TAG, "stream: abort after %d frames", s_str_frames);
    xzopus_deinit();
    xzws_close();
    s_str_open = false;
}

int xz_probe(char *out, int out_len)
{
    if (!wifi_sta_has_ip()) {
        snprintf(out, out_len, "无网络");
        return XZ_ERR_NET;
    }
    xz_cache_clear();
    bool ok = xz_ota();
    char code[16] = {0};
    const char *acp = strstr(s_ota_body, "\"activation\"");
    if (acp) jget(acp, "code", code, sizeof(code));
    snprintf(out, out_len, "ota=%d url_len=%d tok_len=%d code=%s",
             (int)ok, (int)strlen(s_url), (int)strlen(s_token), code[0] ? code : "-");
    return ok ? 0 : XZ_ERR_OTA;
}