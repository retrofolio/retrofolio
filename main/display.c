#include "display.h"
#include "esp_heap_caps.h"
#include <string.h>

/* 5.79" 792x272 墨水屏默认排版（与 V1.1 常量一一对应，迁移自 render.h / editor.h）。 */
const display_metrics_t DISPLAY_METRICS_EPD_5IN79 = {
    .width        = 792,
    .height       = 272,
    .margin_x     = 12,
    .margin_y     = 12,
    .pitch_x      = 14,
    .pitch_y      = 35,
    .visible_lines = 7,
    .line_w       = 768,
    .line_max_cp  = 56,
};

/* 全局实例：metrics 取默认值；后端回调由 main 启动时按具体屏幕挂载。 */
display_t g_display = {
    .m = DISPLAY_METRICS_EPD_5IN79,
    .be = { 0 },
};

int display_fb_bytes(const display_metrics_t *m)
{
    return m->width * m->height / 8;
}

uint8_t *display_fb_alloc(void)
{
    int bytes = display_fb_bytes(&g_display.m);
    /* 帧缓冲只被 CPU 读写（push_merged 先 memcpy 进内部 s_linebuf 再走 SPI DMA），
       所以放 PSRAM 完全可行，能省下 26.8KB 内部 RAM 给 BLE 控制器（内部 RAM 只够
       47KB 时 bluedroid 的 gatt_init 会 malloc 失败并断言重启）。 */
    uint8_t *p = (uint8_t *)heap_caps_aligned_alloc(4, bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p) return p;
    /* 兜底：没有 PSRAM 的板子仍旧走内部 DMA RAM。 */
    return (uint8_t *)heap_caps_aligned_alloc(4, bytes, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
}

void display_fb_clear(uint8_t *fb, bool white)
{
    if (!fb) return;
    memset(fb, white ? 0xFF : 0x00, display_fb_bytes(&g_display.m));
}
