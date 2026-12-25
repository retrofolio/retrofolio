/**
 * @file app_yz_over.h
 * @brief 快艇骰子「本局结算」下屏动画（256x64 四级灰 OLED）。
 *
 * 来源：用户提供的 256x64 单色四级灰结算稿（5 颗弹跳骰子 + 居中得分面板 +
 * 破纪录徽章星芒，120 帧 / 30fps / 4.0s 无缝循环）。
 * 移植口径与游戏二级页的「暗夜篝火营地」一致：
 *   1) 坐标一像素不改（原稿就是 256x64）；
 *   2) 四级灰 0..3 映射成 0x00/0x05/0x0A/0x0F（x5），对齐本机 16 级灰度；
 *   3) 帧号按时间基准取，与装饰节拍解耦，只问「帧号变了没」。
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>

#include "oled1322.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 当前帧号 0..119（30fps / 4.0s 一循环）。 */
int yz_over_frame_from_ms(uint32_t now_ms);

/**
 * 画一帧结算画面到 OLED 帧缓冲（不清屏，调用方负责 fb_clear）。
 * score   本局总分
 * hi      历史最高（已含本局刷新的值）
 * record  本局是否破了纪录（决定徽章、星芒与「最高分」数字的亮度）
 */
void yz_over_scene(oled1322_t *o, int frame, int32_t score, int32_t hi, bool record);

#ifdef __cplusplus
}
#endif