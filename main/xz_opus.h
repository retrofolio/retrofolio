/**
 * @file xz_opus.h
 * @brief Opus 编码封装（移植自 oracle154 main/audio/opusx.c，只留编码）。
 *
 * 本工程只做"语音转文字"，不需要下行 TTS 解码，所以解码器整段砍掉，
 * 省一路内部堆。帧参数：16000 Hz / 单声道 / 60 ms = 960 采样/帧。
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define XZ_OPUS_SR       16000
#define XZ_OPUS_FRAME_MS 60
#define XZ_OPUS_SAMPLES  (XZ_OPUS_SR * XZ_OPUS_FRAME_MS / 1000)   /* 960 */

/** 打开编码器（幂等）。失败返回 false，调用方按内存不足处理。 */
bool xzopus_init(void);

/** 关掉编码器并归还内部堆（一段识别结束后立刻调，别常驻）。 */
void xzopus_deinit(void);

/** 编一帧 960 采样，返回字节数；失败 <0。 */
int xzopus_encode(const int16_t *pcm, uint8_t *out, int out_cap);

#ifdef __cplusplus
}
#endif