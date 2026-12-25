/**
 * @file xz_opus.c
 * @brief Opus 编码封装实现（移植自 oracle154 main/audio/opusx.c）。
 */
#include "xz_opus.h"

#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_opus_enc.h"

static const char *TAG = "xzopus";

static void *s_enc;

static void log_mem(const char *tag)
{
    ESP_LOGI(TAG, "%s int_free=%u lg=%u", tag,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
}

bool xzopus_init(void)
{
    if (s_enc) {
        return true;
    }
    esp_opus_enc_config_t ec = ESP_OPUS_ENC_CONFIG_DEFAULT();
    ec.sample_rate = XZ_OPUS_SR;
    ec.channel = 1;
    ec.bits_per_sample = 16;
    ec.bitrate = 24000;                       /* 24 kbps：16k 语音够用，上行更省 */
    ec.frame_duration = ESP_OPUS_ENC_FRAME_DURATION_60_MS;
    ec.application_mode = ESP_OPUS_ENC_APPLICATION_VOIP;
    ec.complexity = 3;
    ec.enable_fec = false;
    ec.enable_dtx = false;
    ec.enable_vbr = false;
    esp_audio_err_t e = esp_opus_enc_open(&ec, sizeof(ec), &s_enc);
    if (e != ESP_AUDIO_ERR_OK) {
        ESP_LOGE(TAG, "enc open fail %d", (int)e);
        s_enc = NULL;
        log_mem("after enc fail");
        return false;
    }
    int in_sz = 0, out_sz = 0;
    esp_opus_enc_get_frame_size(s_enc, &in_sz, &out_sz);
    ESP_LOGI(TAG, "ready %d Hz, in=%d bytes out<=%d bytes", XZ_OPUS_SR, in_sz, out_sz);
    log_mem("after enc open");
    return true;
}

void xzopus_deinit(void)
{
    if (s_enc) {
        esp_opus_enc_close(s_enc);
        s_enc = NULL;
    }
}

int xzopus_encode(const int16_t *pcm, uint8_t *out, int out_cap)
{
    if (!s_enc) {
        return -1;
    }
    esp_audio_enc_in_frame_t in = {
        .buffer = (uint8_t *)pcm,
        .len = XZ_OPUS_SAMPLES * 2,
    };
    esp_audio_enc_out_frame_t o = {
        .buffer = out,
        .len = out_cap,
        .encoded_bytes = 0,
        .pts = 0,
    };
    esp_audio_err_t e = esp_opus_enc_process(s_enc, &in, &o);
    if (e != ESP_AUDIO_ERR_OK) {
        return -1;
    }
    return (int)o.encoded_bytes;
}