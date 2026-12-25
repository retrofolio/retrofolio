/**
 * @file voice_session.h
 * @brief 语音会话编排（#255）：把采集（mic_capture）与识别（asr_client）串成
 *        一次"按住说话、松开识别、文本回填编辑器"的独立任务。
 *
 * 生命周期：
 *  - voice_session_start()：写作页长按空格触发；起独立任务开始录音。
 *  - voice_session_stop()：松开空格；通知采集收尾，任务随后发起识别并回填。
 *  - 任务结束前回填 ui->ed，结果/错误文案写回 ui->voice_text / voice_rc。
 *
 * 并发：会话进行中 ui->voice_busy=true，主循环应忽略写作输入；任务结束自清 busy。
 */
#pragma once

#include "ui.h"


/** D263：内部堆是否已紧到撑不起一次识别（供界面区分「内存紧张」与「语音忙」）。 */
bool voice_session_lowheap(void);

#ifdef __cplusplus
extern "C" {
#endif

/** 启动一次语音会话（录音 + 识别 + 回填）。忙/不可用时返回 false。 */
bool voice_session_start(ui_t *ui);

/** 结束录音，触发识别收尾（松开空格时调用）。 */
void voice_session_stop(void);

/** 会话是否在进行（录音或识别中）。 */
bool voice_session_busy(void);

/** D235：用户主动放弃（ESC）：立即清界面状态，旧任务的结果一律丢弃。 */
void voice_session_cancel(ui_t *ui);

/** D235：主循环节流调用（每秒一次）；会话挂太久强制清状态。 */
void voice_session_watchdog(ui_t *ui);

#ifdef __cplusplus
}
#endif
