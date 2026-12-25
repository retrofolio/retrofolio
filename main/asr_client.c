/**
 * @file asr_client.c
 * @brief 百度短语音识别客户端实现（#254）。详见 asr_client.h。
 *
 * 流程：读 Key/Secret →（必要时）换 access_token 并缓存 NVS → PCM base64
 * 组 JSON → POST server_api → cJSON 解析 err_no/result。HTTPS 走证书束校验。
 */
#include "asr_client.h"
#include "settings_store.h"
#include "wifi_sta.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdint.h>
#include "esp_log.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_mac.h"
#include "nvs_flash.h"
#include "esp_http_client.h"
#include "esp_timer.h"
#include "esp_crt_bundle.h"
#include "cJSON.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "asr";

#define ASR_TOKEN_URL   "https://aip.baidubce.com/oauth/2.0/token"
#define ASR_SERVER_URL  "https://vop.baidu.com/server_api"
#define ASR_DEV_PID     1537          /* 普通话输入法模型 */
#define ASR_SAMPLE_RATE 16000
#define ASR_UPLOAD_RATE 16000          /* D258：上行降采样后的采样率（省一半字节） */
#define ASR_HTTP_TIMEOUT_MS  15000
#define ASR_TOKEN_MARGIN_S   300      /* 过期前 5 分钟视为失效，提前刷新 */

#define NVS_NS   "asr"
#define KEY_TOKEN "token"
#define KEY_TSTART "tstart"           /* token 获取时刻（uptime 秒） */
#define KEY_TLIFE  "tlife"            /* expires_in 秒 */

#define ASR_KEY_LEN   48
#define ASR_TOKEN_LEN 512
#define RESP_BUF_LEN  4096

/* ── base64 编码（标准字母表，+ / 结尾补 =）─────────────────────────────── */

static const char B64_TABLE[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static size_t b64_encoded_len(size_t n)
{
    return ((n + 2) / 3) * 4 + 1;
}

static size_t b64_encode(const uint8_t *in, size_t n, char *out, size_t out_cap)
{
    size_t o = 0;
    for (size_t i = 0; i < n; i += 3) {
        uint32_t b0 = in[i];
        uint32_t b1 = (i + 1 < n) ? in[i + 1] : 0;
        uint32_t b2 = (i + 2 < n) ? in[i + 2] : 0;
        uint32_t triple = (b0 << 16) | (b1 << 8) | b2;
        char chunk[5];
        chunk[0] = B64_TABLE[(triple >> 18) & 0x3F];
        chunk[1] = B64_TABLE[(triple >> 12) & 0x3F];
        chunk[2] = (i + 1 < n) ? B64_TABLE[(triple >> 6) & 0x3F] : '=';
        chunk[3] = (i + 2 < n) ? B64_TABLE[triple & 0x3F] : '=';
        chunk[4] = '\0';
        if (o + 4 >= out_cap) break;
        memcpy(out + o, chunk, 4);
        o += 4;
    }
    out[o] = '\0';
    return o;
}

/* ── token 缓存（RAM 一级 + NVS 二级，按 uptime 判定过期，不依赖 NTP 对时）
 *
 * 关键约束（D237）：语音任务为省内部 RAM 把栈放在 PSRAM，而 PSRAM 栈的任务
 * 一旦写 flash（NVS commit）就会触发
 *   assert esp_task_stack_is_sane_cache_disabled()
 * 直接 PANIC 重启。因此 NVS 写只在“内部栈任务”里做；PSRAM 栈调用方只更新
 * RAM 缓存，本次开机内仍然省掉重复换 token。
 */

static char     s_ram_token[ASR_TOKEN_LEN];
static uint32_t s_ram_start;
static uint32_t s_ram_life;
static bool     s_ram_valid;

static uint32_t uptime_sec(void)
{
    return (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS / 1000);
}

/* 当前任务栈是否在 PSRAM（PSRAM 栈禁止写 flash）。 */
static bool stack_is_psram(void)
{
    void *sp = NULL;
#if defined(__XTENSA__)
    __asm__ volatile("mov %0, sp" : "=r"(sp));
#else
    sp = __builtin_frame_address(0);
#endif
    return sp != NULL && !esp_ptr_internal(sp);
}

static bool token_cache_valid(char *token, int token_len)
{
    uint32_t now = uptime_sec();
    if (s_ram_valid && s_ram_life > ASR_TOKEN_MARGIN_S &&
        (now - s_ram_start) < (s_ram_life - ASR_TOKEN_MARGIN_S) &&
        (int)strlen(s_ram_token) < token_len) {
        snprintf(token, token_len, "%s", s_ram_token);
        return true;
    }
    /* PSRAM 栈任务读 NVS 也会走 esp_flash_read → 关 cache → 断言崩溃，必须绕开。 */
    if (stack_is_psram()) return false;
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) return false;
    uint32_t start = 0, life = 0;
    bool ok = false;
    size_t req = 0;
    if (nvs_get_str(h, KEY_TOKEN, NULL, &req) == ESP_OK &&
        req < (size_t)token_len &&
        nvs_get_str(h, KEY_TOKEN, token, &req) == ESP_OK &&
        nvs_get_u32(h, KEY_TSTART, &start) == ESP_OK &&
        nvs_get_u32(h, KEY_TLIFE, &life) == ESP_OK) {
        if (life > ASR_TOKEN_MARGIN_S &&
            (now - start) < (life - ASR_TOKEN_MARGIN_S)) {
            ok = true;
        }
    }
    nvs_close(h);
    if (ok) {
        /* 命中 NVS 就顺手套进 RAM 缓存，后面不再碰 flash。 */
        snprintf(s_ram_token, sizeof(s_ram_token), "%s", token);
        s_ram_start = start;
        s_ram_life = life;
        s_ram_valid = true;
    }
    return ok;
}

