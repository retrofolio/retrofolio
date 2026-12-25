#include "feedback.h"

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

/** 徽标在 OLED 停留时长 ms：过后自动回落装饰帧。 */
#define FB_HOLD_MS 2800

static fb_kind_t        s_kind = FB_NONE;
static TickType_t       s_tick = 0;
static SemaphoreHandle_t s_mutex = NULL;
/* [D421] 每播一条徽标自增：让调用方判断"我要的提示之后有没有别的提示播过"。
   feedback 是单槽覆盖式（后到覆盖先到），没有序列号就没法排先后。 */
static volatile uint32_t s_seq = 0;

uint32_t feedback_seq(void) { return s_seq; }

static void lock(void)   { if (s_mutex) xSemaphoreTake(s_mutex, portMAX_DELAY); }
static void unlock(void) { if (s_mutex) xSemaphoreGive(s_mutex); }

void feedback_notify(fb_kind_t kind)
{
    if (!s_mutex) s_mutex = xSemaphoreCreateMutex();
    lock();
    s_kind = kind;
    s_tick = xTaskGetTickCount();
    s_seq++;
    unlock();
}

bool feedback_active(void)
{
    lock();
    bool active;
    if (s_kind == FB_NONE) {
        active = false;
    } else if ((xTaskGetTickCount() - s_tick) * portTICK_PERIOD_MS < FB_HOLD_MS) {
        active = true;
    } else {
        s_kind = FB_NONE;   /* 停留窗过，回常态 */
        active = false;
    }
    unlock();
    return active;
}

fb_kind_t feedback_kind(void)
{
    lock();
    fb_kind_t k = s_kind;
    unlock();
    return k;
}
