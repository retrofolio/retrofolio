#include "wifi_ap.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <errno.h>
#include <sys/socket.h>
#include <netdb.h>
#include <unistd.h>
#include "esp_timer.h"
#include "esp_log.h"
#include "esp_err.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "esp_wifi.h"
#include "esp_http_server.h"
#include "esp_tls.h"
#include "esp_crt_bundle.h"
#include "esp_attr.h"
#include "esp_vfs_fat.h"
#include "doc_store.h"
#include "wifi_sta.h"
#include "settings_store.h"
#include "fw_version.h"
#include "dict_sd.h"
#include "dict.h"
#include "ime_history.h"
#include "font_provider.h"
#include "app_dict.h"
#include "upload_progress.h"
#include "diag_log.h"
#include "ble_kb.h"
#include "ota_local.h"
#include "weather.h"
#include "app_todo.h"
#include "llm_client.h"
#include "todo_parse.h"
#include "battery.h"     /* D561：GET /bat 电量实时探针 */
#include "sd_card.h"     /* D564：/diag 直读 SD 挂载结论（次数/错误码/频率） */
#include "driver/usb_serial_jtag.h"   /* /bat 里读 USB 主机枚举判据 */
#include <time.h>
#include "mic_capture.h"
#include "asr_client.h"
#include "xz_client.h"
#include "xz_opus.h"
#include "freertos/idf_additions.h"
#include "oled_view.h"
#include "oled_game.h"
#include "oled_fx.h"
#include "display.h"
#include "render.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hid_kb.h"
#include "wallpaper.h"
#include <sys/stat.h>
#include <errno.h>
static const char *TAG = "wifi_ap";
#define AP_SSID   FW_PRODUCT
#define AP_IP     "192.168.4.1"
#define AP_CHANNEL 1/* 整篇文稿序列化缓冲：标题 + 换行 + 全部正文行（每码位最多 3 字节 UTF-8）； * 随行数放大，放 PSRAM BSS，不占内部 RAM。 */
#define EXPORT_TEXT_BUF (DOC_TITLE_CP * 3 + 1 + ED_LOG_LINES * (ED_MAX_CP * 3 + 1) + 16)/* httpd 逐篇链接预注册槽位；handler 数量有限，超出槽位的文稿走二维码导出。 */
#define WIFI_DOC_SLOTS 32/* 列表页 HTML 缓冲：8 条 ×（显示名 + 转义膨胀 + 标签）。 */
#define HTML_BUF 12288
static bool       s_started = false;
static bool       s_ready   = false;
static httpd_handle_t s_server = NULL;
EXT_RAM_BSS_ATTR static char s_text[EXPORT_TEXT_BUF];
/* D409：HTML 输出缓冲 6KB 原来占内部 RAM，Wi-Fi+BLE 同时起来后内部堆只剩 18KB、
   largest 块仅 10KB；放进 PSRAM BSS（与 s_text 同口径），内部 RAM 直接省 6KB。 */
EXT_RAM_BSS_ATTR static char s_html[HTML_BUF];
/* ── 手机端统一外观（D549）─────────────────────────────────────────────────
 * 纯黑白 + 直角 + 等宽小字标签，跟墨水屏本体一个调子；导出页与设置页共用。
 * 只写一份样式，避免两页视觉漂移。 */
static const char *const kUiCss =
    "<style>*{box-sizing:border-box}"
    "body{margin:0;background:#fff;color:#111;font:15px/1.6 -apple-system,BlinkMacSystemFont,"
    "\"PingFang SC\",\"Noto Sans CJK SC\",\"Microsoft YaHei\",sans-serif}"
    "header{display:flex;align-items:center;gap:12px;padding:24px 20px 18px;border-bottom:2px solid #111}"
    ".mark{width:40px;height:40px;background:#111;color:#fff;font:700 21px/40px ui-monospace,Menlo,monospace;text-align:center}"
    ".word{font:700 16px/1 ui-monospace,Menlo,monospace;letter-spacing:.24em}"
    ".sub{margin-top:6px;font:400 10px/1 ui-monospace,Menlo,monospace;letter-spacing:.2em;color:#888}"
    "main{max-width:640px;margin:0 auto;padding:0 20px 40px}"
    "h2{font:600 11px/1 ui-monospace,Menlo,monospace;letter-spacing:.22em;color:#888;margin:32px 0 10px;"
    "padding-bottom:8px;border-bottom:1px solid #e2e2e2}"
    ".st{font-size:13px;color:#555;margin:0 0 12px}"
    "ul.ap{list-style:none;margin:0 0 16px;padding:0;border:1px solid #e2e2e2}"
    "ul.ap li{border-bottom:1px solid #e2e2e2}ul.ap li:last-child{border-bottom:0}"
    "ul.ap a{display:flex;justify-content:space-between;gap:10px;padding:13px 14px;color:#111;text-decoration:none}"
    "ul.ap a:active{background:#f2f2f2}"
    ".rssi{font:400 11px/1 ui-monospace,Menlo,monospace;color:#999;white-space:nowrap;padding-top:2px}"
    "label{display:block;font:400 11px/1 ui-monospace,Menlo,monospace;letter-spacing:.12em;color:#888;margin:16px 0 6px}"
    "input{width:100%;padding:11px 12px;border:1px solid #111;background:#fff;color:#111;font:15px/1.4 inherit;border-radius:0}"
    "button{margin-top:20px;width:100%;padding:14px;border:0;background:#111;color:#fff;font:600 15px/1 inherit;letter-spacing:.08em}"
    "button:active{background:#333}"
    "a.card{display:flex;justify-content:space-between;align-items:center;border:1px solid #e2e2e2;"
    "padding:15px;margin-bottom:10px;text-decoration:none;color:#111}"
    "a.card b{font-weight:600}a.card span{font:400 11px/1 ui-monospace,Menlo,monospace;color:#999}"
    "ul.doc{list-style:none;margin:0;padding:0}"
    "ul.doc li{display:flex;gap:12px;align-items:center;padding:13px 0;border-bottom:1px solid #e2e2e2;line-height:1.4}"
    "ul.doc a{color:#111;text-decoration:none;flex:1;word-break:break-all}"
    "ul.doc a.dl{flex:0 0 auto;font:400 11px/1 ui-monospace,Menlo,monospace;letter-spacing:.1em;"
    "border:1px solid #111;padding:8px 10px}"
    "details{margin-top:6px;border:1px solid #e2e2e2;padding:14px}"
    "summary{font:400 12px/1 ui-monospace,Menlo,monospace;letter-spacing:.1em;color:#666}"
    "footer{padding:26px 20px 44px;text-align:center;font:400 10px/1.7 ui-monospace,Menlo,monospace;"
    "letter-spacing:.12em;color:#bbb}</style>";

/* 页头：R 方块 + RETROFOLIO 字标 + 副标题，<main> 由调用方接着写。 */
static const char *const kHdrOpen =
    "<header><div class=\"mark\">R</div><div><div class=\"word\">RETROFOLIO</div>"
    "<div class=\"sub\">E-INK TYPEWRITER</div></div></header><main>";

/* 页脚：版本 + 地址。 */
#define PAGE_FOOT "</main><footer>RETROFOLIO %s<br>192.168.4.1</footer></body></html>"

/* 把标题里的 HTML 特殊字符转义后追加到 out；多字节 UTF-8 字节原样拷贝。 */
static int append_escaped(const char *src, char *out, int out_len){
    int o = 0;
    for (const char *p = src;
 *p;
 p++) {
        const char *rep = NULL;
        switch (*p) {
        case '&': rep = "&amp;";
 break;
        case '<': rep = "&lt;";
  break;
        case '>': rep = "&gt;";
  break;
        case '"': rep = "&quot;";
 break;
        default:  break;
        }
        if (rep) {
            int rl = (int)strlen(rep);
            if (o + rl >= out_len) break;
            memcpy(out + o, rep, rl);
            o += rl;
        }
 else {
            if (o + 1 >= out_len) break;
            out[o++] = *p;
        }
    }
    out[o] = '\0';
    return o;
}
/* 列表页：每条文稿两个链接——查看(inline 显示) / 下载(attachment 落盘 .txt)。 */
/* POST /ota ：本地热点 OTA 上传固件镜像（裸 body，非 multipart）。 */
#define OTA_UPLOAD_BUF 4096
/* [D539] 跟随分区表：app 槽 0x3F0000 = 4032KB。旧值 3500KB 是 3.5MB 时代的槽大小，
   D538 扩槽后没跟着改，导致固件一旦超过 3,584,000 B 就会被这里以 400 拒收（只能串口烧）。
   改分区表时这个宏必须同步。 */
#define OTA_MAX_SIZE   (4032 * 1024)
static esp_err_t ota_upload_handler(httpd_req_t *req){
    wifi_sta_http_touch();          /* [D572] 大包传输期间要满速 */
    int content_len = req->content_len;
    if (content_len <= 0 || content_len > OTA_MAX_SIZE) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad image size");
        return ESP_FAIL;
    }
    esp_err_t err = ota_local_begin((size_t)content_len);
    if (err != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "ota begin failed");
        return ESP_FAIL;
    }
    upload_prog_begin("OTA升级中", content_len);
    /* [D479] 唯一故意留在内部 RAM 的上传缓冲：这 4KB 直接喂 esp_ota_write()，
       走的是写 Flash 的路径，一旦升级中途失败只能 USB 救砖，不值得为 4KB 冒这个险。
       其余上传/响应缓冲（词库、字体、壁纸、书籍、配置表单、各调试接口）已全部
       EXT_RAM_BSS_ATTR 迁到 PSRAM，合计回吐约 16.6KB 内部 RAM。 */
    static uint8_t ota_buf[OTA_UPLOAD_BUF];
    int remaining = content_len;
    bool ok = true;
    while (remaining > 0) {
        int want = remaining < OTA_UPLOAD_BUF ? remaining : OTA_UPLOAD_BUF;
        int n = httpd_req_recv(req, (char *)ota_buf, want);
        if (n <= 0) {
 ok = false;
 break;
 }
        err = ota_local_write(ota_buf, (size_t)n);
        if (err != ESP_OK) {
 ok = false;
 break;
 }
        remaining -= n;
        upload_prog_set_received((int)ota_local_received());
    }
    if (!ok) {
        ota_local_abort();
        upload_prog_finish(false);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "ota write failed");
        return ESP_FAIL;
    }
    err = ota_local_finish();
    if (err != ESP_OK) {
        upload_prog_finish(false);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "ota verify failed");
        return ESP_FAIL;
    }
    upload_prog_finish(true);
    int o = snprintf(s_html, sizeof(s_html),        "<!doctype html><html><head><meta charset=\"utf-8\">"        "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"        "<title>固件已更新</title></head><body>"        "<h2>固件已更新</h2>"        "<p>%d 字节，校验通过，设备即将重启…</p>"        "<p>若数秒后未自动重启，请手动断电重启。</p>"        "</body></html>", content_len);
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_send(req, s_html, o);
    /* 留时间把响应发回浏览器，再切槽软重启。 */
    vTaskDelay(pdMS_TO_TICKS(1500));
    ota_local_reboot_to_new();
    return ESP_OK;
}
/* GET /diag ：导出诊断包（系统信息 + 重启历史 + 运行日志）为 diag.txt。 */
static void diag_log_chunk(void *ctx, const char *line){
    httpd_req_t *req = (httpd_req_t *)ctx;
    httpd_resp_send_chunk(req, line, HTTPD_RESP_USE_STRLEN);
    httpd_resp_send_chunk(req, "\n", 1);
}

/* GET /dns?h=host&p=443 ：联网排障用——DNS 解析 + TCP 连接分步打印。
   用来分辨「解析不到」和「连不上/被拒」，ASR/天气连不通时先打这个。 */
static esp_err_t dns_handler(httpd_req_t *req)
{
    char qs[160] = {0};
    char host[96];
    int port = 443;
    snprintf(host, sizeof(host), "%s", "aip.baidubce.com");
    if (httpd_req_get_url_query_str(req, qs, sizeof(qs)) == ESP_OK) {
        char v[96];
        if (httpd_query_key_value(qs, "h", v, sizeof(v)) == ESP_OK && v[0]) {
            snprintf(host, sizeof(host), "%s", v);
        }
        if (httpd_query_key_value(qs, "p", v, sizeof(v)) == ESP_OK) port = atoi(v);
    }
    char out[640];
    int o = snprintf(out, sizeof(out), "host=%s port=%d\n", host, port);

    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo *res = NULL;
    int64_t t0 = esp_timer_get_time();
    int g = getaddrinfo(host, NULL, &hints, &res);
    int ms = (int)((esp_timer_get_time() - t0) / 1000);
    o += snprintf(out + o, sizeof(out) - o, "getaddrinfo=%d (%dms)\n", g, ms);
    if (g == 0 && res) {
        struct sockaddr_in sa;
        memcpy(&sa, res->ai_addr, sizeof(sa));
        sa.sin_port = htons(port);
        char ip[32];
        inet_ntoa_r(sa.sin_addr, ip, sizeof(ip));
        o += snprintf(out + o, sizeof(out) - o, "ip=%s\n", ip);
        int sk = socket(AF_INET, SOCK_STREAM, 0);
        if (sk < 0) {
            o += snprintf(out + o, sizeof(out) - o, "socket fail\n");
        } else {
            t0 = esp_timer_get_time();
            int rc = connect(sk, (struct sockaddr *)&sa, sizeof(sa));
            int eno = rc ? errno : 0;
            ms = (int)((esp_timer_get_time() - t0) / 1000);
            o += snprintf(out + o, sizeof(out) - o, "connect=%d errno=%d (%dms)\n", rc, eno, ms);
            close(sk);
        }
        freeaddrinfo(res);
    }
    /* tls=1：再做一次 esp_tls 握手，判断「TCP 通但 TLS 挂」。 */
    char tv[8] = {0};
    if (httpd_req_get_url_query_str(req, qs, sizeof(qs)) == ESP_OK) {
        httpd_query_key_value(qs, "tls", tv, sizeof(tv));
    }
    if (tv[0] == '1') {
        /* D541：原来只拉高不收回——/dns?tls=1 用过一次，之后每次 TLS 握手都在刷
           VERBOSE 日志，把 D240「关掉 TLS 详细日志别拖慢串口」的优化整个废掉。
           改成先存原等级、分支结束再恢复。 */
        esp_log_level_t old_mb  = esp_log_level_get("mbedtls");
        esp_log_level_t old_tls = esp_log_level_get("esp-tls");
        esp_log_level_set("mbedtls", ESP_LOG_VERBOSE);
        esp_log_level_set("esp-tls", ESP_LOG_VERBOSE);
        esp_tls_cfg_t tc = {
            .crt_bundle_attach = esp_crt_bundle_attach,
            .timeout_ms = 15000,
        };
        esp_tls_t *t = esp_tls_init();
        t0 = esp_timer_get_time();
        int rc = (t != NULL) ? esp_tls_conn_new_sync(host, strlen(host), port, &tc, t) : -99;
        ms = (int)((esp_timer_get_time() - t0) / 1000);
        o += snprintf(out + o, sizeof(out) - o, "tls=%d (%dms) hblk=%u\n", rc, ms,
                      (unsigned)esp_get_free_internal_heap_size());
        if (t) {
            esp_tls_conn_destroy(t);
        }
        /* D541：恢复 /dns?tls=1 临时拉高的日志等级。 */
        esp_log_level_set("mbedtls", old_mb);
        esp_log_level_set("esp-tls", old_tls);
    }
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    httpd_resp_sendstr(req, out);
    return ESP_OK;
}
/* D236：话筒 + ASR 自检。   GET /mictest?sec=3  → 同步录一段，回 samples/peak/rms（判硬件通不通）   GET /asrtest?sec=4  → 起一段录音并送百度识别（立刻返回 started）   GET /asrtest        → 查结果 "done=1 rc=0 text=..."        */
EXT_RAM_BSS_ATTR static char s_asrtest_buf[512];
static volatile int s_asrtest_done = 2;
   /* 0=跑着 1=成功 2=空闲/失败 */
