#include "diag_log.h"

#include <stdio.h>
#include <string.h>
#include <stdarg.h>

#include "esp_log.h"
#include "esp_err.h"
#include "nvs_flash.h"
#include "esp_chip_info.h"
#include "esp_mac.h"
#include "esp_idf_version.h"
#include "esp_heap_caps.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_attr.h"
#include "esp_ota_ops.h"

#include "fw_version.h"
#include "psram_guard.h"

static const char *TAG = "diag";

#define DIAG_NVS_NS  "diag"
#define DIAG_NVS_KEY "boot"
#define BOOT_MAGIC   0xD1A60001u

/* ── 复位历史（NVS 环形）─────────────────────────────────────────────── */

typedef struct {
    uint32_t magic;
    uint8_t  count;   /* 已写入条数（<= DIAG_BOOT_MAX） */
    uint8_t  head;    /* 下一个写入槽位 */
    uint16_t pad;
    diag_boot_rec_t rec[DIAG_BOOT_MAX];
} boot_ring_t;

static uint32_t uptime_ms(void)
{
    return (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
}

const char *diag_reset_name(int reason)
{
    switch ((esp_reset_reason_t)reason) {
    case ESP_RST_POWERON:  return "POWERON";
    case ESP_RST_EXT:      return "EXT";
    case ESP_RST_SW:       return "SW";
    case ESP_RST_PANIC:    return "PANIC";
    case ESP_RST_INT_WDT:  return "INT_WDT";
    case ESP_RST_TASK_WDT: return "TASK_WDT";
    case ESP_RST_WDT:      return "WDT";
    case ESP_RST_DEEPSLEEP:return "DEEPSLEEP";
    case ESP_RST_BROWNOUT: return "BROWNOUT";
    case ESP_RST_SDIO:     return "SDIO";
    default:                return "UNKNOWN";
    }
}

void diag_boot_record(void)
{
    nvs_handle_t h;
    if (nvs_open(DIAG_NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        ESP_LOGW(TAG, "nvs open rw failed");
        return;
    }

    boot_ring_t ring;
    size_t len = sizeof(ring);
    if (nvs_get_blob(h, DIAG_NVS_KEY, &ring, &len) != ESP_OK ||
        ring.magic != BOOT_MAGIC) {
        memset(&ring, 0, sizeof(ring));
        ring.magic = BOOT_MAGIC;
    }

    diag_boot_rec_t *r = &ring.rec[ring.head];
    r->uptime_ms    = uptime_ms();
    r->heap_free    = (uint32_t)esp_get_free_heap_size();
    r->heap_largest = (uint32_t)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    r->reset_reason = (uint16_t)esp_reset_reason();
    r->fw_build     = FW_BUILD;

    ring.head = (ring.head + 1) % DIAG_BOOT_MAX;
    if (ring.count < DIAG_BOOT_MAX) ring.count++;

    if (nvs_set_blob(h, DIAG_NVS_KEY, &ring, sizeof(ring)) != ESP_OK)
        ESP_LOGW(TAG, "nvs set boot ring failed");
    nvs_commit(h);
    nvs_close(h);

    /* 轨迹分界线：这条之后是本次运行的记录，之前的属于上一次崩溃现场 */
    diag_crumb("== boot b%d rst=%s ==", FW_BUILD, diag_reset_name((int)r->reset_reason));
}

int diag_boot_history(diag_boot_rec_t *recs, int max)
{
    if (!recs || max <= 0) return 0;

    nvs_handle_t h;
    if (nvs_open(DIAG_NVS_NS, NVS_READONLY, &h) != ESP_OK) return 0;

    boot_ring_t ring;
    size_t len = sizeof(ring);
    if (nvs_get_blob(h, DIAG_NVS_KEY, &ring, &len) != ESP_OK ||
        ring.magic != BOOT_MAGIC) {
        nvs_close(h);
        return 0;
    }
    nvs_close(h);

    int n = ring.count < max ? (int)ring.count : max;
    /* 最新在前：从最后写入槽位的前一个往回取。 */
    for (int i = 0; i < n; i++) {
        int idx = (ring.head - 1 - i + DIAG_BOOT_MAX) % DIAG_BOOT_MAX;
        recs[i] = ring.rec[idx];
    }
    return n;
}

/* ── 崩溃轨迹（RTC 保留内存）────────────────────────────────────────────
   panic / 任务看门狗重启时，NVS 与 PSRAM 里的环形日志都来不及落盘，只有 RTC
   保留区能活下来。这里只存 24x30 字节，够看最后几步操作。 */

typedef struct {
    uint32_t magic;
    uint8_t  head;
    uint8_t  pad[3];
    char     s[DIAG_CRUMB_MAX][DIAG_CRUMB_LEN];
} crumb_ring_t;

#define CRUMB_MAGIC 0x0C4B2026u

static RTC_NOINIT_ATTR crumb_ring_t s_crumb;

static void crumb_ensure(void)
{
    if (s_crumb.magic != CRUMB_MAGIC) {
        memset(&s_crumb, 0, sizeof(s_crumb));
        s_crumb.magic = CRUMB_MAGIC;
    }
}

void diag_crumb(const char *fmt, ...)
{
    crumb_ensure();
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s_crumb.s[s_crumb.head], DIAG_CRUMB_LEN, fmt, ap);
    va_end(ap);
    s_crumb.head = (uint8_t)((s_crumb.head + 1) % DIAG_CRUMB_MAX);
}

int diag_crumb_count(void)
{
    crumb_ensure();
    int n = 0;
    for (int i = 0; i < DIAG_CRUMB_MAX; i++) {
        if (s_crumb.s[i][0]) n++;
    }
    return n;
}

const char *diag_crumb_at(int i)
{
    crumb_ensure();
    if (i < 0 || i >= DIAG_CRUMB_MAX) return NULL;
    int idx = (s_crumb.head - 1 - i + DIAG_CRUMB_MAX * 2) % DIAG_CRUMB_MAX;
    const char *t = s_crumb.s[idx];
    return t[0] ? t : NULL;
}

/* ── 运行日志环形缓冲（PSRAM 内存）────────────────────────────────────── */

typedef struct {
    uint32_t uptime_ms;
    char     msg[DIAG_LOG_MSG_LEN];
} diag_log_entry_t;

static diag_log_entry_t *s_log = NULL;
static volatile int s_log_head  = 0;
static volatile int s_log_count = 0;
static vprintf_like_t s_orig_vprintf = NULL;

static int diag_vprintf(const char *fmt, va_list args)
{
    va_list copy;
    va_copy(copy, args);
    int rc = s_orig_vprintf ? s_orig_vprintf(fmt, copy) : 0;
    va_end(copy);

    if (s_log) {
        char line[DIAG_LOG_MSG_LEN + 24];
        vsnprintf(line, sizeof(line), fmt, args);
        int idx = s_log_head;
        s_log[idx].uptime_ms = uptime_ms();
        strncpy(s_log[idx].msg, line, sizeof(s_log[idx].msg) - 1);
        s_log[idx].msg[sizeof(s_log[idx].msg) - 1] = '\0';
        s_log_head = (idx + 1) % DIAG_LOG_MAX;
        if (s_log_count < DIAG_LOG_MAX) s_log_count++;
    }
    return rc;
}

void diag_log_init(void)
{
    /* PSRAM 优先；失败退回内部堆，避免启动期 OOM 拖死。 */
    s_log = (diag_log_entry_t *)heap_caps_malloc(
        sizeof(diag_log_entry_t) * DIAG_LOG_MAX,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_log) {
        s_log = (diag_log_entry_t *)malloc(sizeof(diag_log_entry_t) * DIAG_LOG_MAX);
    }
    if (s_log) memset(s_log, 0, sizeof(diag_log_entry_t) * DIAG_LOG_MAX);

    s_orig_vprintf = esp_log_set_vprintf(diag_vprintf);
    ESP_LOGI(TAG, "diag log ready: %d entries", DIAG_LOG_MAX);
}

void diag_log_dump(diag_log_line_cb cb, void *ctx)
{
    if (!s_log || !cb) return;
    /* 最早 → 最新。 */
    int start = (s_log_head - s_log_count + DIAG_LOG_MAX) % DIAG_LOG_MAX;
    for (int i = 0; i < s_log_count; i++) {
        int idx = (start + i) % DIAG_LOG_MAX;
        if (s_log[idx].msg[0]) cb(ctx, s_log[idx].msg);
    }
}

int diag_log_count(void)
{
    return s_log ? s_log_count : 0;
}

/** 按最早起序号取一条日志消息；越界返回 NULL。 */
const char *diag_log_at(int idx)
{
    if (!s_log || idx < 0 || idx >= s_log_count) return NULL;
    int start = (s_log_head - s_log_count + DIAG_LOG_MAX) % DIAG_LOG_MAX;
    int slot  = (start + idx) % DIAG_LOG_MAX;
    return s_log[slot].msg[0] ? s_log[slot].msg : NULL;
}

/* ── 系统信息（关于页 / 诊断页 / 网页导出复用）────────────────────────── */

static const char *chip_model_name(esp_chip_model_t m)
{
    switch (m) {
    case CHIP_ESP32:    return "ESP32";
    case CHIP_ESP32S2:  return "ESP32-S2";
    case CHIP_ESP32S3:  return "ESP32-S3";
    case CHIP_ESP32C3:  return "ESP32-C3";
    case CHIP_ESP32C2:  return "ESP32-C2";
    case CHIP_ESP32C6:  return "ESP32-C6";
    default:            return "ESP32-?";
    }
}

int diag_sysinfo(char *out, int out_len)
{
    if (!out || out_len <= 0) return -1;

    esp_chip_info_t chip;
    esp_chip_info(&chip);
    uint32_t psram = (uint32_t)heap_caps_get_total_size(MALLOC_CAP_SPIRAM);
    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_STA);

    char psram_txt[16];
    if (psram > 0) snprintf(psram_txt, sizeof(psram_txt), "%lu KB",
                            (unsigned long)(psram / 1024u));
    else snprintf(psram_txt, sizeof(psram_txt), "-");

    /* [D539] 报告当前运行槽：双 OTA 时用它确认到底从 0x20000 还是 0x410000 启动，
       以前只能猜。esp_ota_get_running_partition() 首次调用会读 flash，
       PSRAM 栈上调用必崩（见 psram_guard.h），所以先判栈再调。 */
    const char *s_run_label = "-";
    uint32_t    s_run_addr  = 0;
    if (!psram_stack_active()) {
        const esp_partition_t *rp = esp_ota_get_running_partition();
        if (rp) { s_run_label = rp->label; s_run_addr = rp->address; }
    }

    int n = snprintf(out, out_len,
        "product:   %s\n"
        "version:   %s\n"
        "built:     %s %s\n"
        "chip:      %s rev%d\n"
        "flash:     %s\n"
        "psram:     %s\n"
        "mac:       %02X:%02X:%02X:%02X:%02X:%02X\n"
        "running:   %s @ 0x%lx\n"
        "idf:       %s\n"
        "heap free: %u B (largest %u B)\n",
        FW_PRODUCT, FW_VERSION_STR, __DATE__, __TIME__,
        chip_model_name(chip.model), chip.revision,
        CONFIG_ESPTOOLPY_FLASHSIZE, psram_txt,
        mac[0], mac[1], mac[2], mac[3], mac[4], mac[5],
        s_run_label, (unsigned long)s_run_addr,
        esp_get_idf_version(),
        (unsigned)esp_get_free_heap_size(),
        (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));

    return (n < out_len) ? n : -1;
}
