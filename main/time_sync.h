/**
 * @file time_sync.h
 * @brief NTP 网络对时 + 时区（#68）。
 *
 * STA 拿到 IP 后由 wifi_sta 触发 time_sync_start()，esp_sntp 轮询同步；
 * 时区固定东八区（CST-8）。未对时时 time() 不可信，调用方需先查 time_sync_synced()。
 */
#pragma once

#include <stdbool.h>
#include <time.h>

/** 系统时间可信阈值：2025-01-01 00:00:00 UTC；早于此值视为未对时/占位。 */
#define TIME_SYNC_VALID_AFTER 1735689600UL

/** 设时区并注册同步回调；开机调用一次。 */
void time_sync_init(void);

/** STA 获取 IP 后调用：启动 SNTP 轮询。幂等。 */
void time_sync_start(void);

/** 系统时间是否已有效（已对时，晚于 2025-01-01 UTC）。 */
bool time_sync_synced(void);

/** 当前 Unix 秒；未对时返回 0。 */
uint32_t time_sync_now(void);

/** 取本地日历时间；未对时返回 false。 */
bool time_sync_local_tm(struct tm *out);