static volatile int s_asrtest_busy = 0;
static void asrtest_task(void *arg){
    int sec = (int)(intptr_t)arg;
    char text[256];
    text[0] = '\0';
    int rc = -99;
    int16_t peak = 0;
    int rms = 0;
    size_t bytes = 0;
    ESP_LOGW(TAG, "asrtest: task start, sec=%d", sec);
    if (mic_capture_start(sec) != ESP_OK) {
        snprintf(s_asrtest_buf, sizeof(s_asrtest_buf), "mic start failed\n");
        s_asrtest_done = 2;
        s_asrtest_busy = 0;
        vTaskDeleteWithCaps(NULL);
        return;
    }
    int waited = 0;
    while (mic_capture_state() == MIC_STATE_RECORDING && waited < (sec + 3) * 1000) {
        vTaskDelay(pdMS_TO_TICKS(50));
        waited += 50;
    }
    const int16_t *pcm = NULL;
    mic_capture_levels(&peak, &rms);
    if (mic_capture_get_pcm(&pcm, &bytes) == ESP_OK && bytes > 0) {
        ESP_LOGW(TAG, "asrtest: recognize %u bytes", (unsigned)bytes);
        rc = asr_client_recognize(pcm, bytes, text, sizeof(text));
        ESP_LOGW(TAG, "asrtest: rc=%d", rc);
    }
    snprintf(s_asrtest_buf, sizeof(s_asrtest_buf),             "peak=%d rms=%d samples=%u rc=%d text=\"%s\"\n",             (int)peak, rms, (unsigned)(bytes / 2), rc, text);
    mic_capture_release();
    s_asrtest_done = (rc == ASR_OK) ? 1 : 2;
    s_asrtest_busy = 0;
    vTaskDeleteWithCaps(NULL);
}
static esp_err_t asrtest_handler(httpd_req_t *req){
    char qs[64] = {
0}
;
    char v[16];
    int sec = 0;
    if (httpd_req_get_url_query_str(req, qs, sizeof(qs)) == ESP_OK &&        httpd_query_key_value(qs, "sec", v, sizeof(v)) == ESP_OK) {
        int n = atoi(v);
        if (n >= 1 && n <= 10) sec = n;
    }
    if (sec == 0) {
                       /* 查结果 */
        char out[600];
        snprintf(out, sizeof(out), "done=%d busy=%d %s", s_asrtest_done,                 s_asrtest_busy, s_asrtest_buf);
        httpd_resp_set_type(req, "text/plain; charset=utf-8");
        httpd_resp_sendstr(req, out);
        return ESP_OK;
    }
    if (s_asrtest_busy) {
        httpd_resp_sendstr(req, "busy\n");
        return ESP_OK;
    }
    if (mic_capture_state() == MIC_STATE_RECORDING) {
        httpd_resp_sendstr(req, "busy: recording\n");
        return ESP_OK;
    }
    /* D237：录音任务栈在 PSRAM，不能读 NVS，先在此处（httpd 内部栈）预热。 */
    asr_client_refresh_keys();
    s_asrtest_buf[0] = '\0';
    s_asrtest_done = 2;
    s_asrtest_busy = 1;
    BaseType_t ok = xTaskCreateWithCaps(asrtest_task, "asrtest", 12288,                                       (void *)(intptr_t)sec, tskIDLE_PRIORITY + 2,                                       NULL, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    ESP_LOGW(TAG, "asrtest: enter sec=%d task=%s", sec, ok == pdPASS ? "ok" : "FAILED");
    if (ok != pdPASS) s_asrtest_busy = 0;
    httpd_resp_sendstr(req, ok == pdPASS ? "started\n" : "task create failed\n");
    return ESP_OK;
}
/* D272：小智通道自检。GET /xzs?sec=4 起一段录音送小智识别；GET /xzs 查结果。
   跟 /asrtest 一个套路，只是换了识别后端，用来对比同一句话两条链路的耗时与文字。 */
EXT_RAM_BSS_ATTR static char s_xzs_buf[512];
static volatile int s_xzs_done = 2;
static volatile int s_xzs_busy = 0;
/* D274：流式自检。POST 16k/16bit/单声道裸 PCM，按 60ms 实时节奏走 xz_stream_* 全套，
   松手只听 stt。用来在没有真人的情况下量流式链路的耗时与识别质量；GET /xzsp 取结果。 */
static uint8_t *s_xzsp_pcm = NULL;
static size_t s_xzsp_len = 0;
static volatile int s_xzsp_busy = 0, s_xzsp_done = 0;
EXT_RAM_BSS_ATTR static char s_xzsp_buf[384];
static void xzsp_task(void *arg){
    (void)arg;
    char text[256];
    text[0] = '\0';
    int rc = -99;
    int frames = 0;
    int64_t t0 = esp_timer_get_time();
    rc = xz_stream_begin();
    if (rc == 0) {
        const int fb = XZ_OPUS_SAMPLES * 2;
        int n = (int)(s_xzsp_len / fb);
        const int16_t *p = (const int16_t *)s_xzsp_pcm;
        for (int i = 0; i < n; i++) {
            rc = xz_stream_feed(p + (size_t)i * XZ_OPUS_SAMPLES, XZ_OPUS_SAMPLES);
            if (rc != 0) break;
            frames++;
            int64_t due = (int64_t)(i + 1) * XZ_OPUS_FRAME_MS * 1000;
            int64_t now = esp_timer_get_time() - t0;
            if (due > now) vTaskDelay(pdMS_TO_TICKS((uint32_t)((due - now) / 1000)));
        }
        int64_t fed = esp_timer_get_time();
        int e = xz_stream_end(text, sizeof(text));
        ESP_LOGW(TAG, "xzsp: frames=%d feed=%lldms end=%lldms rc=%d",
                 frames, (long long)((fed - t0) / 1000),
                 (long long)((esp_timer_get_time() - fed) / 1000), e);
        rc = e;
    }
    snprintf(s_xzsp_buf, sizeof(s_xzsp_buf), "rc=%d frames=%d total=%lldms text=\"%s\"\n",
             rc, frames, (long long)((esp_timer_get_time() - t0) / 1000), text);
    s_xzsp_done = (rc == 0) ? 1 : 2;
    s_xzsp_busy = 0;
    vTaskDeleteWithCaps(NULL);
}
static esp_err_t xzsp_post_handler(httpd_req_t *req){
    if (s_xzsp_busy) {
        return httpd_resp_send(req, "busy\n", HTTPD_RESP_USE_STRLEN);
    }
    const size_t cap = 320 * 1024;
    if (!s_xzsp_pcm) s_xzsp_pcm = heap_caps_malloc(cap, MALLOC_CAP_SPIRAM);
    if (!s_xzsp_pcm) {
        return httpd_resp_send(req, "nomem\n", HTTPD_RESP_USE_STRLEN);
    }
    size_t total = 0;
    int remaining = req->content_len;
    while (remaining > 0 && total < cap) {
        int room = (int)(cap - total);
        int n = httpd_req_recv(req, (char *)s_xzsp_pcm + total, (remaining < room) ? remaining : room);
        if (n <= 0) break;
        total += (size_t)n;
        remaining -= n;
    }
    xz_cfg_refresh();
    xz_force_enable(true);
    s_xzsp_len = total & ~1u;
    s_xzsp_done = 0;
    s_xzsp_buf[0] = '\0';
    s_xzsp_busy = 1;
    ESP_LOGW(TAG, "xzsp: got %u bytes", (unsigned)s_xzsp_len);
    TaskHandle_t th = NULL;
    if (xTaskCreateWithCaps(xzsp_task, "xzsp", 40960, NULL, 5, &th, MALLOC_CAP_SPIRAM) != pdPASS) {
        s_xzsp_busy = 0;
        s_xzsp_done = 2;
        snprintf(s_xzsp_buf, sizeof(s_xzsp_buf), "task fail\n");
    }
    return httpd_resp_send(req, "started\n", HTTPD_RESP_USE_STRLEN);
}
static esp_err_t xzsp_get_handler(httpd_req_t *req){
    char b[448];
    int n = snprintf(b, sizeof(b), "busy=%d done=%d %s", s_xzsp_busy, s_xzsp_done, s_xzsp_buf);
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    return httpd_resp_send(req, b, n);
}
static void xzs_task(void *arg){
    int sec = (int)(intptr_t)arg;
    char text[256];
    text[0] = '\0';
    int rc = -99;
    int16_t peak = 0;
    int rms = 0;
    size_t bytes = 0;
    ESP_LOGW(TAG, "xzs: task start, sec=%d", sec);
    if (mic_capture_start(sec) != ESP_OK) {
        snprintf(s_xzs_buf, sizeof(s_xzs_buf), "mic start failed\n");
        s_xzs_done = 2;
        s_xzs_busy = 0;
        vTaskDeleteWithCaps(NULL);
        return;
    }
    int waited = 0;
    while (mic_capture_state() == MIC_STATE_RECORDING && waited < (sec + 3) * 1000) {
        vTaskDelay(pdMS_TO_TICKS(50));
        waited += 50;
    }
    const int16_t *pcm = NULL;
    mic_capture_levels(&peak, &rms);
    if (mic_capture_get_pcm(&pcm, &bytes) == ESP_OK && bytes > 0) {
        ESP_LOGW(TAG, "xzs: transcribe %u bytes", (unsigned)bytes);
        rc = xz_transcribe(pcm, bytes, text, sizeof(text));
        ESP_LOGW(TAG, "xzs: rc=%d", rc);
    }
    snprintf(s_xzs_buf, sizeof(s_xzs_buf),
             "peak=%d rms=%d samples=%u rc=%d text=\"%s\"\n",
             (int)peak, rms, (unsigned)(bytes / 2), rc, text);
    mic_capture_release();
    s_xzs_done = (rc == 0) ? 1 : 2;
    s_xzs_busy = 0;
    vTaskDeleteWithCaps(NULL);
}
/* D272：远程切识别通道。GET /xzset?on=1 走小智、?on=0 走百度；不带参数只回报当前值。 */
static esp_err_t xzset_handler(httpd_req_t *req){
    char qs[64] = {0};
    char v[8];
    int cur = settings_get_xz() ? 1 : 0;
    if (httpd_req_get_url_query_str(req, qs, sizeof(qs)) == ESP_OK &&
        httpd_query_key_value(qs, "on", v, sizeof(v)) == ESP_OK) {
        cur = (atoi(v) != 0) ? 1 : 0;
        settings_set_xz((uint8_t)cur);
        xz_cfg_refresh();
        xz_cache_clear();
        ESP_LOGW(TAG, "xzset: channel -> %d", cur);
    }
    char out[64];
    snprintf(out, sizeof(out), "xz=%d (%s)\n", cur, cur ? "小智" : "百度");
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    httpd_resp_sendstr(req, out);
    return ESP_OK;
}
static esp_err_t xzs_handler(httpd_req_t *req){
    char qs[64] = {0};
    char v[16];
    int sec = 0;
    if (httpd_req_get_url_query_str(req, qs, sizeof(qs)) == ESP_OK && httpd_query_key_value(qs, "sec", v, sizeof(v)) == ESP_OK) {
        int n = atoi(v);
        if (n >= 1 && n <= 10) sec = n;
    }
    if (sec == 0) {
        char out[600];
        snprintf(out, sizeof(out), "done=%d busy=%d %s", s_xzs_done, s_xzs_busy, s_xzs_buf);
        httpd_resp_set_type(req, "text/plain; charset=utf-8");
        httpd_resp_sendstr(req, out);
        return ESP_OK;
    }
    if (s_xzs_busy) {
        httpd_resp_sendstr(req, "busy\n");
        return ESP_OK;
    }
    if (mic_capture_state() == MIC_STATE_RECORDING) {
        httpd_resp_sendstr(req, "busy: recording\n");
        return ESP_OK;
    }
    xz_cfg_refresh();
    xz_force_enable(true);
    s_xzs_buf[0] = '\0';
    s_xzs_done = 2;
    s_xzs_busy = 1;
    BaseType_t ok = xTaskCreateWithCaps(xzs_task, "xzs", 40960, (void *)(intptr_t)sec,
                                       tskIDLE_PRIORITY + 2, NULL, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    ESP_LOGW(TAG, "xzs: enter sec=%d task=%s", sec, ok == pdPASS ? "ok" : "FAILED");
    if (ok != pdPASS) s_xzs_busy = 0;
    httpd_resp_sendstr(req, ok == pdPASS ? "started\n" : "task create failed\n");
    return ESP_OK;
}
static esp_err_t mictest_handler(httpd_req_t *req){
    char qs[64] = {
0}
;
    int sec = 3;
    if (httpd_req_get_url_query_str(req, qs, sizeof(qs)) == ESP_OK) {
        char v[16];
        if (httpd_query_key_value(qs, "sec", v, sizeof(v)) == ESP_OK) {
            int n = atoi(v);
            if (n >= 1 && n <= 10) sec = n;
        }
    }
    if (mic_capture_state() == MIC_STATE_RECORDING) {
        httpd_resp_sendstr(req, "busy: recording\n");
        return ESP_OK;
    }
    char buf[160];
    if (mic_capture_start(sec) != ESP_OK) {
        httpd_resp_sendstr(req, "mic start failed (i2s not ready)\n");
        return ESP_OK;
    }
    int waited = 0;
    while (mic_capture_state() == MIC_STATE_RECORDING && waited < (sec + 3) * 1000) {
        vTaskDelay(pdMS_TO_TICKS(50));
        waited += 50;
    }
    int16_t peak = 0;
    int rms = 0;
    mic_capture_levels(&peak, &rms);
    const int16_t *pcm = NULL;
    size_t bytes = 0;
    mic_capture_get_pcm(&pcm, &bytes);
    snprintf(buf, sizeof(buf),             "state=%d waited=%dms samples=%u peak=%d rms=%d (threshold peak>=280 rms>=35)\n",             (int)mic_capture_state(), waited, (unsigned)(bytes / 2), (int)peak, rms);
    mic_capture_release();
    httpd_resp_set_type(req, "text/plain");
    httpd_resp_sendstr(req, buf);
    return ESP_OK;
}
static esp_err_t diag_handler(httpd_req_t *req){
    wifi_sta_http_touch();          /* [D572] */
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    httpd_resp_set_hdr(req, "Content-Disposition",                        "attachment; filename=\"diag.txt\"");
    char info[768];
    diag_sysinfo(info, sizeof(info));
    httpd_resp_send_chunk(req, info, HTTPD_RESP_USE_STRLEN);
    /* D233：SD 容量/剩余（大库分块上传时判断是不是写满了 / 卡写挂了）。 */
    {
        uint64_t tot = 0, fre = 0;
        char sdbuf[96];
        if (esp_vfs_fat_info("/sdcard", &tot, &fre) == ESP_OK) {
            snprintf(sdbuf, sizeof(sdbuf), "sd: total %llu MB, free %llu MB\n",                     (unsigned long long)(tot / (1024 * 1024)),                     (unsigned long long)(fre / (1024 * 1024)));
        }
 else {
            snprintf(sdbuf, sizeof(sdbuf), "sd: info unavailable\n");
        }
        httpd_resp_send_chunk(req, sdbuf, HTTPD_RESP_USE_STRLEN);
        /* [D564] 挂载结论。原来只有 "sd: info unavailable" 一行，分不清是
           "从来没挂上"、"挂在第几轮"、"卡在哪个错误码"，只能靠猜。
           这里直接输出：结论 / 试了几轮 / 最后一轮错误码 / 最后一轮 SPICLK。 */
        {
            int sd_tries = 0, sd_err = 0, sd_freq = 0;
            int sd_st = sd_card_mount_diag(&sd_tries, &sd_err, &sd_freq);
            if (sd_st == 0) {
                snprintf(sdbuf, sizeof(sdbuf), "sd_mount: (no record)\n");
            } else {
                snprintf(sdbuf, sizeof(sdbuf),
                         "sd_mount: %s tries=%d err=0x%x freq=%dkHz\n",
                         (sd_st > 0) ? "OK" : "FAIL",
                         sd_tries, (unsigned)sd_err, sd_freq);
            }
            httpd_resp_send_chunk(req, sdbuf, HTTPD_RESP_USE_STRLEN);
        }
    }
    /* D454：ime 扩容词库与写作页字库 bundle 的落点状态。
       2 号机"开机提示 SD 卡不可用"那次，人在屏幕前、我在网络这一头，两边都只能看到
       "sd: total 14902 MB"这一行，看不出到底是卡没挂、词库缺、还是字库缺。
       这一行把"哪个文件、什么结论"直接写出来，省掉一轮重启观察。 */
    {
        char st[224];
        snprintf(st, sizeof(st), "ime: %s (cn=%d en=%d jp=%d)\n",
                 sd_dict_fallback_reason(), sd_dict_cn_count(), sd_dict_en_count(),
                 sd_dict_jp_count());
        httpd_resp_send_chunk(req, st, HTTPD_RESP_USE_STRLEN);
        snprintf(st, sizeof(st), "font: %s fam=%u sz=%u %s\n",
                 font_provider_bundle_state(),
                 (unsigned)font_provider_family(), (unsigned)font_provider_size(),
                 font_provider_bundle_path());
        httpd_resp_send_chunk(req, st, HTTPD_RESP_USE_STRLEN);
    }
    /* [D569] 丢键诊断。缺字母时抓这一行就能分流：
       key 不涨 = 报告没到（键盘/链路）；dup 在涨且间隔 <150ms = 快速连击的
       释放报告丢了、被去重逻辑吞掉；qmax 顶到 16 = 队列满、一定丢过键。 */
    {
        char kb[512];
        hid_kb_stat_text(kb, sizeof(kb));
        httpd_resp_send_chunk(req, kb, HTTPD_RESP_USE_STRLEN);
        /* [D570] BLE 组件内部的三段计数：通知份数 / 解析出的按下数 / 队列丢弃数。 */
        unsigned brx = 0, bdn = 0, bup = 0, bqd = 0;
        ble_kb_stats(&brx, &bdn, &bup, &bqd);
        char bb[160];
        snprintf(bb, sizeof(bb), "ble: rx=%u down=%u up=%u qdrop=%u\n",
                 brx, bdn, bup, bqd);
        httpd_resp_send_chunk(req, bb, HTTPD_RESP_USE_STRLEN);
        /* [D571] 解析层吞键细分。ro>0 且 rokey 与现场缺字数对得上，就是 ErrorRollOver
           整份丢弃（快速连打相邻键时键盘常报这个）；dup 很大说明键盘在发保持报告或
           去重误杀；lBad>0 说明有报告长度不认识被整份跳过。 */
        unsigned ro = 0, rok = 0, dup = 0, lbad = 0, l2 = 0, l7 = 0, l8 = 0, l11 = 0;
        ble_kb_stats2(&ro, &rok, &dup, &lbad, &l2, &l7, &l8, &l11);
        snprintf(bb, sizeof(bb),
                 "ble2: ro=%u rokey=%u dup=%u lBad=%u len2=%u len7=%u len8=%u len11=%u\n",
                 ro, rok, dup, lbad, l2, l7, l8, l11);
        httpd_resp_send_chunk(req, bb, HTTPD_RESP_USE_STRLEN);
        {
            char rh[96];
            int rn = ble_kb_rollover_raw(rh, sizeof(rh));
            char rb[128];
            snprintf(rb, sizeof(rb), "ro_raw: %s\n", rn > 0 ? rh : "(none)");
            httpd_resp_send_chunk(req, rb, HTTPD_RESP_USE_STRLEN);
        }
        /* [D577] 实际连接间隔。请求 15ms 不代表落地 15ms，键盘可以回自己的口径；
           缺字母若还出现，先看这个数——>20ms 就说明没协商下来。 */
        {
            char ib[64];
            snprintf(ib, sizeof(ib), "ble3: itvl=%ums\n", ble_kb_conn_itvl_ms());
            httpd_resp_send_chunk(req, ib, HTTPD_RESP_USE_STRLEN);
        }
        /* [D578] 空格三段计数：recv=输入法收到空格 / commit=真提交了候选 /
           block=候选为空被挡 / other=英文补全或联想分支。 */
        {
            uint32_t sr = 0, sc = 0, sb = 0, so = 0, sd = 0;
            ui_ime_space_stats(&sr, &sc, &sb, &so, &sd);
            char sbuf[96];
            snprintf(sbuf, sizeof(sbuf), "ime_sp: recv=%u commit=%u block=%u other=%u dup=%u\n",
                     (unsigned)sr, (unsigned)sc, (unsigned)sb, (unsigned)so, (unsigned)sd);
            httpd_resp_send_chunk(req, sbuf, HTTPD_RESP_USE_STRLEN);
        }
    }
    diag_boot_rec_t recs[DIAG_BOOT_MAX];
    int n = diag_boot_history(recs, DIAG_BOOT_MAX);
    httpd_resp_send_chunk(req, "\n== Restart history ==\n", HTTPD_RESP_USE_STRLEN);
    if (n == 0) {
        httpd_resp_send_chunk(req, "(none)\n", HTTPD_RESP_USE_STRLEN);
    }
 else {
        char line[128];
        for (int i = 0;
 i < n;
 i++) {
            snprintf(line, sizeof(line),                     "#%d  %s  b%u  uptime %lus  heap free %u / largest %u\n",                     i + 1, diag_reset_name(recs[i].reset_reason),                     recs[i].fw_build, recs[i].uptime_ms / 1000u,                     (unsigned)recs[i].heap_free, (unsigned)recs[i].heap_largest);
            httpd_resp_send_chunk(req, line, HTTPD_RESP_USE_STRLEN);
        }
    }
    httpd_resp_send_chunk(req, "\n== Crumbs (newest first) ==\n", HTTPD_RESP_USE_STRLEN);
    {
        int cn = diag_crumb_count();
        if (cn == 0) {
            httpd_resp_send_chunk(req, "(none)\n", HTTPD_RESP_USE_STRLEN);
        }
 else {
            for (int ci = 0;
 ci < DIAG_CRUMB_MAX;
 ci++) {
                const char *c = diag_crumb_at(ci);
                if (!c) continue;
                char cb[64];
                snprintf(cb, sizeof(cb), "%2d  %s\n", ci, c);
                httpd_resp_send_chunk(req, cb, HTTPD_RESP_USE_STRLEN);
            }
        }
    }
    httpd_resp_send_chunk(req, "\n== Runtime log ==\n", HTTPD_RESP_USE_STRLEN);
    diag_log_dump(diag_log_chunk, req);
    httpd_resp_send_chunk(req, NULL, 0);
   /* 结束 chunked 传输 */
    return ESP_OK;
}
static esp_err_t list_handler(httpd_req_t *req){
    int cnt = doc_store_count();
    int o = 0;
    o += snprintf(s_html + o, sizeof(s_html) - o,
        "<!doctype html><html lang=\"zh\"><head><meta charset=\"utf-8\">"
        "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
        "<title>RETROFOLIO · 文稿</title>");
    o += snprintf(s_html + o, sizeof(s_html) - o, "%s", kUiCss);
    o += snprintf(s_html + o, sizeof(s_html) - o, "</head><body>%s", kHdrOpen);
    o += snprintf(s_html + o, sizeof(s_html) - o, "<h2>文稿 · %d</h2>", cnt);

    if (cnt > 0) {
        o += snprintf(s_html + o, sizeof(s_html) - o, "<ul class=\"doc\">");
        for (int i = 0; i < cnt; i++) {
            char name[9 + DOC_TITLE_CP * 3 + 1];
            doc_store_display_name(i, name, sizeof(name));
            /* D541：链接带文稿 id 而非数组下标，删掉前面一篇后旧链接不会串稿。 */
            const doc_meta_t *m = doc_store_get(i);
            unsigned long did = m ? (unsigned long)m->id : (unsigned long)(i + 1);
            o += snprintf(s_html + o, sizeof(s_html) - o, "<li><a href=\"/dl?id=%lu\">", did);
            o += append_escaped(name, s_html + o, sizeof(s_html) - o);
            o += snprintf(s_html + o, sizeof(s_html) - o,
                          "</a><a class=\"dl\" href=\"/file?id=%lu\">下载</a></li>\n", did);
            if (o >= (int)sizeof(s_html) - 300) break;
        }
        o += snprintf(s_html + o, sizeof(s_html) - o, "</ul>");
    } else {
        o += snprintf(s_html + o, sizeof(s_html) - o,
                      "<p class=\"st\">这台设备上还没有文稿。</p>");
    }

    /* 导出页只放文稿 + 一个设置入口；固件升级与诊断日志都挪到 /setup。 */
    o += snprintf(s_html + o, sizeof(s_html) - o,
        "<p style=\"height:22px\"></p>"
        "<a class=\"card\" href=\"/setup\"><b>设备设置</b><span>Wi-Fi · 密钥 · 固件 ›</span></a>");
    o += snprintf(s_html + o, sizeof(s_html) - o, PAGE_FOOT, FW_VERSION_STR);
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_send(req, s_html, HTTPD_RESP_USE_STRLEN);
    ESP_LOGI(TAG, "list page: %d doc(s), %d bytes", cnt, o);
    return ESP_OK;
}
/* 发送指定文稿：disposition=inline 浏览器直接查看；attachment 作为 .txt 下载落盘。 */
static esp_err_t send_doc(httpd_req_t *req, int idx, const char *disposition){
    int n = doc_store_export_utf8(idx, s_text, sizeof(s_text));
    if (n <= 0) {
        httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "doc not found");
        return ESP_FAIL;
    }
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    if (strcmp(disposition, "attachment") == 0) {
        char hdr[64];
        /* D541：文件名用文稿 id，不再用数组下标（下标会随删除漂移）。 */
        const doc_meta_t *m = doc_store_get(idx);
        unsigned long did = m ? (unsigned long)m->id : (unsigned long)(idx + 1);
        snprintf(hdr, sizeof(hdr), "attachment; filename=\"doc_%lu.txt\"", did);
        httpd_resp_set_hdr(req, "Content-Disposition", hdr);
    }
    else {
        httpd_resp_set_hdr(req, "Content-Disposition", "inline");
    }
    httpd_resp_send(req, s_text, n);
    ESP_LOGI(TAG, "%s doc idx=%d: %d bytes", disposition, idx, n);
    return ESP_OK;
}

/* D541：从 ?id=<文稿 id> 找数组下标。找不到返回 -1。
   用 id 而不是下标，是因为删掉前面一篇后下标会整体前移，浏览器里的旧链接
   会指向另一篇稿子——这个坑在 /dl/0 时代是真实存在的。 */
static int doc_idx_from_query(httpd_req_t *req){
    char qs[48], v[12];
    if (httpd_req_get_url_query_str(req, qs, sizeof(qs)) != ESP_OK) return -1;
    if (httpd_query_key_value(qs, "id", v, sizeof(v)) != ESP_OK) return -1;
    char *endp = NULL;
    unsigned long id = strtoul(v, &endp, 10);
    if (endp == v || id == 0) return -1;
    int cnt = doc_store_count();
    for (int i = 0; i < cnt; i++) {
        const doc_meta_t *m = doc_store_get(i);
        if (m && m->id == (uint32_t)id) return i;
    }
    return -1;
}

/* GET /dl?id=<id> ：浏览器内查看纯文本。 */
static esp_err_t dl_handler(httpd_req_t *req){
    int idx = doc_idx_from_query(req);
    if (idx < 0) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad id");
        return ESP_FAIL;
    }
    return send_doc(req, idx, "inline");
}

