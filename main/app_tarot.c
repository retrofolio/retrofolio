/**
 * @file app_tarot.c
 * @brief 塔罗抽牌 + AI 解读（#415 / #416）。
 *
 * 随机：改走 rng.c 的自建熵池（移植自 oracle154），拒绝采样抹掉取模偏差；
 *       抽牌前把按键/时序熵掺进池子（tarot_add_entropy）。
 * 解读：提示词与系统角色照抄 oracle154 那套（书面语、280~360 字、按位置逐一、
 *       结尾给一件今天可做之事、不分点不复述牌义），请求走 llm_client。
 */
#include "app_tarot.h"
#include "llm_client.h"
#include "rng.h"
#include "tarot_meaning.h"
#include "settings_store.h"
#include "editor.h"
#include "doc_store.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "wifi_sta.h"

static const char *TAG = "tarot";

#define TAROT_TASK_CAPS (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)

/* ── 抽牌 ──────────────────────────────────────────────────────────────── */

void tarot_reset(tarot_state_t *st)
{
    if (!st) return;
    st->stage = TAROT_STAGE_DRAW;
    for (int i = 0; i < TAROT_SPREAD; i++) {
        st->idx[i] = -1;
        st->rev[i] = 0;
    }
    st->drawn = 0;
    st->read_page = 0;
    st->ai_page = 0;
    st->ai_state = TAROT_AI_IDLE;
}

void tarot_new_reading(tarot_state_t *st)
{
    tarot_ai_cancel();
    tarot_reset(st);
}

void tarot_add_entropy(uint32_t v)
{
    rng_add_entropy(v);
}

void tarot_reveal_next(tarot_state_t *st)
{
    if (!st) return;
    if (st->drawn < 0) st->drawn = 0;
    if (st->drawn >= TAROT_SPREAD) return;

    /* 抽一张与已翻开的不重复的牌：78 张里最多只占 2 张，重复概率低，
       撞上了直接重抽，比建剩余池便宜。 */
    int idx = 0;
    int guard = 0;
    do {
        idx = (int)rng_below(TAROT_CARD_COUNT);
        guard++;
        bool dup = false;
        for (int i = 0; i < st->drawn; i++) {
            if (st->idx[i] == idx) { dup = true; break; }
        }
        if (!dup) break;
    } while (guard < 40);
    if (guard >= 40) {
        /* 极端兜底：顺序找一张没被占的，保证一定有牌可出。 */
        for (idx = 0; idx < TAROT_CARD_COUNT; idx++) {
            bool dup = false;
            for (int i = 0; i < st->drawn; i++) {
                if (st->idx[i] == idx) { dup = true; break; }
            }
            if (!dup) break;
        }
    }

    const int slot = st->drawn;
    st->idx[slot] = (int8_t)idx;
    st->rev[slot] = (uint8_t)(rng_below(2) != 0);
    st->drawn++;
    st->ai_state = TAROT_AI_IDLE;

    ESP_LOGI(TAG, "第 %d 张：%s（%s）%d,%d,%d", st->drawn, tarot_name[idx],
             st->rev[slot] ? "逆位" : "正位", st->idx[0],
             st->drawn > 1 ? st->idx[1] : -1, st->drawn > 2 ? st->idx[2] : -1);
}

/* ── AI 解读 ───────────────────────────────────────────────────────────── */

#define AI_TEXT_CAP 3072

static volatile int s_ai_state;      /* tarot_ai_state_t */
static volatile int s_ai_gen;        /* 每次请求 +1，旧结果按代号丢弃 */
static char s_ai_text[AI_TEXT_CAP];
static char s_ai_status[40];

/* 请求发出时的牌面快照：任务里不再碰 ui 结构，避免和主循环抢数据。 */
static int8_t  s_req_idx[TAROT_SPREAD];
static uint8_t s_req_rev[TAROT_SPREAD];

