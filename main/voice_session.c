/**
 * @file voice_session.c
 * @brief 语音会话编排实现（#255）。详见 voice_session.h。
 */
#include "voice_session.h"
#include "mic_capture.h"
#include "asr_client.h"
#include "xz_client.h"
#include "xz_opus.h"
#include "settings_store.h"
#include "board_config.h"
#include "editor.h"
#include "ime.h"

#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include "esp_log.h"
#include "esp_err.h"
#include "esp_timer.h"
#include "diag_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"
#include "esp_heap_caps.h"

static const char *TAG = "voice";

/* #263 小声/杂音门槛（16bit 量程，整段统计）。实测近静音 peak=88 rms=10，
   正常说话 peak≈9302 rms≈556；任一指标低于门槛即判太轻，不上传识别、不回填噪声文本。
   数值为首版保守默认，真机听感后再微调。 */
/* D236：实测电平重新标定。空房间底噪 peak≈200 / rms≈32；扬声器满音量播报
   一句话 peak≈400 / rms≈50。原来 500/60 的静音门槛高于真实说话电平，
   难怪每次都判"未听清"。改成 280/35：底噪仍能挡住，正常说话能过。 */
#define VOICE_MIN_PEAK  280
#define VOICE_MIN_RMS   35

static bool s_busy = false;
static TickType_t s_start_tick = 0;   /* D230：上次开录时刻，用来兜底回收卡住的会话 */
static uint32_t s_gen = 0;            /* D235：会话世代。取消/放弃后自增，旧任务回来一律丢弃结果 */

/* 识别结果码 → 界面提示文案（首版固定中文）。 */
static const char *err_text(int rc)
{
    switch (rc) {
    case ASR_ERR_CONFIG: return "未填语音 Key";
    case ASR_ERR_NETWORK: return "无网络连接";
    case ASR_ERR_TOKEN:  return "鉴权失败";
    case ASR_ERR_HTTP:   return "网络请求失败";
    case ASR_ERR_RECOG:  return "识别失败";
    case ASR_ERR_EMPTY:  return "未听清内容";
    default:             return "语音出错";
    }
}

/* UTF-8 串解码为码位逐个上屏；换行码位走回车。 */
static void insert_utf8(editor_t *ed, const char *s)
{
    int i = 0;
    while (s[i]) {
        uint8_t b = (uint8_t)s[i];
        int len;
        uint32_t c;
        if (b < 0x80) { c = b; len = 1; }
        else if ((b & 0xE0) == 0xC0) { c = b & 0x1F; len = 2; }
        else if ((b & 0xF0) == 0xE0) { c = b & 0x0F; len = 3; }
        else { c = b & 0x07; len = 4; }
        for (int k = 1; k < len; k++)
            c = (c << 6) | ((uint8_t)s[i + k] & 0x3F);
        if (c == '\n' || c == '\r') editor_newline(ed);
        else                        editor_type_cp(ed, c);
        i += len;
    }
}

/* D272：两条识别通道——百度（默认）与小智。
   小智把 xz_client 的结果码折成 ASR_* 一套，界面文案不分家。 */
static int recognize_dispatch(const int16_t *pcm, size_t bytes, char *out, int out_len)
{
    if (!settings_get_xz()) {
        return asr_client_recognize(pcm, bytes, out, out_len);
    }
    int rc = xz_transcribe(pcm, bytes, out, out_len);
    switch (rc) {
    case XZ_OK:          return ASR_OK;
    case XZ_ERR_OFF:     return ASR_ERR_CONFIG;
    case XZ_ERR_NET:     return ASR_ERR_NETWORK;
    case XZ_ERR_OTA:     return ASR_ERR_TOKEN;
    case XZ_ERR_WS:
    case XZ_ERR_SEND:    return ASR_ERR_HTTP;
    case XZ_ERR_EMPTY:   return ASR_ERR_EMPTY;
    case XZ_ERR_MEM:     return ASR_ERR_RECOG;
    case XZ_ERR_TIMEOUT:
    default:             return ASR_ERR_RECOG;
    }
}

