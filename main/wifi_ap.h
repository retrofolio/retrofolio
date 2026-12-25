/**
 * @file wifi_ap.h
 * @brief WiFi 热点（SoftAP）+ 内置 HTTP 文稿下载服务（#49 路线 A）。
 *
 * 设备自身开热点，手机连该热点后浏览器访问 192.168.4.1：
 *  - `/`      ：文库文稿列表（每篇一个下载链接）；
 *  - `/dl/N`  ：第 N 篇文稿的 UTF-8 纯文本，浏览器直接显示，可长按复制。
 *
 * 不依赖路由器、不需输入 WiFi 密码；AP 与 BLE 键盘共存于同一颗 S3。
 */
#pragma once

#include <stdbool.h>

/** 启动 SoftAP + HTTP 服务；幂等，重复调用不重复初始化。失败仅记日志，不阻塞主流程。 */
void wifi_ap_start(void);

/** #342 待机射频停止后唤醒：重新下发 SoftAP 配置以恢复热点广播（httpd 句柄保留，不重建）。 */
void wifi_ap_restore(void);

/** AP 与 HTTP 服务是否就绪可访问。 */
bool wifi_ap_ready(void);

/** 热点 SSID（ASCII）。 */
const char *wifi_ap_ssid(void);

/** 手机浏览器应访问的本机地址（ASCII，如 "192.168.4.1"）。 */
const char *wifi_ap_ip(void);
