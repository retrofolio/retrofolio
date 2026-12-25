/**
 * @file mic_capture.c
 * @brief INMP441 I2S 录音采集实现（#253）。详见 mic_capture.h。
 *
 * 数据流：I2S DMA（32bit stereo 交错）→ 抽左声道偶索引 → 一阶高通去直流
 * → 24bit 截到 16bit → 写入 PSRAM 线性 PCM 缓冲。采集跑在独立任务，
 * 到时长上限或收到 stop 信号后收尾，状态转 DONE 供上层取缓冲。
 */
#include "mic_capture.h"
#include "board_config.h"

#include <stdio.h>
#include <string.h>
#include <math.h>
#include "esp_log.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "driver/i2s_std.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "mic_cap";

#if MIC_ENABLE

#define MIC_I2S_NUM        I2S_NUM_0
#define MIC_DMA_DESC_NUM   2
#define MIC_DMA_FRAME_NUM  256          /* 每描述符帧数；256 @16kHz = 16ms */
#define MIC_BLOCK_FRAMES   MIC_DMA_FRAME_NUM
#define MIC_DC_RC          0.99f        /* 一阶高通系数，抑制直流/低频漂移 */

static i2s_chan_handle_t s_rx = NULL;

static volatile mic_state_t s_state = MIC_STATE_IDLE;
static TaskHandle_t s_task   = NULL;
static volatile bool s_stop  = false;

static int16_t *s_pcm       = NULL;   /* PSRAM，16bit 单声道 */
static size_t   s_cap_samples = 0;    /* 缓冲容量（样本数） */
static volatile size_t s_sample_count = 0;  /* 本段实际样本数；[D543] 跨任务轮询（voice_stream_pump / 上层进度）必须 volatile */

/* DMA 一次读入的 stereo 交错块；放静态区而不是任务栈，避免 2KB 压栈
 * 把 3072 采集任务栈顶爆（#259 录音启动后 Core0 取指非法复位）。 */
static int32_t s_block[MIC_BLOCK_FRAMES * 2];

static int16_t  s_peak = 0;
static int      s_rms  = 0;

/* #262 最近一个 DMA 块（≈16ms）的实时电平，供下屏声纹动画跳动；
   与整段累计的 s_peak/s_rms 分开，动画读这个滚动值。 */
static volatile int16_t s_live_peak = 0;
static volatile int     s_live_rms  = 0;

/* D235：墙钟兜底。原来循环只按"采到多少样本"判定到顶，话筒不出数据时
   永远采不满，状态就永远停在 RECORDING（录音条一直挂着、按键全被吞）。
   这里记住本段开始时刻与上限秒数，超时就自己收尾。 */
static TickType_t s_t0 = 0;
static uint32_t   s_max_sec = 0;

/* D236：INMP441 直采电平偏低（说话只有 -30dBFS 量级），识别和声纹都吃亏。
   存盘/上传与下屏声纹用带增益的样本；静音判定仍用原始电平，免得增益把底噪也抬上去。 */
#define MIC_GAIN 4

static inline int16_t mic_gain(int32_t v)
{
    int32_t g = v * MIC_GAIN;
    if (g > 32767)  g = 32767;
    if (g < -32768) g = -32768;
    return (int16_t)g;
}

/* D235：采集任务还在写 PSRAM 时不能就地 free（会在别人脚下抽走缓冲，
   轻则丢数据、重则堆损坏把主任务挂死）。这里只记一笔，由任务收尾时自己释放。 */
static volatile bool s_rel_pending = false;

/* ── I2S 初始化（配置同探针工程 probe-tenergy，已真机验证）────────────────── */

