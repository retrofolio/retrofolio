/**
 * @file app_todo.c
 * @brief 待办模块实现。详见 app_todo.h。
 */
#include "app_todo.h"
#include "todo_parse.h"
#include "llm_client.h"
#include "time_sync.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_async.h"
#include "diag_log.h"
#include "nvs_flash.h"

static const char *TAG = "todo";

#define NVS_NS   "todolist"
#define KEY_LIST "list"
#define TODO_TASK_CAPS (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)

static todo_item_t s_it[TODO_N];
static bool s_loaded = false;

static volatile int s_ai_state = TODO_AI_IDLE;
static int  s_ai_slot = -1;
static int  s_ai_gen = 0;
static char s_ai_msg[64];
static char s_ai_spoken[128];   /* 本次要解析的原话，任务里读，避免跨任务指针 */

/* ── 存取 ──────────────────────────────────────────────────────────────── */

static volatile bool s_save_pending;

static void todo_save_now(void)
{
    diag_crumb("nvs wr begin");
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        ESP_LOGW(TAG, "nvs open rw failed");
        s_save_pending = false;
        return;
    }
    esp_err_t e = nvs_set_blob(h, KEY_LIST, s_it, sizeof(s_it));
    if (e != ESP_OK) ESP_LOGW(TAG, "nvs set list failed (%d)", (int)e);
    nvs_commit(h);
    nvs_close(h);
    s_save_pending = false;
    diag_crumb("nvs wr end e=%d", (int)e);
}

/* 语音待办在 todo_ai 任务里回写（栈在 PSRAM），PSRAM 栈上写 Flash 会断言重启，
   所以统一丢给 nvs_async 的内部栈小任务落盘；连点多次只保留一次写。 */
static void todo_save(void)
{
    diag_crumb("sv enter pend=%d", (int)s_save_pending);
    if (s_save_pending) {
        return;
    }
    s_save_pending = true;
    bool ok = nvs_async_post(todo_save_now);
    diag_crumb("sv posted ok=%d", (int)ok);
    if (!ok) {
        s_save_pending = false;
    }
}

/* D278：待办正文只留「动作 + 对象」。模型经常把口语前缀留在第二行
   （现场：“记得明早5点提醒我起床”→“提醒我起床”、“…叫我吃饭”→“叫我吃饭”），
   这里统一从头反复剥掉这类词，再去掉结尾的标点。 */
void todo_clean_action(char *s)
{
    static const char *pre[] = {
        "提醒我", "提醒", "叫我", "让我", "帮我", "麻烦你", "麻烦",
        "记得", "请", "我需要", "我要", "我想",
    };
    if (!s) return;
    bool again = true;
    while (again) {
        again = false;
        while (*s == ' ' || *s == '\t') memmove(s, s + 1, strlen(s));
        for (size_t i = 0; i < sizeof(pre) / sizeof(pre[0]); i++) {
            const size_t n = strlen(pre[i]);
            if (strncmp(s, pre[i], n) == 0 && s[n]) {
                memmove(s, s + n, strlen(s + n) + 1);
                again = true;
                break;
            }
        }
    }
    /* 结尾的逗号/句号/空格一并去掉（全角 ，。 是 3 字节） */
    for (;;) {
        size_t n = strlen(s);
        if (n == 0) break;
        if (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == ',' || s[n - 1] == '.' ||
            s[n - 1] == '!' || s[n - 1] == '?') { s[n - 1] = '\0'; continue; }
        if (n >= 3 && ((uint8_t)s[n - 3] == 0xEF && (uint8_t)s[n - 2] == 0xBC &&
                       ((uint8_t)s[n - 1] == 0x8C || (uint8_t)s[n - 1] == 0x81 ||
                        (uint8_t)s[n - 1] == 0x9F || (uint8_t)s[n - 1] == 0x9E))) {
            s[n - 3] = '\0';                 /* ， ！ ？ */
            continue;
        }
        if (n >= 3 && (uint8_t)s[n - 3] == 0xE3 && (uint8_t)s[n - 2] == 0x80 &&
            ((uint8_t)s[n - 1] == 0x82 || (uint8_t)s[n - 1] == 0x81)) {
            s[n - 3] = '\0';                 /* 。 、 */
            continue;
        }
        break;
    }
}

