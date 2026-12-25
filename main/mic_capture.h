/**
 * @file mic_capture.h
 * @brief INMP441 I2S 录音采集（#253，在线语音输入第一阶段）。
 *
 * 职责边界（本阶段只做采集，不上传、不回填）：
 *  - 开机初始化 I2S std RX（16 kHz / 32bit slot / STEREO，软件抽左声道）；
 *  - 按指令开始/停止一段录音，PCM 转 16bit 单声道放 PSRAM；
 *  - 对外提供状态、PCM 缓冲指针与电平统计，供 #254 上传、#255 交互使用。
 *
 * 音频格式（对齐百度短语音识别要求）：16 kHz / 16bit / 单声道 / 小端 PCM，≤60s。
 * MIC_ENABLE=0 时所有接口为空实现，不初始化 I2S，现网行为不变。
 */
#pragma once

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 录音会话状态机。 */
typedef enum {
    MIC_STATE_IDLE = 0,    /**< 空闲，未在录音。 */
    MIC_STATE_RECORDING,   /**< 采集中。 */
    MIC_STATE_DONE,        /**< 一段结束，PCM 缓冲可取。 */
    MIC_STATE_ERROR,       /**< 采集出错。 */
} mic_state_t;

/** 开机初始化 I2S RX；失败仅记日志，不阻塞主流程。MIC_ENABLE=0 直接返回 OK。 */
esp_err_t mic_capture_init(void);

/**
 * 开始一段录音。max_sec 为本段上限（秒，≤ MIC_MAX_SEC）。
 * 重新分配/复用 PSRAM PCM 缓冲；若上一段未 release，先释放再录。
 */
esp_err_t mic_capture_start(int max_sec);

/** 主动停止录音（提前结束）；采集任务收尾后状态转 DONE。可重复调用。 */
void mic_capture_stop(void);

/** 当前录音状态。 */
mic_state_t mic_capture_state(void);

/**
 * 取本段录好的 16bit 单声道 PCM（16 kHz，小端）。仅 MIC_STATE_DONE 有效；
 * 返回指针与字节数（字节数 = 样本数 × 2）。指针归模块所有，调用方不要 free。
 */
esp_err_t mic_capture_get_pcm(const int16_t **pcm, size_t *bytes);

/** 释放本段 PCM 缓冲；上传/回填完成后调用，回到 IDLE。 */
void mic_capture_release(void);

/**
 * D274：录音进行中也可取 PCM（边录边发用）。指针归模块所有，内容随采集继续增长；
 * bytes 为当前已写入的字节数（按样本对齐，可能仍在涨）。状态 RECORDING/DONE 均有效。
 */
esp_err_t mic_capture_peek(const int16_t **pcm, size_t *bytes);

/** D274：当前已写入字节数，纯计数版 peek，逐 60ms 轮询用。 */
size_t mic_capture_used_bytes(void);

/**
 * 最近一段电平统计（16bit 量程）：peak 为绝对值最大样本，rms 为均方根整数。
 * 无有效段落时二者置 0。供录音界面声纹/电平显示与串口诊断。
 */
void mic_capture_levels(int16_t *peak, int *rms);

/**
 * 最近一个采集块（≈16ms）的实时电平（16bit 量程），供录音界面声纹动画跳动。
 * 与 levels 的整段累计值不同；无有效段落时二者置 0。
 */
void mic_capture_live(int16_t *peak, int *rms);

/**
 * D525：取一段即时底噪做 32 位熵（给游戏随机数用）。
 *
 * 直接读常开的 I2S RX 的 DMA（约 4ms 样本），不进状态机、不碰 s_pcm，
 * 所以不会打断/污染正在进行的录音；但录音进行中一律返回 0（不抢实时电平）。
 * I2S 未初始化或读失败也返回 0。返回的是噪声位的 FNV 混合值，
 * 调用方直接丢进随机池（rng_add_entropy）即可。
 */
uint32_t mic_capture_noise32(void);

#ifdef __cplusplus
}
#endif
