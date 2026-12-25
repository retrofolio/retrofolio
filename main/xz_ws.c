/**
 * @file xz_ws.c
 * @brief 极简 WebSocket 客户端实现（移植自 oracle154 main/net/ws.c）。
 *
 * 与 oracle154 的差别只有三处：
 *  - 符号统一加 xzw_ 前缀，避免和本工程其它模块撞名；
 *  - 接收缓冲优先放 PSRAM（本工程内部堆常年只剩 33KB）；
 *  - 接收任务栈也放 PSRAM（本工程内部栈任务只剩 hb/httpd 几个名额）。
 */
#include "xz_ws.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_random.h"
#include "esp_tls.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/sockets.h"

static const char *TAG = "xzws";

#define XZW_RX_BUF 6144

static esp_tls_t        *s_tls;
static int               s_sock = -1;
static bool              s_open;
static SemaphoreHandle_t s_tx_lock;
static xzws_text_cb      s_on_text;
static xzws_bin_cb       s_on_bin;
static xzws_close_cb     s_on_close;
static uint8_t          *s_rxbuf;
static char              s_base64[32];

/* ---------- base64（只用来生成 Sec-WebSocket-Key） ---------- */
static void b64_16(const uint8_t *in, char *out)
{
    static const char T[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    int o = 0;
    for (int i = 0; i < 15; i += 3) {
        uint32_t v = (in[i] << 16) | (in[i + 1] << 8) | in[i + 2];
        out[o++] = T[(v >> 18) & 63];
        out[o++] = T[(v >> 12) & 63];
        out[o++] = T[(v >> 6) & 63];
        out[o++] = T[v & 63];
    }
    uint32_t v = (in[15] << 16);
    out[o++] = T[(v >> 18) & 63];
    out[o++] = T[(v >> 12) & 63];
    out[o++] = '=';
    out[o++] = '=';
    out[o] = 0;
}

/* ---------- 裸收发 ---------- */
static int raw_write(const uint8_t *d, int n)
{
    int sent = 0;
    while (sent < n) {
        int r;
        if (s_tls) {
            r = esp_tls_conn_write(s_tls, d + sent, n - sent);
        } else {
            r = send(s_sock, d + sent, n - sent, 0);
        }
        if (r <= 0) {
            return -1;
        }
        sent += r;
    }
    return sent;
}

static int raw_read(uint8_t *d, int n)
{
    if (s_tls) {
        return esp_tls_conn_read(s_tls, d, n);
    }
    return recv(s_sock, d, n, 0);
}

static int read_exact(uint8_t *d, int n)
{
    int got = 0;
    while (got < n) {
        if (!s_open) {
            return -1;
        }
        int r = raw_read(d + got, n - got);
        if (r <= 0) {
            return -1;
        }
        got += r;
    }
    return got;
}

/* ---------- 帧 ---------- */
static bool send_frame(uint8_t op, const uint8_t *payload, int len)
{
    if (!s_open) {
        return false;
    }
    uint8_t hdr[14];
    int h = 0;
    hdr[h++] = 0x80 | op;
    if (len < 126) {
        hdr[h++] = 0x80 | len;
    } else if (len < 65536) {
        hdr[h++] = 0x80 | 126;
        hdr[h++] = (len >> 8) & 0xFF;
        hdr[h++] = len & 0xFF;
    } else {
        hdr[h++] = 0x80 | 127;
        for (int i = 7; i >= 0; i--) {
            hdr[h++] = (uint8_t)((uint64_t)len >> (8 * i));
        }
    }
    uint8_t mask[4] = {esp_random() & 0xFF, esp_random() & 0xFF,
                       esp_random() & 0xFF, esp_random() & 0xFF};
    memcpy(hdr + h, mask, 4);
    h += 4;

    xSemaphoreTake(s_tx_lock, portMAX_DELAY);
    bool ok = raw_write(hdr, h) > 0;
    if (ok && len > 0) {
        uint8_t tmp[512];
        uint8_t *buf = (len <= (int)sizeof(tmp)) ? tmp : malloc(len);
        if (!buf) {
            ok = false;
        } else {
            for (int i = 0; i < len; i++) {
                buf[i] = payload[i] ^ mask[i & 3];
            }
            ok = raw_write(buf, len) > 0;
            if (buf != tmp) {
                free(buf);
            }
        }
    }
    xSemaphoreGive(s_tx_lock);
    if (!ok) {
        s_open = false;
    }
    return ok;
}

bool xzws_send_text(const char *s) { return send_frame(0x1, (const uint8_t *)s, (int)strlen(s)); }
bool xzws_send_bin(const uint8_t *d, int n) { return send_frame(0x2, d, n); }
bool xzws_is_open(void) { return s_open; }

/* ---------- 接收任务 ---------- */
static void rx_task(void *arg)
{
    (void)arg;
    uint8_t hdr[2];
    /* 拼帧缓冲放 PSRAM：单条 JSON 可能几百字节，音频帧 60~200 字节 */
    uint8_t *acc = heap_caps_malloc(XZW_RX_BUF, MALLOC_CAP_SPIRAM);
    bool acc_psram = (acc != NULL);
    if (!acc) {
        acc = malloc(XZW_RX_BUF);
    }
    if (!acc) {
        ESP_LOGE(TAG, "no mem for rx acc");
        s_open = false;
        vTaskDeleteWithCaps(NULL);
        return;
    }
    int acc_len = 0;
    uint8_t acc_op = 0;

    while (s_open) {
        if (read_exact(hdr, 2) != 2) {
            break;
        }
        uint8_t op = hdr[0] & 0x0F;
        bool fin = (hdr[0] & 0x80) != 0;
        uint64_t len = hdr[1] & 0x7F;
        bool masked = (hdr[1] & 0x80) != 0;
        if (len == 126) {
            uint8_t e[2];
            if (read_exact(e, 2) != 2) break;
            len = ((uint64_t)e[0] << 8) | e[1];
        } else if (len == 127) {
            uint8_t e[8];
            if (read_exact(e, 8) != 8) break;
            len = 0;
            for (int i = 0; i < 8; i++) len = (len << 8) | e[i];
        }
        uint8_t mask[4] = {0};
        if (masked && read_exact(mask, 4) != 4) {
            break;
        }
        if (len > XZW_RX_BUF) {
            ESP_LOGE(TAG, "frame too big %u", (unsigned)len);
            break;
        }
        uint8_t *p = s_rxbuf;
        if (len && read_exact(p, (int)len) != (int)len) {
            break;
        }
        if (masked) {
            for (uint64_t i = 0; i < len; i++) p[i] ^= mask[i & 3];
        }

        if (op == 0x9) {                        /* ping → pong */
            send_frame(0xA, p, (int)len);
            continue;
        }
        if (op == 0xA) continue;
        if (op == 0x8) {
            int code = (len >= 2) ? ((p[0] << 8) | p[1]) : 0;
            ESP_LOGW(TAG, "server closed code=%d reason=%.80s", code,
                     (len > 2) ? (const char *)p + 2 : "");
            break;
        }
        if (op == 0x1 || op == 0x2) {
            acc_op = op;
            acc_len = 0;
        } else if (op != 0x0) {
            continue;
        }
        if (acc_len + (int)len <= XZW_RX_BUF) {
            memcpy(acc + acc_len, p, (int)len);
            acc_len += (int)len;
        }
        if (!fin) continue;
        if (acc_op == 0x1) {
            acc[acc_len] = 0;
            if (s_on_text) s_on_text((const char *)acc, acc_len);
        } else if (acc_op == 0x2 && s_on_bin) {
            s_on_bin(acc, acc_len);
        }
        acc_len = 0;
    }

    if (acc_psram) {
        heap_caps_free(acc);
    } else {
        free(acc);
    }
    bool was = s_open;
    s_open = false;
    ESP_LOGW(TAG, "rx task exit, was_open=%d", (int)was);
    if (was && s_on_close) s_on_close();
    vTaskDeleteWithCaps(NULL);
}

/* ---------- 连接 ---------- */
bool xzws_open(const char *url, const char *bearer, const char *device_id,
               const char *client_id, const char *ua,
               xzws_text_cb on_text, xzws_bin_cb on_bin, xzws_close_cb on_close)
{
    if (s_open) return true;
    if (!s_rxbuf) {
        s_rxbuf = heap_caps_malloc(XZW_RX_BUF, MALLOC_CAP_SPIRAM);
        if (!s_rxbuf) s_rxbuf = malloc(XZW_RX_BUF);
        if (!s_rxbuf) {
            ESP_LOGE(TAG, "no mem for rx buf");
            return false;
        }
    }
    if (!s_tx_lock) s_tx_lock = xSemaphoreCreateMutex();
    s_on_text = on_text;
    s_on_bin = on_bin;
    s_on_close = on_close;

    bool tls = strncmp(url, "wss://", 6) == 0;
    const char *p = url + (tls ? 6 : (strncmp(url, "ws://", 5) == 0 ? 5 : 0));
    char host[96];
    int hn = 0;
    while (*p && *p != ':' && *p != '/' && hn < (int)sizeof(host) - 1) host[hn++] = *p++;
    host[hn] = 0;
    int port = tls ? 443 : 80;
    if (*p == ':') {
        port = atoi(p + 1);
        while (*p && *p != '/') p++;
    }
    const char *path = (*p == '/') ? p : "/";

    int64_t t0 = esp_timer_get_time();
    if (tls) {
        esp_tls_cfg_t cfg = {
            .crt_bundle_attach = esp_crt_bundle_attach,
            .timeout_ms = 20000,
        };
        s_tls = esp_tls_init();
        if (!s_tls || esp_tls_conn_new_sync(host, strlen(host), port, &cfg, s_tls) != 1) {
            ESP_LOGE(TAG, "tls connect %s:%d fail", host, port);
            if (s_tls) {
                esp_tls_conn_destroy(s_tls);
                s_tls = NULL;
            }
            return false;
        }
        /* D274：Opus 一帧才 100~200 字节，Nagle + 延迟 ACK 会把每帧卡住 ~40ms
           （实测 200 帧上传 7002ms）。关掉 Nagle，小包立刻发。 */
        int fd = -1;
        if (esp_tls_get_conn_sockfd(s_tls, &fd) == ESP_OK && fd >= 0) {
            int one = 1;
            setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        }
    } else {
        struct sockaddr_in sa = {0};
        sa.sin_family = AF_INET;
        sa.sin_port = htons(port);
        sa.sin_addr.s_addr = inet_addr(host);
        s_sock = socket(AF_INET, SOCK_STREAM, 0);
        if (s_sock < 0 || connect(s_sock, (struct sockaddr *)&sa, sizeof(sa)) != 0) {
            ESP_LOGE(TAG, "tcp connect %s:%d fail", host, port);
            if (s_sock >= 0) {
                close(s_sock);
                s_sock = -1;
            }
            return false;
        }
    }
    ESP_LOGI(TAG, "tls %lld ms", (long long)((esp_timer_get_time() - t0) / 1000));
    s_open = true;

    uint8_t rnd[16];
    esp_fill_random(rnd, sizeof(rnd));
    b64_16(rnd, s_base64);

    char req[768];
    int n = snprintf(req, sizeof(req),
                     "GET %s HTTP/1.1\r\n"
                     "Host: %s\r\n"
                     "Upgrade: websocket\r\n"
                     "Connection: Upgrade\r\n"
                     "Sec-WebSocket-Key: %s\r\n"
                     "Sec-WebSocket-Version: 13\r\n"
                     "Authorization: Bearer %s\r\n"
                     "Protocol-Version: 1\r\n"
                     "Device-Id: %s\r\n"
                     "Client-Id: %s\r\n"
                     "User-Agent: %s\r\n\r\n",
                     path, host, s_base64, bearer ? bearer : "",
                     device_id ? device_id : "", client_id ? client_id : "",
                     ua ? ua : "Retrofolio/1.0");
    if (raw_write((const uint8_t *)req, n) <= 0) {
        ESP_LOGE(TAG, "handshake write fail");
        xzws_close();
        return false;
    }

    char resp[1024];
    int total = 0;
    while (total < (int)sizeof(resp) - 1) {
        int r = raw_read((uint8_t *)resp + total, 1);
        if (r <= 0) break;
        total += r;
        if (total >= 4 && memcmp(resp + total - 4, "\r\n\r\n", 4) == 0) break;
    }
    resp[total] = 0;
    if (strstr(resp, "101") == NULL) {
        ESP_LOGE(TAG, "handshake rejected: %.80s", resp);
        xzws_close();
        return false;
    }
    ESP_LOGI(TAG, "connected %s", url);

    if (xTaskCreateWithCaps(rx_task, "xzws_rx", 6144, NULL, 6, NULL,
                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        ESP_LOGE(TAG, "rx task create fail");
        xzws_close();
        return false;
    }
    return true;
}

void xzws_close(void)
{
    bool was = s_open;
    s_open = false;
    if (s_tls) {
        esp_tls_conn_destroy(s_tls);
        s_tls = NULL;
    }
    if (s_sock >= 0) {
        close(s_sock);
        s_sock = -1;
    }
    if (was) ESP_LOGW(TAG, "closed by us");
}