static void token_cache_save(const char *token, uint32_t life)
{
    snprintf(s_ram_token, sizeof(s_ram_token), "%s", token);
    s_ram_start = uptime_sec();
    s_ram_life = life;
    s_ram_valid = true;

    if (stack_is_psram()) {
        ESP_LOGW(TAG, "token: stack in psram, keep in RAM only (skip nvs)");
        return;
    }
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_str(h, KEY_TOKEN, token);
    nvs_set_u32(h, KEY_TSTART, s_ram_start);
    nvs_set_u32(h, KEY_TLIFE, life);
    nvs_commit(h);
    nvs_close(h);
}

static void token_cache_clear(void)
{
    s_ram_valid = false;
    s_ram_token[0] = '\0';
    if (stack_is_psram()) {
        ESP_LOGW(TAG, "token: stack in psram, skip nvs erase");
        return;
    }
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_erase_key(h, KEY_TOKEN);
    nvs_erase_key(h, KEY_TSTART);
    nvs_erase_key(h, KEY_TLIFE);
    nvs_commit(h);
    nvs_close(h);
}

/* ── Key/Secret RAM 缓存 ──────────────────────────────────────────────────
 * 同理：settings_get_* 会 nvs_get_str → esp_flash_read，PSRAM 栈上调用即崩。
 * 由「内部栈」的调用方（主任务 / httpd 任务）预先 refresh 一次，录音任务只读
 * RAM 副本。
 */

static char s_akey[ASR_KEY_LEN];
static char s_asec[ASR_KEY_LEN];
static bool s_keys_loaded;

void asr_client_refresh_keys(void)
{
    if (stack_is_psram()) {
        ESP_LOGW(TAG, "refresh keys from psram stack refused");
        return;
    }
    s_akey[0] = '\0';
    s_asec[0] = '\0';
    settings_get_asr_key(s_akey, sizeof(s_akey));
    settings_get_asr_secret(s_asec, sizeof(s_asec));
    s_keys_loaded = true;
    ESP_LOGI(TAG, "keys refreshed: key=%d sec=%d",
             s_akey[0] ? 1 : 0, s_asec[0] ? 1 : 0);
}

static bool have_keys(void)
{
    if (!s_keys_loaded && !stack_is_psram()) asr_client_refresh_keys();
    return s_akey[0] && s_asec[0];
}