/* D275：整表按提醒时间重排——先把已用条目压实到前面（不留空洞），再按 due
   升序排；没有提醒时间的垫在最后。已完成（划掉）的条目照样留在时间序列里，
   只是打勾，不往前挪也不清出去（用户口径）。 */
static void todo_sort(void)
{
    int n = 0;
    for (int i = 0; i < TODO_N; i++) {
        if (!s_it[i].used) continue;
        if (i != n) {
            s_it[n] = s_it[i];
            memset(&s_it[i], 0, sizeof(s_it[i]));
        }
        n++;
    }
    for (int i = 0; i < n - 1; i++) {
        int best = i;
        for (int j = i + 1; j < n; j++) {
            int32_t a = s_it[j].due > 0 ? s_it[j].due : INT32_MAX;
            int32_t b = s_it[best].due > 0 ? s_it[best].due : INT32_MAX;
            if (a < b) best = j;
        }
        if (best != i) {
            todo_item_t t = s_it[i];
            s_it[i] = s_it[best];
            s_it[best] = t;
        }
    }
}

int todo_count(void)
{
    int n = 0;
    for (int i = 0; i < TODO_N; i++)
        if (s_it[i].used) n++;
    return n;
}

void todo_init(void)
{
    memset(s_it, 0, sizeof(s_it));
    s_loaded = true;
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) return;
    size_t len = 0;
    if (nvs_get_blob(h, KEY_LIST, NULL, &len) == ESP_OK && len == sizeof(s_it)) {
        if (nvs_get_blob(h, KEY_LIST, s_it, &len) != ESP_OK) memset(s_it, 0, sizeof(s_it));
    }
    nvs_close(h);
    todo_sort();
    ESP_LOGI(TAG, "loaded: pending=%d", todo_pending());
}

const todo_item_t *todo_get(int idx)
{
    if (idx < 0 || idx >= TODO_N) return NULL;
    return &s_it[idx];
}

/* 按 UTF-8 边界截断到 max-1 字节以内。 */
static void utf8_copy(char *dst, int cap, const char *src)
{
    if (cap <= 1) { if (cap == 1) dst[0] = '\0'; return; }
    if (!src) { dst[0] = '\0'; return; }
    int n = 0;
    while (src[n] && n < cap - 1) {
        uint8_t b = (uint8_t)src[n];
        int need = b < 0x80 ? 1 : ((b & 0xE0) == 0xC0 ? 2 : ((b & 0xF0) == 0xE0 ? 3 : 4));
        if (n + need > cap - 1) break;
        for (int k = 0; k < need; k++) {
            if (!src[n + k]) { dst[n] = '\0'; return; }
            dst[n + k] = src[n + k];
        }
        n += need;
    }
    dst[n] = '\0';
}

bool todo_add(int idx, const char *text, const char *when, int32_t due, bool overwrite)
{
    if (idx < 0 || idx >= TODO_N) return false;
    if (!s_loaded) todo_init();
    if (s_it[idx].used && !overwrite) return false;
    memset(&s_it[idx], 0, sizeof(s_it[idx]));
    s_it[idx].used = 1;
    s_it[idx].due = due;
    utf8_copy(s_it[idx].text, sizeof(s_it[idx].text), text ? text : "");
    /* D278：不管正文是大模型给的、本地解析给的还是原话兜底，落盘前统一削一遍口语前缀 */
    {
        char tmp[TODO_TEXT_MAX];
        snprintf(tmp, sizeof(tmp), "%s", s_it[idx].text);
        todo_clean_action(tmp);
        if (tmp[0]) utf8_copy(s_it[idx].text, sizeof(s_it[idx].text), tmp);
    }
    utf8_copy(s_it[idx].when, sizeof(s_it[idx].when), when ? when : "");
    todo_sort();                      /* D275：录完立刻按提醒时间重排 */
    todo_save();
    ESP_LOGI(TAG, "add slot=%d due=%ld when=%s text=%s", idx, (long)due,
             s_it[idx].when, s_it[idx].text);
    return true;
}

