/**
 * @file sd_card.h
 * @brief SD 卡（SPI 复用 SPI3 大屏总线）最小挂载模块。
 *
 * 硬件：SCK12/MOSI11 与墨水屏共享 SPI3；MISO=SD_PIN_MISO、CS=SD_PIN_CS 独立。
 * 须在 epd_init() 建好 SPI3 总线之后调用 sd_card_init()。
 *
 * 本阶段只做最小挂载验证：识别卡、打印容量/类型、列根目录、写读一个自测文件；
 * 文稿持久化仍走片内 SPIFFS，本模块不接入业务存储。SD_CARD_ENABLE=0 时直接返回。
 */
#pragma once

#include "esp_err.h"

/**
 * 初始化 SD SPI 设备、识别卡并挂载 FATFS 到 /sdcard，跑一次读写自测。
 * @return ESP_OK：已挂载或开关关闭直接返回；失败返回 SDMMC/SPI/FATFS 错误码。
 */
esp_err_t sd_card_init(void);

/**
 * D336 USB 文件传输用：卸载 /sdcard 与 SD SPI 设备（卡结构一并释放）。
 * 卸载后 sd_card_init() 可再次挂回。未挂载时直接返回 ESP_OK。
 */
esp_err_t sd_card_unmount(void);

/** 当前是否已挂载 /sdcard。 */
int sd_card_mounted(void);

/**
 * [D564] 读上一次 sd_card_init() 的挂载结论（存 RTC 保留内存，跨重启保留）。
 * 起因：563 上机后 2 号机开机报"SD 卡未挂载"，而 [M1..M3] 的 mount try end 日志
 * 在启动 9 秒前就被 WiFi 初始化冲出了 128 条环，网络上抓不到任何失败码。
 * @param tries     试了几轮（0..3）
 * @param err       最后一轮的 esp_err_t（SDMMC/SPI/FATFS 错误码）
 * @param freq_khz  最后一轮用的 SPI 时钟
 * @return 1 挂载成功；-1 失败；0 无记录（首次上电或 RTC 区被清）
 */
int sd_card_mount_diag(int *tries, int *err, int *freq_khz);
