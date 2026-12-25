/**
 * @file boot_anim.h
 * @brief 开机动画：retrofolio 方块点阵逐档点亮。
 *
 * 须在首帧主页 base 之前调用：首档清白底 base 建局刷基线，后续档走全屏 partial
 * 递进，末档方块字定格后再交主页 base 覆盖。方块坐标/档位由 tools/boot_anim.py
 * 生成到 boot_anim_blocks.h。
 */
#pragma once
#include <stdint.h>
#include "display.h"

/**
 * @param fb  调用方分配的整帧缓冲
 * @param be  已接好引脚与回调的显示后端
 */
void boot_anim_run(uint8_t *fb, display_backend_t *be);
