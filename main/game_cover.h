/**
 * @file game_cover.h
 * @brief 四款游戏 792x272 1-bit 封面（gzip 压缩，解压即整帧位图）。
 *
 * 为什么要压：app 分区 0x380000 只剩 4~5% 余量，四张封面原始 4x26928 = 105KB，
 * 直接编进去就撑满；gzip -9 之后合计只有 13708 字节。运行期用现成的 gz_gunzip()
 * 解到 EPD 帧缓冲（EPD_FB_BYTES = 26928，行跨度 99 字节，MSB-first，1=黑）。
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>

#define GAME_COVER_W      792
#define GAME_COVER_H      272
#define GAME_COVER_STRIDE 99
#define GAME_COVER_BYTES  26928

typedef enum {
    GAME_COVER_THRONE = 0,   /* 王座 · 墨铁王朝 */
    GAME_COVER_CAVE,         /* 巨洞冒险 */
    GAME_COVER_YZ,           /* 快艇骰子 */
    GAME_COVER_MS,           /* 扫雷 */
    GAME_COVER_COUNT
} game_cover_id_t;

#define S_THRONE_GZ_LEN 3940
#define S_CAVE_GZ_LEN 3413
#define S_YZ_GZ_LEN 3286
#define S_MS_GZ_LEN 3069

/** 返回指定封面的 gzip 数据与长度；非法 id 返回空指针。 */
const uint8_t *game_cover_gz(int which, int *len);
/** 把封面解压进 26928 字节的 1bpp 帧缓冲（会先清零）；失败返回 false。 */
bool game_cover_blit(uint8_t *fb, int which);