/* 缓冲被写满时退回最后一个完整句子，别让人读到半句话。 */
static void trim_to_sentence(char *s)
{
    const uint8_t *p = (const uint8_t *)s;
    char *last = NULL;
    while (*p) {
        if (p[0] == 0xE3 && p[1] == 0x80 && p[2] == 0x82) {         /* 。 */
            last = (char *)p + 3;
        } else if (p[0] == 0xEF && p[1] == 0xBC &&
                   (p[2] == 0x81 || p[2] == 0x9F)) {                 /* ！ ？ */
            last = (char *)p + 3;
        } else if (p[0] == 0xEF && p[1] == 0xBC && p[2] == 0x9B) {   /* ； */
            last = (char *)p + 3;
        } else if (p[0] == 0xE2 && p[1] == 0x80 && p[2] == 0xA6) {   /* … */
            last = (char *)p + 3;
        }
        p++;
    }
    if (last) {
        *last = 0;
    }
}

static void tarot_ai_task(void *arg)
{
    int gen = (int)(intptr_t)arg;

    /* 首点就发请求：WiFi 可能还在连，干等一会儿再打，别把重试次数浪费在没网的上。 */
    for (int w = 0; w < 40 && !wifi_sta_has_ip(); w++) {
        vTaskDelay(pdMS_TO_TICKS(300));
    }
    if (gen != s_ai_gen) {
        vTaskDeleteWithCaps(NULL);
        return;
    }

    char prompt[640];
    int n = 0;
    n += snprintf(prompt + n, sizeof(prompt) - n, "我抽到的三张塔罗牌：\n");
    for (int i = 0; i < TAROT_SPREAD && n < (int)sizeof(prompt) - 160; i++) {
        if (s_req_idx[i] < 0) continue;
        n += snprintf(prompt + n, sizeof(prompt) - n, "%d. %s（%s）：%s\n",
                      i + 1, tarot_name[s_req_idx[i]],
                      s_req_rev[i] ? "逆位" : "正位",
                      s_req_rev[i] ? tarot_rev[s_req_idx[i]] : tarot_up[s_req_idx[i]]);
    }
    snprintf(prompt + n, sizeof(prompt) - n,
             "请按上面的位置顺序写成一段解读。用书面语、正式详实，不要口语。"
             "括号里的牌义只是给你理解牌面用的，不要照抄，也不要逐句改写。");

    /* D393：用户反馈"解读重复多"。根源是模型把同一句判断换个说法往三个位置各写一遍，
       所以这里把"不许跨位置重复"写成硬约束，并给出每个位置该说什么的分工。 */
    static const char *sys =
        "你是塔罗解读人。文风要求：书面语，正式、详实、克制，句子短而完整。"
        "禁止口语化——不用语气词（吧、呢、啊、嘛、呀）、不用口头插入语"
        "（其实、说白了、老实说、你会发现、不妨、咱们）、不用网络用语和感叹号，"
        "不寒暄、不反问、不煽情、不说教、不承诺结果，不提医疗法律投资建议。"
        "硬性要求：三张牌各写各的位置，禁止把同一句判断换个说法重复三遍；"
        "每张牌必须给出与前一张不同的信息——处境、牵制它的力、以及它把事情推向哪里，"
        "三者各占一句，不复述牌义原文，不堆同义形容词。"
        "整体态势只写一次，不要在每个位置开头重新总结全盘。"
        "写 380 到 520 字：先用两句说这组牌的整体态势，"
        "再按过去、现在、未来逐一说明（每张三句，互相不可替换），"
        "最后给一件今天可做之事，并补一句值得留意的细节。"
        "不分点、不加小标题、不用序号，收尾干净，不要祝福语和结束语。";

    char *buf = heap_caps_malloc(4096, TAROT_TASK_CAPS);
    if (!buf) {
        buf = malloc(4096);
    }

    if (buf) {
        int st = llm_chat(sys, prompt, buf, 4096);
        if (gen != s_ai_gen) {
            ESP_LOGI(TAG, "ai gen %d 已过期，丢弃（status=%d）", gen, st);
            free(buf);
            vTaskDeleteWithCaps(NULL);
            return;
        }
        if (st == 200 && buf[0]) {
            trim_to_sentence(buf);
            snprintf(s_ai_text, sizeof(s_ai_text), "%s", buf);
            s_ai_status[0] = '\0';
            s_ai_state = TAROT_AI_READY;
        } else {
            snprintf(s_ai_status, sizeof(s_ai_status), "%s", llm_status_text(st));
            s_ai_state = TAROT_AI_FAIL;
        }
        ESP_LOGI(TAG, "ai state=%d status=%d len=%d", (int)s_ai_state, st, (int)strlen(buf));
        free(buf);
    } else {
        snprintf(s_ai_status, sizeof(s_ai_status), "内存不足");
        s_ai_state = TAROT_AI_FAIL;
    }
    vTaskDeleteWithCaps(NULL);
}

