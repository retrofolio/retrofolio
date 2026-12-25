/**
 * @file llm_client.c
 * @brief OpenAI 兼容对话客户端实现（移植自 oracle154 main/net/llm.c）。
 *
 * 与原版差异：
 *  - 配置改读 settings_store（不再有 netcfg_t）；网络就绪改判 wifi_sta_has_ip()；
 *  - 去掉天气模块依赖，模块自包含；
 *  - 请求体思考开关按家区分（智谱 thinking.type=disabled，vLLM 系 enable_thinking）。
 */
#include "llm_client.h"
#include "psram_guard.h"

#include <stdlib.h>
#include <string.h>

#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "settings_store.h"
#include "wifi_sta.h"

static const char *TAG = "llm";

#define RESP_CAP 8192          /* 响应缓冲，够放 800 token 的 JSON */
#define BODY_CAP 4096          /* 请求体（中文 UTF-8 直出，牌义提示词约 1.2KB） */
#define PSTR_CAP 1152          /* system/user 转义后各一份 */

#define LLM_WAIT_MS   45000    /* 等锁总预算：一次请求 6~14s、最长两轮供应商，够排一个 */
#define LLM_HEAP_WAIT 4000     /* 内部堆不够时先让出 4s（别的请求刚放锁那一瞬最容易误判） */
/* 内部堆门槛：原来 48KB 是按「TLS in 缓冲 16KB」估的，但本机内部最大连续块
   实测只有 22KB，48KB 永远够不上，塔罗在设备上从未成功过一次。
   sdkconfig 已把 MBEDTLS_SSL_IN_CONTENT_LEN 降到 4096（连接省 12KB），
   这里同步降到 24KB：够 mbedtls 握手 + mbedtls 自身静态结构，剩下的缓冲走 PSRAM。 */
#define LLM_HEAP_MIN  (24 * 1024)

static char *s_resp;
static int   s_resp_len;
static int   s_resp_cap;

/* 一家服务商一个槽：0=智谱 1=硅基流动 2=备用 */
typedef struct {
    char    model[48];
    uint8_t prov;
} llm_try_t;

/* 一家配置的快照：一次请求里只读一趟 NVS，避免每个候选都开一次 */
typedef struct {
    char url[96];
    char key[80];
    char model[96];
    char alt[96];
} llm_prov_t;

static char        s_win[48];      /* 上次把字答回来的那家 + 模型：下次排第一个 */
static uint8_t     s_win_prov;
static int32_t     s_lat[SET_LLM_PROV_N]; /* D275：各家实测耗时（ms，0=还没测过），
                                            解牌时按它排序，谁快先用谁 */
static int64_t     s_pbad[SET_LLM_PROV_N]; /* 某家 key 不对/欠费被拒的时刻（秒），10 分钟内不再试 */

/* D237：塔罗/待办 AI 任务栈在 PSRAM，任务内读 NVS 会断言崩（表现为「内存不足」/
   直接重启）。配置在内部栈里预热一次，之后各任务只读这份 RAM 快照。 */
static llm_prov_t s_cache[SET_LLM_PROV_N];
static bool       s_cache_ok;

void llm_client_preload(void)
{
    if (psram_stack_active()) return;
    for (int i = 0; i < SET_LLM_PROV_N; i++) {
        settings_get_llm(i, s_cache[i].url, sizeof(s_cache[i].url),
                         s_cache[i].key, sizeof(s_cache[i].key),
                         s_cache[i].model, sizeof(s_cache[i].model),
                         s_cache[i].alt, sizeof(s_cache[i].alt));
    }
    s_cache_ok = true;
    ESP_LOGI(TAG, "providers preloaded (p1 key=%d p2 key=%d)",
             s_cache[0].key[0] ? 1 : 0, (SET_LLM_PROV_N > 1) ? (s_cache[1].key[0] ? 1 : 0) : 0);
}

static void load_prov(llm_prov_t *p)
{
    if (!s_cache_ok) {
        llm_client_preload();
        if (!s_cache_ok) {
            memset(p, 0, sizeof(llm_prov_t) * SET_LLM_PROV_N);
            return;
        }
    }
    memcpy(p, s_cache, sizeof(llm_prov_t) * SET_LLM_PROV_N);
}

static int push_try(llm_try_t *dst, int n, int max, uint8_t prov, const char *model)
{
    if (n >= max || !model || !*model) {
        return n;
    }
    for (int i = 0; i < n; i++) {
        if (dst[i].prov == prov && strcmp(dst[i].model, model) == 0) {
            return n;                       /* 已经排过 */
        }
    }
    snprintf(dst[n].model, sizeof(dst[n].model), "%s", model);
    dst[n].prov = prov;
    return n + 1;
}

