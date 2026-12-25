/**
 * @file oled1322.c
 * @brief SSD1322 256x64 PMOLED 副屏驱动骨架（点亮验证阶段）。
 *
 * 初始化序列口径：EastRising/Arduino 256x64 4-SPI 例程；上机若花屏/偏移，
 * 优先核对 0xA0 重映射、0xCA MUX、列地址 0x15 的 0x1c 偏移。
 */
#include "oled1322.h"

#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include <string.h>

static const char *TAG = "oled1322";

/* 单次 DMA 事务批次；整帧一次发出（受 max_transfer_sz 约束）。 */
#define SPI_CHUNK OLED1322_FB_BYTES

static void wr_cmd(oled1322_t *o, uint8_t cmd)
{
    gpio_set_level(o->pins.dc, 0);
    spi_transaction_t t = { .length = 8, .tx_buffer = &cmd };
    spi_device_polling_transmit(o->spi, &t);
}

static void wr_data(oled1322_t *o, const uint8_t *data, int len)
{
    gpio_set_level(o->pins.dc, 1);
    while (len > 0) {
        int n = len > SPI_CHUNK ? SPI_CHUNK : len;
        spi_transaction_t t = { .length = n * 8, .tx_buffer = data };
        spi_device_polling_transmit(o->spi, &t);
        data += n;
        len -= n;
    }
}

static void hw_reset(oled1322_t *o)
{
    gpio_set_level(o->pins.rst, 1);
    esp_rom_delay_us(10 * 1000);
    gpio_set_level(o->pins.rst, 0);
    esp_rom_delay_us(10 * 1000);
    gpio_set_level(o->pins.rst, 1);
    esp_rom_delay_us(10 * 1000);
}

/** 设 RAM 窗口（像素坐标，含端点）。列地址精度为 4 像素/列单位，带 0x1c 偏移；行 1 像素。 */
static void set_window(oled1322_t *o, int x0, int y0, int x1, int y1)
{
    int c0 = x0 / 4 + 0x1c;
    int c1 = x1 / 4 + 0x1c;
    wr_cmd(o, 0x15);                       // 列地址
    wr_data(o, (uint8_t[]){(uint8_t)c0, (uint8_t)c1}, 2);
    wr_cmd(o, 0x75);                       // 行地址
    wr_data(o, (uint8_t[]){(uint8_t)y0, (uint8_t)y1}, 2);
    wr_cmd(o, 0x5C);                       // 写 RAM
}

static const uint8_t s_init[] = {
    /* cmd, n, data... 由下方表解析；命令后跟 n 个参数。 */
    0xFD, 1, 0x12,   // 解锁 MCU 保护
    0xAE, 0,         // 关显示
    0xB3, 1, 0x91,   // 时钟分频 / 振荡频率
    0xCA, 1, 0x3F,   // MUX ratio 1/64
    0xA2, 1, 0x00,   // 显示偏移
    0xA1, 1, 0x00,   // 起始行
    0xA0, 2, 0x14, 0x11,  // 重映射
    0xAB, 1, 0x01,   // 内部 VDD 使能
    0xB4, 2, 0xA0, 0xFD,  // 增强电容 / 高电平
    0xC1, 1, 0x80,   // 对比度电流
    0xC7, 1, 0x0F,   // 主对比度
    0xB1, 1, 0xE2,   // 相位长度
    0xD1, 2, 0x82, 0x20,
    0xBB, 1, 0x1F,   // 预充电电压
    0xB6, 1, 0x08,   // 第二预充电周期
    0xBE, 1, 0x07,   // VCOMH
    0xA6, 0,         // 正常显示（非反色）
    0xAF, 0,         // 开显示
};

esp_err_t oled1322_init(oled1322_t *o, const oled1322_pins_t *pins, spi_host_device_t host)
{
    if (!o || !pins) return ESP_ERR_INVALID_ARG;
    o->pins = *pins;

    gpio_config_t out_cfg = {
        .pin_bit_mask = (1ULL << pins->dc) | (1ULL << pins->rst),
        .mode = GPIO_MODE_OUTPUT,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&out_cfg), TAG, "gpio out config");

    /* 独立 SPI 总线（默认 SPI2_HOST，不与墨水屏 SPI3 共享 SCK/MOSI）；无 MISO；开 DMA 整帧推送。 */
    spi_bus_config_t bus = {
        .miso_io_num     = -1,
        .mosi_io_num     = pins->mosi,
        .sclk_io_num     = pins->sck,
        .quadwp_io_num   = -1,
        .quadhd_io_num   = -1,
        .max_transfer_sz = SPI_CHUNK,
    };
    ESP_RETURN_ON_ERROR(spi_bus_initialize(host, &bus, SPI_DMA_CH_AUTO),
                        TAG, "spi bus init");

    spi_device_interface_config_t dev = {
        .clock_speed_hz = 20 * 1000 * 1000,
        .mode           = 0,
        .spics_io_num   = pins->cs,
        .queue_size    = 1,
    };
    ESP_RETURN_ON_ERROR(spi_bus_add_device(host, &dev, &o->spi),
                        TAG, "spi add device");

    hw_reset(o);

    /* 解析初始化表：cmd, n, n 个参数。 */
    size_t i = 0;
    while (i < sizeof(s_init)) {
        uint8_t cmd = s_init[i++];
        uint8_t n   = s_init[i++];
        wr_cmd(o, cmd);
        if (n) {
            wr_data(o, &s_init[i], n);
            i += n;
        }
    }
    ESP_LOGI(TAG, "init ok %dx%d", OLED1322_WIDTH, OLED1322_HEIGHT);
    return ESP_OK;
}