/* GET /file?id=<id> ：作为 .txt 附件下载落盘。 */
static esp_err_t file_handler(httpd_req_t *req){
    int idx = doc_idx_from_query(req);
    if (idx < 0) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad id");
        return ESP_FAIL;
    }
    return send_doc(req, idx, "attachment");
}
/* ── 语音 ASR 凭证填写页（#252）──────────────────────────────────────────── * 手机/电脑连热点后访问 /asr，在网页表单粘贴 API Key / Secret Key； * POST 回设备写入 NVS。页面只显示“已填写/未填写”，不回显明文。 */
#define ASR_FIELD_LEN 48/* 百分号解码：%XX → 字节，'+' → 空格；原地安全解码到 out。 */
static int form_url_decode(const char *src, char *out, int out_len){    int o = 0;    for (const char *p = src; *p && o + 1 < out_len; p++) {        char c = *p;        if (c == '+') {            out[o++] = ' ';        } else if (c == '%' && p[1] && p[2]) {            int hi = (p[1] >= '0' && p[1] <= '9') ? p[1] - '0' :                     (p[1] >= 'a' && p[1] <= 'f') ? p[1] - 'a' + 10 :                     (p[1] >= 'A' && p[1] <= 'F') ? p[1] - 'A' + 10 : -1;            int lo = (p[2] >= '0' && p[2] <= '9') ? p[2] - '0' :                     (p[2] >= 'a' && p[2] <= 'f') ? p[2] - 'a' + 10 :                     (p[2] >= 'A' && p[2] <= 'F') ? p[2] - 'A' + 10 : -1;            if (hi >= 0 && lo >= 0) {                out[o++] = (char)((hi << 4) | lo);                p += 2;            } else {                out[o++] = c;            }        } else {            out[o++] = c;        }    }    out[o] = '\0';    return o;}

/* 从 urlencoded body 中取命名字段，解码到 out；未找到置空串。 */
static void form_field(const char *body, const char *name, char *out, int out_len){    out[0] = '\0';    size_t nlen = strlen(name);    const char *p = body;    while (*p) {        if ((p == body || p[-1] == '&') && strncmp(p, name, nlen) == 0 && p[nlen] == '=') {            const char *v = p + nlen + 1;            const char *e = strchr(v, '&');            int vlen = e ? (int)(e - v) : (int)strlen(v);            char raw[240];   /* #416：要装下 96 字节的模型列表 / 接口地址 */            if (vlen >= (int)sizeof(raw)) vlen = sizeof(raw) - 1;            memcpy(raw, v, vlen);            raw[vlen] = '\0';            form_url_decode(raw, out, out_len);            return;        }        p++;    }}

static esp_err_t asr_form_handler(httpd_req_t *req){    char akey[ASR_FIELD_LEN], asec[ASR_FIELD_LEN];    bool has_key = settings_get_asr_key(akey, sizeof(akey));    bool has_sec = settings_get_asr_secret(asec, sizeof(asec));    int o = 0;    o += snprintf(s_html + o, sizeof(s_html) - o,        "<!doctype html><html><head><meta charset=\"utf-8\">"        "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"        "<title>语音凭证</title></head><body>"        "<h2>语音输入凭证</h2>""<p style=\"color:#666\">语音识别固定走小智直连，一般不需要填这两栏；留空即按小智识别。下列仅作百度兜底备份。</p>"        "<p>API Key：%s<br>Secret Key：%s</p>"        "<form method=\"POST\" action=\"/asr\">"        "<p>API Key<br><input name=\"akey\" maxlength=\"48\" style=\"width:90%%\"></p>"        "<p>Secret Key<br><input name=\"asec\" maxlength=\"48\" style=\"width:90%%\"></p>"        "<p><button type=\"submit\">保存</button></p>"        "</form><p><a href=\"/\">返回文稿导出</a></p></body></html>",        has_key ? "已填写" : "未填写",        has_sec ? "已填写" : "未填写");    httpd_resp_set_type(req, "text/html; charset=utf-8");    httpd_resp_send(req, s_html, HTTPD_RESP_USE_STRLEN);    ESP_LOGI(TAG, "asr form page: key=%d sec=%d", has_key, has_sec);    return ESP_OK;}

