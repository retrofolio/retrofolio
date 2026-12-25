/**
 * @file key_btn.h
 * @brief 外接操作键（脱键盘导航）扫描模块。
 *
 * 两个轻触按键，内部上拉、低有效：一端接 GPIO，一端接 GND。
 *   确认键 KEY_CONFIRM_PIN：单击=回车确认，双击=返回 Esc；
 *   下一键   KEY_NEXT_PIN ：单击=下一个，双击=上一个；
 *   两键同按：基底全刷（复用 KB_ACT_FORCE_BASE）。
 *
 * 判定出的按键事件转成 kb_event_t 投入现有共享 HID 队列，复用 ui_handle 路径，
 * 不另起输入链路。KEY_BTN_ENABLE=0 时不初始化 GPIO、不建任务，现网行为不变。
 */
#pragma once

#include <stdbool.h>
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

/**
 * 启动外接操作键扫描任务，事件投入 q（HID 共享队列）。
 * @param q 共享按键事件队列句柄（hid_kb_event_queue()）；可为 NULL（开关关闭时）。
 * @return ESP_OK：已启动或开关关闭直接返回；失败返回 GPIO/任务创建错误。
 */
esp_err_t key_btn_start(QueueHandle_t q);

/**
 * 反转两个实体键的动作：on=true 时「确认键」发下一项、「下一键」发确认（长按同对调）。
 * 设置页「其他 → 反转实体按键」调用；只在事件发送时生效，不改 GPIO 配置。
 */
void key_btn_set_swapped(bool on);
