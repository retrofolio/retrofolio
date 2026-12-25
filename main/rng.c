/**
 * @file rng.c
 * @brief 占卜用随机池实现（移植自 oracle154 main/core/rng.c）。
 */
#include "rng.h"

#include "esp_random.h"
#include "esp_timer.h"

/* 32 位整数混淆：三次右移异或 + 两个奇数乘法常量，雪崩性够占卜用。
   常量取自 splitmix/xxhash 一族的成熟取值，不做自创。 */
static uint32_t mix32(uint32_t x)
{
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

static uint32_t s_pool = 0x9e3779b9u;

void rng_init(void)
{
    s_pool = mix32(esp_random() ^ (uint32_t)esp_timer_get_time());
    for (int i = 0; i < 8; i++) {
        s_pool = mix32(s_pool ^ esp_random());
    }
}

void rng_add_entropy(uint32_t v)
{
    s_pool = mix32(s_pool ^ v ^ (uint32_t)esp_timer_get_time() ^ esp_random());
}

uint32_t rng_u32(void)
{
    /* 每次取值都重新拌硬件熵：池子不再是唯一信息源，单点被预测也不影响后续。 */
    s_pool = mix32(s_pool ^ esp_random() ^ (uint32_t)esp_timer_get_time());
    return s_pool;
}

uint32_t rng_below(uint32_t n)
{
    if (n <= 1) {
        return 0;
    }
    /* 拒绝采样：limit 之上那段不整除的尾巴直接丢弃，剩下的 r % n 才是均匀的。 */
    const uint32_t limit = 0xFFFFFFFFu - (0xFFFFFFFFu % n) - 1u;
    uint32_t r;
    do {
        r = rng_u32();
    } while (r > limit);
    return r % n;
}

uint32_t rng_coins(int tal)
{
    if (tal <= 0) {
        return 0;
    }
    if (tal > 32) {
        tal = 32;
    }
    uint32_t v = rng_u32();
    uint32_t n = 0;
    for (int i = 0; i < tal; i++) {
        n += (v >> i) & 1u;
    }
    return n;
}