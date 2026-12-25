/**
 * @file game_draw.h
 * @brief 自包含游戏模块共用的极简绘图原语（上屏 792x272 1bpp）。
 *
 * 为什么有这一层：新游戏（快艇骰子 / 扫雷 / 数织…）要做成一个文件就能接入的
 * 自包含模块，就不能去调 render.c 里的内部静态函数，也不该自己算位偏移写
 * 帧缓冲（1bpp 极性、行步长 99 字节这些细节很容易写错）。
 *
 * 实现放在 render.c，复用已有的 set_pixel / cjk_find / font14x24 / 字距表：
 *   上屏字：24px 字格（中文 28px/字、ASCII 14px/字、字高 24px）。
 *
 * 坐标约定：x0/y0/x1/y1 全部是**闭区间**像素坐标；ink=true 画墨（黑），
 * ink=false 擦白。越界由底层裁剪，不会写坏缓冲。
 *
 * 下屏（OLED 256x64）的文字请用 oled_view.h 的 oled_view_text() /
 * oled_view_text_w()，图形直接调 oled1322_fill_rect() / oled1322_pixel()。
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>

#define GD_TEXT_H 24   /* 上屏字高（draw 时 y 为字格顶） */

/** 整屏擦白（不含 EPD 推屏动作，推屏由上层 refresh 负责）。 */
void gd_clear(uint8_t *fb);

/** 实心矩形（含端点）。 */
void gd_rect(uint8_t *fb, int x0, int y0, int x1, int y1, bool ink);

/** 1px 空心框（含端点，画在框线上）。 */
void gd_frame(uint8_t *fb, int x0, int y0, int x1, int y1, bool ink);

/** 水平线 y 行、x0..x1。 */
void gd_line_h(uint8_t *fb, int x0, int x1, int y, bool ink);

/** 垂直线 x 列、y0..y1。 */
void gd_line_v(uint8_t *fb, int x, int y0, int y1, bool ink);

/** 画一行 24px 混排文本（UTF-8），左上角 (x,y)。ink=false 表示在墨底上画白字。 */
void gd_text(uint8_t *fb, int x, int y, const char *utf8, bool ink);

/** 右对齐：把文本右端压到 x_right（含）。 */
void gd_text_r(uint8_t *fb, int x_right, int y, const char *utf8, bool ink);

/** 水平居中：以 cx 为中线。 */
void gd_text_c(uint8_t *fb, int cx, int y, const char *utf8, bool ink);

/** 一行 24px 文本的像素宽（中文 28/字、ASCII 14/字）。 */
int gd_text_w(const char *utf8);