/* 逗号分隔的模型列表，逐个塞进顺序表 */
static int add_list(llm_try_t *dst, int n, int max, uint8_t prov, const char *list)
{
    const char *p = list;
    while (p && *p && n < max) {
        const char *q = strchr(p, ',');
        int len = q ? (int)(q - p) : (int)strlen(p);
        while (len > 0 && *p == ' ') {
            p++;
            len--;
        }
        while (len > 0 && p[len - 1] == ' ') {
            len--;
        }
        if (len > 0 && len < 48) {
            char tmp[48];
            snprintf(tmp, sizeof(tmp), "%.*s", len, p);
            n = push_try(dst, n, max, prov, tmp);
        }
        if (!q) {
            break;
        }
        p = q + 1;
    }
    return n;
}

bool llm_ready(void)
{
    llm_prov_t p[SET_LLM_PROV_N];
    load_prov(p);
    for (int i = 0; i < SET_LLM_PROV_N; i++) {
        if (p[i].url[0] && p[i].key[0] && p[i].model[0]) {
            return true;
        }
    }
    return false;
}

/* D275：不再写死「智谱优先」，改成按实测耗时排序——每家成功一次就记下本次
   端到端耗时（EWMA），下次按小到大排，谁快就把谁放前面；还没测过的（0）先试
   一次拿样本。某家被拒（401/402/403）仍由 s_pbad 拉黑 10 分钟。 */
static int build_order(llm_try_t *dst, int max, const llm_prov_t *p)
{
    int idx[SET_LLM_PROV_N], m = 0;
    for (int i = 0; i < SET_LLM_PROV_N; i++) {
        if (p[i].url[0] && p[i].key[0]) idx[m++] = i;
    }
    for (int i = 0; i < m - 1; i++) {
        int best = i;
        for (int j = i + 1; j < m; j++) {
            int32_t aj = s_lat[idx[j]] > 0 ? s_lat[idx[j]] : 0;
            int32_t ab = s_lat[idx[best]] > 0 ? s_lat[idx[best]] : 0;
            if (aj < ab) best = j;
        }
        if (best != i) { int t = idx[i]; idx[i] = idx[best]; idx[best] = t; }
    }
    int n = 0;
    for (int i = 0; i < m; i++) {
        const int k = idx[i];
        n = push_try(dst, n, max, (uint8_t)k, p[k].model);
        n = add_list(dst, n, max, (uint8_t)k, p[k].alt);
    }
    if (s_win[0] && n > 1) {
        /* 上次赢的模型顶到最前（同一家可能有多个备选模型） */
        for (int i = 1; i < n; i++) {
            if (strcmp(dst[i].model, s_win) == 0) {
                llm_try_t t = dst[i];
                memmove(&dst[1], &dst[0], sizeof(llm_try_t) * i);
                dst[0] = t;
                break;
            }
        }
    }
    return n;
}

/* JSON 字符串转义：只处理 " \\ \n \r \t，其余原样（中文是 UTF-8 直出） */
static int json_escape(char *dst, int cap, const char *src)
{
    int n = 0;
    for (; *src && n < cap - 2; src++) {
        unsigned char c = (unsigned char)*src;
        if (c == '"' || c == '\\') {
            dst[n++] = '\\';
            dst[n++] = (char)c;
        } else if (c == '\n') {
            dst[n++] = '\\';
            dst[n++] = 'n';
        } else if (c == '\r') {
            dst[n++] = '\\';
            dst[n++] = 'r';
        } else if (c == '\t') {
            dst[n++] = '\\';
            dst[n++] = 't';
        } else if (c < 0x20) {
            dst[n++] = ' ';
        } else {
            dst[n++] = (char)c;
        }
    }
    dst[n] = 0;
    return n;
}

/* D253：把一次请求拆成三段计时，用来分辨「设备 TLS 握手慢」和「服务端排队慢」。
   t_conn = TCP+TLS+cert bundle 校验完；t_hdr = 首字节响应头到；t_body = 正文收完。 */
static volatile int s_t_conn, s_t_hdr, s_t_body, s_t_perf, s_t_clean;
static int64_t s_t0;

int llm_phase_ms(int *conn, int *hdr, int *body)
{
    if (conn) *conn = s_t_conn;
    if (hdr)  *hdr  = s_t_hdr;
    if (body) *body = s_t_body;
    return 0;
}

