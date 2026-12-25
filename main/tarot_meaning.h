/**
 * @file tarot_meaning.h
 * @brief 塔罗 78 张牌名 / 正逆位短句 / 单张详解的声明。
 *
 * 由 tools/gen_tarot_meaning.py 从 tools/tarot_meaning_*.txt 生成，勿手改。
 */
#pragma once

#include "tarot_cards.h"

#define TAROT_MEANING_COUNT TAROT_CARD_COUNT

extern const char *const tarot_name[TAROT_MEANING_COUNT];
extern const char *const tarot_up[TAROT_MEANING_COUNT];
extern const char *const tarot_rev[TAROT_MEANING_COUNT];
/* D369：单张牌详解（牌义页回车进详解页时显示）。 */
extern const char *const tarot_detail[TAROT_MEANING_COUNT];
