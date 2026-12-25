/**
 * @file asr_client.h
 * @brief 百度短语音识别客户端（#254，在线 ASR 第二阶段）。
 *
 * 职责：
 *  - 从 NVS 读 API Key / Secret Key，换取 access_token 并缓存（NVS + 过期判定）；
 *  - 把 mic_capture 录好的 16k/16bit/单声道 PCM 以 JSON+base64 上传标准版识别；
 *  - 解析返回 JSON，成功把识别文本（UTF-8）交给调用方回填编辑器。
 *
 * 联网前提：STA 已关联并拿到 IP（wifi_sta_has_ip）；SoftAP 热点本身无外网。
 * 本模块为同步阻塞调用，必须在独立任务中执行，不要在主循环/UI 任务里直接调。
 */
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ── 识别结果码 ──────────────────────────────────────────────────────────── */
#define ASR_OK           0    /**< 识别成功，out 已填 UTF-8 文本。 */
#define ASR_ERR_CONFIG  -1    /**< 未填 API Key / Secret Key。 */
#define ASR_ERR_NETWORK -2    /**< STA 未联网（无 IP）。 */
#define ASR_ERR_TOKEN   -3    /**< 换取 access_token 失败。 */
#define ASR_ERR_HTTP    -4    /**< 上传识别请求 HTTP/传输失败。 */
#define ASR_ERR_RECOG   -5    /**< 云端 err_no != 0（见串口 err_msg）。 */
#define ASR_ERR_EMPTY   -6    /**< 识别成功但 result 为空。 */

/** 是否已配置可用的 Key/Secret（供交互层判断语音功能是否可用）。 */
bool asr_client_configured(void);

/**
 * 把 Key/Secret 从 NVS 读进 RAM 缓存。
 *
 * 录音/识别任务为省内部 RAM 把栈放在 PSRAM，而 NVS 读会走 esp_flash_read
 * 关 cache，PSRAM 栈上执行直接断言 PANIC。因此必须在「内部栈任务」（main
 * 主循环、httpd handler、UI 任务）里先调用本函数预热；录音任务随后只读
 * RAM 副本。保存 /cfg 或 /asr 表单后也应调用一次。
 */
void asr_client_refresh_keys(void);

/**
 * 对一段 PCM 发起识别（阻塞）。
 * @param pcm      16bit 单声道 PCM（16 kHz），来自 mic_capture_get_pcm。
 * @param bytes    PCM 字节数（样本数 × 2）。
 * @param out      识别结果文本输出缓冲（UTF-8）。
 * @param out_len  out 缓冲长度。
 * @return ASR_OK 成功；否则为负错误码（见上方宏）。
 */
int asr_client_recognize(const int16_t *pcm, size_t bytes, char *out, int out_len);

/**
 * D272：复用百度的 VAD 裁首尾静音 + 峰值归一，给别的识别通道（小智）用。
 * @param pcm       原始 16k/16bit/单声道
 * @param bytes     PCM 字节数
 * @param out_bytes 输出可用字节数（0 = 整段没检测到说话）
 * @param out_peak  原始峰值
 * @param out_gain  实际放大倍数
 * @return 可用的 PCM 起点（在 pcm 内部，已原地放大）；无语音返回 NULL
 */
const int16_t *asr_client_prepare(const int16_t *pcm, size_t bytes,
                                  size_t *out_bytes, int *out_peak, int *out_gain);

/**
 * 上行带宽自检（D258）：往识别端点 POST 一段 kb 大小的填充 body，只为量
 * 「握手 / 上传 / 响应」耗时（日志里有 `phase: open=.. wr=..` 一行）。
 * 内容不是合法音频，服务端会回错误码，属正常现象。仅调试用。
 * @return HTTP 状态码；负数表示传输失败。
 */
int asr_client_bench(int kb);

#ifdef __cplusplus
}
#endif
