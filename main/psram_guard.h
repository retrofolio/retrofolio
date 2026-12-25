/**
 * @file psram_guard.h
 * @brief 判断「当前任务栈是否在 PSRAM」——PSRAM 栈任务禁止任何 flash 访问。
 *
 * 背景（D237）：ESP32-S3 上 NVS 读写走 esp_partition_read/write → esp_flash_read/write，
 * 内部会 disable caches；此时若当前任务栈在 PSRAM，PSRAM 访问断链，直接断言：
 *   assert failed: spi_flash_disable_interrupts_caches_and_other_cpu
 *   (esp_task_stack_is_sane_cache_disabled())
 * 表现就是「读一下设置 / 存一下待办就整机重启」。凡是为省内部 RAM 把栈放进 PSRAM
 * 的任务（语音、天气、塔罗 AI、待办 AI），进任务前必须在内部栈把 NVS 数据预热到
 * RAM，任务内只读副本；settings_store 也据此做了兜底（PSRAM 栈直接返回默认值）。
 */
#pragma once

#include <stdbool.h>

#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static inline bool psram_stack_active(void)
{
    void *sp = NULL;
#if defined(__XTENSA__)
    __asm__ volatile("mov %0, sp" : "=r"(sp));
#else
    sp = __builtin_frame_address(0);
#endif
    return sp != NULL && !esp_ptr_internal(sp);
}