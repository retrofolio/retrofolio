/**
 * @file xz_client.h
 * @brief 小智（xiaozhi）语音识别通道——只取文字，不要语音。
 *
 * 为什么用它：
 *  - 上行是 Opus 24 kbps，一句 10 秒的话只有 ~30KB，比 PCM+base64 的 310KB 省 10 倍；
 *  - 服务端是大模型 ASR，中英混合（3D / PETG / ESP32 这类词）识别明显好于
 *    百度的纯中文 dev_pid=1537；
 *  - 协议里服务端会单独下发 {"type":"stt","text":"..."}，我们收下这句就够，
 *    后面的 TTS 直接 abort 掉。
 *
 * 移植来源：xiaozhi-esp32 (https://github.com/78/xiaozhi-esp32) main/net/xiaozhi.c
 * 与 RLCD 工程 F:\RLCD\xiaozhi-zhouhao（同一套 OTA + WebSocket 协议）。
 *
 * 生命周期（重要）：
 *  - xz_cfg_refresh() 只能在「内部栈」任务里调（主循环 / httpd），它读 NVS；
 *  - xz_transcribe() 会被放在 PSRAM 栈的 voice_sess 任务里跑，**绝不能碰 NVS**，
 *    所以配置必须先 refresh 进 RAM，它只读 RAM 副本。
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ── 结果码（与 asr_client 的 ASR_* 分开，voice_session 负责翻译） ────────── */
#define XZ_OK           0    /**< 成功，out 已填文本。 */
#define XZ_ERR_OFF     -1    /**< 设置里没开小智通道。 */
#define XZ_ERR_NET     -2    /**< STA 没联网。 */
#define XZ_ERR_OTA     -3    /**< OTA 换址失败（可能是还没在 xiaozhi.me 绑定）。 */
#define XZ_ERR_WS      -4    /**< WebSocket 连不上 / 握手被拒。 */
#define XZ_ERR_SEND    -5    /**< 发音频帧失败（链路断）。 */
#define XZ_ERR_TIMEOUT -6    /**< 等到超时也没拿到 stt 文本。 */
#define XZ_ERR_EMPTY   -7    /**< 服务端回了但文本为空。 */
#define XZ_ERR_MEM     -8    /**< Opus 编码器打不开（内部堆不够）。 */

/** 从 NVS 把开关预热进 RAM（内部栈任务里调；voice_session_start 已代为调用）。 */
void xz_cfg_refresh(void);

/** 通道是否已启用（只看设置开关）。 */
bool xz_cfg_enabled(void);

/**
 * 把一整段 PCM 送上去换文字（阻塞，必须在独立任务里跑）。
 * @param pcm     16 kHz / 16bit / 单声道
 * @param bytes   PCM 字节数
 * @param out     输出文本（UTF-8）
 * @param out_len 输出缓冲长度
 * @return XZ_OK 或 XZ_ERR_*
 */
int xz_transcribe(const int16_t *pcm, size_t bytes, char *out, int out_len);

/**
 * 诊断：只做 OTA 换址（不建 ws），把结果摘要写进 out。
 * 用来判断"激活了没 / 服务端给不给地址"，即使内部堆很紧也能跑。
 * @return 0 成功；<0 见 XZ_ERR_*
 */
int xz_probe(char *out, int out_len);

/** 清掉缓存的 ws 地址/Token（改服务端或换绑后调）。 */
void xz_cache_clear(void);

/**
 * 诊断用：临时忽略设置开关（/xzs 自检要能测，不必先把通道拨过去）。
 * 只影响 xz_transcribe 的开关判断，不动 NVS。
 */
void xz_force_enable(bool on);

/* ── D274：流式（边录边发）────────────────────────────────────────────────
 * 老路子是"整段录完 → 一次性推 → 等文字"，10 秒话要白等 7 秒上传。
 * 换成下面这套后，连接和上传都在用户说话的同时完成，松手只剩服务端出字那一下。
 *
 * 用法（同一任务里顺序调）：
 *   xz_stream_begin();                       // OTA(有缓存)+ws+hello+listen start
 *   while (录音中) xz_stream_feed(frame, N); // 每 60ms 一帧，N=XZ_OPUS_SAMPLES
 *   xz_stream_end(out, out_len);             // listen stop + 等 stt + abort + 收摊
 * 任一环节失败都返回 XZ_ERR_*，调用方回落到 xz_transcribe() 整段识别即可。
 */
int xz_stream_begin(void);

/** 喂一帧（XZ_OPUS_SAMPLES=960 个 16bit 样本）。内部做峰值归一 + Opus 编码 + 发送。 */
int xz_stream_feed(const int16_t *pcm, int samples);

/** 已喂了多少帧 / 是否已开（诊断用）。 */
int  xz_stream_frames(void);
bool xz_stream_is_open(void);

/** 收尾：发 listen stop、等服务端 stt、abort、关连接。成功后 out 填文本。 */
int xz_stream_end(char *out, int out_len);

/** 中途放弃（取消、用户 ESC 等）：直接关连接，不等结果。 */
void xz_stream_abort(void);

#ifdef __cplusplus
}
#endif