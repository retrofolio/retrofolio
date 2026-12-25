/**
 * @file font_provider.h
 * @brief 写作页字体/字号提供者：内置思源点阵 24 档兜底 + SD 单档字库 bundle。
 *
 * 约束（#字体字号）：
 *  - 字体/字号设置**仅作用主屏写作页**；菜单、设置页、OLED 副屏仍用各自内置字库，不经本模块。
 *  - 内置兜底：现有 font_cjk16x24.h（24x24 中文）+ font14x24.h（12x24 ASCII）常驻 Flash。
 *  - SD bundle：每个 (字体族, 字号档) 一个文件，整包读入 PSRAM；magic/version/CRC32 校验，
 *    失败静默回退内置。bundle 缺某字时该字回退内置。
 *  - 设备端不做 TTF 实时栅格化；bundle 点阵由 PC 工具 tools/gen_font_bundle.py 预渲染打包。
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "display.h"

/* 字体族序号（NVS 持久化）。#374 筛选后保留 4 族；雅黑粗已移除。
 * 注意：枚举序号与 SD bundle 文件族号（f<id>p<px>.bin）不同，映射见 font_provider.c。 */
typedef enum {
    FONT_FAMILY_FZX = 0,        /* 思源黑体 24（默认；SD f0p24 同源，缺字回退内置；仅 24 档） */
    FONT_FAMILY_HEI_HM = 1,     /* 鸿蒙黑粗 */
    FONT_FAMILY_ZHSONG = 2,     /* 粗柳坊新 24x（SD f3p24；仅 24 档） */
    FONT_FAMILY_CUHEISONG = 3,  /* 缝合像素 12x2（SD f4p24；仅 24 档） */
    FONT_FAMILY_LIUSONG = 4,    /* 柳宋 24（SD f5p24；仅 24 档） */
    FONT_FAMILY_COUNT = 5,
} font_family_t;

/* 字号档序号（NVS 持久化）。 */
typedef enum {
    FONT_SIZE_20 = 0,
    FONT_SIZE_24 = 1,
    FONT_SIZE_28 = 2,
    FONT_SIZE_COUNT = 3,
} font_size_t;

/** 启动加载：读 NVS 偏好，尝试加载当前档 SD bundle；失败静默回退内置。 */
void font_provider_init(void);

/** 当前字体族序号（0..FONT_FAMILY_COUNT-1）。 */
uint8_t font_provider_family(void);

/** D454：SD bundle 当前状态——"ok" / "missing"（文件不存在）/ "corrupt"（校验不过）。 */
const char *font_provider_bundle_state(void);

/** D454：本次尝试加载的 bundle 路径（未加载过时为空串），供 /diag 显示"在找哪个文件"。 */
const char *font_provider_bundle_path(void);

/** 当前字号档序号（0..FONT_SIZE_COUNT-1）。 */
uint8_t font_provider_size(void);

/** 当前档对应的正文排版参数（已写回 g_display.m，这里只读返回）。 */
const display_metrics_t *font_provider_metrics(void);

/** 切换字体族/字号：落 NVS、更新内存、重载 bundle 并重算排版。入参越界按默认处理。 */
void font_provider_set(uint8_t family, uint8_t size);

/**
 * 取中文点阵。bundle 命中时返回点阵指针并填宽、高；未命中或 bundle 未就绪返回 NULL，
 * 调用方回退内置 24x24 字库。点阵排布：每行 bpc=ceil(w/8) 字节，bit7=左，位=1 墨点。
 */
const uint8_t *font_provider_cjk(uint32_t cp, int *w, int *h);

/** 取 ASCII 点阵（cp 为 0x20..0x7E）。未命中/未就绪返回 NULL，调用方回退内置 ASCII。 */
const uint8_t *font_provider_ascii(uint32_t cp, int *w, int *h);

/** 当前档中文/半角字框尺寸（未就绪时回退 24 档默认）。 */
int font_provider_cjk_w(void);
int font_provider_cjk_h(void);
int font_provider_ascii_w(void);
int font_provider_ascii_h(void);

/** 当前档半角/全角字间距（供编辑器折行与排版）。 */
int font_provider_pitch_ascii(void);
int font_provider_pitch_cjk(void);