int llm_phase2_ms(int *perf, int *clean)
{
    if (perf)  *perf  = s_t_perf;
    if (clean) *clean = s_t_clean;
    return 0;
}

static esp_err_t evt(esp_http_client_event_t *e)
{
    if (e->event_id == HTTP_EVENT_ON_CONNECTED) {
        s_t_conn = (int)((esp_timer_get_time() - s_t0) / 1000);
    } else if (e->event_id == HTTP_EVENT_ON_HEADER) {
        if (!s_t_hdr) s_t_hdr = (int)((esp_timer_get_time() - s_t0) / 1000);
    } else if (e->event_id == HTTP_EVENT_ON_DATA) {
        int room = s_resp_cap - s_resp_len - 1;
        int n = e->data_len < room ? e->data_len : room;
        if (n > 0 && s_resp) {
            memcpy(s_resp + s_resp_len, e->data, n);
            s_resp_len += n;
            s_resp[s_resp_len] = 0;
        }
    } else if (e->event_id == HTTP_EVENT_ON_FINISH) {
        s_t_body = (int)((esp_timer_get_time() - s_t0) / 1000);
        if (!s_t_hdr) s_t_hdr = s_t_body;
    }
    return ESP_OK;
}

/* 从响应里把 "\"content\":\"" 之后的内容抠出来。
 * 有的服务商会在 choices[0] 里同时塞空的 delta 和真实的 message，
 * 所以不取第一个 content，而是挨个抠、留最长的那个。 */
static bool pick_one(const char *json, char *out, size_t cap, const char **next)
{
    const char *p = strstr(json, "\"content\"");
    if (!p) {
        return false;
    }
    p = strchr(p, ':');
    if (!p) {
        return false;
    }
    p++;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
        p++;
    }
    if (*p != '"') {
        return false;                      /* null 或非字符串 */
    }
    p++;

    size_t n = 0;
    while (*p && n < cap - 1) {
        if (*p == '\\') {
            p++;
            switch (*p) {
            case 'n': out[n++] = '\n'; p++; break;
            case 't': out[n++] = ' ';  p++; break;
            case 'r': p++; break;
            case '"': out[n++] = '"';  p++; break;
            case '\\': out[n++] = '\\'; p++; break;
            case '/': out[n++] = '/';  p++; break;
            case 'u': {
                /* \uXXXX：只翻译 ASCII 区，其余退化成空格（中文一般是裸 UTF-8） */
                if (p[1] && p[2] && p[3] && p[4]) {
                    char hex[5] = {p[1], p[2], p[3], p[4], 0};
                    long v = strtol(hex, NULL, 16);
                    out[n++] = (v >= 0x20 && v < 0x7F) ? (char)v : ' ';
                    p += 5;
                } else {
                    p++;
                }
                break;
            }
            default: out[n++] = *p ? *p : ' '; p++; break;
            }
        } else if (*p == '"') {
            break;
        } else {
            out[n++] = *p++;
        }
    }
    out[n] = 0;
    *next = *p ? p + 1 : p;    /* 空串也认，交给上层按长度挑 */
    return true;
}

static bool pick_content(const char *json, char *out, size_t cap)
{
    static char tmp[4096];
    size_t best = 0;
    const char *p = json;
    bool ok = false;
    while (p && *p) {
        if (!pick_one(p, tmp, sizeof(tmp), &p)) {
            break;
        }
        size_t n = strlen(tmp);
        if (n > best && n < cap) {
            memcpy(out, tmp, n + 1);
            best = n;
            ok = true;
        }
    }
    if (ok) {
        out[best] = 0;
    }
    return ok;
}

/* 大块缓冲优先放 PSRAM：TLS 握手本来就吃内部 RAM */
static void *ps_alloc(size_t n)
{
    void *p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? p : malloc(n);
}

