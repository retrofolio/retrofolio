/**
 * @file hid_kb.h
 * @brief USB 有线键盘（HID Boot 协议）Host 输入模块。
 *
 * 负责 USB Host 初始化、键盘插拔跟踪、HID 键码到 ASCII 翻译；
 * 解析出的按键事件通过队列交给上层（editor + 刷新）处理。
 * 仅支持首版 ASCII：字母/数字/标点、回车、退格、空格。
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    KB_ACT_TYPE = 0,      // 输入一个可打印字符，ch 有效
    KB_ACT_BACKSPACE,     // 退格 Backspace（0x2A；正文删字 / 按钮返回）
    KB_ACT_DEL_WORD,      // [D565] Ctrl+Backspace：按词退格（连续 ASCII 词 / 连续汉字 / 一串空格）
    KB_ACT_BACKSPACE_REP, // [D567] 长按 Backspace 的自动重复（仅写作页认，其他页当"返回"会连退）
    KB_ACT_DEL,           // 前向删除 Delete（0x4C；列表删除项触发）
    KB_ACT_NEWLINE,       // 回车（正文换行 / 按钮确认，由上层解释）
    KB_ACT_TAB,           // Tab：循环移动焦点
    KB_ACT_ESC,           // Esc：返回上级 / 退出
    KB_ACT_UP,            // 方向键上
    KB_ACT_DOWN,          // 方向键下
    KB_ACT_LEFT,          // 方向键左
    KB_ACT_RIGHT,         // 方向键右
    KB_ACT_HOME,          // Home：光标到行首
    KB_ACT_END,           // End：光标到行尾
    KB_ACT_IM_TOGGLE,     // 输入法中/英切换（Ctrl+Shift）
    KB_ACT_COPY,          // Ctrl+C：复制选区
    KB_ACT_PASTE,         // Ctrl+V：粘贴剪贴板
    KB_ACT_CUT,           // Ctrl+X：剪切选区
    KB_ACT_SELECT_ALL,    // Ctrl+A：全选全文（跨行）
    KB_ACT_UNDO,          // Ctrl+Z：撤销上一步编辑
    KB_ACT_CAPS_LOCK,     // 英文态大写锁存切换（CapsLock；中文态忽略）
    KB_ACT_SHIFT_TAP,     // #127-I4 轻点 Shift：临时英文武装（一键后自动回中文）
    KB_ACT_FORCE_BASE,    // #225 双 Shift 同按 / 外接两键同按：手动触发 GC 全刷清墨
    KB_ACT_VOICE_HOLD,    // #255 长按空格达阈值：开始语音录音
    KB_ACT_VOICE_STOP,    // #255 长按空格松开：结束录音并发起识别
    KB_ACT_SLEEP,         // #271 进入待机屏保（长同按两键触发）
    KB_ACT_SAVE,          // #424 Ctrl+S：手动落盘（不退出写作页，不清输入法会话）
    KB_ACT_FIND,          // D348 Ctrl+F：书架拼音检索
    KB_ACT_MARK,          // D353 Ctrl+D：阅读页翻转书签
    KB_ACT_SORT,          // D355 Ctrl+O：书架切换排序（名称/大小/最近）
    KB_ACT_HIST,          // D356 Ctrl+H：塔罗历史记录
    KB_ACT_SPACE_UNDO,    // D370 长按空格判为语音时，撤回按下沿已上屏的那个空格
    KB_ACT_GOTO,          // D371 Ctrl+G / Tab：阅读页跳到指定页
    KB_ACT_PAGE_UP,       // D529 PageUp：写作页整页上翻回看（不动光标）
    KB_ACT_PAGE_DOWN,     // D529 PageDown：写作页整页下翻回看（不动光标）
} kb_action_t;

/* 修饰键位掩码（kb_event_t.mod） */
#define KB_MOD_SHIFT 0x01
#define KB_MOD_CTRL  0x02
#define KB_MOD_ALT   0x04

typedef struct {
    kb_action_t action;
    char ch;
    uint8_t     mod;      // KB_MOD_* 位掩码
} kb_event_t;

/** 启动 USB Host 与 HID 键盘驱动。事件队列长度 16。 */
esp_err_t hid_kb_start(void);

/** 取一个按键事件；timeout 为 FreeRTOS 超时，无事件返回 false。 */
bool hid_kb_get_event(kb_event_t *ev, TickType_t timeout);

/** 共享按键事件队列句柄（BLE 键盘模块复用同一队列交付上层）。 */
QueueHandle_t hid_kb_event_queue(void);

/** 把一个 HID 键码翻译为按键事件并送入指定队列（USB/BLE 共用翻译逻辑）。 */
void hid_kb_dispatch_key(QueueHandle_t q, uint8_t modifier, uint8_t key_code);

/** 观察一份键盘报告（修饰键 + 按下键集合），维护 Shift 按下/释放时序；
 *  判定为"轻点 Shift"时向队列入队 KB_ACT_SHIFT_TAP。USB/BLE 两路共用。 */
void hid_kb_observe_report(QueueHandle_t q, uint8_t modifier,
                            const uint8_t *keys, int key_n);

/* [D584] 在 BLE 事件流里调用 observe_report 之前先告知"这份报告对应什么事件"：
   2=不是空格，1=空格按下，0=空格抬起。不告知（USB 全状态路径）就仍按 keys 判定。
   这样空格不再依赖 s_keys 状态是否被正确清除。 */
void hid_kb_space_event_hint(int ev);

/** 主循环周期调用：主动检查按住的空格是否达长按阈值（补不重复发报告的键盘）。 */
void hid_kb_poll_long_press(void);
/* [D568] 上层要求提前终止长按连删（例如已删到段首，不该再吃掉上一段）。
   松手前不会自己重新启动；重新按一下才恢复。 */
void hid_kb_cancel_backspace_repeat(void);

/* [D569] 丢键诊断计数（只读，不改变输入行为）。缺字母时抓一次 /diag，
   就能分开"报告没来 / 被去重吞掉 / 队列满被丢"三种情况。 */
void hid_kb_stat_report(int n_keys, bool all_empty);
void hid_kb_stat_short(void);
void hid_kb_stat_dup(uint8_t key);
/* [D570] 记最近收到的一串键码（仅按下），用于"打 heng 到底收到什么"的现场对账。 */
void hid_kb_stat_seq(uint8_t key);
void hid_kb_stat_text(char *buf, int n);

/** 诊断：打印原始修饰位与键码（仅非空报告），核对新键盘修饰位/键码映射。 */
void hid_kb_dump_report(uint8_t modifier, const uint8_t *keys, int key_n);

/** 当前 CapsLock 大写锁存是否点亮（供上层状态栏显示）。 */
bool hid_kb_caps_lock(void);

/** 翻转 CapsLock 大写锁存（上层按当前中英态决定是否响应）。 */
void hid_kb_toggle_caps_lock(void);

#ifdef __cplusplus
}
#endif