/* ── D274：边录边发 ──────────────────────────────────────────────────────
 * 以前是"录完 → 整段编码上传 → 等文字"，10 秒的话要白等 7 秒上行。
 * 现在录音同时在喂小智（连 ws 也藏在开口那一下里），松手只剩服务端出字。
 * 门限取"平均绝对值"（静音实测 rms=132，均值约 100），不用开方，省算力。 */
#define XZS_GATE_LV  180          /* 单帧均值门限：超过就算开口 */
#define XZS_TAIL_PAD 3            /* 收尾多留 3 帧（180ms）静音，别把字尾削掉 */

typedef struct {
    bool   open;                  /* 小智流式会话已建立 */
    bool   used;                  /* 本次真的发过帧 */
    bool   dead;                  /* 握手/发送失败过，别再重试 */
    size_t off;                   /* 已喂到的字节偏移（按帧对齐） */
} vstream_t;

static int frame_level(const int16_t *p, int n)
{
    int64_t acc = 0;
    for (int i = 0; i < n; i++) {
        acc += (p[i] < 0) ? -(int32_t)p[i] : (int32_t)p[i];
    }
    return (int)(acc / n);
}

/* final=false：录音中定期调用，边开口边发；final=true：收尾时把剩下的发完。 */
static void voice_stream_pump(vstream_t *vs, bool final)
{
    const int frame_bytes = XZ_OPUS_SAMPLES * 2;
    const int16_t *pcm = NULL;
    size_t bytes = 0;

    if (vs->dead) return;
    if (mic_capture_peek(&pcm, &bytes) != ESP_OK || !pcm || bytes < frame_bytes) return;

    size_t end = bytes;
    if (final) {
        /* 尾巴剪静音：从末尾往前找到最后一个有声帧，再留一点余量 */
        size_t fn = bytes / frame_bytes;
        size_t last = fn;
        while (last > 0) {
            if (frame_level(pcm + (size_t)(last - 1) * XZ_OPUS_SAMPLES, XZ_OPUS_SAMPLES) >= XZS_GATE_LV) break;
            last--;
        }
        if (last == 0) return;                  /* 全程没声：交给上层按太安静处理 */
        last += XZS_TAIL_PAD;
        if (last > fn) last = fn;
        end = last * frame_bytes;
    }

    if (!vs->open) {
        /* 找人声起点：第一帧过门限的地方开始连、开始发 */
        size_t f = vs->off / frame_bytes;
        size_t fn = end / frame_bytes;
        while (f < fn) {
            if (frame_level(pcm + f * XZ_OPUS_SAMPLES, XZ_OPUS_SAMPLES) >= XZS_GATE_LV) break;
            f++;
        }
        if (f >= fn) {
            /* 还没开口：只保留最后一帧，前面的静音丢掉，别把偏移推太远 */
            if (fn > 1) vs->off = (fn - 1) * frame_bytes;
            return;
        }
        vs->off = f * frame_bytes;
        int rc = xz_stream_begin();
        if (rc != XZ_OK) {
            ESP_LOGW(TAG, "stream begin rc=%d, fallback to whole-segment", rc);
            vs->dead = true;
            vs->open = false;
            vs->off = 0;
            return;
        }
        vs->open = true;
        vs->used = true;
        ESP_LOGI(TAG, "stream: start at %.1fs (off=%u)", (double)vs->off / (XZ_OPUS_SR * 2),
                 (unsigned)vs->off);
    }

    while (vs->off + (size_t)frame_bytes <= end) {
        int rc = xz_stream_feed(pcm + vs->off / 2, XZ_OPUS_SAMPLES);
        if (rc != XZ_OK) {
            ESP_LOGW(TAG, "stream feed rc=%d after %d frames", rc, xz_stream_frames());
            vs->open = false;
            vs->dead = true;      /* 别再重开一局，避免同一段话发两遍 */
            return;
        }
        vs->off += (size_t)frame_bytes;
    }
}