static int llm_chat_locked(const char *system, const char *user, char *out, size_t cap)
{
    llm_prov_t prov[SET_LLM_PROV_N];
    load_prov(prov);

    if (!out || cap < 8) {
        return -4;
    }
    out[0] = 0;

    char *body = ps_alloc(BODY_CAP);
    s_resp = ps_alloc(RESP_CAP);
    char *es = ps_alloc(PSTR_CAP);
    char *eu = ps_alloc(PSTR_CAP);
    if (!body || !s_resp || !es || !eu) {
        free(body);
        free(s_resp);
        s_resp = NULL;
        free(es);
        free(eu);
        return -5;
    }
    s_resp_len = 0;
    s_resp_cap = RESP_CAP;
    s_resp[0] = 0;

    json_escape(es, PSTR_CAP, system);
    json_escape(eu, PSTR_CAP, user);

    /* 免费池忙起来是账号级的 429，原地睡几秒等于白等。
       手上有几家几模就轮流打，一个被拒立刻换下一个，两轮内谁先答上来用谁。 */
    llm_try_t order[8];
    int nm = build_order(order, 8, prov);
    if (nm <= 0) {
        free(es);
        free(eu);
        free(body);
        free(s_resp);
        s_resp = NULL;
        return -2;
    }

    esp_err_t err = ESP_FAIL;
    int status = 0;
    int64_t t0 = esp_timer_get_time();
    for (int pass = 0; pass < 2; pass++) {
        bool done = false;
        for (int i = 0; i < nm; i++) {
            uint8_t pr = order[i].prov;
            int64_t now_s = esp_timer_get_time() / 1000000;
            if (s_pbad[pr] && now_s - s_pbad[pr] < 600) {
                continue;                /* 刚被判欠费/key 无效，十分钟内别再来 */
            }
            const char *base = prov[pr].url;
            int bl = (int)strlen(base);
            while (bl > 0 && base[bl - 1] == '/') {
                bl--;
            }
            char url[160];
            if (strstr(base, "chat/completions")) {   /* 配置里已经是完整端点 */
                snprintf(url, sizeof(url), "%.*s", bl, base);
            } else {
                snprintf(url, sizeof(url), "%.*s/chat/completions", bl, base);
            }
            /* 智谱用 thinking.type=disabled 关思考；硅基/其他（vLLM 系）只认
               enable_thinking，不关会先吐几千字推理，实测 70~110 秒才出正文。 */
            snprintf(body, BODY_CAP,
                     "{\"model\":\"%s\",\"messages\":["
                     "{\"role\":\"system\",\"content\":\"%s\"},"
                     "{\"role\":\"user\",\"content\":\"%s\"}],"
                     "\"temperature\":0.9,\"max_tokens\":1400,\"stream\":false%s}",
                     order[i].model, es, eu,
                     pr == 0 ? ",\"thinking\":{\"type\":\"disabled\"}"
                             : ",\"enable_thinking\":false");
            s_resp_len = 0;
            s_resp[0] = 0;

            esp_http_client_config_t cfg = {
                .url = url,
                .method = HTTP_METHOD_POST,
                .event_handler = evt,
                .crt_bundle_attach = esp_crt_bundle_attach,
                .timeout_ms = 90000,
                .buffer_size = 2048,
            };
            esp_http_client_handle_t cli = esp_http_client_init(&cfg);
            if (!cli) {
                continue;
            }
            char auth[128];
            snprintf(auth, sizeof(auth), "Bearer %s", prov[pr].key);
            esp_http_client_set_header(cli, "Content-Type", "application/json");
            esp_http_client_set_header(cli, "Authorization", auth);
            esp_http_client_set_post_field(cli, body, (int)strlen(body));

            ESP_LOGI(TAG, "[%d/%d p%d] try %s ...", i + 1, nm, pr, order[i].model);
            s_t_conn = s_t_hdr = s_t_body = 0;
            s_t_perf = s_t_clean = 0;
            s_t0 = esp_timer_get_time();
            err = esp_http_client_perform(cli);
            s_t_perf = (int)((esp_timer_get_time() - s_t0) / 1000);
            status = esp_http_client_get_status_code(cli);
            esp_http_client_cleanup(cli);
            s_t_clean = (int)((esp_timer_get_time() - s_t0) / 1000);
            ESP_LOGI(TAG,
                     "p%d %s pass=%d -> err=%d status=%d %dms "
                     "(conn=%d hdr=%d body=%d perf=%d clean=%d)",
                     pr, order[i].model, pass, (int)err, status,
                     (int)((esp_timer_get_time() - t0) / 1000), s_t_conn, s_t_hdr,
                     s_t_body, s_t_perf, s_t_clean);
            if (err == ESP_OK && status == 200) {
                strncpy(s_win, order[i].model, sizeof(s_win) - 1);
                s_win[sizeof(s_win) - 1] = 0;
                s_win_prov = pr;
                /* D275：记下这家的实测耗时（EWMA），下次按快慢排序 */
                s_lat[pr] = s_lat[pr] > 0 ? (s_lat[pr] * 3 + s_t_perf) / 4 : s_t_perf;
                done = true;
                break;
            }
            if (status == 401 || status == 402 || status == 403) {
                s_pbad[pr] = esp_timer_get_time() / 1000000;
                ESP_LOGW(TAG, "p%d refused (%d), 换下一家", pr, status);
            }
        }
        if (done) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(1200));  /* 一轮全废，歇一下再整轮重来 */
    }
    free(es);
    free(eu);
    free(body);

    bool ok = false;
    if (err == ESP_OK && status == 200 && s_resp && s_resp_len > 0) {
        ok = pick_content(s_resp, out, cap);
    }
    if (!ok && s_resp && s_resp_len > 0) {
        ESP_LOGW(TAG, "status=%d resp=%.300s", status, s_resp);
    }
    free(s_resp);
    s_resp = NULL;
    s_resp_cap = 0;
    return err == ESP_OK ? status : -1;
}

