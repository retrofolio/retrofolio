/**
 * @file app_ink_over.h
 * @brief 墨铁王朝「王朝覆灭」256x64 四级灰结算场景（下屏）。
 */

#pragma once

#include <stdint.h>

#include "oled1322.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 循环总帧数（120 帧 @30fps = 4.0s）。 */
int  ink_over_frames(void);
/** 由毫秒时钟取帧号。 */
int  ink_over_frame_from_ms(uint32_t now_ms);

/**
 * 画一帧。
 * @param death  墨铁死因下标 0..7（ink_state.death，state==1 时有效）
 * @param reign  在位年数
 * @param best   该王图鉴最长在位年数（含本局）
 */
void ink_over_scene(oled1322_t *o, int frame, uint8_t death, int reign, int best);

#ifdef __cplusplus
}
#endif