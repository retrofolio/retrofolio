/**
 * @file wallpaper.h
 * @brief 锁屏壁纸：SD 卡 /sdcard/wallpapers 目录里的 1bit PNG 直接当静态锁屏画面。
 *
 * 只认"和屏同尺寸"的黑白 PNG（792x272，位深 1，灰度/无调色板，无隔行）：
 * 这类文件是出图脚本直出的，体积 16~24KB，解码只走本工程的极简 inflate。
 * 目录里放别的 PNG（彩色、缩放）会解码失败，调用方回退默认 logo。
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>

#define WP_MAX       16     /* 最多认 16 张，够 8 张默认壁纸翻倍 */
#define WP_NAME_LEN  28

/** 重新扫描 /sdcard/wallpapers（按文件名升序），返回可用张数。 */
int  wp_rescan(void);

/** 当前缓存的张数（不碰 SD 卡）。 */
int  wp_count(void);

/** 取第 idx 张的文件名（不含目录）；越界返回 false。 */
bool wp_name(int idx, char *out, int cap);

/** 把第 idx 张壁纸解码进整帧缓冲；失败（文件缺失/格式不符）返回 false，fb 内容未定义。 */
bool wp_render(uint8_t *fb, int idx);