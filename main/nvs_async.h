/* NVS 异步落盘（#427）。
 *
 * 背景：为了省内部 RAM，本工程多个任务（天气取数 wx_task、语音待办 todo_ai、
 * 下屏装饰 oled_decor）的栈都放在 PSRAM。PSRAM 栈上直接写 SPI Flash 会命中
 * `spi_flash_disable_interrupts_caches_and_other_cpu: esp_task_stack_is_sane_cache_disabled`
 * 断言，设备立刻重启——表现为"取一次天气就黑屏重启"。
 *
 * 所以所有可能跑在这些任务里的 NVS 写，都改成把"写函数"丢给这里：由一个 3KB
 * 内部栈的小任务串行执行，调用方只做一次 xQueueSend，不碰 Flash。
 *
 * 用法：
 *     static void my_save(void) { ...nvs_set_xxx / nvs_commit... }
 *     nvs_async_post(my_save);
 *
 * 队列满时返回 false（调用方自己决定丢或重试）；写函数必须是 void(void) 且
 * 只用静态/全局数据（任务里不能带参数）。 */
#pragma once

#include <stdbool.h>

typedef void (*nvs_async_fn)(void);

/** 起工作线程（幂等，程序启动时调一次即可；不调也会在首次 post 时惰性创建）。 */
void nvs_async_start(void);

/** 把写盘函数排队。返回 false 表示队列满/任务创建失败。 */
bool nvs_async_post(nvs_async_fn fn);