/**
 * @file epd1085.c
 * @brief 奇耘 10.85" QYEG1085BNU79DF0（1360x480，UC8279d x2）驱动实现。
 *
 * 本版依据已在 COM25 上点亮整屏的验证版本（F:\10.85 Eink\epd1085-test）移植：
 *   - 4 线 SPI，Mode 0，MSB first，1MHz；
 *   - 初始化只发 0x00 = 0x1F（芯片软复位后的基本设置）；
 *   - 关键：每次写 RAM 前先 panel_reset()（硬复位 + 0x00=0x1F），
 *     否则上一轮 refresh 末尾进了深睡，IC 不响应、BUSY 一直钳低；
 *   - 全刷：0xE0/0x03、0xE5/0x4B 温度补偿 → 0x04 上电 → 0x12 刷新
 *           → 0x02 下电 → 0x07/0xA5 深睡；
 *   - 每颗 IC 先写 0x10（旧 RAM）再写 0x13（新 RAM），逐行下发。
 */
#include "epd1085.h"

#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"

static const char *TAG = "epd1085";

/* 片选目标 */
#define SEL_MASTER 0
#define SEL_SLAVE  1
#define SEL_BOTH   2

static void delay_ms(uint32_t ms) { vTaskDelay(pdMS_TO_TICKS(ms)); }

/* ── GPIO ────────────────────────────────────────────────────────────────── */

static void gpio_out(int pin)
{
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << pin,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&io);
}

static void gpio_in(int pin)
{
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << pin,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&io);
}

static inline void gpio_w(int pin, int lvl) { gpio_set_level((gpio_num_t)pin, lvl); }
static inline int  gpio_r(int pin)          { return gpio_get_level((gpio_num_t)pin); }

/* 单行暂存（85 字节），静态区保证 DMA 可用 */
static uint8_t s_row[EPD1085_HALF_ROW];

static void cs_release(const epd1085_t *epd)
{
    gpio_w(epd->pins.cs1, 1);
    gpio_w(epd->pins.cs2, 1);
}

static void cs_select(const epd1085_t *epd, int sel)
{
    switch (sel) {
    case SEL_MASTER: gpio_w(epd->pins.cs1, 0); gpio_w(epd->pins.cs2, 1); break;
    case SEL_SLAVE:  gpio_w(epd->pins.cs1, 1); gpio_w(epd->pins.cs2, 0); break;
    default:         gpio_w(epd->pins.cs1, 0); gpio_w(epd->pins.cs2, 0); break;
    }
}

/* ── SPI ─────────────────────────────────────────────────────────────────── */

static void spi_w_n(const epd1085_t *epd, const uint8_t *d, int n)
{
    spi_transaction_t t = { .length = (size_t)n * 8, .tx_buffer = d };
    ESP_ERROR_CHECK(spi_device_polling_transmit(epd->spi_m, &t));
}

static void write_cmd(const epd1085_t *epd, uint8_t cmd, int sel)
{
    cs_release(epd);
    gpio_w(epd->pins.dc, 0);
    cs_select(epd, sel);
    spi_w_n(epd, &cmd, 1);
    cs_release(epd);
}

static void write_data(const epd1085_t *epd, uint8_t dat, int sel)
{
    cs_release(epd);
    gpio_w(epd->pins.dc, 1);
    cs_select(epd, sel);
    spi_w_n(epd, &dat, 1);
    cs_release(epd);
}

static void write_row(const epd1085_t *epd, int sel)
{
    cs_release(epd);
    gpio_w(epd->pins.dc, 1);
    cs_select(epd, sel);
    spi_w_n(epd, s_row, EPD1085_HALF_ROW);
    cs_release(epd);
}

/* ── 状态 / 复位 ─────────────────────────────────────────────────────────── */

/* BUSY：低=忙，高=空闲。 */
static void wait_busy(const epd1085_t *epd, const char *stage)
{
    int timeout = 0;
    while (gpio_r(epd->pins.busy) == 0) {
        delay_ms(20);
        if (++timeout > 300) {          /* 6s 超时保护 */
            ESP_LOGW(TAG, "busy timeout @ %s", stage);
            break;
        }
    }
}

static void panel_hw_reset(const epd1085_t *epd)
{
    gpio_w(epd->pins.rst, 1); delay_ms(20);
    gpio_w(epd->pins.rst, 0); delay_ms(100);
    gpio_w(epd->pins.rst, 1); delay_ms(100);
    wait_busy(epd, "reset");
}

/* 每次刷屏前必须调用：把深睡中的 IC 唤醒并重建基本设置。 */
static void panel_reset(const epd1085_t *epd)
{
    panel_hw_reset(epd);
    write_cmd(epd, 0x00, SEL_BOTH);
    write_data(epd, 0x1F, SEL_BOTH);
}

/* ── RAM 写入 ────────────────────────────────────────────────────────────── */

/* 把某颗 IC 的 0x10 / 0x13 两块 RAM 都填成同一内容。
 * fb 为 NULL 时填常量 pat（0xFF 白 / 0x00 黑）。 */
