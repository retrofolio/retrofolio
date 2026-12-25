/**
 * @file key_btn.c
 * @brief 外接操作键扫描模块实现（详见 key_btn.h）。
 *
 * 资源约束：IRAM 已近满，本模块不使用 IRAM_ATTR；扫描任务栈走内部 RAM 约 3KB，
 * 无大缓冲。事件经 xQueueSend 投入共享 HID 队列，超时 0（不阻塞主循环）。
 */
#include "key_btn.h"
#include "board_config.h"
#include "hid_kb.h"

#include "esp_log.h"
#include "esp_err.h"
#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"

static const char *TAG = "key_btn";

/* FreeRTOS 任务入口只传一个 pvParameters，队列句柄用静态全局保存，
 * 避免任务函数第二个形参拿到未初始化的垃圾值。 */
static QueueHandle_t s_key_queue = NULL;

/* 扫描节拍与去抖：20ms 采样，连续 2 次（40ms）电平一致才认可状态变化。 */
#define KB_SCAN_MS        20
#define KB_DEBOUNCE_CNT   2
/* 长按阈值：按住稳定超过该时长判为长按（返回/上移），否则松开判短按。 */
#define KB_LONG_PRESS_MS  500
/* #271 两键同按持续超过该时长 → 进待机屏保；短同按（未达此时长松开）仍触发基底全刷。 */
#define COMBO_SLEEP_MS    1200

/* 键位索引：0=确认键，1=下一键。 */
enum {
    BTN_CONFIRM = 0,
    BTN_NEXT    = 1,
    BTN_COUNT   = 2,
};

typedef enum {
    BTN_ST_IDLE = 0,   // 松开
    BTN_ST_PRESSED,    // 按下稳定，等松开或长按超时
} btn_state_t;

typedef struct {
    int          gpio;
    btn_state_t  state;
    bool         level;        // 去抖后稳定电平：1=松开，0=按下（内部上拉）
    int          raw_cnt;      // 原始电平与 level 不一致的连续计数（去抖）
    bool         long_fired;    // 本次按住周期内是否已发过长按
    TickType_t   press_tick;   // 按下稳定的时刻
} btn_t;

#if KEY_BTN_ENABLE

/* 单键事件映射：[索引][0=短按, 1=长按]。 */
static const kb_action_t s_act_short[BTN_COUNT] = {
    KB_ACT_NEWLINE,   // 确认键短按：回车确认
    KB_ACT_DOWN,      // 下一键短按：下一个
};
static const kb_action_t s_act_long[BTN_COUNT] = {
    KB_ACT_ESC,       // 确认键长按：返回
    KB_ACT_UP,        // 下一键长按：上一个
};

/* 反转实体按键（设置→其他→反转实体按键）：只对调两个键的动作，GPIO 不动。
   确认键与下一键都按着时的「同按」判定不受影响。 */
static volatile bool s_swap = false;

void key_btn_set_swapped(bool on)
{
    s_swap = on;
    ESP_LOGI(TAG, "swap keys -> %d", on ? 1 : 0);
}

static void kb_send(QueueHandle_t q, kb_action_t action)
{
    if (!q) return;
    kb_event_t ev;
    ev.action = action;
    ev.ch     = 0;
    ev.mod    = 0;
    xQueueSend(q, &ev, 0);
    ESP_LOGI(TAG, "event action=%d", (int)action);
}