static void voice_task(void *arg)
{
    ui_t *ui = (ui_t *)arg;
    int rc = ASR_ERR_EMPTY;
    const uint32_t my_gen = s_gen;      /* D235：本段所属世代 */

    ESP_LOGI(TAG, "session: recording start, stack HWM=%u",
             (unsigned)uxTaskGetStackHighWaterMark(NULL));
    /* D235：按场景给不同的录音上限。待办一条话很短，15s 足够；
       原来一律吃满 60s，话筒不出数时就会被"语音忙"挡一分钟。 */
    const int cap_sec = (ui->voice_target == VOICE_TARGET_TODO) ? 15 : 30;
    if (mic_capture_start(cap_sec) != ESP_OK) {
        ESP_LOGW(TAG, "mic start failed");
        ui->voice_recording = false;
        ui->voice_busy = false;
        s_busy = false;
        vTaskDeleteWithCaps(NULL);
        return;
    }

    /* 等录音收尾：松开空格 mic_capture_stop()，或到上限自动停。
       D230：原来只等状态位，一旦 i2s 一直吐空块（没声/没接麦）就永远停在这一步，
       s_busy / voice_recording 双双卡住——表现就是下屏恐龙 10 倍速跑、之后每次
       按空格都回「语音忙」。这里补一个墙钟兜底。 */
    vstream_t vs = {0};                 /* D274：边录边发状态 */
    int waited_ms = 0;
    const int hard_ms = (cap_sec + 4) * 1000;
    while (mic_capture_state() == MIC_STATE_RECORDING) {
        voice_stream_pump(&vs, false);  /* 说话的同时就把音频推上去 */
        vTaskDelay(pdMS_TO_TICKS(40));
        waited_ms += 40;
        if (waited_ms >= hard_ms) {
            ESP_LOGW(TAG, "record overrun %d ms, force stop", waited_ms);
            mic_capture_stop();
            if (waited_ms >= hard_ms + 3000) {
                ESP_LOGE(TAG, "mic stuck in RECORDING, give up this take");
                break;
            }
        }
    }
    ui->voice_recording = false;
    if (my_gen != s_gen) {              /* 已被取消（ESC / 回收）：这段直接丢弃 */
        ESP_LOGW(TAG, "session cancelled by user, drop take");
        if (vs.open) xz_stream_abort();
        mic_capture_release();
        vTaskDeleteWithCaps(NULL);
        return;
    }
    ESP_LOGI(TAG, "session: recording stopped, recognizing");

    const int16_t *pcm = NULL;
    size_t bytes = 0;
    int16_t peak = 0;
    int rms = 0;
    mic_capture_levels(&peak, &rms);
    ESP_LOGI(TAG, "levels peak=%d rms=%d", (int)peak, rms);

    char text[128];
    text[0] = '\0';
    bool got = false;

    /* D274：先把流式这条收尾——把剩下的帧推完，只听服务端那个 stt。
       流式没跑起来（或中途断了）才回落到整段识别，准确优先于那几秒。 */
    if (vs.used) {
        voice_stream_pump(&vs, true);
        int64_t t_s = esp_timer_get_time();
        int s_rc = xz_stream_end(text, sizeof(text));
        diag_crumb("xzs end=%lldms rc=%d",
                   (long long)((esp_timer_get_time() - t_s) / 1000), s_rc);
        if (s_rc == XZ_OK) {
            got = true;
            rc = ASR_OK;
        } else {
            ESP_LOGW(TAG, "stream end rc=%d, fallback to whole-segment", s_rc);
        }
    } else if (vs.open) {
        xz_stream_abort();
    }

    if (!got) {
        bool too_quiet = (peak < VOICE_MIN_PEAK) || (rms < VOICE_MIN_RMS);
        if (too_quiet) {
            /* #263 太轻/杂音：不上传识别，按未听清处理，避免兜底文本回填进文稿。 */
            ESP_LOGW(TAG, "too quiet, skip recognize (peak=%d rms=%d)", (int)peak, rms);
            rc = ASR_ERR_EMPTY;
        } else if (mic_capture_get_pcm(&pcm, &bytes) == ESP_OK && bytes > 0) {
            int64_t t_asr = esp_timer_get_time();
            rc = recognize_dispatch(pcm, bytes, text, sizeof(text));
            diag_crumb("asr t=%lldms rc=%d (%s)",
                       (long long)((esp_timer_get_time() - t_asr) / 1000), rc,
                       vs.dead ? "fallback" : "whole");
            got = (rc == ASR_OK);
        }
    }

    if (my_gen != s_gen) {              /* 识别期间被取消：别把文字塞回去 */
        ESP_LOGW(TAG, "session cancelled during asr, drop result");
        mic_capture_release();
        vTaskDeleteWithCaps(NULL);
        return;
    }

    if (got) {
        if (ui->voice_target == VOICE_TARGET_TODO) {
            /* #425 待办：不回填编辑器，文本留在 voice_text，主循环交给 todo_ai_start
               拆成「时间 + 事情」，避免把口述内容写进正在写的那篇稿子。 */
            ESP_LOGI(TAG, "session: todo target, text=\"%s\"", text);
        } else {
            editor_undo_push(&ui->ed);
            ime_cancel(&ui->ime);
            insert_utf8(&ui->ed, text);
        }
        strncpy(ui->voice_text, text, sizeof(ui->voice_text) - 1);
        ui->voice_text[sizeof(ui->voice_text) - 1] = '\0';
    } else {
        if (rc == ASR_OK) rc = ASR_ERR_RECOG;
        strncpy(ui->voice_text, err_text(rc), sizeof(ui->voice_text) - 1);
        ui->voice_text[sizeof(ui->voice_text) - 1] = '\0';
    }
    mic_capture_release();

    ui->voice_rc = rc;
    if (rc < ASR_OK) {
        /* 失败文案下屏短暂停留（#264）；成功回填不置失败提示。 */
        ui->voice_fail_tick = xTaskGetTickCount();
    } else {
        ui->voice_fail_tick = 0;
    }
    ui->voice_busy = false;
    s_busy = false;
    ESP_LOGI(TAG, "session done: rc=%d text=\"%s\", stack HWM=%u", rc,
             ui->voice_text, (unsigned)uxTaskGetStackHighWaterMark(NULL));
    vTaskDeleteWithCaps(NULL);
}

