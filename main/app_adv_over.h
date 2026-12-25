#pragma once
/**
 * @file app_adv_over.h
 * @brief 《巨洞冒险》结局结算画面（256x64 四级灰，256x64 原稿 1:1 移植）。
 *
 * 两套画面同一块场景，只换氛围：
 *   - 通关（won）    → 标题「探险终了」、灯火常明 + 呼吸光晕、宝箱开盖透宝石光；
 *   - 生命耗尽        → 标题「迷失洞穴」、灯火闪烁 + 余烟、宝箱紧闭。
 * 120 帧 @ 30 FPS 无缝循环（4.0 s），与快艇/王座两份结算稿同节拍。
 */

#include <stdint.h>
#include <stdbool.h>

#include "oled1322.h"
#include "app_adv.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 本局是否已结束（通关 或 复活次数耗尽）。restart 走 adv_init() 自动清零。 */
static inline bool adv_over_active(const adv_state_t *g)
{
    return g != 0 && (g->won || g->deaths > ADV_MAX_LIVES);
}

void adv_over_scene(oled1322_t *o, int frame, bool win,
                    int score, int steps, int loot, int best);
int  adv_over_frames(void);
int  adv_over_frame_from_ms(uint32_t now_ms);

#ifdef __cplusplus
}
#endif