bool todo_mark_done(int idx, bool done)
{
    if (idx < 0 || idx >= TODO_N || !s_it[idx].used) return false;
    diag_crumb("md enter %d", idx);
    s_it[idx].done = done ? 1 : 0;
    if (done) s_it[idx].fired = 1;   /* 完成了就不必再提醒 */
    todo_sort();                      /* D275：划掉后仍按时间排序 */
    todo_save();
    diag_crumb("md saved");
    ESP_LOGI(TAG, "slot=%d done=%d", idx, (int)s_it[idx].done);
    return true;
}

bool todo_delete(int idx)
{
    if (idx < 0 || idx >= TODO_N || !s_it[idx].used) return false;
    diag_crumb("del enter %d", idx);
    memset(&s_it[idx], 0, sizeof(s_it[idx]));
    todo_sort();                      /* D275：删掉后重排，不留空洞 */
    todo_save();
    diag_crumb("del saved");
    ESP_LOGI(TAG, "slot=%d deleted", idx);
    return true;
}

int todo_pending(void)
{
    int n = 0;
    for (int i = 0; i < TODO_N; i++)
        if (s_it[i].used && !s_it[i].done) n++;
    return n;
}

int todo_first_pending(int from)
{
    if (from < 0) from = 0;
    for (int i = from; i < TODO_N; i++)
        if (s_it[i].used && !s_it[i].done) return i;
    return -1;
}

void todo_format_when(int32_t due, char *buf, int len)
{
    if (!buf || len <= 0) return;
    buf[0] = '\0';
    if (due <= 0) return;
    time_t t = (time_t)due;
    struct tm tm;
    if (!localtime_r(&t, &tm)) return;
    snprintf(buf, len, "%02d-%02d %02d:%02d",
             tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min);
}

bool todo_due_check(char *text_out, int len)
{
    uint32_t now = time_sync_now();
    if (!now) return false;
    for (int i = 0; i < TODO_N; i++) {
        if (!s_it[i].used || s_it[i].done || s_it[i].fired) continue;
        if (s_it[i].due <= 0 || (uint32_t)s_it[i].due > now) continue;
        s_it[i].fired = 1;
        todo_save();
        if (text_out && len > 0) {
            snprintf(text_out, len, "%s", s_it[i].text);
        }
        ESP_LOGI(TAG, "due slot=%d text=%s", i, s_it[i].text);
        return true;
    }
    return false;
}

/* ── 语音录入：一句话 → 时间 + 事情 ────────────────────────────────────── */

/* 去掉首尾空白与模型爱加的全角引号/句号（按字节判，不用多字节字符常量）。 */
static bool ends_with(const char *s, const char *suf)
{
    size_t ls = strlen(s), lf = strlen(suf);
    return ls >= lf && memcmp(s + ls - lf, suf, lf) == 0;
}

