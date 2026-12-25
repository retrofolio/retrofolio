/**
 * @file boot_anim.c
 * @brief 开机静态画面：retrofolio 方块点阵满帧停留 2 秒后交主页。
 *
 * 坐标/块几何见 boot_anim_blocks.h。首帧 base 全刷并写入参考 RAM 建局刷基线，
 * 停留期间不再局刷递进，避免多档 partial 累积残影。
 */
#include "boot_anim.h"
#include "boot_anim_blocks.h"
#include "epd5in79.h"

#include <string.h>
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "boot_anim";

#define ANIM_HOLD_MS  1000   /* 静态方块字停留时长，之后交主页 */

static void block_px(uint8_t *fb, int x, int y, bool black)
{
    if (x < 0 || x >= EPD_WIDTH || y < 0 || y >= EPD_HEIGHT) return;
    int idx = y * (EPD_WIDTH / 8) + x / 8;
    uint8_t mask = (uint8_t)(0x80 >> (x % 8));
    if (black) fb[idx] &= (uint8_t)(~mask);
    else       fb[idx] |= mask;
}

static void draw_block(uint8_t *fb, int cx, int cy)
{
    int h = BOOT_ANIM_BLOCK_HALF;
    for (int y = cy - h; y <= cy + h; y++)
        for (int x = cx - h; x <= cx + h; x++)
            block_px(fb, x, y, true);
}

void boot_anim_run(uint8_t *fb, display_backend_t *be)
{
    memset(fb, 0xFF, EPD_FB_BYTES);          /* 清白底（bit=1 白） */
    for (int i = 0; i < BOOT_ANIM_BLOCKS; i++)
        draw_block(fb, boot_block_x[i], boot_block_y[i]);

    /* base 全刷推满帧静态字，并写入参考 RAM 建立后续局刷基线。 */
    be->display_base(be->ctx, fb);
    ESP_LOGI(TAG, "static logo: %d blocks, hold %dms", BOOT_ANIM_BLOCKS, ANIM_HOLD_MS);
    vTaskDelay(pdMS_TO_TICKS(ANIM_HOLD_MS));
}
