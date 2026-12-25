/**
 * @file oled1322.h
 * @brief 3.12" 256x64 PMOLED（SSD1322，COF，4-bit 16 灰阶）SPI 副屏驱动骨架。
 *
 * 对应 #81 到货模块 SER3.12-D（白光，出厂 4 线 SPI，CN1 16P）。
 * 当前为点亮验证阶段：只提供初始化、清屏/填充、测试图案，不接输入法渲染。
 *
 * 硬件基准（Surenoo SOG25664B1_M312，4-SPI 模式 CN1 脚位）：
 *   1 GND / 2 VDD(3.3V) / 3 NC / 4 SCLK(D0) / 5 SDIN(D1) /
 *   6 NC / 7-13 NC(可接地) / 14 D/C(RS) / 15 /RST / 16 /CS。
 *
 * 显存：256 列 × 64 行，4bpp，每字节存 2 像素（高 nibble 左、低 nibble 右），
 * 整帧 128×64 = 8192 字节。列地址 0x15、行地址 0x75、写 RAM 0x5C。
 *
 * 注意：本组件使用独立 SPI 主机（默认 SPI2_HOST），init 内自行 spi_bus_initialize，
 * 不与墨水屏 SPI3 共享 SCK/MOSI；SCK/MOSI/CS/DC/RST 全部占用独立 GPIO。
 */
#pragma once

#include <stdint.h>
#include <stddef.h>
#include "esp_err.h"
#include "driver/spi_master.h"

#ifdef __cplusplus
extern "C" {
#endif

#define OLED1322_WIDTH   256
#define OLED1322_HEIGHT  64
#define OLED1322_FB_BYTES (OLED1322_WIDTH * OLED1322_HEIGHT / 2)  // 8192

typedef struct {
    int sck;    // 本屏 SPI SCK（独立总线）
    int mosi;   // 本屏 SPI MOSI
    int cs;     // 片选，低有效
    int dc;     // 数据/命令：高=数据，低=命令
    int rst;    // 复位，低电平复位
} oled1322_pins_t;

typedef struct {
    oled1322_pins_t pins;
    spi_device_handle_t spi;
    uint8_t fb[OLED1322_FB_BYTES];  // 4bpp 帧缓冲：每字节两像素，高 nibble 左、低 nibble 右
} oled1322_t;

/** 初始化独立 SPI 总线与 GPIO，下发初始化序列。host 传 SPI2_HOST。 */
esp_err_t oled1322_init(oled1322_t *oled, const oled1322_pins_t *pins, spi_host_device_t host);

/** 清帧缓冲为指定 4-bit 灰度（0x0 灭 … 0xF 最亮）；不推屏，flush 后生效。 */
void oled1322_fb_clear(oled1322_t *oled, uint8_t gray);

/** 写一个帧缓冲像素（坐标越界忽略）；gray 取低 4 位。不推屏。 */
void oled1322_pixel(oled1322_t *oled, int x, int y, uint8_t gray);

/** 在帧缓冲内画实心矩形（含端点）；gray 取低 4 位。不推屏。 */
void oled1322_fill_rect(oled1322_t *oled, int x0, int y0, int x1, int y1, uint8_t gray);

/** 把整帧缓冲推到屏 RAM（全屏窗口，分段 polling）。 */
esp_err_t oled1322_flush(oled1322_t *oled);

/** 全屏填充指定 4-bit 灰度值（0x0 灭 … 0xF 最亮）。 */
esp_err_t oled1322_fill(oled1322_t *oled, uint8_t gray);

/** 测试图案：上半/下半交替灰度棋盘格，用于确认像素排布与方向。 */
esp_err_t oled1322_test_pattern(oled1322_t *oled);

/** 进入深度睡眠（0x10=0x01）；下次使用需重新 init。 */
void oled1322_sleep(oled1322_t *oled);

/** #271 关显示（0xAE）：像素全灭，显存保留；唤醒发 display_on 即可，无需重 init。 */
void oled1322_display_off(oled1322_t *oled);

/** #271 开显示（0xAF）：与 display_off 配对。 */
void oled1322_display_on(oled1322_t *oled);

#ifdef __cplusplus
}
#endif
