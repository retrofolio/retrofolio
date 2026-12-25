#pragma once
#include <stdint.h>

/* 中央点阵时钟字模：7 列 x 9 行，位=1 点亮，每行 1 字节 bit7=最左。 */
#define CLK_FONT_W 7
#define CLK_FONT_H 9

static const uint8_t D0_data[CLK_FONT_H][1] = {
    { 0xfe },
    { 0x82 },
    { 0x82 },
    { 0x82 },
    { 0x82 },
    { 0x82 },
    { 0x82 },
    { 0x82 },
    { 0xfe },
};

static const uint8_t D1_data[CLK_FONT_H][1] = {
    { 0x10 },
    { 0x30 },
    { 0x10 },
    { 0x10 },
    { 0x10 },
    { 0x10 },
    { 0x10 },
    { 0x10 },
    { 0x10 },
};

static const uint8_t D2_data[CLK_FONT_H][1] = {
    { 0xfe },
    { 0x02 },
    { 0x02 },
    { 0x02 },
    { 0xfe },
    { 0x80 },
    { 0x80 },
    { 0x80 },
    { 0xfe },
};

static const uint8_t D3_data[CLK_FONT_H][1] = {
    { 0xfe },
    { 0x02 },
    { 0x02 },
    { 0x02 },
    { 0xfe },
    { 0x02 },
    { 0x02 },
    { 0x02 },
    { 0xfe },
};

static const uint8_t D4_data[CLK_FONT_H][1] = {
    { 0x82 },
    { 0x82 },
    { 0x82 },
    { 0x82 },
    { 0xfe },
    { 0x02 },
    { 0x02 },
    { 0x02 },
    { 0x02 },
};

static const uint8_t D5_data[CLK_FONT_H][1] = {
    { 0xfe },
    { 0x80 },
    { 0x80 },
    { 0x80 },
    { 0xfe },
    { 0x02 },
    { 0x02 },
    { 0x02 },
    { 0xfe },
};

static const uint8_t D6_data[CLK_FONT_H][1] = {
    { 0xfe },
    { 0x80 },
    { 0x80 },
    { 0x80 },
    { 0xfe },
    { 0x82 },
    { 0x82 },
    { 0x82 },
    { 0xfe },
};

static const uint8_t D7_data[CLK_FONT_H][1] = {
    { 0xfe },
    { 0x02 },
    { 0x02 },
    { 0x02 },
    { 0x02 },
    { 0x02 },
    { 0x02 },
    { 0x02 },
    { 0x02 },
};

static const uint8_t D8_data[CLK_FONT_H][1] = {
    { 0xfe },
    { 0x82 },
    { 0x82 },
    { 0x82 },
    { 0xfe },
    { 0x82 },
    { 0x82 },
    { 0x82 },
    { 0xfe },
};

static const uint8_t D9_data[CLK_FONT_H][1] = {
    { 0xfe },
    { 0x82 },
    { 0x82 },
    { 0x82 },
    { 0xfe },
    { 0x02 },
    { 0x02 },
    { 0x02 },
    { 0xfe },
};

static const uint8_t COLON_data[CLK_FONT_H][1] = {
    { 0x00 },
    { 0x00 },
    { 0x10 },
    { 0x00 },
    { 0x10 },
    { 0x00 },
    { 0x00 },
    { 0x00 },
    { 0x00 },
};

/* 字符 -> 字模行指针；非数字/冒号返回 NULL。 */
static const uint8_t *clk_glyph(char ch)
{
    switch (ch) {
    case '0': return D0_data[0];
    case '1': return D1_data[0];
    case '2': return D2_data[0];
    case '3': return D3_data[0];
    case '4': return D4_data[0];
    case '5': return D5_data[0];
    case '6': return D6_data[0];
    case '7': return D7_data[0];
    case '8': return D8_data[0];
    case '9': return D9_data[0];
    case ':': return COLON_data[0];
    default: return 0;
    }
}
