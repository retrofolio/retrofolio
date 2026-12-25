#include "time_sync.h"

#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <esp_log.h>
#include "apps/esp_sntp.h"

static const char *TAG = "time_sync";

/* 2025-01-01 00:00:00 UTC：早于此值视为未对时（上电默认 epoch 起点）。 */
#define VALID_AFTER TIME_SYNC_VALID_AFTER

#define NTP_SERVER "cn.pool.ntp.org"

static bool s_started = false;

static void on_sntp_sync(struct timeval *tv)
{
    ESP_LOGI(TAG, "NTP synced, sec=%ld", (long)tv->tv_sec);
}

void time_sync_init(void)
{
    /* POSIX TZ 符号与 UTC 偏移反号：东八区写作 CST-8。 */
    setenv("TZ", "CST-8", 1);
    tzset();
    sntp_set_time_sync_notification_cb(on_sntp_sync);
}

void time_sync_start(void)
{
    if (s_started) return;
    s_started = true;

    esp_sntp_setoperatingmode(SNTP_OPMODE_POLL);
    esp_sntp_setservername(0, NTP_SERVER);
    esp_sntp_init();
    ESP_LOGI(TAG, "SNTP started, server=%s", NTP_SERVER);
}

bool time_sync_synced(void)
{
    time_t now = time(NULL);
    return (now >= (time_t)VALID_AFTER);
}

uint32_t time_sync_now(void)
{
    time_t now = time(NULL);
    if (now < (time_t)VALID_AFTER) return 0;
    return (uint32_t)now;
}

bool time_sync_local_tm(struct tm *out)
{
    if (!out) return false;
    time_t now = time(NULL);
    if (now < (time_t)VALID_AFTER) return false;
    localtime_r(&now, out);
    return true;
}