static esp_err_t asr_post_handler(httpd_req_t *req){    char body[512];    int total = 0;    int remaining = req->content_len;    while (remaining > 0) {        int n = httpd_req_recv(req, body + total,                               (remaining < (int)sizeof(body) - 1 - total)                                   ? remaining : (int)sizeof(body) - 1 - total);        if (n <= 0) break;        total += n;        remaining -= n;    }    body[total] = '\0';    char k[ASR_FIELD_LEN], s[ASR_FIELD_LEN];    form_field(body, "akey", k, sizeof(k));    form_field(body, "asec", s, sizeof(s));    settings_set_asr_key(k);    settings_set_asr_secret(s);    asr_client_refresh_keys();    int o = snprintf(s_html, sizeof(s_html),        "<!doctype html><html><head><meta charset=\"utf-8\">"        "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"        "<title>已保存</title></head><body>"        "<h2>凭证已保存</h2>"        "<p><a href=\"/asr\">返回修改</a> &nbsp; <a href=\"/\">文稿导出</a></p>"        "</body></html>");    httpd_resp_set_type(req, "text/html; charset=utf-8");    httpd_resp_send(req, s_html, o);    ESP_LOGI(TAG, "asr credentials posted: key=%d sec=%d", k[0] ? 1 : 0, s[0] ? 1 : 0);    return ESP_OK;}

/* ── 综合密钥配置页（#416）──────────────────────────────────────────────── * 手机/电脑连热点后访问 /cfg：大模型 3 家 + 和风天气 + 语音 ASR 一次填完。 * 规则：key 框留空 = 保持原值（页面不回显明文）；填 - = 清空。 * url / 模型名不是秘密，回显当前值方便改。 *//* key 留空不改、填 - 清空；其它按原样替换。 */
static const char *key_rule(const char *in, const char *old, char *scratch, int cap){    if (!in || !*in) {        return old;                        /* 留空：不改 */    }    if (in[0] == '-' && in[1] == '\0') {        return "";                         /* 单横线：清空 */    }    snprintf(scratch, (size_t)cap, "%s", in);    return scratch;}

static esp_err_t cfg_form_handler(httpd_req_t *req){    char u[96], k[80], m[96], a[96];    char wkey[96], whost[96], wcity[96];    char ak[48], as[48];    int o = snprintf(s_html, sizeof(s_html),        "<!doctype html><html lang=\"zh\"><head><meta charset=\"utf-8\">"        "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"        "<title>RETROFOLIO · 密钥</title>");    o += snprintf(s_html + o, sizeof(s_html) - o, "%s", kUiCss);    o += snprintf(s_html + o, sizeof(s_html) - o, "</head><body>%s", kHdrOpen);    o += snprintf(s_html + o, sizeof(s_html) - o,        "<h2>密钥</h2>"        "<p class=\"st\">Key 留空表示不改，填一个 - 表示清空。</p>"        "<form method=\"POST\" action=\"/cfg\">");    static const char *const prov[3] = { "智谱", "硅基流动", "备用" };    for (int i = 0; i < SET_LLM_PROV_N && o < (int)sizeof(s_html) - 1400; i++) {        settings_get_llm(i, u, sizeof(u), k, sizeof(k), m, sizeof(m), a, sizeof(a));        o += snprintf(s_html + o, sizeof(s_html) - o,            "<h2>大模型 %d · %s%s</h2>"            "<label>接口地址</label><input name=\"u%d\" maxlength=\"95\" value=\"%s\">"            "<label>API Key</label><input name=\"k%d\" maxlength=\"79\" placeholder=\"%s\">"            "<label>模型</label><input name=\"m%d\" maxlength=\"95\" value=\"%s\">",            i + 1, prov[i], k[0] ? " · 已填" : " · 未填",            i + 1, u,            i + 1, k[0] ? "已填，留空不改" : "尚未填写",            i + 1, m);        if (i == 0) {            o += snprintf(s_html + o, sizeof(s_html) - o,                "<label>备用模型（逗号分隔）</label><input name=\"a1\" maxlength=\"95\" value=\"%s\">", a);        }    }    settings_get_wx(wkey, sizeof(wkey), whost, sizeof(whost), wcity, sizeof(wcity));    o += snprintf(s_html + o, sizeof(s_html) - o,        "<h2>和风天气</h2>"        "<label>API Key</label><input name=\"wk\" maxlength=\"63\" placeholder=\"%s\">"        "<label>API Host</label><input name=\"wh\" maxlength=\"95\" value=\"%s\">"        "<label>城市 LocationID</label><input name=\"wc\" maxlength=\"15\" value=\"%s\">",        wkey[0] ? "已填，留空不改" : "尚未填写", whost, wcity);    bool has_key = settings_get_asr_key(ak, sizeof(ak));    bool has_sec = settings_get_asr_secret(as, sizeof(as));    o += snprintf(s_html + o, sizeof(s_html) - o,        "<h2>语音识别兜底（百度，通常不用填）</h2>"        "<label>API Key</label><input name=\"ak\" maxlength=\"47\" placeholder=\"%s\">"        "<label>Secret Key</label><input name=\"as\" maxlength=\"47\" placeholder=\"%s\">",        has_key ? "已填，留空不改" : "尚未填写",        has_sec ? "已填，留空不改" : "尚未填写");    o += snprintf(s_html + o, sizeof(s_html) - o,        "<button>保存全部</button></form>"        "<p style=\"height:18px\"></p>"        "<a class=\"card\" href=\"/setup\"><b>设备设置</b><span>Wi-Fi · 文件 ›</span></a>");    o += snprintf(s_html + o, sizeof(s_html) - o, PAGE_FOOT, FW_VERSION_STR);    httpd_resp_set_type(req, "text/html; charset=utf-8");    httpd_resp_send(req, s_html, o);    ESP_LOGI(TAG, "cfg form page");    return ESP_OK;}

static esp_err_t cfg_post_handler(httpd_req_t *req){    EXT_RAM_BSS_ATTR static char body[2048];    int total = 0;    int remaining = req->content_len;    while (remaining > 0 && total < (int)sizeof(body) - 1) {        int room = (int)sizeof(body) - 1 - total;        int n = httpd_req_recv(req, body + total, (remaining < room) ? remaining : room);        if (n <= 0) break;        total += n;        remaining -= n;    }    body[total] = '\0';    static char nu[96], nk[80], nm[96], na[96], scratch[128];    for (int i = 0; i < SET_LLM_PROV_N; i++) {        char ou[96], ok[80], om[96], oa[96];        settings_get_llm(i, ou, sizeof(ou), ok, sizeof(ok), om, sizeof(om), oa, sizeof(oa));        char fn[8];        snprintf(fn, sizeof(fn), "u%d", i + 1);        form_field(body, fn, nu, sizeof(nu));        snprintf(fn, sizeof(fn), "m%d", i + 1);        form_field(body, fn, nm, sizeof(nm));        na[0] = '\0';        if (i == 0) {            form_field(body, "a1", na, sizeof(na));        }        char kn[8];        snprintf(kn, sizeof(kn), "k%d", i + 1);        form_field(body, kn, nk, sizeof(nk));        settings_set_llm(i,                         nu[0] ? nu : ou,                         key_rule(nk, ok, scratch, sizeof(scratch)),                         nm[0] ? nm : om,                         (i == 0 && na[0]) ? na : oa);    }    char wk[64], wh[96], wc[16];    char owk[96], owh[96], owc[96];    settings_get_wx(owk, sizeof(owk), owh, sizeof(owh), owc, sizeof(owc));    form_field(body, "wk", wk, sizeof(wk));    form_field(body, "wh", wh, sizeof(wh));    form_field(body, "wc", wc, sizeof(wc));    settings_set_wx(key_rule(wk, owk, scratch, sizeof(scratch)),                    wh[0] ? wh : owh,                    wc[0] ? wc : owc);    char ak[48], as[48], oak[48], oas[48];    settings_get_asr_key(oak, sizeof(oak));    settings_get_asr_secret(oas, sizeof(oas));    form_field(body, "ak", ak, sizeof(ak));    form_field(body, "as", as, sizeof(as));    settings_set_asr_key(key_rule(ak, oak, scratch, sizeof(scratch)));    settings_set_asr_secret(key_rule(as, oas, scratch, sizeof(scratch)));    asr_client_refresh_keys();    int o = snprintf(s_html, sizeof(s_html),        "<!doctype html><html><head><meta charset=\"utf-8\">"        "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"        "<title>已保存</title></head><body>"        "<h2>已保存</h2><p>返回设备设置页可看到「已填」状态。</p>"        "<p><a href=\"/cfg\">返回修改</a> &nbsp; <a href=\"/\">文稿导出</a></p>"        "</body></html>");    httpd_resp_set_type(req, "text/html; charset=utf-8");    httpd_resp_send(req, s_html, o);    ESP_LOGI(TAG, "cfg posted: content_len=%d", (int)req->content_len);    return ESP_OK;}

/* ── 配网页 /wifi（D547）──────────────────────────────────────────────────
 * 手机连上本机热点后扫码进来：扫一轮附近 AP 供点选，或手填 SSID + 密码，
 * POST 后直接写 NVS 并重连 STA。墨水屏键盘逐字敲 Wi-Fi 密码太费劲，
 * 这条路径免掉全部手敲。AP 与 STA 共用射频，扫描期间热点会短暂消失，属正常。 */

/* 百分号编码，供 <a href="?pick="> 携带 SSID。 */
static void pct_enc(char *out, int cap, const char *in)
{
    static const char hex[] = "0123456789ABCDEF";
    int o = 0;
    for (const unsigned char *p = (const unsigned char *)in; *p && o < cap - 4; p++) {
        unsigned char c = *p;
        if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
            (c >= 'A' && c <= 'Z') || c == '-' || c == '_' || c == '.' || c == '~') {
            out[o++] = (char)c;
        } else {
            out[o++] = '%';
            out[o++] = hex[c >> 4];
            out[o++] = hex[c & 0x0F];
        }
    }
    out[o] = '\0';
}

/* HTML 实体转义。 */
static void html_esc(char *out, int cap, const char *in)
{
    int o = 0;
    for (const char *p = in; *p && o < cap - 8; p++) {
        const char *rep = NULL;
        switch (*p) {
        case '&':  rep = "&amp;";  break;
        case '<':  rep = "&lt;";   break;
        case '>':  rep = "&gt;";   break;
        case '"':  rep = "&quot;"; break;
        case '\'': rep = "&#39;";  break;
        default:   out[o++] = *p;  break;
        }
        if (rep) {
            int l = (int)strlen(rep);
            memcpy(out + o, rep, (size_t)l);
            o += l;
        }
    }
    out[o] = '\0';
}


static esp_err_t wifi_post_handler(httpd_req_t *req)
{
    static char body[384];
    int total = 0;
    int remaining = req->content_len;
    while (remaining > 0 && total < (int)sizeof(body) - 1) {
        int room = (int)sizeof(body) - 1 - total;
        int n = httpd_req_recv(req, body + total, (remaining < room) ? remaining : room);
        if (n <= 0) break;
        total += n;
        remaining -= n;
    }
    body[total] = '\0';

    char ssid[40] = "", pass[72] = "";
    form_field(body, "ssid", ssid, sizeof(ssid));
    form_field(body, "pass", pass, sizeof(pass));

    int o;
    if (!ssid[0]) {
        o = snprintf(s_html, sizeof(s_html),
            "<!doctype html><html><head><meta charset=\"utf-8\">"
            "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
            "<title>未保存</title></head><body><h2>SSID 不能为空</h2>"
            "<p><a href=\"/wifi\">返回配网</a></p></body></html>");
    } else {
        wifi_sta_save_and_connect(ssid, pass);
        char se[128];
        html_esc(se, sizeof(se), ssid);
        o = snprintf(s_html, sizeof(s_html),
            "<!doctype html><html><head><meta charset=\"utf-8\">"
            "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
            "<title>已保存</title></head><body><h2>已保存，正在连接</h2>"
            "<p>目标：%s</p><p>设备热点不会断，回设备上看状态行即可。</p>"
            "<p><a href=\"/wifi\">重新配网</a> &nbsp; <a href=\"/cfg\">密钥配置</a>"
            " &nbsp; <a href=\"/\">文稿导出</a></p></body></html>", se);
    }
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_send(req, s_html, o);
    ESP_LOGI(TAG, "wifi posted: ssid=[%s] pass=%d", ssid, pass[0] ? 1 : 0);
    return ESP_OK;
}

/* ── 统一设置页 /setup（D549）─────────────────────────────────────────────
 * 手机扫码进来一页做完三件事：连 Wi-Fi、进密钥、拿文件；固件升级也收在这一页。
 * 附近网络点一下即填 SSID，表单 POST 到 /wifi（沿用同一套写入逻辑）。 */
static esp_err_t setup_handler(httpd_req_t *req)
{
    char pick[40] = "";
    char qbuf[200];
    if (httpd_req_get_url_query_str(req, qbuf, sizeof(qbuf)) == ESP_OK) {
        if (httpd_query_key_value(qbuf, "pick", pick, sizeof(pick)) != ESP_OK) {
            pick[0] = '\0';
        }
    }

    char cur[40] = "";
    bool saved = wifi_sta_configured();
    if (saved) snprintf(cur, sizeof(cur), "%s", wifi_sta_ssid());
    char cur_esc[128];
    html_esc(cur_esc, sizeof(cur_esc), cur);

    char init[40];
    snprintf(init, sizeof(init), "%s", pick[0] ? pick : cur);
    char init_esc[128];
    html_esc(init_esc, sizeof(init_esc), init);

    int o = 0;
    o += snprintf(s_html + o, sizeof(s_html) - o,
        "<!doctype html><html lang=\"zh\"><head><meta charset=\"utf-8\">"
        "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
        "<title>RETROFOLIO · 设置</title>");
    o += snprintf(s_html + o, sizeof(s_html) - o, "%s", kUiCss);
    o += snprintf(s_html + o, sizeof(s_html) - o, "</head><body>%s", kHdrOpen);

    o += snprintf(s_html + o, sizeof(s_html) - o,
        "<h2>Wi-Fi</h2><p class=\"st\">当前：%s</p>",
        saved ? cur_esc : "未配置");

    /* 附近网络：点一下即把 SSID 填进下面表单。 */
    EXT_RAM_BSS_ATTR static wifi_scan_item_t ap_items[8];
    int n = wifi_sta_scan(ap_items, 8);
    if (n > 0) {
        o += snprintf(s_html + o, sizeof(s_html) - o, "<ul class=\"ap\">");
        for (int i = 0; i < n && o < (int)sizeof(s_html) - 500; i++) {
            char se[128], sp[192];
            html_esc(se, sizeof(se), ap_items[i].ssid);
            pct_enc(sp, sizeof(sp), ap_items[i].ssid);
            o += snprintf(s_html + o, sizeof(s_html) - o,
                "<li><a href=\"/setup?pick=%s\">%s<span class=\"rssi\">%d%s</span></a></li>",
                sp, se, ap_items[i].rssi,
                (ap_items[i].authmode == WIFI_AUTH_OPEN) ? " · 开放" : " · 加密");
        }
        o += snprintf(s_html + o, sizeof(s_html) - o, "</ul>");
    } else {
        o += snprintf(s_html + o, sizeof(s_html) - o,
            "<p class=\"st\">未扫到网络（扫描时热点会短暂断开，稍后刷新）。</p>");
    }

    o += snprintf(s_html + o, sizeof(s_html) - o,
        "<form method=\"POST\" action=\"/wifi\">"
        "<label>名称 SSID</label>"
        "<input name=\"ssid\" maxlength=\"32\" value=\"%s\" autocapitalize=\"off\" "
        "autocorrect=\"off\" spellcheck=\"false\">"
        "<label>密码</label>"
        "<input name=\"pass\" maxlength=\"63\" placeholder=\"开放网络留空\" "
        "autocapitalize=\"off\" autocorrect=\"off\" spellcheck=\"false\">"
        "<button>保存并连接</button></form>", init_esc);

    o += snprintf(s_html + o, sizeof(s_html) - o,
        "<h2>密钥</h2>"
        "<a class=\"card\" href=\"/cfg\"><b>大模型 · 天气 · 语音</b><span>填写 ›</span></a>");

    o += snprintf(s_html + o, sizeof(s_html) - o,
        "<h2>文件</h2>"
        "<a class=\"card\" href=\"/\"><b>文稿导出</b><span>%d 篇 ›</span></a>",
        doc_store_count());

    o += snprintf(s_html + o, sizeof(s_html) - o,
        "<h2>设备</h2>"
        "<details><summary>固件升级（本地 .bin）</summary>"
        "<input type=\"file\" id=\"fw\" accept=\".bin\">"
        "<button onclick=\"up()\">上传升级</button>"
        "<p class=\"st\" id=\"m\" style=\"margin:10px 0 0\"></p>"
        "<script>"
        "async function up(){var f=document.getElementById('fw').files[0];"
        "var m=document.getElementById('m');if(!f){m.textContent='请选 .bin 固件';return;}"
        "m.textContent='上传中…';var r=await fetch('/ota',{method:'POST',body:f});"
        "m.textContent=r.ok?'完成，即将重启':'失败 '+r.status;}"
        "</script></details>"
        "<a class=\"card\" href=\"/diag\" style=\"margin-top:10px\"><b>诊断日志</b><span>查看 ›</span></a>");

    o += snprintf(s_html + o, sizeof(s_html) - o, PAGE_FOOT, FW_VERSION_STR);

    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_send(req, s_html, o);
    ESP_LOGI(TAG, "setup page: saved=%d scan=%d pick=[%s]", (int)saved, n, pick);
    return ESP_OK;
}

