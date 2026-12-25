#include "nvs_async.h"
#include "diag_log.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"

static const char *TAG = "nvs_async";

#define NVS_ASYNC_DEPTH 8
#define NVS_ASYNC_STACK 4096
#define NVS_ASYNC_CAPS  (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)   /* 必须在内部 RAM */

static QueueHandle_t s_q;

/* D249：队列句柄走任务参数，不再读全局 s_q。
   原来 worker 读的是 s_q，而 s_q 是在 xTaskCreateWithCaps 返回之后才赋值的——
   worker 优先级 2 高于主任务 1，创建瞬间就被调度上去，读到 s_q == NULL，
   xQueueReceive 直接 assert（"xQueueReceive queue.c:1531 (( pxQueue ))"）重启。
   待办页确认完成必崩就是这个：调用方是主任务，优先级更低必然被抢占；
   httpd 任务优先级高不会被抢占，所以 /nvsprobe 那次侥幸没崩。 */
static void worker(void *arg)
{
    QueueHandle_t q = (QueueHandle_t)arg;
    nvs_async_fn fn;
    for (;;) {
        if (xQueueReceive(q, &fn, portMAX_DELAY) == pdTRUE && fn) {
            diag_crumb("wrk run");
            fn();
            diag_crumb("wrk done");
        }
    }
}

void nvs_async_start(void)
{
    if (s_q) {
        return;
    }
    QueueHandle_t q = xQueueCreate(NVS_ASYNC_DEPTH, sizeof(nvs_async_fn));
    if (!q) {
        ESP_LOGW(TAG, "queue create failed");
        return;
    }
    /* 先登记 s_q，再建任务：即便建任务失败，post 也能感知队列存在与否的语义一致。 */
    diag_crumb("na create...");
    if (xTaskCreateWithCaps(worker, "nvs_wr", NVS_ASYNC_STACK, q, 2, NULL,
                            NVS_ASYNC_CAPS) != pdPASS) {
        ESP_LOGW(TAG, "task create failed");
        diag_crumb("na create fail");
        vQueueDelete(q);
        return;
    }
    s_q = q;
    diag_crumb("na created");
}

bool nvs_async_post(nvs_async_fn fn)
{
    if (!fn) {
        return false;
    }
    nvs_async_start();
    if (!s_q) {
        return false;
    }
    return xQueueSend(s_q, &fn, 0) == pdTRUE;
}