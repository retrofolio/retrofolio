/**
 * @file app_todo.h
 * @brief 待办模块：16 条槽位（4 页 × 每页 4 条）、语音录入、完成/删除、到点提醒。
 *
 * 数据：NVS 命名空间 "todolist" 下一个 blob（整表一次读写），断电不丢。
 * 录入：长按空格录音 → ASR 文本 → llm_chat 拆成「时间 + 事情」→ 落到指定槽位；
 *       模型不可用/解析失败时整句原文落到槽位（当条不设提醒），一句话都不丢。
 * 提醒：主循环每秒扫一次，到点的那条 fired 置位并回一句文案给下屏。
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#define TODO_SLOTS    4                          /* 一页 4 条，键盘 1~4 直接选 */
#define TODO_PER_PAGE TODO_SLOTS                 /* 读代码时的别名：一页条数 */
#define TODO_PAGES    4                          /* 4 页 → 16 条槽位 */
#define TODO_N        (TODO_SLOTS * TODO_PAGES)
#define TODO_TEXT_MAX 40                         /* UTF-8 字节数，约 13 个汉字 */
#define TODO_WHEN_MAX 12                         /* "12-17 09:00" */

typedef struct {
    uint8_t used;                 /* 槽位有内容 */
    uint8_t done;                 /* 已完成（划线保留） */
    uint8_t fired;                /* 到点提醒已弹过 */
    int32_t due;                  /* Unix 秒；0 = 不提醒 */
    char    text[TODO_TEXT_MAX];  /* 事情梗概（UTF-8） */
    char    when[TODO_WHEN_MAX];  /* 显示用时间串 */
} todo_item_t;

/* 语音录入的解析状态（UI 靠它决定画「正在安排 / 已加入 / 失败」）。 */
#define TODO_AI_IDLE    0
#define TODO_AI_RUNNING 1
#define TODO_AI_READY   2
#define TODO_AI_FAIL    3

/** 开机读一次 NVS；失败按空表处理。 */
void todo_init(void);

/** 只读取槽位；越界返回 NULL。 */
const todo_item_t *todo_get(int idx);

/** 写一个槽位。overwrite=false 且已有内容时返回 false。text/when 可为 NULL。 */
bool todo_add(int idx, const char *text, const char *when, int32_t due, bool overwrite);

/** 标记完成/未完成（划线与取消划线），立即落 NVS。 */
bool todo_mark_done(int idx, bool done);

/** 删除一条（清空槽位），立即落 NVS。 */
bool todo_delete(int idx);

/** 未完成条数（锁屏与提醒用）。 */
int todo_pending(void);
int todo_count(void);      /* D275：已用条目数（排序后恒为前 N 条连续） */
void todo_clean_action(char *s); /* D278：削掉“提醒我/叫我/帮我”等口语前缀 */

/** 从 from 起向后找第一条未完成；没有返回 -1。 */
int todo_first_pending(int from);

/** 到点提醒：有到点的未完成条目时置 fired、落盘、把事由写进 text_out 并返回 true。 */
bool todo_due_check(char *text_out, int len);

/** 起语音解析任务：把 spoken 拆成时间+事情写进 slot。忙/无网/无 key 都会快速失败。 */
void todo_ai_start(int slot, const char *spoken);
bool todo_ai_busy(void);
int  todo_ai_state(void);
const char *todo_ai_msg(void);
void todo_ai_cancel(void);

/** 清掉上一轮解析状态与结果文案（进页时调，避免旧「已加入」提示挂一整天）。 */
void todo_ai_clear_state(void);

/** Unix 秒 → "MM-DD HH:MM"；due<=0 写空串。 */
void todo_format_when(int32_t due, char *buf, int len);