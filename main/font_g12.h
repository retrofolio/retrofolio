#pragma once
/* 12x12 中文点阵 + 8x12 数字点阵（OLED 结算画面专用）。
   三份 256x64 原稿（快艇结算 / 王座覆灭 / 巨洞结算）各自带了一套点阵，
   这里合并去重后存 bit 数组，比字符串存法省 flash。 */

#include <stdint.h>

/* 命中返回 12 行点阵（bit11..bit0 = x0..x11），未命中返回空指针 */
const uint16_t *font_g12_cjk(uint32_t cp, uint8_t *w);
/* '0'..'9' → 12 行 8bit 点阵；其它返回空指针 */
const uint8_t *font_g12_digit(char ch);
