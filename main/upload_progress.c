#include "upload_progress.h"

#include <string.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "wifi_sta.h"

static const char *TAG = "upload_prog";

/** 完成态在 OLED 停留时长 ms：过后自动退回空闲装饰帧。 */
#define UP_DONE_HOLD_MS 4000

static up_state_t  s_state      = UP_IDLE;
static int         s_total      = 0;
static int         s_received   = 0;
static char        s_label[24]  = { 0 };
static TickType_t  s_finish_tick = 0;
static SemaphoreHandle_t s_mutex = NULL;

static void lock(void)   { if (s_mutex) xSemaphoreTake(s_mutex, portMAX_DELAY); }
static void unlock(void) { if (s_mutex) xSemaphoreGive(s_mutex); }

void upload_prog_begin(const char *label, int total)
{
    if (!s_mutex) s_mutex = xSemaphoreCreateMutex();
    lock();
    s_state    = UP_RUNNING;
    s_total    = total > 0 ? total : 0;
    s_received = 0;
    s_finish_tick = 0;
    strncpy(s_label, label ? label : "", sizeof(s_label) - 1);
    s_label[sizeof(s_label) - 1] = '\0';
    unlock();
    /* [D439] 上传是大流量：按需策略下如果此刻落着 MIN_MODEM，几 MB 会拖成几分钟
       （OTA 实测卡住）。这里抬网并临时锁 PS_NONE，finish 时释放。 */
    wifi_sta_net_demand();
    wifi_sta_net_boost(true);
}

void upload_prog_set_received(int received)
{
    lock();
    if (s_state == UP_RUNNING)
        s_received = received > 0 ? received : 0;
    unlock();
}

void upload_prog_finish(bool ok)
{
    lock();
    s_state       = ok ? UP_DONE_OK : UP_DONE_FAIL;
    s_finish_tick = xTaskGetTickCount();
    unlock();
    wifi_sta_net_boost(false);   /* [D439] 上传结束，PS 档位交回主循环策略 */
}

bool upload_prog_active(void)
{
    lock();
    bool active;
    if (s_state == UP_RUNNING) {
        active = true;
    } else if (s_state == UP_DONE_OK || s_state == UP_DONE_FAIL) {
        if ((xTaskGetTickCount() - s_finish_tick) * portTICK_PERIOD_MS < UP_DONE_HOLD_MS)
            active = true;
        else {
            s_state = UP_IDLE;   /* 停留窗过，回空闲 */
            active = false;
        }
    } else {
        active = false;
    }
    unlock();
    return active;
}

up_state_t upload_prog_state(void)
{
    lock();
    up_state_t st = s_state;
    unlock();
    return st;
}

int upload_prog_total(void)
{
    lock();
    int v = s_total;
    unlock();
    return v;
}

int upload_prog_received(void)
{
    lock();
    int v = s_received;
    unlock();
    return v;
}

const char *upload_prog_label(void)
{
    lock();
    const char *v = s_label;
    unlock();
    return v;
}
