/**
 * @file epd1085.h
 * @brief 10.85" 1360x480 黑白（4 灰）SPI 双 UC8279d 墨水屏驱动（ESP-IDF）。
 *
 * 面板：QYEG1085BNU79DF0，内部左右两颗 UC8279d 各控 680x480，
 *       用两颗独立片选（CS1/CS2）物理选通；同一时刻只拉低一个 CS。
 *       面板高压（VGH/VGL/VSH/VSL/VCOM）由外部升压板（DESPI-C02 类）产生，
 *       本驱动不输出 PWR 使能脚。
 *
 * 对照商家 STM32F103 例程（EPD_W21/EPAPER.c）：
 *  - SPI 模式 0（CPOL=0/CPHA=0），MSB first；
 *  - 命令 0x10 写旧/参考 RAM、0x13 写新图 RAM；
 *  - 0x91 进局部模式、0x90 设局部窗口；
 *  - 刷新流程：0x04 上电 → 0x12 刷新 → 0x02 下电 → 0x07 深睡。
 *
 * 帧缓冲布局：1bpp，bit=1 白 / bit=0 黑（与现有工程一致）。
 *  整帧逻辑宽 1360，每行 170 字节；左半（master）取每行前 85 字节，
 *  右半（slave）取每行后 85 字节，680/8=85 正好整数对齐。
 *
 * 待上机实测确认点（见 .c 注释 TODO）：
 *  - BUSY 电平极性；
 *  - 左右半屏数据方向 / 是否需要镜像；
 *  - 局部窗口坐标映射。
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"
#include "driver/spi_master.h"

#ifdef __cplusplus
extern "C" {
#endif

#define EPD1085_WIDTH       1360
#define EPD1085_HEIGHT      480
#define EPD1085_HALF_W      680
#define EPD1085_ROW_BYTES   (EPD1085_WIDTH / 8)        // 170 字节/整行
#define EPD1085_HALF_ROW    (EPD1085_HALF_W / 8)      // 85 字节/半行
#define EPD1085_FB_BYTES    (EPD1085_WIDTH * EPD1085_HEIGHT / 8)   // 81600
#define EPD1085_HALF_BYTES  (EPD1085_HALF_W * EPD1085_HEIGHT / 8)  // 40800

typedef struct {
    int mosi;   // DIN  (MOSI)
    int sck;    // CLK  (SCK)
    int cs1;    // 左半（master）片选，低有效
    int cs2;    // 右半（slave）片选，低有效
    int dc;     // 数据/命令：高=数据，低=命令（两颗 IC 共用）
    int rst;    // 硬复位，低有效
    int busy;   // 忙状态输入（极性待上机确认）
    int miso;   // 总线 MISO；屏不读数据，-1=不接。复用总线挂 SD 时由上层传入。
} epd1085_pins_t;

typedef struct {
    epd1085_pins_t pins;
    spi_device_handle_t spi_m;   // 走 CS1
    spi_device_handle_t spi_s;   // 走 CS2
} epd1085_t;

/* ── 帧缓冲 ─────────────────────────────────────────────────────────────── */

/** 整帧内部 DMA RAM 缓冲（81600B，4B 对齐）。内部 RAM 偏紧，失败返回 NULL。 */
uint8_t *epd1085_fb_alloc_internal(void);

/** 整帧 PSRAM 缓冲（81600B，4B 对齐）。CPU 推送路径可用，省内部 RAM。 */
uint8_t *epd1085_fb_alloc_psram(void);

/** 整帧填充：white=true 填白(0xFF)，false 填黑(0x00)。 */
void epd1085_fb_clear(uint8_t *fb, bool white);

/* ── 生命周期与刷新 ─────────────────────────────────────────────────────── */

/** 初始化引脚、SPI 总线（两颗 device）与面板初始化序列。 */
esp_err_t epd1085_init(epd1085_t *epd, const epd1085_pins_t *pins);

/** 基底全刷（GC，约 3s，会闪烁）：先写参考 RAM 再写新图，建立局刷基线。
 *  局刷前必须先做一次。 */
esp_err_t epd1085_display_base(epd1085_t *epd, const uint8_t *fb);

/** 全屏局部刷新（E5=0x6E，约 0.35s 级）：只推新图，参考 RAM 保留基线。
 *  残影累积快，调用方须定期回到 epd1085_display_base 清残影。 */
esp_err_t epd1085_display_partial(epd1085_t *epd, const uint8_t *fb);

/** 快刷（E5=0x4B，约 1.2s 级）：全屏快速刷新。 */
esp_err_t epd1085_display_quick(epd1085_t *epd, const uint8_t *fb);

/** 直接把整屏刷白（不依赖帧缓冲内容）。 */
void epd1085_clear_white(epd1085_t *epd);

/** 进入深度睡眠；下次使用需重新 epd1085_init。 */
void epd1085_sleep(epd1085_t *epd);

/** 上机自检（临时诊断）：复位前后 & 每次动作后 1ms 采样 BUSY 记录跳变，
 *  再依次刷黑、刷白，便于判断面板是否收到命令。稳定后应移除调用。 */
void epd1085_selftest(epd1085_t *epd);

#ifdef __cplusplus
}
#endif