static esp_err_t btn_gpio_init(int gpio)
{
    gpio_config_t io = {
        .pin_bit_mask = (1ULL << gpio),
        .mode         = GPIO_MODE_INPUT,
        .pull_up_en   = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    return gpio_config(&io);
}

/* 读单键原始电平和去抖，返回是否出现了电平跳变（沿）。 */
static bool btn_sample(btn_t *b)
{
    bool raw = gpio_get_level(b->gpio) ? true : false;
    if (raw == b->level) {
        b->raw_cnt = 0;
        return false;
    }
    if (++b->raw_cnt >= KB_DEBOUNCE_CNT) {
        b->level   = raw;
        b->raw_cnt = 0;
        return true;   // 去抖后电平翻转
    }
    return false;
}

static void btn_task(btn_t *btns)
{
    bool combo_armed  = false;   // 两键当前是否都按着
    bool combo_fired  = false;   // 本按住周期是否已发过待机（长同按）
    TickType_t combo_tick = 0;   // 同按起始时刻

    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(KB_SCAN_MS));
        TickType_t now = xTaskGetTickCount();

        bool both_down = (btns[BTN_CONFIRM].level == false) &&
                         (btns[BTN_NEXT].level == false);

        /* 组合键状态机：同按启动计时；按住达 COMBO_SLEEP_MS 发待机；
         * 未达时长就松开 → 补发基底全刷（保留原短同按行为）。同按期间抑制单键事件。 */
        if (both_down) {
            if (!combo_armed) {
                combo_armed  = true;
                combo_fired  = false;
                combo_tick   = now;
            } else if (!combo_fired &&
                       (now - combo_tick) >= pdMS_TO_TICKS(COMBO_SLEEP_MS)) {
                kb_send(s_key_queue, KB_ACT_SLEEP);
                combo_fired = true;
            }
        } else if (combo_armed) {
            if (!combo_fired) kb_send(s_key_queue, KB_ACT_FORCE_BASE);
            combo_armed = false;
            combo_fired = false;
        }

        for (int i = 0; i < BTN_COUNT; i++) {
            btn_t *b = &btns[i];
            const int mi = s_swap ? (BTN_COUNT - 1 - i) : i;   /* 动作表下标 */
            bool edge = btn_sample(b);

            if (edge) {
                if (b->level == false) {            // 按下沿
                    if (b->state == BTN_ST_IDLE) {
                        b->state      = BTN_ST_PRESSED;
                        b->press_tick = now;
                        b->long_fired = false;
                    }
                } else {                            // 释放沿
                    if (b->state == BTN_ST_PRESSED) {
                        if (!b->long_fired) {       // 未达长按阈值 → 短按
                            if (!combo_armed) kb_send(s_key_queue, s_act_short[mi]);
                        }
                        b->long_fired = false;
                        b->state      = BTN_ST_IDLE;
                    }
                }
            }

            // 长按超时：按住稳定超过阈值 → 发长按，本周期松开不再重复发短按。
            if (b->state == BTN_ST_PRESSED && !b->long_fired &&
                (now - b->press_tick) >= pdMS_TO_TICKS(KB_LONG_PRESS_MS)) {
                if (!combo_armed) kb_send(s_key_queue, s_act_long[mi]);
                b->long_fired = true;
            }
        }
    }
}

#endif /* KEY_BTN_ENABLE */

#if !KEY_BTN_ENABLE
/* 开关关闭时保持符号存在，设置页照常调用不炸链接。 */
void key_btn_set_swapped(bool on) { (void)on; }
#endif

esp_err_t key_btn_start(QueueHandle_t q)
{
#if !KEY_BTN_ENABLE
    (void)q;
    return ESP_OK;
#else
    if (!q) return ESP_ERR_INVALID_ARG;
    s_key_queue = q;

    static btn_t btns[BTN_COUNT] = {
        { .gpio = KEY_CONFIRM_PIN, .state = BTN_ST_IDLE, .level = true, .raw_cnt = 0, .long_fired = false, .press_tick = 0 },
        { .gpio = KEY_NEXT_PIN,    .state = BTN_ST_IDLE, .level = true, .raw_cnt = 0, .long_fired = false, .press_tick = 0 },
    };

    esp_err_t err = btn_gpio_init(KEY_CONFIRM_PIN);
    if (err != ESP_OK) return err;
    err = btn_gpio_init(KEY_NEXT_PIN);
    if (err != ESP_OK) return err;

    /* 初始电平以上拉默认松开为准；任务首轮采样会用真实电平校正。 */
    btns[BTN_CONFIRM].level = gpio_get_level(KEY_CONFIRM_PIN) ? true : false;
    btns[BTN_NEXT].level    = gpio_get_level(KEY_NEXT_PIN)    ? true : false;

    BaseType_t ok = xTaskCreate((TaskFunction_t)btn_task, "key_btn", 3072,
                                btns, 4, NULL);
    if (ok != pdPASS) return ESP_FAIL;

    ESP_LOGI(TAG, "started: confirm=%d next=%d", KEY_CONFIRM_PIN, KEY_NEXT_PIN);
    return ESP_OK;
#endif
}