/* ── SD 壁纸上传 ─────────────────────────────────────────────────────────
 * POST /wallpapers?f=01.png：二进制 body 落 /sdcard/wallpapers/01.png。
 * 只接受 8.3 风格的文件名（字母数字 . png），防目录穿越；上传后重新扫目录，
 * 下次进"锁屏内容"页或下次待机即可看到，不用重启。 */
#define WP_DIR_UP       "/sdcard/wallpapers"
#define WP_UPLOAD_BUF   4096
#define WP_MAX_SIZE     (256 * 1024)

static bool wp_name_ok(const char *n)
{
    if (!n || !n[0]) return false;
    int len = 0;
    for (const char *p = n; *p; p++, len++) {
        char c = *p;
        bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
                  (c >= 'A' && c <= 'Z') || c == '.' || c == '_' || c == '-';
        if (!ok) return false;
    }
    if (len > 24) return false;
    return strstr(n, "..") == NULL && strcasestr(n, ".png") != NULL;
}

static esp_err_t wallpaper_upload_handler(httpd_req_t *req)
{
    char qbuf[64], name[28];
    if (httpd_req_get_url_query_str(req, qbuf, sizeof(qbuf)) != ESP_OK ||
        httpd_query_key_value(qbuf, "f", name, sizeof(name)) != ESP_OK ||
        !wp_name_ok(name)) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad wallpaper name");
        return ESP_FAIL;
    }
    int content_len = req->content_len;
    if (content_len <= 0 || content_len > WP_MAX_SIZE) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad size");
        return ESP_FAIL;
    }
    if (mkdir(WP_DIR_UP, 0777) != 0) {
        ESP_LOGW(TAG, "mkdir %s errno=%d", WP_DIR_UP, errno);
    }
    char path[64];
    snprintf(path, sizeof(path), "%s/%s", WP_DIR_UP, name);
    /* D409：三个上传缓冲各 4KB 原本压在内部 RAM，改 PSRAM BSS。 */
    EXT_RAM_BSS_ATTR static uint8_t up_buf[WP_UPLOAD_BUF];
    FILE *f = fopen(path, "wb");
    if (f == NULL) {
        ESP_LOGE(TAG, "fopen %s failed errno=%d", path, errno);
        upload_prog_finish(false);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "open failed");
        return ESP_FAIL;
    }
    upload_prog_begin("正在上传壁纸", content_len);
    int remaining = content_len, total = 0;
    bool ok = true;
    while (remaining > 0) {
        int want = remaining < WP_UPLOAD_BUF ? remaining : WP_UPLOAD_BUF;
        int n = httpd_req_recv(req, (char *)up_buf, want);
        if (n <= 0) { ok = false; break; }
        if (fwrite(up_buf, 1, (size_t)n, f) != (size_t)n) { ok = false; break; }
        total += n;
        remaining -= n;
        upload_prog_set_received(total);
    }
    fclose(f);
    upload_prog_finish(ok);
    if (!ok) {
        remove(path);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "write failed");
        return ESP_FAIL;
    }
    int nw = wp_rescan();
    ESP_LOGI(TAG, "wallpaper uploaded: %d B -> %s (%d in dir)", total, path, nw);
    char msg[128];
    int n = snprintf(msg, sizeof(msg), "ok %d bytes -> %s, %d wallpaper(s)\n",
                     total, name, nw);
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    return httpd_resp_send(req, msg, n);
}

/* ── 书架文本上传（D343）────────────────────────────────────────────────
 * POST /books?f=<name>.txt|.md：正文二进制落 /sdcard/books/，书架进页时重扫即见。
 * 名字只允许字母数字 . _ -，须以 .txt/.md 结尾，单本 ≤2MB（与 app_book 上限一致）。
 * 上传后不热加载，回书架页再进一次即可（book_scan 每次进页都跑）。 */
#define BK_DIR          "/sdcard/books"
#define BK_UPLOAD_BUF   1024   /* 内部 RAM 极紧（WiFi 常驻后 DMA 池见底），书籍缓冲压到 1KB */
#define BK_MAX_SIZE     (2 * 1024 * 1024)

static bool bk_name_ok(const char *n)
{
    if (!n || !n[0]) return false;
    int len = 0;
    for (const char *p = n; *p; p++, len++) {
        char c = *p;
        bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
                  (c >= 'A' && c <= 'Z') || c == '.' || c == '_' || c == '-';
        if (!ok) return false;
    }
    if (len > 64) return false;
    if (strstr(n, "..")) return false;
    return strcasestr(n, ".txt") != NULL || strcasestr(n, ".md") != NULL;
}

static esp_err_t book_upload_handler(httpd_req_t *req)
{
    char qbuf[128], name[68];
    if (httpd_req_get_url_query_str(req, qbuf, sizeof(qbuf)) != ESP_OK ||
        httpd_query_key_value(qbuf, "f", name, sizeof(name)) != ESP_OK ||
        !bk_name_ok(name)) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad book name");
        return ESP_FAIL;
    }
    int content_len = req->content_len;
    if (content_len <= 0 || content_len > BK_MAX_SIZE) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad size");
        return ESP_FAIL;
    }
    /* 目录由开机的 book_boot_init() 准备好；这里不再 mkdir（httpd 任务里 mkdir 这块板会回 EIO）。 */
    char path[96];
    snprintf(path, sizeof(path), "%s/%s", BK_DIR, name);
    EXT_RAM_BSS_ATTR static uint8_t bk_buf[BK_UPLOAD_BUF];
    FILE *f = fopen(path, "wb");
    if (f == NULL) {
        ESP_LOGE(TAG, "fopen %s failed errno=%d (%s)", path, errno, strerror(errno));
        upload_prog_finish(false);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "open failed");
        return ESP_FAIL;
    }
    upload_prog_begin("正在上传书籍", content_len);
    int remaining = content_len, total = 0;
    bool ok = true;
    while (remaining > 0) {
        int want = remaining < BK_UPLOAD_BUF ? remaining : BK_UPLOAD_BUF;
        int n = httpd_req_recv(req, (char *)bk_buf, want);
        if (n <= 0) { ok = false; break; }
        if (fwrite(bk_buf, 1, (size_t)n, f) != (size_t)n) { ok = false; break; }
        total += n;
        remaining -= n;
        upload_prog_set_received(total);
    }
    fclose(f);
    upload_prog_finish(ok);
    if (!ok) {
        remove(path);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "write failed");
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "book uploaded: %d B -> %s", total, path);
    char msg[128];
    int n = snprintf(msg, sizeof(msg), "ok %d bytes -> %s\n", total, name);
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    return httpd_resp_send(req, msg, n);
}

/* ── SD 字体 bundle 上传（#字体字号）───────────────────────────────────── * POST /fonts?f=f<族>p<字号>.bin：二进制 body 落 /sdcard/fonts/。 * #374 白名单族号：0 思源(仅24)、2 鸿蒙黑、3 粗柳坊新、4 缝合像素、5 柳宋(仅24)；1 已停用。 * 拼回标准 8.3 短名路径防穿越；单份落盘，校验由 font_provider 启动/切换时做，失败回退内置。 * 上传后不热加载，重启生效。 */
#define FNT_DIR         "/sdcard/fonts"
#define FNT_UPLOAD_BUF  4096
#define FNT_MAX_SIZE    (1024 * 1024)
static bool fnt_parse_name(const char *query, char *path, size_t n){    char name[24];    if (httpd_query_key_value(query ? query : "", "f", name, sizeof(name)) != ESP_OK)        return false;    int fam, px;    if (sscanf(name, "f%dp%d.bin", &fam, &px) != 2) return false;    if (fam != 0 && fam != 2 && fam != 3 && fam != 4 && fam != 5) return false;    if (fam == 0 || fam == 5) {        if (px != 24) return false;    } else if (px != 20 && px != 24 && px != 28) {        return false;    }    snprintf(path, n, "%s/f%dp%d.bin", FNT_DIR, fam, px);    return true;}

static esp_err_t font_upload_handler(httpd_req_t *req){    char qbuf[32];    if (httpd_req_get_url_query_str(req, qbuf, sizeof(qbuf)) != ESP_OK) {        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "missing font name");        return ESP_FAIL;    }    char path[64];    if (!fnt_parse_name(qbuf, path, sizeof(path))) {        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad font bundle name");        return ESP_FAIL;    }    int content_len = req->content_len;    if (content_len <= 0 || content_len > FNT_MAX_SIZE) {        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad bundle size");        return ESP_FAIL;    }    int mkr = mkdir(FNT_DIR, 0777);    if (mkr != 0) {        ESP_LOGW(TAG, "mkdir %s -> %d errno=%d (%s)", FNT_DIR, mkr, errno, strerror(errno));    }    EXT_RAM_BSS_ATTR static uint8_t up_buf[FNT_UPLOAD_BUF];    FILE *f = fopen(path, "wb");    if (f == NULL) {        ESP_LOGE(TAG, "fopen %s failed: errno=%d (%s)", path, errno, strerror(errno));        upload_prog_finish(false);        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "open failed");        return ESP_FAIL;    }    upload_prog_begin("正在上传字体", content_len);    int remaining = content_len;    int total = 0;    bool ok = true;    while (remaining > 0) {        int want = remaining < FNT_UPLOAD_BUF ? remaining : FNT_UPLOAD_BUF;        int n = httpd_req_recv(req, (char *)up_buf, want);        if (n <= 0) { ok = false; break; }        if (fwrite(up_buf, 1, (size_t)n, f) != (size_t)n) { ok = false; break; }        total += n;        remaining -= n;        upload_prog_set_received(total);    }    fclose(f);    upload_prog_finish(ok);    if (!ok) {        remove(path);        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "write failed");        ESP_LOGW(TAG, "font bundle upload write failed at %d B", total);        return ESP_FAIL;    }    ESP_LOGI(TAG, "font bundle uploaded: %d B -> %s", total, path);    int o = snprintf(s_html, sizeof(s_html),        "<!doctype html><html><head><meta charset=\"utf-8\">"        "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"        "<title>字库已上传</title></head><body>"        "<h2>字库已落盘</h2>"        "<p>%d 字节，已写入 %s；重启设备后生效。</p>"        "<p><a href=\"/\">返回文稿导出</a></p></body></html>", total, path);    httpd_resp_set_type(req, "text/html; charset=utf-8");    httpd_resp_send(req, s_html, o);    return ESP_OK;}

/* ── SD 词库 bundle 上传（#321）────────────────────────────────────────── * POST /dict：二进制 body 整体落盘 /sdcard/ime/dict.bin，并复制一份 .bak。 * 上传后不热加载，重启由 sd_dict_load 校验后并入；写盘失败清理主文件。 */
#define DICT_UPLOAD_BUF 4096
#define DICT_MAX_SIZE   (4 * 1024 * 1024)   /* D589：v3 bundle（5 万词 + 简拼索引）约 1.9MB，
                                                2 万词 v2 是 673KB；放宽到 4MB 留余量 */
static esp_err_t dict_upload_handler(httpd_req_t *req){    int content_len = req->content_len;    if (content_len <= 0 || content_len > DICT_MAX_SIZE) {        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad bundle size");        return ESP_FAIL;    }    mkdir(DICT_DIR, 0777);    EXT_RAM_BSS_ATTR static uint8_t up_buf[DICT_UPLOAD_BUF];    FILE *f = fopen(DICT_MAIN, "wb");    if (f == NULL) {        upload_prog_finish(false);        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "open main failed");        return ESP_FAIL;    }    upload_prog_begin("正在上传词库", content_len);    int remaining = content_len;    int total = 0;    bool ok = true;    while (remaining > 0) {        int want = remaining < DICT_UPLOAD_BUF ? remaining : DICT_UPLOAD_BUF;        int n = httpd_req_recv(req, (char *)up_buf, want);        if (n <= 0) { ok = false; break; }        if (fwrite(up_buf, 1, (size_t)n, f) != (size_t)n) { ok = false; break; }        total += n;        remaining -= n;        upload_prog_set_received(total);    }    fclose(f);    if (!ok) {        remove(DICT_MAIN);        upload_prog_finish(false);        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "write failed");        ESP_LOGW(TAG, "dict bundle upload write failed at %d B", total);        return ESP_FAIL;    }    /* 主备双份：主文件复制到 .bak。 */    FILE *fm = fopen(DICT_MAIN, "rb");    FILE *fb = fm ? fopen(DICT_BAK, "wb") : NULL;    if (fm && fb) {        int r;        while ((r = (int)fread(up_buf, 1, DICT_UPLOAD_BUF, fm)) > 0) {            fwrite(up_buf, 1, (size_t)r, fb);        }    }    if (fm) fclose(fm);    if (fb) fclose(fb);    upload_prog_finish(true);    ESP_LOGI(TAG, "dict bundle uploaded: %d B -> %s (+bak)", total, DICT_MAIN);    int o = snprintf(s_html, sizeof(s_html),        "<!doctype html><html><head><meta charset=\"utf-8\">"        "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"        "<title>词库已上传</title></head><body>"        "<h2>词库已落盘</h2>"        "<p>%d 字节，主备双份已写入；重启设备后生效。</p>"        "<p><a href=\"/\">返回文稿导出</a></p></body></html>", total);    httpd_resp_set_type(req, "text/html; charset=utf-8");    httpd_resp_send(req, s_html, o);    return ESP_OK;}

/* AP 事件：启动 / 手机接入 / 断开，便于串口诊断 beacon 与关联情况。 */
static void ap_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data){    (void)arg;    if (base != WIFI_EVENT) return;    switch (id) {    case WIFI_EVENT_AP_START:        ESP_LOGI(TAG, "event: AP_START");        break;    case WIFI_EVENT_AP_STACONNECTED: {        const wifi_event_ap_staconnected_t *e = (const wifi_event_ap_staconnected_t *)data;        ESP_LOGI(TAG, "event: STA connected aid=%d " MACSTR, e->aid, MAC2STR(e->mac));        break;    }    case WIFI_EVENT_AP_STADISCONNECTED: {        const wifi_event_ap_stadisconnected_t *e = (const wifi_event_ap_stadisconnected_t *)data;        ESP_LOGI(TAG, "event: STA disconnected aid=%d reason=%d", e->aid, e->reason);        break;    }    default:        break;    }}

