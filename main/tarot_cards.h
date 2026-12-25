/**
 * @file tarot_cards.h
 * @brief 塔罗 78 张牌面 + 牌背（1bpp 位图）声明。
 *
 * 由 tools/gen_tarot_assets.py 生成，勿手改；数据本体在 tarot_cards.c。
 * 牌面素材：1.54 占卜小玩具的现役导出版
 *   <塔罗素材_现役导出>/导出_现役_200高 的 78 张图，两种口径混放：
 *   59 张 202x200 1bpp（按位直读）、19 张 200x200 8bit 灰度（线稿阈值二值化后居中补白边），
 *   都不做重采样。牌名条是画在牌面里的，所以牌面与序号必须一一对应。
 *   牌背自绘（build_back()），逐像素 1:1 生成，不缩放。
 *
 * 位图约定：每行 26 字节（stride），MSB 在左，bit=1 为黑点。
 * 牌序：0-21 大牌，22-35 权杖，36-49 圣杯，50-63 宝剑，64-77 星币。
 */
#pragma once
#include <stdint.h>

#define TAROT_CARD_COUNT  78
#define TAROT_CARD_W      202
#define TAROT_CARD_H      200
#define TAROT_CARD_STRIDE 26

/* 第 idx 张牌的位图（TAROT_CARD_STRIDE * TAROT_CARD_H 字节）。 */
extern const uint8_t *const tarot_card_bits[TAROT_CARD_COUNT];

/* 牌背位图（同尺寸）。 */
extern const uint8_t tarot_back_bits[TAROT_CARD_H * TAROT_CARD_STRIDE];