static void trim_inplace(char *s)
{
    int n = (int)strlen(s);
    for (;;) {
        while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\r' || s[n - 1] == '\n' ||
                         s[n - 1] == '\t' || s[n - 1] == '"'))
            s[--n] = '\0';
        /* 全角句号 。= E3 80 82；右/左全角引号 ”/“ = E2 80 9D / 9C */
        if (ends_with(s, "\xE3\x80\x82")) { s[strlen(s) - 3] = '\0'; n = (int)strlen(s); continue; }
        if (ends_with(s, "\xE2\x80\x9D") || ends_with(s, "\xE2\x80\x9C")) {
            s[strlen(s) - 3] = '\0'; n = (int)strlen(s); continue;
        }
        break;
    }
    int i = 0;
    while (s[i] == ' ' || s[i] == '\t' || s[i] == '"') i++;
    if (s[i] == '\xE2' && s[i + 1] == '\x80' &&
        (s[i + 2] == '\x9C' || s[i + 2] == '\x9D')) i += 3;
    if (i) memmove(s, s + i, strlen(s + i) + 1);
    /* 去掉「1.」「2、」这类模型爱加的行号（、的全角编码是 E3 80 81） */
    if (s[0] >= '0' && s[0] <= '9' &&
        (s[1] == '.' || s[1] == ')' || s[1] == ':' ||
         (s[1] == '\xE3' && s[2] == '\x80' && s[3] == '\x81'))) {
        int skip = (s[1] == '\xE3') ? 4 : 2;
        memmove(s, s + skip, strlen(s + skip) + 1);
        while (*s == ' ') memmove(s, s + 1, strlen(s + 1) + 1);
    }
}

/* "2026-12-17 09:00" / "2026-12-17 9:00" / "-" */
static bool parse_when(const char *s, int32_t *due_out)
{
    int y = 0, mo = 0, d = 0, h = 0, mi = 0;
    if (sscanf(s, "%d-%d-%d %d:%d", &y, &mo, &d, &h, &mi) != 5) return false;
    if (y < 2000 || mo < 1 || mo > 12 || d < 1 || d > 31) return false;
    /* D275：口误兜底——“33 点”按个位理解成 3 点；24 点算 0 点。
       模型已经按提示改过，这里防它偶尔照抄。 */
    if (h > 24) h %= 10;
    if (h == 24) h = 0;
    if (h < 0 || h > 23 || mi < 0 || mi > 59) return false;
    struct tm tm;
    memset(&tm, 0, sizeof(tm));
    tm.tm_year = y - 1900;
    tm.tm_mon  = mo - 1;
    tm.tm_mday = d;
    tm.tm_hour = h;
    tm.tm_min  = mi;
    tm.tm_isdst = -1;
    time_t t = mktime(&tm);
    if (t <= 0) return false;
    *due_out = (int32_t)t;
    return true;
}