/* /wx：PC 端排查天气用的最小端点（与 /diag 同级，只读状态 + 触发一次刷新）。   GET /wx        触发刷新，立刻回状态   GET /wx?wait=1 触发后最多等 18s 到请求结束，直接看 err */
static esp_err_t wx_handler(httpd_req_t *req){    bool wait = false;    char q[48];    if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK && strstr(q, "wait=1")) {        wait = true;    }    ESP_LOGI(TAG, "wx http: enter wait=%d", (int)wait);    weather_start(true);    ESP_LOGI(TAG, "wx http: started busy=%d", (int)weather_busy());    if (wait) {        for (int i = 0; i < 90 && weather_busy(); i++) {            vTaskDelay(pdMS_TO_TICKS(200));        }    }    const wx_data_t *d = weather_data();    EXT_RAM_BSS_ATTR static char buf[1100];       /* 静态：httpd 任务栈小，1KB 局部变量会顶爆 */    int n = snprintf(buf, sizeof(buf),                     "busy=%d err=%d %s\n"                     "city=%s text=%s icon=%s temp=%s hum=%s%% wind=%s%s upd=%s\n"                     "sun=%s/%s\n"                     "d0 %s %s %s~%s\nd1 %s %s %s~%s\nd2 %s %s %s~%s\n"                     "d3 %s %s %s~%s\nd4 %s %s %s~%s\nd5 %s %s %s~%s\n",                     (int)weather_busy(), d->err, wx_err_text(d->err),                     d->city, d->text, d->icon, d->temp, d->humidity,                     d->wind_dir, d->wind_scale, d->upd,                     d->sunrise, d->sunset,                     d->days[0].date, d->days[0].text, d->days[0].tmin, d->days[0].tmax,                     d->days[1].date, d->days[1].text, d->days[1].tmin, d->days[1].tmax,                     d->days[2].date, d->days[2].text, d->days[2].tmin, d->days[2].tmax,                     d->days[3].date, d->days[3].text, d->days[3].tmin, d->days[3].tmax,                     d->days[4].date, d->days[4].text, d->days[4].tmin, d->days[4].tmax,                     d->days[5].date, d->days[5].text, d->days[5].tmin, d->days[5].tmax);    if (n < 0) n = 0;    if (n > (int)sizeof(buf) - 1) n = (int)sizeof(buf) - 1;    httpd_resp_set_type(req, "text/plain; charset=utf-8");    ESP_LOGI(TAG, "wx http: send %d bytes", n);    return httpd_resp_send(req, buf, n);}

/* /net：联网体检（PC 端排查「取数容易失败」用）。GET /net?host=a&port=443   做一遍 DNS 解析 + TCP connect，回解析到的 IP、耗时与 errno。 */
static esp_err_t net_handler(httpd_req_t *req){    EXT_RAM_BSS_ATTR static char buf[512];    char q[128];    char host[96] = "m45cty562j.re.qweatherapi.com";    int  port = 443;    if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK) {        httpd_query_key_value(q, "host", host, sizeof(host));        char v[8];        if (httpd_query_key_value(q, "port", v, sizeof(v)) == ESP_OK) port = atoi(v);    }    int64_t t0 = esp_timer_get_time();    struct addrinfo hints = {0}, *res = NULL;    hints.ai_family = AF_INET;    hints.ai_socktype = SOCK_STREAM;    char ps[8];    snprintf(ps, sizeof(ps), "%d", port);    int g = getaddrinfo(host, ps, &hints, &res);    int64_t t_dns = (esp_timer_get_time() - t0) / 1000;    int pos = snprintf(buf, sizeof(buf), "host=%s port=%d dns_ret=%d dns_ms=%d ",                       host, port, g, (int)t_dns);    if (g != 0 || !res) {        pos += snprintf(buf + pos, sizeof(buf) - (size_t)pos, "dns_fail=%d\n", g);        httpd_resp_set_type(req, "text/plain");        return httpd_resp_send(req, buf, pos);    }    struct sockaddr_in *sa = (struct sockaddr_in *)res->ai_addr;    char ip[20];    snprintf(ip, sizeof(ip), "%d.%d.%d.%d",             (int)((sa->sin_addr.s_addr) & 0xff), (int)((sa->sin_addr.s_addr >> 8) & 0xff),             (int)((sa->sin_addr.s_addr >> 16) & 0xff), (int)((sa->sin_addr.s_addr >> 24) & 0xff));    int s = socket(AF_INET, SOCK_STREAM, 0);    struct timeval tv = { .tv_sec = 6, .tv_usec = 0 };    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));    t0 = esp_timer_get_time();    int rc = -1;    if (s >= 0) rc = connect(s, res->ai_addr, res->ai_addrlen);    int64_t t_tcp = (esp_timer_get_time() - t0) / 1000;    int e = errno;    if (s >= 0) close(s);    freeaddrinfo(res);    pos += snprintf(buf + pos, sizeof(buf) - (size_t)pos,                    "ip=%s tcp_rc=%d errno=%d tcp_ms=%d ", ip, rc, e, (int)t_tcp);    wifi_ap_record_t ap;    if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {        pos += snprintf(buf + pos, sizeof(buf) - (size_t)pos,                        "ssid=%s rssi=%d ch=%d b=%d g=%d n=%d\n",                        (const char *)ap.ssid, ap.rssi, ap.primary,                        ap.phy_11b, ap.phy_11g, ap.phy_11n);    } else {        pos += snprintf(buf + pos, sizeof(buf) - (size_t)pos, "apinfo=none\n");    }    httpd_resp_set_type(req, "text/plain");    return httpd_resp_send(req, buf, pos);}

/* /fx：屏保帧耗时探针（PC 端确认 25ms 帧预算用，只画不推屏，不改任何设置）。   GET /fx        21 个场景各量一遍，回一行一个   GET /fx?n=41   只量 041（可加 &reps=10） */
static esp_err_t fx_handler(httpd_req_t *req){    int n = 0, reps = 3;    char q[64];    if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK) {        char v[16];        if (httpd_query_key_value(q, "n", v, sizeof(v)) == ESP_OK) n = atoi(v);        if (httpd_query_key_value(q, "reps", v, sizeof(v)) == ESP_OK) reps = atoi(v);    }    EXT_RAM_BSS_ATTR static char buf[1400];    int pos = 0;    if (n > 0) {        int us = oled_view_fx_probe(n, reps);        pos = snprintf(buf, sizeof(buf), "n=%d reps=%d avg_us=%d (%.1f ms)\n", n, reps, us,                       us < 0 ? -1.0 : us / 1000.0);    } else {        pos = snprintf(buf, sizeof(buf), "scene  avg_ms\n");        for (int i = 1; i < OLED_FX_COUNT && pos < (int)sizeof(buf) - 40; i++) {            int us = oled_view_fx_probe(i, 2);            pos += snprintf(buf + pos, sizeof(buf) - (size_t)pos, "%02d  %.1f\n", i, us / 1000.0);        }    }    if (pos < 0) pos = 0;    httpd_resp_set_type(req, "text/plain; charset=utf-8");    return httpd_resp_send(req, buf, pos);}

/* /pdict：口袋词典查词探针（PC 端验收 #426 用，只读：命中表 + 词条内容）。   GET /pdict                       回两本词典的状态   GET /pdict?q=abandon&dir=en      英中，回前 5 条命中   GET /pdict?q=daxiongmao&dir=cn   中英（无声调拼音），同上；加 &i=3 看第 3 条全文 */
static esp_err_t pdict_handler(httpd_req_t *req){    char q[160] = {0}, v[64];    int dir = 0, idx = -1;    if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK) {        if (httpd_query_key_value(q, "dir", v, sizeof(v)) == ESP_OK) dir = (v[0] == 'c') ? 1 : 0;        if (httpd_query_key_value(q, "i", v, sizeof(v)) == ESP_OK) idx = atoi(v);    }    EXT_RAM_BSS_ATTR static char buf[2600];    int pos;    char key[64] = {0};    /* [D451] 在 httpd 任务里碰词典全局态（s_hits / s_entry / 共享 FILE*）必须与主循环互斥：
       否则主循环正在词典页逐行 pdict_open 时，这里一搜就把 s_entry 换成别的词，
       两个任务还会各拿同一个 FILE* 做 fseek/fgetc，游标互相搅乱。
       整段词典工作包在锁里，结果只写进 buf；httpd_resp_send 在锁外发。 */
    pdict_lock();
    if (httpd_query_key_value(q, "q", key, sizeof(key)) != ESP_OK) {        pos = snprintf(buf, sizeof(buf), "status: %s\nusage: /pdict?q=word&dir=en|cn[&i=n]\n",                       dict_status());    } else {        int nh = pdict_search(dir, key);        pos = snprintf(buf, sizeof(buf), "dir=%s q=%s hits=%d status=%s\n",                       dir ? "cn" : "en", key, nh, dict_status());        for (int i = 0; i < nh && i < 5 && pos < (int)sizeof(buf) - 40; i++) {            char k[64] = {0};            pdict_hit_key(i, k, sizeof(k));            pos += snprintf(buf + pos, sizeof(buf) - (size_t)pos, "  [%d] %s\n", i, k);        }        if (idx < 0 && nh > 0) idx = 0;        if (idx >= 0 && idx < nh && pdict_open(dir, idx)) {            const pdict_entry_t *e = pdict_entry();            pos += snprintf(buf + pos, sizeof(buf) - (size_t)pos,                            "--- entry[%d] ---\nword: %s\nphon: %s\nflag: %s\n%s\n",                            idx, e->word, e->phon, e->flag, e->body);        }        if (pos > (int)sizeof(buf) - 1) pos = (int)sizeof(buf) - 1;    }    pdict_unlock();    if (pos < 0) pos = 0;    httpd_resp_set_type(req, "text/plain; charset=utf-8");    return httpd_resp_send(req, buf, pos);}

/* POST /pdict?f=en|cn[&off=N][&end=0|1]：裸 body 直写 SD（dict_en.bin / dict_cn.bin）。   先落 .tmp 再改名，中途断传不会毁掉旧词库。   D231：单条 72MB 长连接在真机上会被链路掐断（curl 报 recv failed），所以支持分块续传——   off=0 截断重写，off>0 追加（要求现存 .tmp 大小正好等于 off，否则判定错位让 PC 重来），   end 缺省 1（一段推完就改名生效）；end=0 表示还有后续块，先不生效。 */
static esp_err_t pdict_upload_handler(httpd_req_t *req){    char q[96], v[16];    int dir = 0;    long off = 0;    bool end = true;    if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK) {        if (httpd_query_key_value(q, "f", v, sizeof(v)) == ESP_OK) dir = (v[0] == 'c') ? 1 : 0;        if (httpd_query_key_value(q, "off", v, sizeof(v)) == ESP_OK) off = strtol(v, NULL, 10);        if (httpd_query_key_value(q, "end", v, sizeof(v)) == ESP_OK) end = (v[0] != '0');    }    const char *tmp = dir ? "/sdcard/dict_cn.tmp" : "/sdcard/dict_en.tmp";    const char *dst = dir ? "/sdcard/dict_cn.bin" : "/sdcard/dict_en.bin";    FILE *f;    if (off > 0) {                      /* 续传：先把 .tmp 截回到 off（关文件状态下截断，                                           原来在打开的文件上 truncate 会让 FATFS 后续写全报 EIO），                                           再以纯追加方式打开。 */        FILE *chk = fopen(tmp, "rb");        if (!chk) {            httpd_resp_set_type(req, "text/plain; charset=utf-8");            return httpd_resp_send(req, "no tmp\n", HTTPD_RESP_USE_STRLEN);        }        fseek(chk, 0, SEEK_END);        long sz = ftell(chk);        fclose(chk);        if (sz != off) truncate(tmp, (off_t)off);        f = fopen(tmp, "ab");    } else {        f = fopen(tmp, "wb");    }    if (!f) {        httpd_resp_set_type(req, "text/plain; charset=utf-8");        return httpd_resp_send(req, "open tmp failed\n", HTTPD_RESP_USE_STRLEN);    }    EXT_RAM_BSS_ATTR static char buf[4096];    int left = req->content_len;    int total = 0;    int werr = 0;    bool ok = left > 0;    while (left > 0) {        int want = left < (int)sizeof(buf) ? left : (int)sizeof(buf);        int r = httpd_req_recv(req, buf, want);        if (r == HTTPD_SOCK_ERR_TIMEOUT) continue;        if (r <= 0) { ok = false; break; }        if (fwrite(buf, 1, (size_t)r, f) != (size_t)r) { ok = false; werr = errno; break; }        left -= r;        total += r;    }    fclose(f);    if (!ok) {        if (off == 0) remove(tmp);      /* 首块失败才清；续传失败留着下次对齐 */        char msg[96];        int n = snprintf(msg, sizeof(msg), "recv failed errno=%d written=%d\n", werr, total);        httpd_resp_set_type(req, "text/plain; charset=utf-8");        return httpd_resp_send(req, msg, n);    }    if (!end) {                         /* 还有后续块：先不生效 */        char out2[48];        int n2 = snprintf(out2, sizeof(out2), "ok partial %d\n", total);        httpd_resp_set_type(req, "text/plain; charset=utf-8");        return httpd_resp_send(req, out2, n2);    }    pdict_lock();    /* [D451] 换词库期间别让主循环读旧句柄 */    pdict_close(dir);    remove(dst);    if (rename(tmp, dst) != 0) {        pdict_unlock();        httpd_resp_set_type(req, "text/plain; charset=utf-8");        return httpd_resp_send(req, "rename failed\n", HTTPD_RESP_USE_STRLEN);    }    pdict_init();    pdict_unlock();    ESP_LOGI(TAG, "pdict upload %s %d bytes -> %s", dir ? "cn" : "en", total, dict_status());    char out[96];    int n = snprintf(out, sizeof(out), "ok %d bytes\n%s\n", total, dict_status());    httpd_resp_set_type(req, "text/plain; charset=utf-8");    return httpd_resp_send(req, out, n);}

/* /lockfb?mode=N[&wp=K]：把锁屏（1 综合 2 只待办 3 只天气 4 壁纸第 K 张）渲染到临时帧缓冲，
   直接回 PBM(P4) 二进制，PC 端转 PNG 看排版用。只画不推屏、不改任何设置。 */
static esp_err_t lockfb_handler(httpd_req_t *req)
{
    int mode = 1;
    int wp = -1;
    char q[48], v[8];
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK) {
        if (httpd_query_key_value(q, "mode", v, sizeof(v)) == ESP_OK) mode = atoi(v);
        if (httpd_query_key_value(q, "wp", v, sizeof(v)) == ESP_OK) wp = atoi(v);
    }
    if (mode < 1 || mode > 4) mode = 1;

    const int w = g_display.m.width, h = g_display.m.height;
    const int stride = (w + 7) / 8;
    uint8_t *fb = heap_caps_malloc((size_t)stride * h, MALLOC_CAP_SPIRAM);
    if (!fb) {
        httpd_resp_set_type(req, "text/plain");
        return httpd_resp_send(req, "oom\n", HTTPD_RESP_USE_STRLEN);
    }
    if (mode == 4) {
        int idx = (wp >= 0) ? wp : settings_get_wp_index();
        if (!wp_render(fb, idx)) {
            free(fb);
            char msg[96];
            int n = snprintf(msg, sizeof(msg), "wallpaper render failed idx=%d count=%d\n",
                             idx, wp_count());
            httpd_resp_set_type(req, "text/plain; charset=utf-8");
            return httpd_resp_send(req, msg, n);
        }
    } else {
        render_todo_lock(fb, mode);
    }

    char hdr[32];
    int n = snprintf(hdr, sizeof(hdr), "P4\n%d %d\n", w, h);
    httpd_resp_set_type(req, "image/x-portable-bitmap");
    httpd_resp_send_chunk(req, hdr, n);
    httpd_resp_send_chunk(req, (const char *)fb, (ssize_t)stride * h);
    httpd_resp_send_chunk(req, NULL, 0);
    free(fb);
    return ESP_OK;
}

/* /key?k=up|down|left|right|enter|esc|space|tab|bsp|<单个字符>：
   把一条合成按键塞进共享按键队列，主循环照常处理。用于远程复现交互路径。 */
extern const uint8_t *app_live_fb(void);

/* /nvsprobe：直接走一遍 nvs_async_post，用来远程复现「建落盘任务」这条路径。 */
#include "nvs_async.h"

#include "nvs.h"

static void probe_fn(void)
{
    diag_crumb("probe fn run");
    nvs_handle_t h;
    if (nvs_open("diag", NVS_READWRITE, &h) == ESP_OK) {
        esp_err_t e = nvs_set_u32(h, "probe", (uint32_t)xTaskGetTickCount());
        nvs_commit(h);
        nvs_close(h);
        diag_crumb("probe wr e=%d", (int)e);
    } else {
        diag_crumb("probe open fail");
    }
}