void oled1322_fb_clear(oled1322_t *o, uint8_t gray)
{
    if (!o) return;
    gray &= 0x0F;
    uint8_t byte = (uint8_t)((gray << 4) | gray);
    memset(o->fb, byte, sizeof(o->fb));
}

void oled1322_pixel(oled1322_t *o, int x, int y, uint8_t gray)
{
    if (!o || x < 0 || x >= OLED1322_WIDTH || y < 0 || y >= OLED1322_HEIGHT) return;
    gray &= 0x0F;
    int idx = y * (OLED1322_WIDTH / 2) + x / 2;
    if (x & 1)
        o->fb[idx] = (uint8_t)((o->fb[idx] & 0xF0) | gray);
    else
        o->fb[idx] = (uint8_t)((o->fb[idx] & 0x0F) | (gray << 4));
}

void oled1322_fill_rect(oled1322_t *o, int x0, int y0, int x1, int y1, uint8_t gray)
{
    if (!o) return;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 >= OLED1322_WIDTH) x1 = OLED1322_WIDTH - 1;
    if (y1 >= OLED1322_HEIGHT) y1 = OLED1322_HEIGHT - 1;
    if (x0 > x1 || y0 > y1) return;
    for (int y = y0; y <= y1; y++)
        for (int x = x0; x <= x1; x++)
            oled1322_pixel(o, x, y, gray);
}

esp_err_t oled1322_flush(oled1322_t *o)
{
    if (!o) return ESP_ERR_INVALID_ARG;
    set_window(o, 0, 0, OLED1322_WIDTH - 1, OLED1322_HEIGHT - 1);
    wr_data(o, o->fb, OLED1322_FB_BYTES);
    return ESP_OK;
}

esp_err_t oled1322_fill(oled1322_t *o, uint8_t gray)
{
    if (!o) return ESP_ERR_INVALID_ARG;
    gray &= 0x0F;
    uint8_t byte = (uint8_t)((gray << 4) | gray);

    set_window(o, 0, 0, OLED1322_WIDTH - 1, OLED1322_HEIGHT - 1);
    /* 整帧 8192B，按 64B 分段；单段复用同一填充缓冲。 */
    uint8_t line[SPI_CHUNK];
    memset(line, byte, sizeof(line));
    int remain = OLED1322_FB_BYTES;
    gpio_set_level(o->pins.dc, 1);
    while (remain > 0) {
        int n = remain > SPI_CHUNK ? SPI_CHUNK : remain;
        spi_transaction_t t = { .length = n * 8, .tx_buffer = line };
        spi_device_polling_transmit(o->spi, &t);
        remain -= n;
    }
    return ESP_OK;
}

esp_err_t oled1322_test_pattern(oled1322_t *o)
{
    if (!o) return ESP_ERR_INVALID_ARG;
    set_window(o, 0, 0, OLED1322_WIDTH - 1, OLED1322_HEIGHT - 1);

    uint8_t row[OLED1322_WIDTH / 2];   // 128B
    for (int y = 0; y < OLED1322_HEIGHT; y++) {
        int block_y = y / 8;
        for (int xb = 0; xb < OLED1322_WIDTH / 2; xb++) {
            /* 每字节两像素：左像素 = 列 2*xb，右像素 = 列 2*xb+1。 */
            int xl = 2 * xb, xr = xl + 1;
            int lv = ((block_y + xl / 8) & 1) ? 0xF : 0x0;
            int rv = ((block_y + xr / 8) & 1) ? 0xF : 0x0;
            row[xb] = (uint8_t)((lv << 4) | rv);
        }
        wr_data(o, row, sizeof(row));
    }
    return ESP_OK;
}

void oled1322_sleep(oled1322_t *o)
{
    if (!o) return;
    wr_cmd(o, 0x10);
    wr_data(o, (uint8_t[]){0x01}, 1);
}

void oled1322_display_off(oled1322_t *o)
{
    if (!o) return;
    wr_cmd(o, 0xAE);   // 关显示，显存保留
}

void oled1322_display_on(oled1322_t *o)
{
    if (!o) return;
    wr_cmd(o, 0xAF);   // 开显示
}
