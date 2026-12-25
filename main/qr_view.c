#include "qr_view.h"
#include "doc_store.h"
#include "qrcode.h"
#include <string.h>
#include <stdio.h>
#include "esp_log.h"
#include "esp_attr.h"

static const char *TAG = "qr_view";

/* 单段字节上限：V11-L 标称 321B；当前取 300B（实测每码仅余量 6.7%，不达加密度阈值，维持）。 */
#define SEG_BYTES 300

/* 整篇文稿序列化缓冲：标题 + 换行 + 全部正文行（每码位最多 3 字节 UTF-8）；
 * 随行数放大，放 PSRAM BSS，不占内部 RAM。 */
#define EXPORT_TEXT_BUF (DOC_TITLE_CP * 3 + 1 + ED_LOG_LINES * (ED_MAX_CP * 3 + 1) + 16)

static qr_code_t s_codes[QR_MAX_SEGS];
static int       s_count = 0;
EXT_RAM_BSS_ATTR static char s_text[EXPORT_TEXT_BUF];

static int utf8_len(uint8_t c)
{
    if (c < 0x80) return 1;
    if ((c & 0xE0) == 0xC0) return 2;
    if ((c & 0xF0) == 0xE0) return 3;
    return 4;
}

/* 编码回调：封装层在返回后释放内部缓冲，必须在此把点阵复制走（位打包）。 */
static void copy_cb(esp_qrcode_handle_t h, void *ud)
{
    qr_code_t *o = (qr_code_t *)ud;
    int sz = esp_qrcode_get_size(h);
    o->size = sz;
    for (int y = 0; y < sz; y++)
        for (int x = 0; x < sz; x++) {
            if (esp_qrcode_get_module(h, x, y)) {
                int bit = y * sz + x;
                o->modules[bit / 8] |= (uint8_t)(0x80 >> (bit % 8));
            }
        }
}

static bool encode_one(const char *text, qr_code_t *out)
{
    memset(out, 0, sizeof(*out));
    esp_qrcode_config_t cfg = ESP_QRCODE_CONFIG_DEFAULT();
    cfg.max_qrcode_version   = 11;
    cfg.qrcode_ecc_level     = ESP_QRCODE_ECC_LOW;
    cfg.user_data            = out;
    cfg.display_func_with_cb = copy_cb;
    return esp_qrcode_generate(&cfg, text) == ESP_OK;
}

int qr_view_load_doc(int doc_idx)
{
    s_count = 0;
    int n = doc_store_export_utf8(doc_idx, s_text, sizeof(s_text));
    if (n <= 0) {
        ESP_LOGW(TAG, "doc %d empty or export failed", doc_idx);
        return 0;
    }
    ESP_LOGI(TAG, "doc %d exported %d bytes", doc_idx, n);

    const char *p = s_text;

    while (*p && s_count < QR_MAX_SEGS) {
        char seg[SEG_BYTES + 1];
        int  blen = 0;
        while (*p) {
            int cl = utf8_len((uint8_t)*p);
            if (blen + cl > SEG_BYTES) break;
            for (int k = 0; k < cl; k++) seg[blen++] = *p++;
            seg[blen] = '\0';
        }
        if (blen == 0) break;

        if (encode_one(seg, &s_codes[s_count])) {
            ESP_LOGI(TAG, "seg %d: %d bytes, size %d", s_count, blen, s_codes[s_count].size);
            s_count++;
        } else {
            ESP_LOGW(TAG, "seg %d encode failed", s_count);
            break;
        }
    }
    return s_count;
}

int qr_view_load_text(const char *s)
{
    s_count = 0;
    if (!s || !*s) return 0;
    if (!encode_one(s, &s_codes[0])) {
        ESP_LOGW(TAG, "text encode failed (%u bytes)", (unsigned)strlen(s));
        return 0;
    }
    s_count = 1;
    ESP_LOGI(TAG, "text qr: %u bytes, size %d", (unsigned)strlen(s), s_codes[0].size);
    return 1;
}

int qr_view_load_texts(const char *const *arr, int n)
{
    s_count = 0;
    if (!arr || n <= 0) return 0;
    if (n > QR_MAX_SEGS) n = QR_MAX_SEGS;
    for (int i = 0; i < n; i++) {
        if (!arr[i] || !*arr[i]) break;
        if (!encode_one(arr[i], &s_codes[s_count])) {
            ESP_LOGW(TAG, "texts[%d] encode failed", i);
            break;
        }
        ESP_LOGI(TAG, "texts[%d] %u bytes, size %d", i,
                 (unsigned)strlen(arr[i]), s_codes[s_count].size);
        s_count++;
    }
    return s_count;
}

int qr_view_count(void)
{
    return s_count;
}

int qr_view_pages(void)
{
    return (s_count + QR_PER_PAGE - 1) / QR_PER_PAGE;
}

int qr_view_size(int idx)
{
    if (idx < 0 || idx >= s_count) return 0;
    return s_codes[idx].size;
}

bool qr_view_module(int idx, int x, int y)
{
    if (idx < 0 || idx >= s_count) return false;
    const qr_code_t *q = &s_codes[idx];
    if (x < 0 || y < 0 || x >= q->size || y >= q->size) return false;
    int bit = y * q->size + x;
    return (q->modules[bit / 8] >> (7 - (bit % 8))) & 1;
}
