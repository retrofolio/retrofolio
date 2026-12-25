/**
 * @file oled_game.h
 * @brief OLED 副屏非打字态装饰 + 首页时钟态无缝小恐龙跑酷
 *
 * 两种模式：
 *  - 常态（CLOCK）：底部恐龙左右漫步 + 中央 24h 时钟（3x3 防烧屏漂移）+ 右上角电量；
 *  - 跑酷（PLAY / OVER）：在首页时钟态按空格，恐龙直接从当前位置起跳进入 50fps 跑酷！
 *    跳跃=Space/↑，下蹲=↓，重开=Space/Enter，退出回时钟=Esc/Backspace。
 *
 * 关键避坑（为什么普通实现会卡/闪）：
 *  1) main.c 的 oled_decor_task 在 oled_game_active() 为真时自动切到 20ms(50fps) + div=1；
 *  2) main.c 主循环在首页恐龙吃掉按键后跳过主屏 refresh()，墨水屏 0 刷新、0 闪烁；
 *  3) 拦截 KB_ACT_VOICE_HOLD / KB_ACT_SPACE_UNDO，避免长按空格弹语音提示覆盖下屏。
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "ui.h"
#include "hid_kb.h"
#include "oled1322.h"

/** 初始化装饰与跑酷状态（开机一次）。 */
void oled_game_init(void);

/** 当前是否处于小恐龙跑酷中（PLAY 或 OVER）。
 *  用于 oled_decor_task 提频到 20ms，以及 oled_view_decor_frame 优先渲染。 */
bool oled_game_active(void);

/** 首页按键钩子（主循环 CPU0 调用）。
 *  @param ev        按键事件
 *  @param can_start true 表示当前处于可启动条件（UI_PAGE_HOME && ssaver_focus == 0）
 *  @return true 表示事件已被小恐龙消费，主循环应跳过 ui_handle() 与墨水屏 refresh()！ */
bool oled_game_handle_key(const kb_event_t *ev, bool can_start);

/** 强制退出跑酷回到时钟漫步态（切页/待机时调用）。 */
void oled_game_exit(void);

/** 定时推进一帧（常态 500ms/拍，跑酷 20ms/拍）。 */
void oled_game_tick(ui_page_t page);

/** 把当前帧画进 256x64 4bpp 帧缓冲（调用前 fb 已 clear）。 */
void oled_game_render(oled1322_t *oled);

/** 查询历史最高分（可选，供上屏或设置存 NVS）。 */
/* 调试探针（GET /dino 用）：一行文本导出跑酷内部状态。 */
void oled_game_debug(char *buf, size_t cap);

uint32_t oled_game_best_score(void);
void     oled_game_set_best_score(uint32_t hi);

/** [D496] 取「最高分待落盘」标记（有则清掉并回填新分数）。
 *  必须在**内部 RAM 栈**的任务（主循环 / app_main 任务）里调用并紧接着写 NVS：
 *  装饰任务的栈在 PSRAM，在那里写 NVS 会触发
 *  assert(esp_task_stack_is_sane_cache_disabled()) → PANIC。 */
bool     oled_game_take_dirty_hi(uint32_t *out);