void tarot_ai_start(tarot_state_t *st)
{
    if (!st) return;
    if (s_ai_state == TAROT_AI_RUNNING) {
        st->ai_state = TAROT_AI_RUNNING;
        return;
    }
    llm_client_preload();
    if (!llm_ready()) {
        s_ai_state = TAROT_AI_FAIL;
        snprintf(s_ai_status, sizeof(s_ai_status), "%s", "还没填模型 key");
        st->ai_state = TAROT_AI_FAIL;
        ESP_LOGI(TAG, "ai not configured, skip");
        return;
    }
    for (int i = 0; i < TAROT_SPREAD; i++) {
        s_req_idx[i] = (i < st->drawn) ? st->idx[i] : -1;
        s_req_rev[i] = st->rev[i];
    }
    s_ai_text[0] = '\0';
    s_ai_status[0] = '\0';
    s_ai_state = TAROT_AI_RUNNING;
    int gen = ++s_ai_gen;
    BaseType_t r = xTaskCreateWithCaps(tarot_ai_task, "tarot_ai", 16384,
                                      (void *)(intptr_t)gen, 4, NULL, TAROT_TASK_CAPS);
    if (r != pdPASS) {
        s_ai_state = TAROT_AI_FAIL;
        snprintf(s_ai_status, sizeof(s_ai_status), "%s", "内存不足");
        ESP_LOGW(TAG, "ai task create failed");
    }
    st->ai_state = s_ai_state;
    st->ai_page = 0;
    ESP_LOGI(TAG, "ai start gen=%d ready=%d net=%d", gen, (int)llm_ready(), (int)wifi_sta_has_ip());
}

bool tarot_ai_busy(void)
{
    return s_ai_state == TAROT_AI_RUNNING;
}

const char *tarot_ai_text(void)
{
    return s_ai_text;
}

const char *tarot_ai_status(void)
{
    return s_ai_status;
}

int tarot_ai_state(void)
{
    return s_ai_state;
}

void tarot_ai_cancel(void)
{
    ++s_ai_gen;            /* 在途请求回来时代号对不上，自己丢弃 */
    if (s_ai_state == TAROT_AI_RUNNING) {
        s_ai_state = TAROT_AI_IDLE;
    }
    s_ai_text[0] = '\0';
    s_ai_status[0] = '\0';
}

/* ── D356：历史 ────────────────────────────────────────────────────────
   只存「哪三张、正逆位、何时抽」，不存解读文本（文本随会话走，不落盘）。
   格式：每行 "时间戳:idx,rev;idx,rev;idx,rev"，最近的在前，最多 8 行。 */

#define TAROT_HIST_BUF 512

static tarot_hist_t s_hist[TAROT_HIST_MAX];
static int  s_hist_n;
static bool s_hist_loaded;

static void hist_load(void)
{
    if (s_hist_loaded) return;
    s_hist_loaded = true;
    char buf[TAROT_HIST_BUF];
    if (!settings_get_tarot_hist(buf, sizeof(buf))) return;
    char *p = buf;
    while (*p && s_hist_n < TAROT_HIST_MAX) {
        char *nl = strchr(p, '\n');
        if (nl) *nl = '\0';
        char *colon = strchr(p, ':');
        if (colon) {
            *colon = '\0';
            tarot_hist_t h;
            memset(&h, 0, sizeof(h));
            h.ts = (uint32_t)strtoul(p, NULL, 10);
            char *q = colon + 1;
            int k = 0;
            while (*q && k < TAROT_SPREAD) {
                char *comma = strchr(q, ',');
                if (!comma) break;
                char *semi = strchr(comma + 1, ';');
                h.idx[k] = (int8_t)atoi(q);
                h.rev[k] = (uint8_t)(atoi(comma + 1) ? 1 : 0);
                k++;
                if (!semi) break;
                q = semi + 1;
            }
            if (k == TAROT_SPREAD) s_hist[s_hist_n++] = h;
        }
        if (!nl) break;
        p = nl + 1;
    }
    ESP_LOGI(TAG, "hist: %d record(s)", s_hist_n);
}

