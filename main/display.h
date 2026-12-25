/**
 * @file display.h
 * @brief 显示抽象层：把屏幕排版参数与后端刷新操作从具体屏幕型号上解耦。
 *
 * 换大屏 / LCD 时，只需：① 提供一套新的 display_metrics_t 排版参数；
 * ② 实现一套 display_backend_t 回调；内核、编辑器、输入法、页面状态机不动。
 *
 * 当前后端：微雪 5.79" 792x272 黑白墨水屏（1bpp 位阵列帧缓冲）。
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>
#include <esp_err.h>

/** 排版参数（与具体屏幕解耦；换屏替换整套即可）。 */
typedef struct {
    int width;            // 屏像素宽
    int height;           // 屏像素高
    int margin_x;         // 左右边距（像素）
    int margin_y;         // 上下边距（像素）
    int pitch_x;          // 半角字间距（字宽 + 字距）
    int pitch_y;          // 行间距（字高 + 行距）
    int visible_lines;    // 正文可视行数
    int line_w;           // 正文可用像素宽
    int line_max_cp;      // 每行最大字符数（半角/全角各算 1）
} display_metrics_t;

/** 后端刷新回调；ctx 透传后端私有上下文（如 epd_t*）。
 *  display_partial 的 y0/y1 为物理脏行区间（含，顶部=0）；y0<0 表示全屏局部刷新。
 *  窗口实推路径尚待上机验证（#123），当前上层固定传全屏。 */
typedef struct {
    esp_err_t (*init)(void *ctx);
    void      (*clear)(void *ctx);
    esp_err_t (*display_base)(void *ctx, const uint8_t *fb);
    esp_err_t (*display_partial)(void *ctx, const uint8_t *fb, int y0, int y1);
    void      (*sleep)(void *ctx);
    void *ctx;
} display_backend_t;

typedef struct {
    display_metrics_t m;
    display_backend_t be;
} display_t;

/** 全局显示实例：main 启动时填充 metrics 与后端；render/editor/ime 只读 metrics。 */
extern display_t g_display;

/** 按 metrics 计算 1bpp 帧缓冲字节数（当前缓冲格式；多位深屏后续扩展）。 */
int display_fb_bytes(const display_metrics_t *m);

/** 分配一帧内部 DMA RAM 缓冲（4B 对齐，GDMA 不宜走 PSRAM）。失败返回 NULL。 */
uint8_t *display_fb_alloc(void);

/** 整帧填充：white=true 填白(0xFF)，false 填黑(0x00)。纯内存操作，不碰硬件。 */
void display_fb_clear(uint8_t *fb, bool white);

/** 当前 5.79" 792x272 墨水屏默认排版参数。 */
extern const display_metrics_t DISPLAY_METRICS_EPD_5IN79;