static esp_err_t mic_i2s_init(void)
{
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(MIC_I2S_NUM, I2S_ROLE_MASTER);
    chan_cfg.dma_desc_num = MIC_DMA_DESC_NUM;
    chan_cfg.dma_frame_num = MIC_DMA_FRAME_NUM;
    esp_err_t err = i2s_new_channel(&chan_cfg, NULL, &s_rx);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "i2s_new_channel failed: %s", esp_err_to_name(err));
        s_rx = NULL;   /* [D543] 失败不留半初始化的句柄，上层才判得出"未就绪" */
        return err;
    }

    i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(MIC_SAMPLE_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(
                        I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .bclk = MIC_PIN_BCLK,
            .ws   = MIC_PIN_WS,
            .dout = -1,
            .din  = MIC_PIN_DIN,
            .invert_flags = {
                .mclk_inv = false,
                .bclk_inv = false,
                .ws_inv   = false,
            },
        },
    };

    err = i2s_channel_init_std_mode(s_rx, &std_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "i2s_channel_init_std_mode failed: %s", esp_err_to_name(err));
        i2s_del_channel(s_rx);   /* [D543] 释放已建通道 */
        s_rx = NULL;
        return err;
    }

    err = i2s_channel_enable(s_rx);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "i2s_channel_enable failed: %s", esp_err_to_name(err));
        i2s_del_channel(s_rx);   /* [D543] 释放已建通道 */
        s_rx = NULL;
        return err;
    }
    ESP_LOGI(TAG, "I2S RX ready: BCLK=%d WS=%d DIN=%d, %d Hz, 32-bit stereo, left slot",
             MIC_PIN_BCLK, MIC_PIN_WS, MIC_PIN_DIN, MIC_SAMPLE_RATE);
    return ESP_OK;
}

/* ── 采集任务 ─────────────────────────────────────────────────────────────── */

static void mic_task(void *arg)
{
    (void)arg;
    size_t w = 0;
    float prev_x = 0.0f, prev_y = 0.0f;
    int64_t sum_sq = 0;
    int16_t peak = 0;
    size_t n = 0;

    ESP_LOGI(TAG, "record start: cap=%u samples (%u s), stack HWM=%u",
             (unsigned)s_cap_samples, (unsigned)(s_cap_samples / MIC_SAMPLE_RATE),
             (unsigned)uxTaskGetStackHighWaterMark(NULL));

    while (s_state == MIC_STATE_RECORDING && !s_stop) {
        /* 墙钟到点（含"一直回空块"的情形）：自己收尾，别等采满。 */
        if (s_max_sec > 0 &&
            (uint32_t)((xTaskGetTickCount() - s_t0) * portTICK_PERIOD_MS) >
            (s_max_sec + 2) * 1000u) {
            ESP_LOGW(TAG, "record wall-clock cap %us hit, stop", (unsigned)s_max_sec);
            break;
        }
        size_t bytes_read = 0;
        esp_err_t err = i2s_channel_read(s_rx, s_block, sizeof(s_block),
                                         &bytes_read, pdMS_TO_TICKS(500));
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "i2s read failed: %s", esp_err_to_name(err));
            break;
        }
        size_t frames = bytes_read / sizeof(int32_t);
        int16_t blk_peak = 0;
        int64_t blk_sum_sq = 0;
        size_t blk_n = 0;
        /* stereo 交错：左声道在偶索引（探针已验证）。 */
        for (size_t i = 0; i + 1 < frames; i += 2) {
            int32_t raw = s_block[i];
            int32_t s24 = raw >> 8;                 /* 32bit 帧 → 24bit 有符号 */

            /* 一阶高通去直流：y = x - x_prev + RC*y_prev。 */
            float x = (float)s24;
            float y = x - prev_x + MIC_DC_RC * prev_y;
            prev_x = x;
            prev_y = y;

            /* 24bit → 16bit（再右移 8），clamp 到 int16 量程。 */
            int32_t v16 = (int32_t)(y / 256.0f);
            if (v16 > 32767)  v16 = 32767;
            if (v16 < -32768) v16 = -32768;

            if (w < s_cap_samples) {
                s_pcm[w++] = mic_gain(v16);
            }
            int16_t av = v16 >= 0 ? (int16_t)v16 : (int16_t)(-v16);
            if (av > peak) peak = av;
            /* 声纹动画用带增益的电平，静音时也要看出起伏。 */
            int16_t g16 = mic_gain(v16);
            int16_t gav = g16 >= 0 ? g16 : (int16_t)(-g16);
            if (gav > blk_peak) blk_peak = gav;
            sum_sq += (int64_t)v16 * v16;
            blk_sum_sq += (int64_t)v16 * v16;
            n++;
            blk_n++;

            if (w >= s_cap_samples) {               /* 到时长上限，自动停 */
                s_stop = true;
                break;
            }
        }
        /* 本块实时电平刷新给声纹动画。 */
        s_live_peak = blk_peak;
        s_live_rms  = blk_n ? (int)(sqrt((double)blk_sum_sq / (double)blk_n) * MIC_GAIN) : 0;
        /* D274：把"已写多少"实时放出去——边录边发（voice_stream_pump）靠它取增量。
           原来只在录音结束才写一次，录音中看到的永远是 0，流式就一帧都发不出去。 */
        s_sample_count = w;
    }

    s_sample_count = w;
    s_peak = peak;
    s_rms  = n ? (int)sqrt((double)sum_sq / (double)n) : 0;
    s_state = (w > 0) ? MIC_STATE_DONE : MIC_STATE_ERROR;
    s_task = NULL;

    ESP_LOGI(TAG, "record stop: samples=%u (%u ms), peak=%d rms=%d, stack HWM=%u",
             (unsigned)w, (unsigned)(w * 1000 / MIC_SAMPLE_RATE),
             (int)s_peak, s_rms, (unsigned)uxTaskGetStackHighWaterMark(NULL));

    if (s_rel_pending) {              /* 上层在录音中就要求释放：这里才真正 free */
        s_rel_pending = false;
        free(s_pcm);
        s_pcm = NULL;
        s_cap_samples = 0;
        s_sample_count = 0;
        s_state = MIC_STATE_IDLE;
        ESP_LOGW(TAG, "deferred release done");
    }
    vTaskDelete(NULL);
}