static esp_err_t nvsprobe_handler(httpd_req_t *req)
{
    (void)req;
    diag_crumb("probe post");
    bool ok = nvs_async_post(probe_fn);
    diag_crumb("probe ret=%d", (int)ok);
    return httpd_resp_send(req, ok ? "posted" : "failed", HTTPD_RESP_USE_STRLEN);
}

static esp_err_t key_handler(httpd_req_t *req)
{
    char q[64], k[24];
    k[0] = '\0';
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK) {
        httpd_query_key_value(q, "k", k, sizeof(k));
    }
    kb_event_t ev;
    memset(&ev, 0, sizeof(ev));
    if (!strcmp(k, "up")) ev.action = KB_ACT_UP;
    else if (!strcmp(k, "down")) ev.action = KB_ACT_DOWN;
    else if (!strcmp(k, "left")) ev.action = KB_ACT_LEFT;
    else if (!strcmp(k, "right")) ev.action = KB_ACT_RIGHT;
    else if (!strcmp(k, "enter")) ev.action = KB_ACT_NEWLINE;
    else if (!strcmp(k, "esc")) ev.action = KB_ACT_ESC;
    else if (!strcmp(k, "tab")) ev.action = KB_ACT_TAB;
    else if (!strcmp(k, "bsp")) ev.action = KB_ACT_BACKSPACE;
    else if (!strcmp(k, "del") || !strcmp(k, "delete")) ev.action = KB_ACT_DEL;  /* D369：远程也能测删除 */
    else if (!strcmp(k, "space")) { ev.action = KB_ACT_TYPE; ev.ch = ' '; }
    else if (!strcmp(k, "sleep")) ev.action = KB_ACT_SLEEP;   /* 等同于"两键长同按"进屏保待机 */
    else if (!strcmp(k, "save")) ev.action = KB_ACT_SAVE;     /* D373：远程测 Ctrl+S（塔罗导出） */
    else if (!strcmp(k, "goto")) ev.action = KB_ACT_GOTO;     /* D373：远程测 Ctrl+G（阅读页跳页） */
    else if (k[0] && !k[1]) { ev.action = KB_ACT_TYPE; ev.ch = k[0]; }
    else if (!strcmp(k, "pgup")) ev.action = KB_ACT_PAGE_UP;     /* D529：远程测整页回看 */
    else if (!strcmp(k, "pgdn")) ev.action = KB_ACT_PAGE_DOWN;
    else {
        httpd_resp_set_type(req, "text/plain; charset=utf-8");
        return httpd_resp_send(req, "usage: /key?k=up|down|left|right|enter|esc|tab|bsp|del|space|sleep|save|goto|pgup|pgdn|<char>\n",
                               HTTPD_RESP_USE_STRLEN);
    }
    QueueHandle_t qh = hid_kb_event_queue();
    if (!qh) {
        httpd_resp_set_type(req, "text/plain");
        return httpd_resp_send(req, "no queue\n", HTTPD_RESP_USE_STRLEN);
    }
    if (xQueueSend(qh, &ev, 0) != pdTRUE) {
        httpd_resp_set_type(req, "text/plain");
        return httpd_resp_send(req, "queue full\n", HTTPD_RESP_USE_STRLEN);
    }
    diag_crumb("key %s", k);
    ESP_LOGI(TAG, "inject key %s", k);
    httpd_resp_set_type(req, "text/plain");
    return httpd_resp_send(req, "ok\n", HTTPD_RESP_USE_STRLEN);
}

/* /bledrop：主动把当前 BLE 键盘链路断掉。用来复现"掉线后敲键盘能否自动回连"，
   免得每次都要拔电池/关键盘开关。断完组件自己进 WaitingReconnect 后台扫描。 */
static esp_err_t bledrop_handler(httpd_req_t *req)
{
    ble_kb_drop_link();
    ESP_LOGI(TAG, "diag: ble drop requested");
    httpd_resp_set_type(req, "text/plain");
    return httpd_resp_send(req, "ok\n", HTTPD_RESP_USE_STRLEN);
}

/* /fb：把当前主屏帧缓冲原样回 PBM(P4)，看页面现状用。 */
static esp_err_t fb_handler(httpd_req_t *req)
{
    wifi_sta_http_touch();          /* [D572] */
    const uint8_t *fb = app_live_fb();
    if (!fb) {
        httpd_resp_set_type(req, "text/plain");
        return httpd_resp_send(req, "no fb\n", HTTPD_RESP_USE_STRLEN);
    }
    const int w = g_display.m.width, h = g_display.m.height;
    const int stride = (w + 7) / 8;
    char hdr[32];
    int n = snprintf(hdr, sizeof(hdr), "P4\n%d %d\n", w, h);
    httpd_resp_set_type(req, "image/x-portable-bitmap");
    httpd_resp_send_chunk(req, hdr, n);
    httpd_resp_send_chunk(req, (const char *)fb, (ssize_t)stride * h);
    httpd_resp_send_chunk(req, NULL, 0);
    return ESP_OK;
}

/* /dino：首页小恐龙跑酷内部状态（调试只读）。 */
static esp_err_t dino_handler(httpd_req_t *req)
{
    EXT_RAM_BSS_ATTR static char buf[256];
    oled_game_debug(buf, sizeof(buf));
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    return httpd_resp_send(req, buf, HTTPD_RESP_USE_STRLEN);
}

/* /oled：把下屏 256x64 4bpp 帧缓冲导出成 PGM(P5)，PC 端转 PNG 看下屏排版/游戏画面。 */
static esp_err_t oled_handler(httpd_req_t *req)
{
    EXT_RAM_BSS_ATTR static uint8_t buf[OLED1322_WIDTH * OLED1322_HEIGHT];
    const size_t n = oled_view_snapshot_gray8(buf);
    if (!n) {
        httpd_resp_set_type(req, "text/plain");
        return httpd_resp_send(req, "no oled\n", HTTPD_RESP_USE_STRLEN);
    }
    char hdr[32];
    int hn = snprintf(hdr, sizeof(hdr), "P5\n%d %d\n255\n", OLED1322_WIDTH, OLED1322_HEIGHT);
    httpd_resp_set_type(req, "image/x-portable-graymap");
    httpd_resp_send_chunk(req, hdr, hn);
    httpd_resp_send_chunk(req, (const char *)buf, (ssize_t)n);
    httpd_resp_send_chunk(req, NULL, 0);
    return ESP_OK;
}

/* /tododump：待办槽位原始字段（调试用，只读）。 */
static esp_err_t tododump_handler(httpd_req_t *req)
{
    EXT_RAM_BSS_ATTR static char buf[900];
    int pos = snprintf(buf, sizeof(buf), "pending=%d\n", todo_pending());
    for (int i = 0; i < TODO_N && pos < (int)sizeof(buf) - 120; i++) {
        const todo_item_t *it = todo_get(i);
        if (!it) break;
        pos += snprintf(buf + pos, sizeof(buf) - (size_t)pos,
                        "[%d] used=%d done=%d due=%ld when=[%s]\n     text=[%s]\n",
                        i, (int)it->used, (int)it->done, (long)it->due, it->when, it->text);
    }
    if (pos < 0) pos = 0;
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    return httpd_resp_send(req, buf, pos);
}

/* D251：本地待办解析自检。GET /todoparse?t=<urlencoded 一句话>
   直接回本地解析结果（不发任何网络请求），用来在 PC 上批量验证词表：
   命中给 ok due=... text=...，拿不准给 fallback（真机此时会退到 LLM）。 */
/* D556：简拼档候选诊断。GET /jpdiag?q=sy
   打印该简拼码在板上层与 SD 层命中的每条候选（cn 序号 / 字数 / 静态 rank / 学习计数 hcnt），
   用来判断"选过一次的词为什么没有上浮"到底是学习没写进去，还是排序没读到 hcnt。 */
static int jp_cp_utf8(uint16_t cp, char *out)
{
    if (cp < 0x80) { out[0] = (char)cp; return 1; }
    if (cp < 0x800) {
        out[0] = (char)(0xC0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    out[0] = (char)(0xE0 | (cp >> 12));
    out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
    out[2] = (char)(0x80 | (cp & 0x3F));
    return 3;
}

static esp_err_t jpdiag_handler(httpd_req_t *req)
{
    char q[64] = {0}, key[24] = {0};
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) != ESP_OK) {
        httpd_resp_sendstr(req, "usage: /jpdiag?q=sy\n");
        return ESP_OK;
    }
    httpd_query_key_value(q, "q", key, sizeof(key));
    const int cap = 6000;
    char *out = (char *)heap_caps_malloc(cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!out) { httpd_resp_sendstr(req, "no mem\n"); return ESP_OK; }
    int p = snprintf(out, cap, "q=%s\n", key);

    /* 板上层 */
    const int bn = dict_jp_count();
    int w = dict_jp_lower_bound(key);
    for (; w < bn && p < cap - 200; w++) {
        if (strcmp(dict_jp_py(w), key) != 0) break;
        dict_word_t r;
        dict_jp_at(w, &r);
        char wf[24]; int fl = 0;
        for (int k = 0; k < r.len && fl < 18; k++) fl += jp_cp_utf8(r.cp[k], wf + fl);
        wf[fl] = '\0';
        p += snprintf(out + p, cap - p, "F[%d] cn=%d len=%d rank=%d hcnt=%d %s\n",
                      w, dict_jp_cn_idx(w), (int)r.len, (int)r.rank,
                      (int)hist_count(r.cp, r.len), wf);
    }
    /* SD 层 */
    if (sd_dict_ready()) {
        const int sn = sd_dict_jp_count();
        int s = sd_dict_jp_lower_bound(key);
        for (; s < sn && p < cap - 200; s++) {
            if (strcmp(sd_dict_jp_py(s), key) != 0) break;
            dict_word_t r;
            sd_dict_jp_at(s, &r);
            char wf[24]; int fl = 0;
            for (int k = 0; k < r.len && fl < 18; k++) fl += jp_cp_utf8(r.cp[k], wf + fl);
            wf[fl] = '\0';
            p += snprintf(out + p, cap - p, "S[%d] cn=%d len=%d rank=%d hcnt=%d %s\n",
                          s, sd_dict_jp_cn_idx(s), (int)r.len, (int)r.rank,
                          (int)hist_count(r.cp, r.len), wf);
        }
    }
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    httpd_resp_send(req, out, p);
    free(out);
    return ESP_OK;
}

/* /bat：电量实时探针（PC 端做插拔实验用，只读：不主动采样、不改任何状态）。
   为什么需要它：/diag 的 bat 日志只在 SOC 变化≥2% 或充电态翻转或 60s 心跳时才打，
   插拔那一两秒的细节全被省掉了。这里把 battery_get_state() 的快照连同
   显示滞回（shown_soc/shown_mv/hits/dir）和两个充电判据一起吐出来，
   就能分清"插了电但没识别"（chg=0 / usj=0 / pin=?）和"识别到但 SOC 冻结"（chg=1）。
   采样频率取决于主循环调 battery_poll() 的节拍（约 0.5s 一档），连续刷即可。 */
static esp_err_t bat_handler(httpd_req_t *req)
{
    const battery_state_t *bs = battery_get_state();
    int shown_soc = -1, shown_mv = 0, hits = 0, dir = 0;
    bool pin = false;
    battery_debug(&shown_soc, &shown_mv, &hits, &dir, &pin);

    /* D563：原来 standby 段用 httpd_resp_send_chunk() 先发、主体再 httpd_resp_send()，
       同一响应里混用 chunked 与普通 body，curl 报 "connection reset"（exit 56），
       只能读到第一段。改成全部拼进一个 buf，一次 send。 */
    char buf[768];
    int p = 0;
    const battery_standby_t *sb = battery_standby();
    if (sb->has_in) {
        p = snprintf(buf, sizeof(buf),
                     "standby_in : vbat=%dmV soc=%d%%\n"
                     "standby_out: %s%dmV soc=%d%%\n"
                     "standby_dv : %s%dmV\n",
                     sb->mv_in, sb->soc_in,
                     sb->has_out ? "" : "(未唤醒) ", sb->mv_out, sb->soc_out,
                     sb->has_out ? "" : "-", sb->has_out ? (sb->mv_in - sb->mv_out) : 0);
    } else {
        p = snprintf(buf, sizeof(buf), "standby_in : (无记录)\n");
    }
    if (p < 0) p = 0;
    if (p >= (int)sizeof(buf)) p = (int)sizeof(buf) - 1;

    int n = snprintf(buf + p, sizeof(buf) - p,
                     "vbat=%dmV soc=%d%% chg=%d valid=%d\n"
                     "shown_soc=%d shown_mv=%dmV hits=%d dir=%d\n"
                     "usj=%d (USB 主机枚举判据) chrg_pin=%d (CHRG 飞线，未接则恒 0)\n"
                     "uptime=%llds\n",
                     bs->voltage_mv, bs->soc, (int)bs->charging, (int)bs->valid,
                     shown_soc, shown_mv, hits, dir,
                     (int)usb_serial_jtag_is_connected(), (int)pin,
                     (long long)(esp_timer_get_time() / 1000000));
    if (n < 0) n = 0;
    if (n > (int)sizeof(buf) - p) n = (int)sizeof(buf) - p;
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    return httpd_resp_send(req, buf, p + n);
}

static esp_err_t mem_handler(httpd_req_t *req)
{
    multi_heap_info_t a, b, c;
    heap_caps_get_info(&a, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    heap_caps_get_info(&b, MALLOC_CAP_DMA);
    heap_caps_get_info(&c, MALLOC_CAP_SPIRAM);
    char *out = (char *)heap_caps_malloc(4096, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!out) {
        httpd_resp_sendstr(req, "no mem for report");
        return ESP_OK;
    }
    int p = 0;
    p += snprintf(out + p, 4096 - p,
                  "internal free=%u largest=%u min=%u used=%u blocks=%u\n"
                  "dma      free=%u largest=%u min=%u used=%u\n"
                  "psram    free=%u largest=%u min=%u used=%u\n",
                  (unsigned)a.total_free_bytes, (unsigned)a.largest_free_block,
                  (unsigned)a.minimum_free_bytes, (unsigned)a.total_allocated_bytes,
                  (unsigned)a.allocated_blocks,
                  (unsigned)b.total_free_bytes, (unsigned)b.largest_free_block,
                  (unsigned)b.minimum_free_bytes, (unsigned)b.total_allocated_bytes,
                  (unsigned)c.total_free_bytes, (unsigned)c.largest_free_block,
                  (unsigned)c.minimum_free_bytes, (unsigned)c.total_allocated_bytes);
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    httpd_resp_sendstr(req, out);
    free(out);
    return ESP_OK;
}

static esp_err_t asrup_handler(httpd_req_t *req)
{
    char q[64] = {0};
    char buf[16];
    int kb = 144;
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK &&
        httpd_query_key_value(q, "kb", buf, sizeof(buf)) == ESP_OK) {
        int v = atoi(buf);
        if (v > 0) kb = v;
    }
    int st = asr_client_bench(kb);
    char out[96];
    snprintf(out, sizeof(out), "ok kb=%d status=%d", kb, st);
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    httpd_resp_sendstr(req, out);
    return ESP_OK;
}