void tarot_hist_push(const tarot_state_t *st)
{
    if (!st || st->drawn < TAROT_SPREAD) return;
    hist_load();
    const int m = s_hist_n < TAROT_HIST_MAX ? s_hist_n : TAROT_HIST_MAX - 1;
    for (int i = m; i > 0; i--) s_hist[i] = s_hist[i - 1];
    if (s_hist_n < TAROT_HIST_MAX) s_hist_n++;
    tarot_hist_t *h = &s_hist[0];
    h->ts = (uint32_t)time(NULL);
    for (int i = 0; i < TAROT_SPREAD; i++) {
        h->idx[i] = st->idx[i];
        h->rev[i] = st->rev[i];
    }

    char buf[TAROT_HIST_BUF];
    int o = 0;
    for (int i = 0; i < s_hist_n && o < (int)sizeof(buf) - 40; i++) {
        o += snprintf(buf + o, sizeof(buf) - (size_t)o, "%u:", (unsigned)s_hist[i].ts);
        for (int k = 0; k < TAROT_SPREAD && o < (int)sizeof(buf) - 16; k++) {
            o += snprintf(buf + o, sizeof(buf) - (size_t)o, "%d,%d%s",
                          (int)s_hist[i].idx[k], (int)s_hist[i].rev[k],
                          k + 1 < TAROT_SPREAD ? ";" : "");
        }
        if (o < (int)sizeof(buf) - 2) buf[o++] = '\n';
        buf[o] = '\0';
    }
    settings_set_tarot_hist(buf);
    ESP_LOGI(TAG, "hist: push (n=%d)", s_hist_n);
}

int tarot_hist_count(void)
{
    hist_load();
    return s_hist_n;
}

const tarot_hist_t *tarot_hist_at(int i)
{
    hist_load();
    if (i < 0 || i >= s_hist_n) return NULL;
    return &s_hist[i];
}

/* ── D372：这一轮导出成 txt（三张牌义 + AI 解读）─────────────────────── */

bool tarot_export_txt(const tarot_state_t *st, char *name_out, int cap)
{
    if (!st || st->drawn < TAROT_SPREAD) return false;

    mkdir("/sdcard/tarot", 0777);

    /* 序号递增找空位：tt_001 … tt_999，已存在就往后跳。 */
    char path[96];
    int num = 0;
    for (int i = 1; i <= 999; i++) {
        snprintf(path, sizeof(path), "/sdcard/tarot/tt_%03d.txt", i);
        struct stat sb;
        if (stat(path, &sb) != 0) { num = i; break; }
    }
    if (num == 0) return false;

    FILE *f = fopen(path, "w");
    if (!f) {
        ESP_LOGW(TAG, "export: fopen failed %s", path);
        return false;
    }

    const time_t now = time(NULL);
    if (now > 1600000000) {
        struct tm tmv;
        localtime_r(&now, &tmv);
        fprintf(f, "塔罗三张 %04d-%02d-%02d %02d:%02d\n\n",
                tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday, tmv.tm_hour, tmv.tm_min);
    } else {
        fprintf(f, "塔罗三张\n\n");
    }

    static const char *const pos[3] = { "过去", "现在", "未来" };
    for (int i = 0; i < TAROT_SPREAD; i++) {
        const int idx = st->idx[i];
        if (idx < 0 || idx >= TAROT_MEANING_COUNT) continue;
        fprintf(f, "【%s】%s（%s位）\n", pos[i], tarot_name[idx], st->rev[i] ? "逆" : "正");
        fprintf(f, "%s\n", st->rev[i] ? tarot_rev[idx] : tarot_up[idx]);
        fprintf(f, "%s\n\n", tarot_detail[idx]);
    }

    const char *ai = tarot_ai_text();
    if (ai && ai[0]) fprintf(f, "【AI 解读】\n%s\n", ai);
    else             fprintf(f, "【AI 解读】\n（这次没生成，或在牌义页直接导出的）\n");
    fclose(f);

    if (name_out && cap > 0) snprintf(name_out, (size_t)cap, "tt_%03d.txt", num);
    ESP_LOGI(TAG, "export -> %s", path);
    return true;
}
/* ── D393：收进文库 ──────────────────────────────────────────────────────
   和 Ctrl+S 存 SD 是两条路：SD 那份是纯文本备份，文库这份进「全部书籍」，
   能被书架进度、日历筛选、导出 epub 这些链路复用。 */