/* ── 对外接口 ─────────────────────────────────────────────────────────────── */

esp_err_t mic_capture_init(void)
{
    if (!MIC_ENABLE) return ESP_OK;
    if (s_rx) return ESP_OK;
    return mic_i2s_init();
}

esp_err_t mic_capture_start(int max_sec)
{
    if (!MIC_ENABLE) return ESP_ERR_NOT_SUPPORTED;
    if (!s_rx) {
        ESP_LOGE(TAG, "i2s not initialized");
        return ESP_ERR_INVALID_STATE;
    }
    if (s_state == MIC_STATE_RECORDING) {
        ESP_LOGW(TAG, "already recording; stop previous first");
        return ESP_ERR_INVALID_STATE;
    }
    if (max_sec <= 0) max_sec = MIC_MAX_SEC;
    if (max_sec > MIC_MAX_SEC) max_sec = MIC_MAX_SEC;

    mic_capture_release();   /* 清掉上一段残留缓冲 */

    s_cap_samples = (size_t)max_sec * MIC_SAMPLE_RATE;
    size_t bytes = s_cap_samples * sizeof(int16_t);
    s_pcm = (int16_t *)heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_pcm) {
        ESP_LOGE(TAG, "pcm alloc failed: %u B PSRAM", (unsigned)bytes);
        s_cap_samples = 0;
        s_state = MIC_STATE_ERROR;
        return ESP_ERR_NO_MEM;
    }

    s_sample_count = 0;
    s_peak = 0;
    s_rms = 0;
    s_live_peak = 0;
    s_live_rms = 0;
    s_stop = false;
    s_state = MIC_STATE_RECORDING;
    s_max_sec = (uint32_t)max_sec;
    s_t0 = xTaskGetTickCount();

    BaseType_t ok = xTaskCreate(mic_task, "mic_rec", 4096, NULL,
                                tskIDLE_PRIORITY + 2, &s_task);
    if (ok != pdPASS) {
        ESP_LOGE(TAG, "mic task create failed");
        free(s_pcm);
        s_pcm = NULL;
        s_state = MIC_STATE_ERROR;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void mic_capture_stop(void)
{
    if (!MIC_ENABLE) return;
    if (s_state == MIC_STATE_RECORDING) s_stop = true;
}

mic_state_t mic_capture_state(void)
{
    return s_state;
}

esp_err_t mic_capture_get_pcm(const int16_t **pcm, size_t *bytes)
{
    if (pcm)  *pcm = NULL;
    if (bytes) *bytes = 0;
    if (s_state != MIC_STATE_DONE || !s_pcm) return ESP_ERR_INVALID_STATE;
    if (pcm)  *pcm = s_pcm;
    if (bytes) *bytes = s_sample_count * sizeof(int16_t);
    return ESP_OK;
}

void mic_capture_release(void)
{
    if (s_state == MIC_STATE_RECORDING) {
        /* 采集任务还在往这块缓冲写：让它停下并在收尾时自行释放。 */
        s_stop = true;
        s_rel_pending = true;
        return;
    }
    s_rel_pending = false;
    if (s_pcm) {
        free(s_pcm);
        s_pcm = NULL;
    }
    s_cap_samples = 0;
    s_sample_count = 0;
    s_peak = 0;
    s_rms = 0;
    s_live_peak = 0;
    s_live_rms = 0;
    if (s_state != MIC_STATE_RECORDING) s_state = MIC_STATE_IDLE;
}

void mic_capture_levels(int16_t *peak, int *rms)
{
    if (peak) *peak = s_peak;
    if (rms)  *rms  = s_rms;
}

/* D274：边录边取。录音任务只在 s_sample_count 上追加，读完再用即可。 */
size_t mic_capture_used_bytes(void)
{
    if (!s_pcm) return 0;
    return s_sample_count * sizeof(int16_t);
}

esp_err_t mic_capture_peek(const int16_t **pcm, size_t *bytes)
{
    if (pcm)  *pcm = NULL;
    if (bytes) *bytes = 0;
    if (!s_pcm || s_state == MIC_STATE_IDLE) return ESP_ERR_INVALID_STATE;
    if (pcm)  *pcm = s_pcm;
    if (bytes) *bytes = s_sample_count * sizeof(int16_t);
    return ESP_OK;
}

void mic_capture_live(int16_t *peak, int *rms)
{
    if (peak) *peak = s_live_peak;
    if (rms)  *rms  = s_live_rms;
}

/* D525：顺手捞一块 DMA 当熵源。
   I2S RX 在 mic_i2s_init 里 enable 之后从不关闭，DMA 一直在转，所以这里不需要
   enable/disable，读一次就有最近几毫秒的真实底噪；也不进状态机、不动 s_pcm，
   录音中直接返回 0 免抢数据。 */
uint32_t mic_capture_noise32(void)
{
    if (!s_rx || s_state == MIC_STATE_RECORDING) {
        return 0;
    }

    static int32_t nblk[64];   /* 64 帧 @16kHz = 4ms，256B，静态避免压栈 */
    size_t got = 0;
    esp_err_t err = i2s_channel_read(s_rx, nblk, sizeof(nblk), &got, pdMS_TO_TICKS(50));
    if (err != ESP_OK) {
        return 0;
    }

    /* INMP441 是 24bit 左对齐塞进 32bit slot，bit0..7 恒 0，熵在 bit8 往上的低位；
       取 bit8..15 做 FNV-1a，再叠一次右移异或把高位抖动也搅进来。 */
    uint32_t h = 0x811C9DC5u;
    const size_t n = got / sizeof(int32_t);
    for (size_t i = 0; i < n; i++) {
        h ^= (uint32_t)((nblk[i] >> 8) & 0xFFu);
        h *= 16777619u;
        h ^= (uint32_t)nblk[i] >> 24;
    }
    return h;
}

#else  /* !MIC_ENABLE */

esp_err_t mic_capture_init(void)                 { return ESP_OK; }
esp_err_t mic_capture_start(int max_sec)        { (void)max_sec; return ESP_ERR_NOT_SUPPORTED; }
void      mic_capture_stop(void)                { }
mic_state_t mic_capture_state(void)             { return MIC_STATE_IDLE; }
esp_err_t mic_capture_get_pcm(const int16_t **pcm, size_t *bytes)
{
    if (pcm) *pcm = NULL;
    if (bytes) *bytes = 0;
    return ESP_ERR_INVALID_STATE;
}
void mic_capture_release(void)                  { }
size_t mic_capture_used_bytes(void)             { return 0; }
esp_err_t mic_capture_peek(const int16_t **pcm, size_t *bytes)
{
    if (pcm) *pcm = NULL;
    if (bytes) *bytes = 0;
    return ESP_ERR_INVALID_STATE;
}
void mic_capture_levels(int16_t *peak, int *rms)
{
    if (peak) *peak = 0;
    if (rms)  *rms  = 0;
}
void mic_capture_live(int16_t *peak, int *rms)
{
    if (peak) *peak = 0;
    if (rms)  *rms  = 0;
}
uint32_t mic_capture_noise32(void)              { return 0; }

#endif /* MIC_ENABLE */
