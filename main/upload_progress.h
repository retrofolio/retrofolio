/**
 * @file upload_progress.h
 * @brief WiFi 上传（字库 / 词库 bundle）进度共享状态（#376）。
 *
 * httpd 上传任务在分块收发时写进度；OLED 装饰任务周期读取并画进度条。
 * 跨任务访问用互斥锁保护；完成态停留若干秒后自动退化为空闲，不刷残留画面。
 * 纯进度状态，不触碰编辑器 / 输入法。
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

/** 上传状态机。 */
typedef enum {
    UP_IDLE = 0,    /* 无上传 */
    UP_RUNNING,     /* 收发进行中 */
    UP_DONE_OK,     /* 落盘成功，停留提示中 */
    UP_DONE_FAIL,   /* 落盘失败，停留提示中 */
} up_state_t;

/** 一次上传开始：记标签（ASCII 短词，如 "FONT"/"DICT"）与总字节。 */
void upload_prog_begin(const char *label, int total);

/** 更新已收字节数（分块循环内调用）。 */
void upload_prog_set_received(int received);

/** 本次上传结束；ok=true 成功，false 失败。记完成时刻用于停留窗。 */
void upload_prog_finish(bool ok);

/** 是否需要 OLED 画进度：进行中，或完成态停留窗内。 */
bool upload_prog_active(void);

/** 读取当前状态（只读快照）。 */
up_state_t upload_prog_state(void);
int         upload_prog_total(void);
int         upload_prog_received(void);
const char *upload_prog_label(void);