bool tarot_save_to_library(const tarot_state_t *st, char *name_out, int cap)
{
    if (!st) return false;

    const int CAP = 6144;
    char *text = heap_caps_malloc(CAP, TAROT_TASK_CAPS);
    if (!text) text = malloc(CAP);
    if (!text) return false;

    int n = 0;
    char stamp[48] = "塔罗三张";
    const time_t now = time(NULL);
    if (now > 1600000000) {
        struct tm tmv;
        if (localtime_r(&now, &tmv))
            snprintf(stamp, sizeof(stamp), "塔罗 %02d-%02d %02d:%02d",
                     tmv.tm_mon + 1, tmv.tm_mday, tmv.tm_hour, tmv.tm_min);
    }
    n += snprintf(text + n, (size_t)(CAP - n), "%s\n\n", stamp);

    static const char *const pos[3] = { "过去", "现在", "未来" };
    for (int i = 0; i < TAROT_SPREAD && n < CAP - 900; i++) {
        const int idx = st->idx[i];
        if (idx < 0 || idx >= TAROT_MEANING_COUNT) continue;
        n += snprintf(text + n, (size_t)(CAP - n), "【%s】%s（%s位）\n%s\n\n",
                      pos[i], tarot_name[idx],
                      st->rev[i] ? "逆" : "正",
                      st->rev[i] ? tarot_rev[idx] : tarot_up[idx]);
    }
    const char *ai = tarot_ai_text();
    if (ai && ai[0]) snprintf(text + n, (size_t)(CAP - n), "%s\n", ai);
    else             snprintf(text + n, (size_t)(CAP - n), "（本轮没有 AI 解读）\n");

    /* UTF-8 → 码位，塞进临时 editor 交给文库落盘。 */
    editor_t *ed = heap_caps_calloc(1, sizeof(editor_t), TAROT_TASK_CAPS);
    if (!ed) ed = calloc(1, sizeof(editor_t));
    bool ok = false;
    if (ed) {
        ed->buf = heap_caps_malloc(ED_BUF_CP * sizeof(uint32_t), TAROT_TASK_CAPS);
        if (!ed->buf) ed->buf = malloc(ED_BUF_CP * sizeof(uint32_t));
        if (ed->buf) {
            const uint8_t *p = (const uint8_t *)text;
            int len = 0;
            while (*p && len < ED_BUF_CP) {
                uint32_t cp = 0;
                if (*p < 0x80) {
                    cp = *p; p += 1;
                } else if ((*p & 0xE0) == 0xC0) {
                    cp = (uint32_t)((p[0] & 0x1F) << 6) | (p[1] & 0x3F); p += 2;
                } else if ((*p & 0xF0) == 0xE0) {
                    cp = (uint32_t)((p[0] & 0x0F) << 12) | ((uint32_t)(p[1] & 0x3F) << 6) | (p[2] & 0x3F); p += 3;
                } else {
                    cp = (uint32_t)((p[0] & 0x07) << 18) | ((uint32_t)(p[1] & 0x3F) << 12) |
                         ((uint32_t)(p[2] & 0x3F) << 6) | (p[3] & 0x3F); p += 4;
                }
                ed->buf[len++] = cp;
            }
            ed->len = len;
            ed->caret = len;
            ed->anchor = 0;
            ok = (doc_store_save_current(ed, -1) >= 0);
            if (ok && name_out && cap > 0) snprintf(name_out, (size_t)cap, "%s", stamp);
        }
        free(ed->buf);
        free(ed);
    }
    free(text);
    ESP_LOGI(TAG, "save to library: %s", ok ? "ok" : "fail");
    return ok;
}
