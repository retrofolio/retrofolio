/**
 * @file oled_fx.h
 * @brief 下屏（256x64 SSD1322）屏保动效：4-bit 16 灰阶的生成式动画库。
 *
 * 与 oled_game（恐龙跑酷）二选一：设置里选了屏保就画屏保，关了就回恐龙。
 * 每帧由 decor 任务 50ms 调一次，场景自带时间基与周期，切场景从头起播。
 */
#pragma once

#include <stdint.h>
#include "oled1322.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 屏保总数（含 0 = 关闭）。1..N 为可播场景。D230 瘦身后 13 个场景 + 关闭 = 14。 */
#define OLED_FX_COUNT 14

/** 可播场景数（不含"关闭"）。 */
int oled_fx_scene_n(void);

/** 场景中文名；idx 越界返回 NULL。idx 0 返回"关闭"由 UI 自己给文案。 */
const char *oled_fx_name(int idx);

/** 把第 idx 个场景画进帧缓冲（不清屏，调用方先清）；idx 越界或 0 直接返回。
 *  内部按 esp_timer 推进 t，切到另一个 idx 时自动从 0 起播。 */
void oled_fx_draw(oled1322_t *oled, int idx);

/** D559 设置页下屏专用：播「精细复古磁带机」，画面满幅、不带时钟/电量角标。
 *  该场景不占屏保编号、不出现在屏保选择列表里；进入设置页时从头起播。 */
void oled_fx_draw_cassette(oled1322_t *oled);

/** 强制下次绘制从 t=0 起播（例如刚离开设置页回到主页时重置节奏）。 */
void oled_fx_reset(void);

#ifdef __cplusplus
}
#endif