static void todo_ai_task(void *arg)
{
    int gen = (int)(intptr_t)arg;
    int slot = s_ai_slot;

    char when_now[40] = "";
    struct tm tm;
    memset(&tm, 0, sizeof(tm));
    if (time_sync_local_tm(&tm))
        snprintf(when_now, sizeof(when_now), "%04d-%02d-%02d %02d:%02d",
                 tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min);

    /* D240：把未来两周的「日期—星期」直接列给模型。模型自己推「下周二」经常
       差一天（现场：下周二 22 号被算成 23 号），列成表它只需查表，不再靠内部
       日历推理。表里也标出每个日期是周几，跨月/跨年不会错。 */
    char cal[400];
    int cp = 0;
    cal[0] = '\0';
    {
        time_t base = mktime(&tm);
        static const char *wd[] = {"日", "一", "二", "三", "四", "五", "六"};
        for (int i = 0; i < 14 && base > 0; i++) {
            time_t tt = base + (time_t)i * 86400;
            struct tm d;
            localtime_r(&tt, &d);
            int n = snprintf(cal + cp, sizeof(cal) - cp, "%02d-%02d周%s ",
                             d.tm_mon + 1, d.tm_mday, wd[d.tm_wday]);
            if (n <= 0 || cp + n >= (int)sizeof(cal)) break;
            cp += n;
        }
    }

    char user[640];
    snprintf(user, sizeof(user),
             "当前时间：%s（星期%d）\n未来两周：%s\n我说：%s",
             when_now[0] ? when_now : "2026-01-01 00:00",
             tm.tm_wday == 0 ? 7 : tm.tm_wday + 1,
             cal, s_ai_spoken);

    static const char *sys =
        "你是待办解析器。把用户的一句话拆成两行，只输出这两行，不要任何解释：\n"
        "第一行：提醒时间，格式 YYYY-MM-DD HH:MM（24 小时制，年份写 4 位）。\n"
        "第二行：要做的事，只留动作和对象，最多 14 个字。"
        "必须抹掉“提醒我、叫我、让我、帮我、记得、请、我要、我想”这类口语开头，"
        "也不要带时间词。例如“记得明早5点提醒我起床”→“起床”，“明天下午1点叫我吃饭”→“吃饭”。\n"
        "时间规则：\n"
        "1) 相对日期一律查“未来两周”那张表，不要自己数日子；\n"
        "2) “下周二”指下一个自然周的周二，“这周/本周三”指本自然周；\n"
        "3) 用户说出的钟点、号数原样采用，不许改数字、不许四舍五入到整点；\n"
        "4) 只有“下午/晚上”这类前缀才把 1~6 点换算成 13~18 点，“凌晨/早上/上午”保持原值；\n"
        "5) 钟点必须是 00:00~23:59 的合法时间；用户口误说出超过 23 的数字"
        "（例如“33 点”），按个位数理解成 3 点，不要照抄；\n"
        "6) 一句话里完全没有时间，第一行只输出一个 - 。";

    char *buf = heap_caps_malloc(512, TODO_TASK_CAPS);
    if (!buf) buf = malloc(512);
    int st = -1;
    if (buf) {
        int64_t t0 = esp_timer_get_time();
        st = llm_chat(sys, user, buf, 512);
        diag_crumb("llm t=%lldms st=%d", (long long)((esp_timer_get_time() - t0) / 1000), st);
    }
    ESP_LOGI(TAG, "ai llm rc=%d stack_free=%u", st,
             (unsigned)uxTaskGetStackHighWaterMark(NULL));

    if (gen != s_ai_gen) {          /* 已被新请求取代 / 离开页面作废 */
        if (buf) free(buf);
        s_ai_state = TODO_AI_IDLE;
        vTaskDeleteWithCaps(NULL);
        return;
    }

    bool ok = false;
    int32_t due = 0;
    char when[16] = "";
    char text[TODO_TEXT_MAX] = "";

    if (buf && st == 200 && buf[0]) {
        char *nl = strchr(buf, '\n');
        if (nl) { *nl = '\0'; trim_inplace(buf); trim_inplace(nl + 1); }
        else    { trim_inplace(buf); }

        if (strcmp(buf, "-") != 0 && strcmp(buf, "—") != 0 && strcmp(buf, "无") != 0) {
            if (parse_when(buf, &due)) todo_format_when(due, when, sizeof(when));
            else due = 0;
        }
        const char *body = nl ? nl + 1 : "";
        utf8_copy(text, sizeof(text), body[0] ? body : s_ai_spoken);
        ok = true;
    }

    if (!ok) {
        /* 模型不给力也不能丢这句话：原文落槽，只是不带提醒。 */
        utf8_copy(text, sizeof(text), s_ai_spoken);
        snprintf(s_ai_msg, sizeof(s_ai_msg), "%s", "模型没接上，已存原文");
        todo_add(slot, text, "", 0, true);
        s_ai_state = TODO_AI_FAIL;
        ESP_LOGW(TAG, "ai fail st=%d, stored raw text", st);
    } else {
        todo_add(slot, text, when, due, true);
        snprintf(s_ai_msg, sizeof(s_ai_msg), "%s",
                 when[0] ? "已加入待办" : "已加入（无提醒）");
        s_ai_state = TODO_AI_READY;
        ESP_LOGI(TAG, "ai ok slot=%d when=%s text=%s st=%d", slot, when, text, st);
    }

    if (buf) free(buf);
    vTaskDeleteWithCaps(NULL);
}