/* 同一时刻只允许一个请求：静态 s_resp 是共享的，两个任务并发会互相
 * free 掉对方还在用的响应缓冲；TLS 握手也要吃几十 KB 内部 RAM。 */
static SemaphoreHandle_t s_lock;

/* D252：给 /llmtest 用——回报上次答回来的那家/那个模型，方便判断慢的是谁。 */
const char *llm_last_model(void)
{
    return s_win[0] ? s_win : (const char *)"-";
}

bool llm_busy(void)
{
    if (!s_lock) {
        return false;
    }
    if (xSemaphoreTake(s_lock, 0) == pdTRUE) {
        xSemaphoreGive(s_lock);
        return false;
    }
    return true;
}

/* 每个进来的请求领一个序号。排队期间如果后面又来了更新的请求，
 * 序号就被超越，自己立刻退出，把锁和网络让给最后那个。 */
static volatile int s_req_seq;

int llm_chat(const char *system, const char *user, char *out, size_t cap)
{
    if (!llm_ready()) {
        return -2;
    }
    if (!wifi_sta_has_ip()) {
        /* [D438b] 网络按需后可能已空闲断开：先临时抬网再判，4s 内拿不到 IP 才报 -3。 */
        wifi_sta_net_ensure(4000);
    }
    if (!wifi_sta_has_ip()) {
        return -3;
    }
    if (!s_lock) {
        s_lock = xSemaphoreCreateMutex();
        if (!s_lock) {
            return -8;
        }
    }
    int me = __atomic_add_fetch((int *)&s_req_seq, 1, __ATOMIC_SEQ_CST);

    int waited = 0;
    while (xSemaphoreTake(s_lock, pdMS_TO_TICKS(200)) != pdTRUE) {
        if (me != s_req_seq) {
            ESP_LOGI(TAG, "req %d superseded while waiting", me);
            return -9;
        }
        waited += 200;
        if (waited >= LLM_WAIT_MS) {
            ESP_LOGW(TAG, "busy, drop request after %d ms", waited);
            return -6;
        }
    }
    if (me != s_req_seq) {
        ESP_LOGI(TAG, "req %d superseded at lock", me);
        xSemaphoreGive(s_lock);
        return -9;
    }

    /* D256：这里原来会为「内部堆不足」白等最多 4 秒，可后面无论够不够都照样发请求，
       纯属白烧时间（实测每次请求固定多 4000ms）。改为只采样一次、只告警。 */
    size_t in_free = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (in_free < LLM_HEAP_MIN) {
        /* 只告警不拦：TLS 收缓冲已改走 PSRAM（EXTERNAL_MEM_ALLOC），
           内部堆紧一点也能握上手；硬拦会把本来能成的请求直接判成「内存不足」。 */
        ESP_LOGW(TAG, "internal heap %u B below %u, try anyway",
                 (unsigned)in_free, (unsigned)LLM_HEAP_MIN);
    }
    int r = llm_chat_locked(system, user, out, cap);
    xSemaphoreGive(s_lock);
    return r;
}

const char *llm_status_text(int status)
{
    switch (status) {
    case -2: return "没填模型 key";
    case -3: return "WiFi 没连上";
    case -4: return "请求参数不对";
    case -5: return "内存不足";
    case -6: return "等模型超时";
    case -7: return "内存不足";
    case -8: return "初始化失败";
    case -9: return "已取消";
    case 200: return "";
    case 401:
    case 402:
    case 403: return "key 无效或欠费";
    case 429: return "模型限流";
    default: return "请求失败";
    }
}