/* D263：内部堆余量判定。TLS 握手 + JSON + 任务栈挤在一起，低于这道坎就会
   在握手半路失败（表现为「按住没反应」或「语音忙」），不如当场拒掉并说清楚。 */
/* D274b：门槛按实测重标。mbedtls 大缓冲走 PSRAM（MBEDTLS_EXTERNAL_MEM_ALLOC），
   一次完整会话内部堆只掉 ~5.4KB（27527→22167），原来 14K/10K 的门槛却会因为
   "最大块被切碎"而长期拒绝对话——表现就是第一次能用、之后怎么按都没反应，
   直到重启。改成 12K/6K：仍能挡住真正没地方的状态，但不再被碎片卡死。 */
bool voice_session_lowheap(void)
{
    return heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) < 12 * 1024 ||
           heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) < 6 * 1024;
}

bool voice_session_start(ui_t *ui)
{
    if (voice_session_lowheap()) {
        ESP_LOGW(TAG, "low heap, refuse voice session (int=%u lg=%u)",
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL |
                                                            MALLOC_CAP_8BIT));
        diag_crumb("voice lowheap int=%u lg=%u",
                   (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                   (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL |
                                                              MALLOC_CAP_8BIT));
        return false;
    }
    /* D229：「语音输入」总开关只在写作页生效（write_handle 自己判）。
       待办页长按空格是唯一录入途径，这里只卡 ASR Key 有没有配。 */
    /* D230：上一段会话若卡死（话筒不出数、录音任务没退），超过 2 分钟直接回收，
       否则用户会一直被「语音忙」挡住。 */
    if (s_busy && (int32_t)(xTaskGetTickCount() - s_start_tick) > pdMS_TO_TICKS(120000)) {
        ESP_LOGW(TAG, "reclaim stuck session (busy %u ms)",
                 (unsigned)((xTaskGetTickCount() - s_start_tick) * portTICK_PERIOD_MS));
        mic_capture_stop();
        mic_capture_release();
        s_gen++;
        s_busy = false;
        ui->voice_busy = false;
        ui->voice_recording = false;
    }
    if (s_busy) return false;
    /* D237：本任务栈在 PSRAM，不能碰 NVS。在这里（主循环，内部栈）先把
       Key/Secret 预热进 RAM，录音任务只读 RAM 副本。 */
    /* D272：小智通道的开关同样是 NVS，一起在这里预热。 */
    xz_cfg_refresh();
    asr_client_refresh_keys();
    /* 走小智时不要求填百度 Key；走百度时保持原判据。 */
    if (!settings_get_xz() && !asr_client_configured()) return false;

    /* D235b：内部堆最大连续块只有 7KB 级，8192 栈的内栈任务根本建不起来
       （原来这里直接返回 false，界面看就是"按空格没反应"）。
       改为从 PSRAM 开栈（内部堆另有 ASR/TLS 要抢），任务结束用 vTaskDeleteWithCaps。 */
    if (heap_caps_get_free_size(MALLOC_CAP_SPIRAM) < 256 * 1024) {
        ESP_LOGE(TAG, "not enough psram for voice task (%u)",
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
        return false;
    }

    s_busy = true;
    s_start_tick = xTaskGetTickCount();
    ui->voice_busy = true;
    ui->voice_recording = true;
    ui->voice_rc = -1;
    ui->voice_text[0] = '\0';
    ui->voice_fail_tick = 0;

    BaseType_t ok = xTaskCreateWithCaps(voice_task, "voice_sess", 40960, ui,
                                        tskIDLE_PRIORITY + 2, NULL,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!ok) {
        ESP_LOGE(TAG, "voice task create failed");
        s_busy = false;
        ui->voice_busy = false;
        ui->voice_recording = false;
        return false;
    }
    return true;
}

void voice_session_stop(void)
{
    mic_capture_stop();
}

/* D235：用户主动放弃（ESC）。立刻把界面状态清干净，并让还在跑的旧任务
   把结果丢掉（s_gen 自增），不再出现"下屏一直挂录音条、按键全被吞"。 */
void voice_session_cancel(ui_t *ui)
{
    mic_capture_stop();
    mic_capture_release();
    s_gen++;
    s_busy = false;
    if (ui) {
        ui->voice_busy = false;
        ui->voice_recording = false;
        ui->voice_rc = -1;
        ui->voice_target = VOICE_TARGET_EDITOR;
    }
    ESP_LOGW(TAG, "session cancelled by user");
}

/* D235：主循环每秒调一次。会话挂太久（录音任务没退）就强制清状态。 */
void voice_session_watchdog(ui_t *ui)
{
    if (!s_busy) return;
    if ((int32_t)(xTaskGetTickCount() - s_start_tick) < pdMS_TO_TICKS((MIC_MAX_SEC + 20) * 1000))
        return;
    ESP_LOGE(TAG, "voice session hung >%ds, hard reset state", MIC_MAX_SEC + 20);
    voice_session_cancel(ui);
}

bool voice_session_busy(void)
{
    return s_busy;
}