void todo_ai_start(int slot, const char *spoken)
{
    if (slot < 0 || slot >= TODO_N || !spoken || !*spoken) return;
    if (s_ai_state == TODO_AI_RUNNING) return;      /* 一次只跑一条 */

    snprintf(s_ai_spoken, sizeof(s_ai_spoken), "%s", spoken);
    s_ai_slot = slot;
    s_ai_msg[0] = '\0';

    /* D251：先本地解析。命中就不发 LLM——原来一句待办要串「ASR + LLM」两条 TLS
       链路，端到端 6~10s；本地词表能定死的说法（明天下午三点开会 / 周三交水费 /
       20号体检）当场出结果，只有模糊表达才退回模型。 */
    {
        int32_t ldue = 0;
        char lwhen[TODO_WHEN_MAX] = "";
        char ltext[TODO_TEXT_MAX] = "";
        if (todo_parse_local(s_ai_spoken, &ldue, lwhen, sizeof(lwhen),
                             ltext, sizeof(ltext)) && ltext[0]) {
            todo_add(slot, ltext, ldue > 0 ? lwhen : "", ldue, true);
            snprintf(s_ai_msg, sizeof(s_ai_msg), "%s",
                     ldue > 0 ? "已加入待办" : "已加入（无提醒）");
            s_ai_state = TODO_AI_READY;
            diag_crumb("ai local %s", ldue > 0 ? lwhen : "-");
            ESP_LOGI(TAG, "ai local slot=%d when=%s due=%ld text=%s", slot,
                     lwhen, (long)ldue, ltext);
            return;
        }
        ESP_LOGI(TAG, "ai local miss, fallback llm: %s", s_ai_spoken);
    }

    if (!time_sync_synced()) {
        /* 没对时：提醒没法算，仍把原文存进去，别让用户白说一句。 */
        char t[TODO_TEXT_MAX];
        utf8_copy(t, sizeof(t), spoken);
        todo_add(slot, t, "", 0, true);
        snprintf(s_ai_msg, sizeof(s_ai_msg), "%s", "未对时，先存原文");
        s_ai_state = TODO_AI_FAIL;
        ESP_LOGW(TAG, "not time-synced, stored raw");
        return;
    }
    llm_client_preload();
    if (!llm_ready()) {
        char t[TODO_TEXT_MAX];
        utf8_copy(t, sizeof(t), spoken);
        todo_add(slot, t, "", 0, true);
        snprintf(s_ai_msg, sizeof(s_ai_msg), "%s", "没填模型 key，已存原文");
        s_ai_state = TODO_AI_FAIL;
        ESP_LOGW(TAG, "llm not ready, stored raw");
        return;
    }

    s_ai_state = TODO_AI_RUNNING;
    int gen = ++s_ai_gen;
    /* 20K：这一路要跑完整 TLS 握手 + 解析模型回包，12K 在真机上偏紧 */
    BaseType_t r = xTaskCreateWithCaps(todo_ai_task, "todo_ai", 20480,
                                       (void *)(intptr_t)gen, 4, NULL, TODO_TASK_CAPS);
    if (r != pdPASS) {
        s_ai_state = TODO_AI_FAIL;
        snprintf(s_ai_msg, sizeof(s_ai_msg), "%s", "内存不足，已存原文");
        char t[TODO_TEXT_MAX];
        utf8_copy(t, sizeof(t), spoken);
        todo_add(slot, t, "", 0, true);
        ESP_LOGW(TAG, "ai task create failed");
    }
    ESP_LOGI(TAG, "ai start slot=%d: %s", slot, spoken);
}

bool todo_ai_busy(void)
{
    return s_ai_state == TODO_AI_RUNNING;
}

int todo_ai_state(void)
{
    return s_ai_state;
}

const char *todo_ai_msg(void)
{
    return s_ai_msg;
}

void todo_ai_cancel(void)
{
    if (s_ai_state == TODO_AI_RUNNING) {
        s_ai_gen++;
        s_ai_state = TODO_AI_IDLE;
        ESP_LOGI(TAG, "ai cancel");
    }
}

void todo_ai_clear_state(void)
{
    if (s_ai_state != TODO_AI_RUNNING) {
        s_ai_state = TODO_AI_IDLE;
        s_ai_msg[0] = '\0';
    }
}