static esp_err_t todoparse_handler(httpd_req_t *req)
{
    EXT_RAM_BSS_ATTR static char q[640];
    EXT_RAM_BSS_ATTR static char t[400];
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) != ESP_OK ||
        httpd_query_key_value(q, "t", t, sizeof(t)) != ESP_OK) {
        httpd_resp_set_type(req, "text/plain; charset=utf-8");
        return httpd_resp_send(req, "need ?t=", HTTPD_RESP_USE_STRLEN);
    }
    EXT_RAM_BSS_ATTR static char s[256];
    int o = 0;
    for (int i = 0; t[i] && o < (int)sizeof(s) - 1; i++) {
        if (t[i] == '%' && t[i + 1] && t[i + 2]) {
            int hi = t[i + 1], lo = t[i + 2];
            hi = (hi >= '0' && hi <= '9') ? hi - '0' : ((hi | 0x20) - 'a' + 10);
            lo = (lo >= '0' && lo <= '9') ? lo - '0' : ((lo | 0x20) - 'a' + 10);
            if (hi < 0 || hi > 15 || lo < 0 || lo > 15) break;
            s[o++] = (char)((hi << 4) | lo);
            i += 2;
        } else if (t[i] == '+') {
            s[o++] = ' ';
        } else {
            s[o++] = t[i];
        }
    }
    s[o] = '\0';

    int32_t due = 0;
    char when[TODO_WHEN_MAX] = "";
    char text[TODO_TEXT_MAX] = "";
    bool ok = todo_parse_local(s, &due, when, sizeof(when), text, sizeof(text));
    EXT_RAM_BSS_ATTR static char out[320];
    if (!ok) {
        snprintf(out, sizeof(out), "fallback | %s", s);
    } else {
        char dt[64] = "-";
        if (due > 0) {
            time_t tt = (time_t)due;
            struct tm tm;
            localtime_r(&tt, &tm);
            snprintf(dt, sizeof(dt), "%04d-%02d-%02d %02d:%02d",
                     tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min);
        }
        todo_clean_action(text);   /* D278：自检端点顺带验证「削口语前缀」的落盘效果 */
        snprintf(out, sizeof(out), "ok due=%s | when=%s | text=%s", dt, when, text);
    }
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    return httpd_resp_send(req, out, HTTPD_RESP_USE_STRLEN);
}

/* D252：大模型链路测速。GET /llmtest?run=1 起一次最小请求，再 GET /llmtest 读结果
   （state/耗时/状态码/模型/首字）。用来把「慢」拆成 ASR 慢还是 LLM 慢，不必对着设备说话。 */
static volatile int  s_lt_state;      /* 0 空闲 1 跑着 2 完成 */
static volatile int  s_lt_ms;
static volatile int  s_lt_st;
static char          s_lt_txt[96];

static void llmtest_task(void *arg)
{
    char out[96];
    out[0] = '\0';
    int64_t t0 = esp_timer_get_time();
    int st = llm_chat("你是测试助手，只回一个字：好", "在吗", out, sizeof(out));
    s_lt_ms = (int)((esp_timer_get_time() - t0) / 1000);
    s_lt_st = st;
    snprintf(s_lt_txt, sizeof(s_lt_txt), "%s", out);
    s_lt_state = 2;
    vTaskDeleteWithCaps(NULL);
}

static esp_err_t llmtest_handler(httpd_req_t *req)
{
    EXT_RAM_BSS_ATTR static char buf[320];
    char q[64];
    bool run = false;
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK && strstr(q, "run=1")) run = true;

    if (run) {
        if (s_lt_state == 1) {
            snprintf(buf, sizeof(buf), "already running");
        } else {
            s_lt_state = 1;
            s_lt_ms = 0;
            s_lt_st = 0;
            s_lt_txt[0] = '\0';
            llm_client_preload();
            BaseType_t r = xTaskCreateWithCaps(llmtest_task, "llmtest", 20480, NULL, 4, NULL,
                                               MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            snprintf(buf, sizeof(buf), r == pdPASS ? "started" : "task create failed");
            if (r != pdPASS) s_lt_state = 0;
        }
    } else {
        int c = 0, h = 0, b = 0, pf = 0, cl = 0;
        llm_phase_ms(&c, &h, &b);
        llm_phase2_ms(&pf, &cl);
        snprintf(buf, sizeof(buf),
                 "state=%d ms=%d st=%d model=%s "
                 "conn=%d hdr=%d body=%d perf=%d clean=%d txt=%s",
                 (int)s_lt_state, (int)s_lt_ms, (int)s_lt_st,
                 llm_last_model(), c, h, b, pf, cl, s_lt_txt);
    }
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    return httpd_resp_send(req, buf, HTTPD_RESP_USE_STRLEN);
}

/* D272：小智通道自检。GET /xzt 走一遍 OTA，把 ws 地址/Token 是否拿到、
   以及待绑定时的激活码打出来——设置里翻「识别通道」到小智之前先看这一行。 */
static esp_err_t xz_test_handler(httpd_req_t *req) {
    char buf[160];
    int rc = xz_probe(buf, sizeof(buf));
    char out[224];
    snprintf(out, sizeof(out), "rc=%d\n%s\n", rc, buf);
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    httpd_resp_sendstr(req, out);
    return ESP_OK;
}

/* [D541] 路由表重排。原来两处问题同时爆发：
   ① max_uri_handlers = 1 + 2*32 + 30 = 95，而实际唯一路由 = 36(静态) + 64(/dl、/file
      各 32 条) = 100，超了 5 条。开机日志里正好 5 行 "no slots left for registering
      handler"，失败的是 /file/29、/dl/30、/file/30、/dl/31、/file/31。
   ② /asrtest 在 /dns 之后被重复注册了一次，白占一次调用并打一条 already registered。
   现在把 64 条固定路由合并成 2 条 query 路由（/dl?id=、/file?id=），路由总数降到 38，
   槽位给到 48；顺便解除「最多 32 篇文稿」的硬上限，链接改用文稿 id 而不是数组下标，
   删掉前面一篇后不会再下错文件。 */
static void start_httpd(void)
{
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.max_uri_handlers  = 48;
    config.backlog_conn      = 1;
    config.keep_alive_enable = true;
    config.lru_purge_enable  = true;
    config.stack_size        = 10240;
    config.recv_wait_timeout = 20;   /* D231：大库分块上传，SD 写卡偶尔卡一下别被 5s 超时打断 */
    config.send_wait_timeout = 20;
    if (httpd_start(&s_server, &config) != ESP_OK) {
        ESP_LOGE(TAG, "httpd start failed");
        return;
    }

    httpd_uri_t uri_list = { .uri = "/",          .method = HTTP_GET,  .handler = list_handler };
    httpd_register_uri_handler(s_server, &uri_list);
    httpd_uri_t uri_diag = { .uri = "/diag",      .method = HTTP_GET,  .handler = diag_handler };
    httpd_register_uri_handler(s_server, &uri_diag);
    /* D235b：话筒自检——录 N 秒返回电平，用来分辨"没接麦/没声音"和"会话卡住"。 */
    httpd_uri_t uri_mic = { .uri = "/mictest",    .method = HTTP_GET,  .handler = mictest_handler };
    httpd_register_uri_handler(s_server, &uri_mic);
    httpd_uri_t uri_asrtest = { .uri = "/asrtest", .method = HTTP_GET, .handler = asrtest_handler };
    httpd_register_uri_handler(s_server, &uri_asrtest);
    httpd_uri_t uri_dns = { .uri = "/dns",        .method = HTTP_GET,  .handler = dns_handler };
    httpd_register_uri_handler(s_server, &uri_dns);
    httpd_uri_t uri_fx = { .uri = "/fx",          .method = HTTP_GET,  .handler = fx_handler };
    httpd_register_uri_handler(s_server, &uri_fx);
    httpd_uri_t uri_tododump = { .uri = "/tododump", .method = HTTP_GET, .handler = tododump_handler };
    httpd_register_uri_handler(s_server, &uri_tododump);
    httpd_uri_t uri_jpdiag = { .uri = "/jpdiag",  .method = HTTP_GET,  .handler = jpdiag_handler };
    httpd_register_uri_handler(s_server, &uri_jpdiag);
    httpd_uri_t uri_lockfb = { .uri = "/lockfb",  .method = HTTP_GET,  .handler = lockfb_handler };
    httpd_register_uri_handler(s_server, &uri_lockfb);
    httpd_uri_t uri_key = { .uri = "/key",        .method = HTTP_GET,  .handler = key_handler };
    httpd_register_uri_handler(s_server, &uri_key);
    httpd_uri_t uri_bledrop = { .uri = "/bledrop", .method = HTTP_GET, .handler = bledrop_handler };
    httpd_register_uri_handler(s_server, &uri_bledrop);
    httpd_uri_t uri_dino = { .uri = "/dino",      .method = HTTP_GET,  .handler = dino_handler };
    httpd_register_uri_handler(s_server, &uri_dino);
    httpd_uri_t uri_oled = { .uri = "/oled",      .method = HTTP_GET,  .handler = oled_handler };
    httpd_register_uri_handler(s_server, &uri_oled);
    httpd_uri_t uri_fb = { .uri = "/fb",          .method = HTTP_GET,  .handler = fb_handler };
    httpd_register_uri_handler(s_server, &uri_fb);
    httpd_uri_t uri_nvsprobe = { .uri = "/nvsprobe", .method = HTTP_GET, .handler = nvsprobe_handler };
    httpd_register_uri_handler(s_server, &uri_nvsprobe);
    httpd_uri_t uri_net = { .uri = "/net",        .method = HTTP_GET,  .handler = net_handler };
    httpd_register_uri_handler(s_server, &uri_net);
    httpd_uri_t uri_xzt = { .uri = "/xzt",        .method = HTTP_GET,  .handler = xz_test_handler };
    httpd_register_uri_handler(s_server, &uri_xzt);
    httpd_uri_t uri_xzs = { .uri = "/xzs",        .method = HTTP_GET,  .handler = xzs_handler };
    httpd_register_uri_handler(s_server, &uri_xzs);
    httpd_uri_t uri_xzset = { .uri = "/xzset",    .method = HTTP_GET,  .handler = xzset_handler };
    httpd_register_uri_handler(s_server, &uri_xzset);
    httpd_uri_t uri_xzsp_post = { .uri = "/xzsp", .method = HTTP_POST, .handler = xzsp_post_handler };
    httpd_register_uri_handler(s_server, &uri_xzsp_post);
    httpd_uri_t uri_xzsp_get = { .uri = "/xzsp",  .method = HTTP_GET,  .handler = xzsp_get_handler };
    httpd_register_uri_handler(s_server, &uri_xzsp_get);
    httpd_uri_t uri_wx = { .uri = "/wx",          .method = HTTP_GET,  .handler = wx_handler };
    httpd_register_uri_handler(s_server, &uri_wx);
    httpd_uri_t uri_pdict = { .uri = "/pdict",    .method = HTTP_GET,  .handler = pdict_handler };
    httpd_register_uri_handler(s_server, &uri_pdict);
    httpd_uri_t uri_pdict_post = { .uri = "/pdict", .method = HTTP_POST, .handler = pdict_upload_handler };
    httpd_register_uri_handler(s_server, &uri_pdict_post);
    httpd_uri_t uri_todoparse = { .uri = "/todoparse", .method = HTTP_GET, .handler = todoparse_handler };
    httpd_register_uri_handler(s_server, &uri_todoparse);
    httpd_uri_t uri_asrup = { .uri = "/asrup",    .method = HTTP_GET,  .handler = asrup_handler };
    httpd_register_uri_handler(s_server, &uri_asrup);
    httpd_uri_t uri_mem = { .uri = "/mem",        .method = HTTP_GET,  .handler = mem_handler };
    httpd_register_uri_handler(s_server, &uri_mem);
    httpd_uri_t uri_bat = { .uri = "/bat",        .method = HTTP_GET,  .handler = bat_handler };
    httpd_register_uri_handler(s_server, &uri_bat);
    httpd_uri_t uri_llmtest = { .uri = "/llmtest", .method = HTTP_GET, .handler = llmtest_handler };
    httpd_register_uri_handler(s_server, &uri_llmtest);
    httpd_uri_t uri_ota = { .uri = "/ota",        .method = HTTP_POST, .handler = ota_upload_handler };
    httpd_register_uri_handler(s_server, &uri_ota);
    httpd_uri_t uri_cfg_get = { .uri = "/cfg",    .method = HTTP_GET,  .handler = cfg_form_handler };
    httpd_register_uri_handler(s_server, &uri_cfg_get);
    httpd_uri_t uri_cfg_post = { .uri = "/cfg",   .method = HTTP_POST, .handler = cfg_post_handler };
    httpd_register_uri_handler(s_server, &uri_cfg_post);
    httpd_uri_t uri_wifi_get = { .uri = "/wifi",  .method = HTTP_GET,  .handler = setup_handler };
    httpd_register_uri_handler(s_server, &uri_wifi_get);
    httpd_uri_t uri_wifi_post = { .uri = "/wifi", .method = HTTP_POST, .handler = wifi_post_handler };
    httpd_register_uri_handler(s_server, &uri_wifi_post);
    httpd_uri_t uri_setup = { .uri = "/setup",    .method = HTTP_GET,  .handler = setup_handler };
    httpd_register_uri_handler(s_server, &uri_setup);
    httpd_uri_t uri_asr_get = { .uri = "/asr",    .method = HTTP_GET,  .handler = asr_form_handler };
    httpd_register_uri_handler(s_server, &uri_asr_get);
    httpd_uri_t uri_asr_post = { .uri = "/asr",   .method = HTTP_POST, .handler = asr_post_handler };
    httpd_register_uri_handler(s_server, &uri_asr_post);
    httpd_uri_t uri_dict_post = { .uri = "/dict", .method = HTTP_POST, .handler = dict_upload_handler };
    httpd_register_uri_handler(s_server, &uri_dict_post);
    httpd_uri_t uri_font_post = { .uri = "/fonts", .method = HTTP_POST, .handler = font_upload_handler };
    httpd_register_uri_handler(s_server, &uri_font_post);
    httpd_uri_t uri_wp_post = { .uri = "/wallpapers", .method = HTTP_POST, .handler = wallpaper_upload_handler };
    httpd_register_uri_handler(s_server, &uri_wp_post);
    httpd_uri_t uri_book_post = { .uri = "/books", .method = HTTP_POST, .handler = book_upload_handler };
    httpd_register_uri_handler(s_server, &uri_book_post);

    /* D541：文稿查看/下载合并成两条 query 路由，替代原来 64 条 /dl/<i> /file/<i>。 */
    httpd_uri_t uri_dl = { .uri = "/dl",          .method = HTTP_GET,  .handler = dl_handler };
    httpd_register_uri_handler(s_server, &uri_dl);
    httpd_uri_t uri_file = { .uri = "/file",      .method = HTTP_GET,  .handler = file_handler };
    httpd_register_uri_handler(s_server, &uri_file);

    ESP_LOGI(TAG, "httpd ready on http://%s/", AP_IP);
}

/* 下发 SoftAP 接口配置；start 与待机唤醒 restore 复用。 */
static void ap_apply_config(void){    wifi_config_t ap = {        .ap = {            .channel        = AP_CHANNEL,            .max_connection = 1,            .authmode       = WIFI_AUTH_OPEN,            .pmf_cfg        = { .required = false },        },    };    strncpy((char *)ap.ap.ssid, AP_SSID, sizeof(ap.ap.ssid) - 1);    ap.ap.ssid_len = (uint8_t)strlen(AP_SSID);    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &ap));}void wifi_ap_start(void){    if (s_started) return;    s_started = true;    /* WiFi 核心（netif / 事件循环 / STA+AP netif / wifi init / APSTA / start）     * 已由 wifi_sta_init() 开机统一完成；此处只配 AP 接口并起 HTTP 服务。 */    ESP_ERROR_CHECK(esp_event_handler_instance_register(        WIFI_EVENT, ESP_EVENT_ANY_ID, ap_event_handler, NULL, NULL));    ap_apply_config();    start_httpd();    s_ready = true;    ESP_LOGI(TAG, "AP up: SSID=%s channel=%d, open, http://%s/", AP_SSID, AP_CHANNEL, AP_IP);}void wifi_ap_restore(void){    /* #342 待机 esp_wifi_stop 后射频重启，重新下发 AP 配置恢复 beacon；       httpd 句柄在 stop 期间保留，这里不重建服务。 */    ap_apply_config();    s_ready = true;    ESP_LOGI(TAG, "AP restored: SSID=%s channel=%d, http://%s/", AP_SSID, AP_CHANNEL, AP_IP);}bool wifi_ap_ready(void)        { return s_ready; }const char *wifi_ap_ssid(void)  { return AP_SSID; }const char *wifi_ap_ip(void)    { return AP_IP; }
