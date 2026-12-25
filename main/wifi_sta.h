/**
 * @file wifi_sta.h
 * @brief WiFi STA 连路由器模块（#67）：与 SoftAP 导出共存于 APSTA 模式。
 *
 * 职责：
 *  - WiFi 核心初始化（netif / 事件循环 / STA+AP netif / wifi init / APSTA 模式 / start）；
 *  - NVS 持久化 STA SSID/密码，开机有凭据自动连；
 *  - 连接/断开/获取 IP 事件与状态上报；
 *  - 周边 AP 扫描（供设置页配网界面选择）。
 *
 * 仅用于联网对时（#68 NTP），不做文件传输；文稿导出走独立 SoftAP（wifi_ap.c）。
 */
#pragma once

#include <stdbool.h>
#include "esp_wifi.h"

/** STA 连接状态。 */
typedef enum {
    WIFI_STA_NONE = 0,      // 未保存凭据
    WIFI_STA_SAVED,        // 有凭据，待连接
    WIFI_STA_CONNECTING,   // 连接中
    WIFI_STA_CONNECTED,    // 已关联并拿到 IP
    WIFI_STA_FAILED,       // 多次重试失败
} wifi_sta_state_t;

/** 扫描结果条目。 */
typedef struct {
    char            ssid[33];
    int             rssi;
    wifi_auth_mode_t authmode;
} wifi_scan_item_t;

/** 开机调用一次：初始化 WiFi 核心（APSTA），读 NVS 凭据，有则自动连接。 */
void wifi_sta_init(void);

/** [D417] 挂住 / 放行 STA 关联。挂住期间只起 AP 与 HTTP，不连路由器，
 *  让 BLE 键盘先抢到射频；BLE 连上后再 wifi_sta_connect_now() 放行。 */
void wifi_sta_hold_connect(bool hold);
void wifi_sta_connect_now(void);

/** [D420] 取走"WiFi 已连接"待播徽标标志（main 主循环按键盘优先排序后再播）。 */
bool wifi_sta_take_conn_notice(void);

/* ── [D438] 网络按需：开机不再自动连路由器，只有"要用的页面"才抬 STA ──────────
   背景：PS_NONE 期间射频常开 ≈ +90mA，是续航第一黑洞。改为
   「进写作/塔罗/天气/在线升级页 → 连；离开 3 分钟无需求 → 断」，
   连接存在期间也只在真正取数的那几十秒用高性能档。 */

/** 声明"现在需要网络"：清挂起标志并发起连接；已在连接/已拿到 IP 时只刷新需求时间。 */
void wifi_sta_net_demand(void);

/** 主循环每轮回调：busy = 正在取数（天气/大模型/语音）。
 *  取数中与刚取完 30s 用 PS_NONE（稳 TLS），其余用 MIN_MODEM（省 ~60mA）；
 *  连续 3 分钟无需求且不忙则主动断开 STA（保留 AP 与凭据）。 */
void wifi_sta_net_policy_tick(bool busy);

/** 是否已按"网络按需"策略主动断开（供界面显示"网络待用"）。 */
bool wifi_sta_net_idle(void);

/** [D438b] 联网动作前的"临时抬网"：demand 后最多等 timeout_ms 拿 IP。
 *  语音/大模型/天气这类由用户动作触发的请求在发起前调用，避免因空闲断开直接失败。 */
bool wifi_sta_net_ensure(uint32_t timeout_ms);

/** [D439] 大流量期间强锁高性能档（上传/下载几 MB 时用；结束务必传 false 释放）。 */
void wifi_sta_net_boost(bool on);

/* [D572] HTTP 请求进来时调用：调试模式下靠它把 WiFi 从 MIN_MODEM 抬到 PS_NONE，
   3 秒无请求自动回落，避免 WiFi 长期占射频导致 BLE 键盘丢键。 */
void wifi_sta_http_touch(void);

/** [D441] 调试模式：true = 关掉"网络按需"（STA 常连、常 PS_NONE）。
 *  由工程模式页的"调试模式"开关驱动，开机按 NVS 中的 dbg 值恢复。 */
void wifi_sta_set_debug(bool on);

/** 保存凭据到 NVS 并发起连接（界面配网确认后调用）。 */
void wifi_sta_save_and_connect(const char *ssid, const char *pass);

/** 清除已保存凭据并断开 STA。 */
void wifi_sta_forget(void);

/** 当前 STA 状态。 */
wifi_sta_state_t wifi_sta_state(void);

/** 是否已拿到 IP（可启动 NTP 对时）。 */
bool wifi_sta_has_ip(void);

/** 是否已保存凭据。 */
bool wifi_sta_configured(void);

/** 已保存/当前连接的 SSID（ASCII/UTF-8 字节）；无则返回空串。 */
const char *wifi_sta_ssid(void);

/** 用已保存凭据主动重连（凭据已在 STA 配置中）。 */
void wifi_sta_reconnect(void);

/** #271 待机挂起：断开 STA 并抑制断线自动重连（保留凭据，不清 NVS）。 */
void wifi_sta_suspend(void);

/** #271 待机唤醒：解除挂起，按已保存凭据重新连接。 */
void wifi_sta_resume(void);

/** D359：唤醒时内部堆不足，射频被推迟；由主循环空闲轮询补起（无 pending 时空转）。 */
void wifi_sta_resume_poll(void);

/**
 * 阻塞扫描周边 AP，去重后写入 items，返回条数（<= max）。
 * 需在 STA 接口可用时调用；失败返回 -1。
 */
int wifi_sta_scan(wifi_scan_item_t *items, int max);
