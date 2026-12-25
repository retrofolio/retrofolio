/**
 * @file usb_msc.h
 * @brief D336 USB 文件传输：把 TF 卡整卡当 U 盘交给电脑（TinyUSB MSC）。
 *
 * 语义：进入后设备侧不再挂 /sdcard，卡由电脑独占；退出时先卸载 USB 栈再把
 * 卡挂回 /sdcard。屏幕上给一个"关闭"入口，不需要重启。
 *
 * D336b 改造：起/停改成**同步阻塞**调用，由主循环在页面切换点直接执行。
 * 原来用临时任务 + s_busy 互斥，任务创建/收尾一失败就卡在"点关闭没反应"，
 * 键还能按但永远退不出去（现场复现过一次）。这两个操作各 0.3~2s，一次性、
 * 低频，直接阻塞主循环换确定性，比省那几百毫秒值。
 */
#pragma once

#include <stdbool.h>
#include "esp_err.h"

typedef enum {
    USB_MSC_IDLE = 0,     /* 未启用（正常固件态） */
    USB_MSC_STARTING,     /* 正在卸卡 + 起 USB 栈 */
    USB_MSC_READY,        /* 电脑上已出现盘符 */
    USB_MSC_STOPPING,     /* 正在收栈 + 挂回 SD */
    USB_MSC_FAILED,       /* USB 栈/存储创建失败 */
    USB_MSC_NOCARD,       /* 裸卡初始化失败（无卡/接触不良） */
} usb_msc_state_t;

/**
 * 阻塞：卸 /sdcard → 裸卡重开 → 建 MSC 存储 → 装 USB 栈。
 * 返回 ESP_OK 表示已 READY；失败时卡已挂回 /sdcard，状态置 FAILED/NOCARD。
 */
esp_err_t usb_msc_start(void);

/**
 * 阻塞：收 USB 栈 → 还 PHY 给 USB-Serial-JTAG → 删存储 → 裸卡 deinit
 * → 卡挂回 /sdcard。未激活时是空操作，可安全重复调用。
 */
void usb_msc_stop(void);

/** 当前状态。 */
usb_msc_state_t usb_msc_state(void);

/** READY/STOPPING 期间为真：此时 SD 与墨水屏都不该被常规路径使用。 */
bool usb_msc_active(void);

/** 电脑是否已挂载本盘（tud_mounted）。 */
bool usb_msc_host_mounted(void);

/** 电脑是否仍"占着"介质（PREVENT_ALLOW 的 prohibit_removal=1）。 */
bool usb_msc_host_hold(void);

/** 卡容量（MB），READY 前为 0。 */
unsigned usb_msc_size_mb(void);