/**
 * @file rng.h
 * @brief 占卜用随机池：硬件 TRNG 混入自建池，取数时再拌一次熵。
 *
 * 移植自 oracle154 工程 main/core/rng.c（原样保留 mix32 与拒绝采样口径），
 * 目的：占卜结果的随机性不依赖单一 esp_random() 调用点，抽牌那一刻的
 * 按键时序、温湿度、麦克风底噪都能作为熵沉淀进池子。
 */
#pragma once

#include <stdint.h>

/** 初始化池：esp_random() 与开机微秒数混合后循环搅拌 8 轮。开机调用一次。 */
void rng_init(void);

/** 往池里掺一份外部熵（按键坐标/时刻、环境读数、底噪等），可随时调用。 */
void rng_add_entropy(uint32_t v);

/** 取一个 32 位随机数；每次取值都重新混硬件熵，防止池状态长期沿用。 */
uint32_t rng_u32(void);

/** 无偏均匀随机 [0, n)：拒绝采样抹掉取模偏差。n<=1 直接返回 0。 */
uint32_t rng_below(uint32_t n);

/** 掷 tal 枚硬币，返回正面枚数（即一个 u32 的低 tal 位里 1 的个数）。 */
uint32_t rng_coins(int tal);