/* ── HTTP POST 封装 ──────────────────────────────────────────────────────── */

/* D259：这里曾试过把 client 按 url 缓存复用（省 0.5s TLS 握手），代价是一条 TLS
   会话常驻内部堆——本机内部堆只剩 19KB 量级，缓存后直接掉到 3.6KB，语音任务起不来，
   长按空格表现为「毫无反应」。故不缓存，每次请求自带 client、用完即清。 */

static int post_once(esp_http_client_handle_t cli, const char *body, const char *ctype,
                     char *resp, int resp_cap, int *out_status)
{
    esp_http_client_set_header(cli, "Content-Type", ctype);

    int64_t t0 = esp_timer_get_time();
    int ms_open = 0, ms_wr = 0, ms_hdr = 0, ms_rd = 0;
    esp_err_t err = esp_http_client_open(cli, body ? strlen(body) : 0);
    ms_open = (int)((esp_timer_get_time() - t0) / 1000);
    if (err != ESP_OK) {
        int eno = esp_http_client_get_errno(cli);
        ESP_LOGE(TAG, "open failed: %s errno=%d, int largest=%u", esp_err_to_name(err), eno,
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
        return err;
    }
    if (body) {
        int written = 0;
        int total = (int)strlen(body);
        while (written < total) {
            int w = esp_http_client_write(cli, body + written, total - written);
            if (w <= 0) break;
            written += w;
        }
        ms_wr = (int)((esp_timer_get_time() - t0) / 1000);
        if (written < total) {
            ESP_LOGW(TAG, "short write %d/%d", written, total);
            return ESP_FAIL;
        }
    }
    esp_http_client_fetch_headers(cli);
    int status = esp_http_client_get_status_code(cli);
    ms_hdr = (int)((esp_timer_get_time() - t0) / 1000);
    int o = 0;
    while (o < resp_cap - 1) {
        int n = esp_http_client_read(cli, resp + o, resp_cap - 1 - o);
        if (n <= 0) break;
        o += n;
    }
    resp[o] = '\0';
    ms_rd = (int)((esp_timer_get_time() - t0) / 1000);
    ESP_LOGI(TAG, "phase: open=%d wr=%d hdr=%d rd=%d (body %d B) status=%d",
             ms_open, ms_wr, ms_hdr, ms_rd, body ? (int)strlen(body) : 0, status);
    *out_status = status;
    return ESP_OK;
}

static int http_post(const char *url, const char *body, const char *ctype,
                     char *resp, int resp_cap)
{
    ESP_LOGI(TAG, "http post: %s, internal free=%u largest=%u, psram free=%u",
             url,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    /* D259：每次请求新建、用完立刻清，绝不常驻内部堆（见上面 post_once 前的说明）。 */
    esp_http_client_config_t cfg = {
        .url = url,
        .method = HTTP_METHOD_POST,
        .timeout_ms = ASR_HTTP_TIMEOUT_MS,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .buffer_size = 2048,
        .buffer_size_tx = 4096,
    };
    esp_http_client_handle_t cli = esp_http_client_init(&cfg);
    if (!cli) return -1;
    int status = 0;
    esp_err_t err = post_once(cli, body, ctype, resp, resp_cap, &status);
    esp_http_client_cleanup(cli);
    return (err == ESP_OK && status > 0) ? status : -1;
}

/* ── token 换取 ─────────────────────────────────────────────────────────── */

static bool fetch_token(const char *akey, const char *asec, char *token, int token_len)
{
    char body[256];
    snprintf(body, sizeof(body),
             "grant_type=client_credentials&client_id=%s&client_secret=%s",
             akey, asec);

    /* 4KB 响应缓冲放 PSRAM，避免压进语音任务栈（#259）。 */
    char *resp = (char *)heap_caps_malloc(RESP_BUF_LEN, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!resp) return false;
    int status = http_post(ASR_TOKEN_URL, body,
                           "application/x-www-form-urlencoded",
                           resp, RESP_BUF_LEN);
    if (status <= 0) {
        ESP_LOGW(TAG, "token http failed: status=%d", status);
        free(resp);
        return false;
    }

    cJSON *j = cJSON_Parse(resp);
    if (!j) {
        ESP_LOGW(TAG, "token resp parse failed: %.128s", resp);
        free(resp);
        return false;
    }
    cJSON *tok = cJSON_GetObjectItem(j, "access_token");
    cJSON *life = cJSON_GetObjectItem(j, "expires_in");
    bool ok = false;
    if (tok && tok->valuestring && tok->valuestring[0]) {
        uint32_t tlife = life ? (uint32_t)life->valuedouble : 2592000;
        strncpy(token, tok->valuestring, token_len - 1);
        token[token_len - 1] = '\0';
        token_cache_save(token, tlife);
        ok = true;
        ESP_LOGI(TAG, "token fetched, life=%u s", (unsigned)tlife);
    } else {
        ESP_LOGW(TAG, "token resp no access_token: %.128s", resp);
    }
    cJSON_Delete(j);
    free(resp);
    return ok;
}

static bool get_token(char *token, int token_len)
{
    if (token_cache_valid(token, token_len)) {
        ESP_LOGI(TAG, "token reused from cache");
        return true;
    }
    if (!have_keys()) return false;
    return fetch_token(s_akey, s_asec, token, token_len);
}

/* ── 对外接口 ────────────────────────────────────────────────────────────── */

bool asr_client_configured(void)
{
    return have_keys();
}

/* ── 录音预处理：掐首尾静音 + 峰值归一（D240）───────────────────────────
 * 百度短语音识别对「首尾长静音 + 整体电平偏低」很敏感：整段原样上传既慢
 * （base64 和上行体积随秒数线性涨），又会丢头字、给 3301(音频质量差)。
 * 这里在本地只做两件事，都是原地改缓冲（缓冲由调用方持有，识别完才 release）：
 *   1) 20ms 帧算 RMS，掐掉首尾静音，左右各留 150ms 余量；
 *   2) 有效段峰值不足 -6dBFS 就整体抬到 12000，增益上限 8 倍，峰值本来就
 *      够大则不动，避免把底噪放大成嘶声。 */
#define ASR_FRAME_MS     20
#define ASR_PAD_MS       150
#define ASR_SILENCE_RMS  250
#define ASR_SILENCE_MAX  4000
#define ASR_NORM_PEAK    12000
#define ASR_NORM_MIN_PEAK 600
#define ASR_MAX_GAIN     8
#define ASR_MAX_SEC      12
#define ASR_HIST_BINS    64
#define ASR_HIST_STEP    128

static int isqrt_int(uint32_t v)
{
    uint32_t r = 0, b = 1u << 30;
    while (b > v) b >>= 2;
    while (b) {
        if (v >= r + b) { v -= r + b; r = (r >> 1) + b; }
        else            { r >>= 1; }
        b >>= 2;
    }
    return (int)r;
}

static const int16_t *pcm_prepare(const int16_t *src, size_t n_samples,
                                  size_t *out_samples, int *out_gain,
                                  int *out_peak)
{
    int16_t *pcm = (int16_t *)src;
    size_t frame = (size_t)ASR_SAMPLE_RATE * ASR_FRAME_MS / 1000;
    size_t nframes = n_samples / frame;
    if (nframes == 0) {
        *out_samples = n_samples;
        *out_gain = 1;
        *out_peak = 0;
        return src;
    }

    /* D269：门限改成自适应噪声底。原来固定 250，而这台机器的本底噪声就在门限之上，
       结果「每一帧都算说话」——首尾静音一帧都不裁，3 秒静音也照样整段上传，
       百度再把噪声转成乱词（实测对着没人说话的房间录 3 秒，转出「成功之后会在
       七日内承受业障」，而我真正说的那句反而被淹在里面）。
       做法：先统计每帧 RMS 的直方图，取 20 分位当噪声底（说话多的片段里 20 分位
       仍然落在停顿上，比「取前 200ms」稳），门限 = 噪声底×2.2，下限 250、上限 4000。 */
    uint16_t hist[ASR_HIST_BINS];
    memset(hist, 0, sizeof(hist));
    for (size_t f = 0; f < nframes; f++) {
        int64_t acc = 0;
        const int16_t *p = pcm + f * frame;
        for (size_t i = 0; i < frame; i++) acc += (int32_t)p[i] * p[i];
        int rms = isqrt_int((uint32_t)(acc / (int64_t)frame));
        int bin = rms / ASR_HIST_STEP;
        if (bin >= ASR_HIST_BINS) bin = ASR_HIST_BINS - 1;
        hist[bin]++;
    }
    uint32_t want = (uint32_t)(nframes / 5);          /* 20 分位 */
    uint32_t acc_n = 0;
    int noise = 0;
    for (int b = 0; b < ASR_HIST_BINS; b++) {
        acc_n += hist[b];
        if (acc_n >= want) { noise = b * ASR_HIST_STEP + ASR_HIST_STEP / 2; break; }
    }
    int thr = noise * 22 / 10;
    if (thr < ASR_SILENCE_RMS) thr = ASR_SILENCE_RMS;
    if (thr > ASR_SILENCE_MAX) thr = ASR_SILENCE_MAX;

    size_t first = 0, last = 0;
    bool found = false;
    int run = 0;                                      /* 连续 2 帧过门限才算开口 */
    for (size_t f = 0; f < nframes; f++) {
        int64_t acc = 0;
        const int16_t *p = pcm + f * frame;
        for (size_t i = 0; i < frame; i++) acc += (int32_t)p[i] * p[i];
        int rms = isqrt_int((uint32_t)(acc / (int64_t)frame));
        if (rms >= thr) {
            if (++run >= 2 && !found) { first = (f >= 1) ? f - 1 : 0; found = true; }
            if (found) last = f;
        } else {
            run = 0;
        }
    }
    if (!found) { *out_samples = 0; *out_gain = 1; *out_peak = 0; return src; }

    size_t pad = (size_t)ASR_SAMPLE_RATE * ASR_PAD_MS / 1000;
    size_t start_i = (first * frame > pad) ? first * frame - pad : 0;
    size_t end_i = last * frame + frame + pad;
    if (end_i > n_samples) end_i = n_samples;

    /* 上限：一次别超过 ASR_MAX_SEC，噪声段偶尔被判成说话时不至于传十分钟。 */
    size_t cap = (size_t)ASR_SAMPLE_RATE * ASR_MAX_SEC;
    if (end_i - start_i > cap) end_i = start_i + cap;

    int peak = 0;
    for (size_t i = start_i; i < end_i; i++) {
        int v = pcm[i] < 0 ? -pcm[i] : pcm[i];
        if (v > peak) peak = v;
    }
    int gain = 1;
    /* 只有确实有信号才放大：峰值低于 600 基本是底噪，放大 8 倍只会把噪声喂给识别。 */
    if (peak >= ASR_NORM_MIN_PEAK && peak < ASR_NORM_PEAK) {
        gain = ASR_NORM_PEAK / peak;
        if (gain > ASR_MAX_GAIN) gain = ASR_MAX_GAIN;
        if (gain > 1) {
            for (size_t i = start_i; i < end_i; i++) {
                int32_t v = (int32_t)pcm[i] * gain;
                if (v > 32767) v = 32767;
                if (v < -32768) v = -32768;
                pcm[i] = (int16_t)v;
            }
        }
    }
    *out_samples = end_i - start_i;
    *out_gain = gain;
    *out_peak = peak;
    ESP_LOGI(TAG, "vad: noise=%d thr=%d frames=%u -> %.1fs", noise, thr,
             (unsigned)nframes, (double)(end_i - start_i) / ASR_SAMPLE_RATE);
    return src + start_i;
}

/* D272：把同一套 VAD + 归一开放给其它识别通道（小智 Opus 那条）。
   没有这一步，录音里一大半静音会照着 24kbps 原样推上去，服务端拿到的信噪比很低，
   识别质量明显不如百度那条（百度链路一直有这层预处理）。 */
const int16_t *asr_client_prepare(const int16_t *pcm, size_t bytes,
                                  size_t *out_bytes, int *out_peak, int *out_gain)
{
    if (out_bytes) *out_bytes = 0;
    if (out_peak) *out_peak = 0;
    if (out_gain) *out_gain = 1;
    if (!pcm || bytes < sizeof(int16_t)) return NULL;

    size_t n_samples = bytes / sizeof(int16_t);
    size_t use_samples = 0;
    int gain = 1, peak = 0;
    const int16_t *use = pcm_prepare(pcm, n_samples, &use_samples, &gain, &peak);
    if (use_samples == 0) return NULL;
    if (out_bytes) *out_bytes = use_samples * sizeof(int16_t);
    if (out_peak) *out_peak = peak;
    if (out_gain) *out_gain = gain;
    return use;
}

int asr_client_recognize(const int16_t *pcm, size_t bytes, char *out, int out_len)
{
    if (out && out_len > 0) out[0] = '\0';
    if (!pcm || bytes == 0) return ASR_ERR_EMPTY;

    if (!asr_client_configured()) return ASR_ERR_CONFIG;
    /* [D438b] 网络按需后可能已空闲断开：录完上传前临时抬网，2.5s 拿不到 IP 才报无网。 */
    if (!wifi_sta_has_ip()) wifi_sta_net_ensure(2500);
    if (!wifi_sta_has_ip()) return ASR_ERR_NETWORK;

    const int64_t t_local = esp_timer_get_time();

    char token[ASR_TOKEN_LEN];
    if (!get_token(token, sizeof(token))) return ASR_ERR_TOKEN;

    /* cuid：STA MAC，十六进制冒号分隔，≤60 字符。 */
    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    char cuid[20];
    snprintf(cuid, sizeof(cuid), "%02x%02x%02x%02x%02x%02x",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);

    /* D240：掐首尾静音 + 峰值归一后再上传。上行体积直接决定识别耗时，
       一段 8 秒里常有一半是静音，去掉能省掉近一半的 base64 与上传时间。 */
    size_t n_samples = bytes / sizeof(int16_t);
    size_t use_samples = 0;
    int gain = 1, peak = 0;
    const int16_t *use = pcm_prepare(pcm, n_samples, &use_samples, &gain, &peak);
    ESP_LOGI(TAG, "prep: %u -> %u samples (%.1f s), peak=%d gain=%dx",
             (unsigned)n_samples, (unsigned)use_samples,
             (double)use_samples / ASR_SAMPLE_RATE, peak, gain);
    if (use_samples == 0) return ASR_ERR_EMPTY;
    const size_t use_bytes = use_samples * sizeof(int16_t);

    /* PCM → base64（PSRAM）。D267：上行回到 16k。
       8k 只省一半字节，却把 4kHz 以上整个丢了——数字连读与专有名词掉得厉害
       （实测 "1234" 变 "134"、"北京" 变 "别说了算是"），准确率优先，这条路放弃。
       上行体积改从「减少浪费」和「提高带宽」两头想办法。 */
    const int16_t *up = use;
    const size_t up_bytes = use_bytes;

    size_t b64_cap = b64_encoded_len(up_bytes);
    char *b64 = (char *)heap_caps_malloc(b64_cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!b64) {
        ESP_LOGE(TAG, "b64 alloc failed: %u B", (unsigned)b64_cap);
        return ASR_ERR_HTTP;
    }
    b64_encode((const uint8_t *)up, up_bytes, b64, b64_cap);

    /* D266：请求体不再走 cJSON。cJSON_PrintUnformatted 处理 100KB 级的 "speech"
       字段时是按 256 字节一步反复 realloc 扩容的（几百次扩容 + 每次整体 memcpy，
       而且缓冲先在内部堆上），实测每次识别光这一步就要 ~1 秒。字段是固定的八个，
       直接按模板往 PSRAM 里一次性拼好，长度可算，零扩容。 */
    size_t body_cap = strlen(b64) + 320;
    char *body = (char *)heap_caps_malloc(body_cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (body) {
        snprintf(body, body_cap,
                 "{\"format\":\"pcm\",\"rate\":%d,\"channel\":1,\"cuid\":\"%s\","
                 "\"token\":\"%s\",\"dev_pid\":%d,\"len\":%d,\"speech\":\"%s\"}",
                 ASR_UPLOAD_RATE, cuid, token, ASR_DEV_PID, (int)up_bytes, b64);
    }
    free(b64);

    if (!body) {
        ESP_LOGE(TAG, "body build failed (%u B)", (unsigned)body_cap);
        return ASR_ERR_HTTP;
    }
    /* D266：本地准备（静音裁剪 + 降采样 + base64 + 组包）总耗时，用来确认
       「说完到开始上传」这段还有没有浪费。 */
    ESP_LOGI(TAG, "local prep %lld ms",
             (long long)((esp_timer_get_time() - t_local) / 1000));
    ESP_LOGI(TAG, "recognize: pcm=%u B -> up %u B @%dHz, json body=%u B, cuid=%s",
             (unsigned)bytes, (unsigned)up_bytes, ASR_UPLOAD_RATE,
             (unsigned)strlen(body), cuid);

    char *resp = (char *)heap_caps_malloc(RESP_BUF_LEN, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    int rc = ASR_ERR_HTTP;
    if (resp) {
        int64_t t0 = esp_timer_get_time();
        int status = http_post(ASR_SERVER_URL, body, "application/json",
                               resp, RESP_BUF_LEN);
        ESP_LOGI(TAG, "post done in %lld ms, status=%d",
                 (esp_timer_get_time() - t0) / 1000, status);
        free(body);
        if (status > 0) {
            cJSON *j = cJSON_Parse(resp);
            if (j) {
                cJSON *en = cJSON_GetObjectItem(j, "err_no");
                int err_no = en ? en->valueint : -999;
                if (err_no == 0) {
                    cJSON *r = cJSON_GetObjectItem(j, "result");
                    cJSON *s = r ? cJSON_GetArrayItem(r, 0) : NULL;
                    if (s && s->valuestring && s->valuestring[0]) {
                        strncpy(out, s->valuestring, out_len - 1);
                        out[out_len - 1] = '\0';
                        rc = ASR_OK;
                        ESP_LOGI(TAG, "asr ok: \"%s\"", out);
                    } else {
                        rc = ASR_ERR_EMPTY;
                        ESP_LOGW(TAG, "asr empty result");
                    }
                } else {
                    cJSON *em = cJSON_GetObjectItem(j, "err_msg");
                    ESP_LOGW(TAG, "asr err_no=%d msg=%.128s", err_no,
                             em && em->valuestring ? em->valuestring : "?");
                    /* token 失效类错误清缓存，下次重新换取。 */
                    /* 只有 token 真失效（110/111）才清缓存。3301/3303 是音频质量
                       问题，清 token 只会让下一次多花一次换取时间。 */
                    if (err_no == 110 || err_no == 111) {
                        token_cache_clear();
                    }
                    rc = ASR_ERR_RECOG;
                }
            } else {
                ESP_LOGW(TAG, "asr resp parse failed: %.128s", resp);
                rc = ASR_ERR_HTTP;
            }
            cJSON_Delete(j);
        } else {
            ESP_LOGW(TAG, "asr http failed: status=%d", status);
        }
        free(resp);
    } else {
        free(body);
    }
    return rc;
}

/* ── 上行带宽自检（D258）───────────────────────────────────────────────── */
int asr_client_bench(int kb)
{
    if (kb < 1 || kb > 400) return -1;
    size_t n = (size_t)kb * 1024;
    char *body = (char *)heap_caps_malloc(n + 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    char *resp = (char *)heap_caps_malloc(RESP_BUF_LEN, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!body || !resp) {
        free(body);
        free(resp);
        return -1;
    }
    memset(body, 'A', n);
    body[n] = '\0';
    ESP_LOGI(TAG, "bench: %d KB filler -> %s", kb, ASR_SERVER_URL);
    int st = http_post(ASR_SERVER_URL, body, "application/json", resp, RESP_BUF_LEN);
    free(body);
    free(resp);
    return st;
}