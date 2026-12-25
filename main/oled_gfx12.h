/**
 * @file oled_gfx12.h
 * @brief 256x64 四级灰 OLED 像素图形层（结算画面共用）。
 *
 * 坐标口径与两份原稿一致：所有 lv 都是原稿的 0..3 级灰，落屏时 ×5
 * （0x00/0x05/0x0A/0x0F），与本机 SSD1322 的 16 级灰度对齐。
 * 与篝火营地（oled_view.c 里的 cf_*）是两套独立实现：那边是场景专用，
 * 这边是结算画面通用层，两边都不改对方的作图参数。
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>

#include "oled1322.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 绑定目标屏（此后所有绘制都写这块屏的帧缓冲；不自行清屏）。 */
void og_begin(oled1322_t *o);

void og_pix(int x, int y, uint8_t lv);
void og_pix_max(int x, int y, uint8_t lv);
/** 4x4 Bayer 有序抖动；b 取 0.0~3.0 级灰。 */
void og_dither(int x, int y, float b, bool maxblend);
void og_line(int x0, int y0, int x1, int y1, uint8_t lv);
void og_fill(int x, int y, int w, int h, uint8_t lv);
void og_rect(int x, int y, int w, int h, uint8_t lv);
/** 空心圆（Bresenham 八分对称）。 */
void og_circle(int cx, int cy, int r, uint8_t lv);

/** 多灰阶精灵：'.'/(非 0~3) 透明，'0'~'3' 灰阶；以 (cx,cy) 为中心。 */
void og_sprite(const char *const *rows, int n, int cx, int cy);
/** 同上，但 (ox,oy) 是精灵左上角（王座覆灭稿的 drawSprite 口径）。 */
void og_sprite_tl(const char *const *rows, int n, int ox, int oy);

/** UTF-8 中文串，逐字 12x12，字间 gap（原稿默认 1）；返回结束 x。 */
int og_cjk(const char *s, int x, int y, uint8_t lv, int gap);
/** 数字串，8x12，步进 9；返回结束 x。 */
int og_digits(const char *s, int x, int y, uint8_t lv);

#ifdef __cplusplus
}
#endif