static void fill_ram(const epd1085_t *epd, int sel, int half,
                     const uint8_t *fb, bool use_pat, uint8_t pat)
{
    for (int pass = 0; pass < 2; pass++) {
        write_cmd(epd, pass == 0 ? 0x10 : 0x13, sel);
        for (int y = 0; y < EPD1085_HEIGHT; y++) {
            if (use_pat) {
                memset(s_row, pat, EPD1085_HALF_ROW);
            } else {
                const uint8_t *src = fb + (size_t)y * EPD1085_ROW_BYTES
                                    + half * EPD1085_HALF_ROW;
                memcpy(s_row, src, EPD1085_HALF_ROW);
            }
            write_row(epd, sel);
        }
    }
}

/* ── 刷新 ────────────────────────────────────────────────────────────────── */

static void refresh_full(const epd1085_t *epd)
{
    write_cmd(epd, 0xE0, SEL_BOTH); write_data(epd, 0x03, SEL_BOTH);
    write_cmd(epd, 0xE5, SEL_BOTH); write_data(epd, 0x4B, SEL_BOTH);

    write_cmd(epd, 0x04, SEL_BOTH);          /* PON */
    delay_ms(100);
    wait_busy(epd, "PON");

    write_cmd(epd, 0x12, SEL_BOTH);          /* DRF */
    wait_busy(epd, "DRF");

    write_cmd(epd, 0x02, SEL_BOTH);          /* POF */
    delay_ms(60);
    wait_busy(epd, "POF");

    write_cmd(epd, 0x07, SEL_BOTH);          /* DSLP */
    write_data(epd, 0xA5, SEL_BOTH);
    delay_ms(60);
}

/* ── 帧缓冲 ──────────────────────────────────────────────────────────────── */

uint8_t *epd1085_fb_alloc_internal(void)
{
    return heap_caps_aligned_alloc(4, EPD1085_FB_BYTES,
                                   MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
}

uint8_t *epd1085_fb_alloc_psram(void)
{
    return heap_caps_aligned_alloc(4, EPD1085_FB_BYTES, MALLOC_CAP_SPIRAM);
}

void epd1085_fb_clear(uint8_t *fb, bool white)
{
    if (fb) memset(fb, white ? 0xFF : 0x00, EPD1085_FB_BYTES);
}

/* ── 公开接口 ────────────────────────────────────────────────────────────── */

esp_err_t epd1085_init(epd1085_t *epd, const epd1085_pins_t *pins)
{
    if (!epd || !pins) return ESP_ERR_INVALID_ARG;
    epd->pins = *pins;

    gpio_out(epd->pins.rst);
    gpio_out(epd->pins.dc);
    gpio_out(epd->pins.cs1);
    gpio_out(epd->pins.cs2);
    gpio_in(epd->pins.busy);

    cs_release(epd);
    gpio_w(epd->pins.dc, 1);

    spi_bus_config_t bus = {
        .miso_io_num = epd->pins.miso,
        .mosi_io_num = epd->pins.mosi,
        .sclk_io_num = epd->pins.sck,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = 4096,
    };
    esp_err_t err = spi_bus_initialize(SPI3_HOST, &bus, SPI_DMA_CH_AUTO);
    /* 总线可能已被别的设备初始化过，此时直接用已有总线 */
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) return err;

    spi_device_interface_config_t dev = {
        .mode = 0,
        .clock_speed_hz = 1000000,
        .spics_io_num = -1,          /* 双片选全部手动控制 */
        .queue_size = 1,
    };
    ESP_RETURN_ON_ERROR(spi_bus_add_device(SPI3_HOST, &dev, &epd->spi_m),
                        TAG, "add device");
    epd->spi_s = epd->spi_m;         /* 共用同一句柄，片选靠 GPIO 区分 */

    ESP_LOGI(TAG, "bus ready %dx%d, BUSY idle=%d",
             EPD1085_WIDTH, EPD1085_HEIGHT, gpio_r(epd->pins.busy));

    panel_reset(epd);
    return ESP_OK;
}

esp_err_t epd1085_display_base(epd1085_t *epd, const uint8_t *fb)
{
    if (!epd || !fb) return ESP_ERR_INVALID_ARG;
    panel_reset(epd);
    fill_ram(epd, SEL_MASTER, 0, fb, false, 0);
    fill_ram(epd, SEL_SLAVE,  1, fb, false, 0);
    refresh_full(epd);
    return ESP_OK;
}

esp_err_t epd1085_display_quick(epd1085_t *epd, const uint8_t *fb)
{
    return epd1085_display_base(epd, fb);
}

/* 局刷暂按全刷实现（面板先点亮，局刷参数后续单独调）。 */
esp_err_t epd1085_display_partial(epd1085_t *epd, const uint8_t *fb)
{
    return epd1085_display_base(epd, fb);
}

void epd1085_clear_white(epd1085_t *epd)
{
    if (!epd) return;
    panel_reset(epd);
    fill_ram(epd, SEL_MASTER, 0, NULL, true, 0xFF);
    fill_ram(epd, SEL_SLAVE,  1, NULL, true, 0xFF);
    refresh_full(epd);
}

void epd1085_sleep(epd1085_t *epd)
{
    if (!epd) return;
    write_cmd(epd, 0x07, SEL_BOTH);
    write_data(epd, 0xA5, SEL_BOTH);
    delay_ms(60);
}

void epd1085_selftest(epd1085_t *epd)
{
    if (!epd) return;
    ESP_LOGW(TAG, "selftest: BUSY idle=%d", gpio_r(epd->pins.busy));
}
