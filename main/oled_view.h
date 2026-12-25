/**
 * @file oled_view.h
 * @brief #81-A 副屏视图：把输入法拼音串与候选词渲染到 OLED 快屏。
 *
 * A 方案：候选/编码行从墨水屏挪到 OLED；选词仍即时进正文墨水屏（草稿层攒句属 B，未做）。
 * 本模块只负责把 ime 状态画进 oled1322 帧缓冲并推屏；不改动输入法/编辑器状态。
 */
#pragma once

#include "ui.h"
#include "oled1322.h"

/** 绑定 OLED 实例（init 后调用一次）。 */
void oled_view_init(oled1322_t *oled);

/** 开机仪式：下屏 CRT 横线拉开 → 缩小 retrofolio logo 停留；须在装饰任务启动前调用。 */
void oled_view_boot_sequence(void);

/** 按当前 UI/输入法状态刷新一帧 OLED。每次按键批次后调用。 */
void oled_view_update(const ui_t *ui);

/** 装饰帧：清屏后画漫步恐龙 + 时钟并推屏（由独立装饰任务按节拍调用）；有降级提示时优先画提示。 */
void oled_view_decor_frame(const ui_t *ui);

/** D522 游戏二级页下屏（暗夜篝火营地）节拍：装饰任务 20ms 问一次，
    帧号变了才返回 true（值得重绘推屏），一帧 30fps / 4.0s 循环。 */
bool oled_view_games_tick(void);

/** D560 设置树判定：设置主页与各二级页（连接/输入/屏幕/系统/关于…）。
    这些页下屏统一播「精细复古磁带机」，装饰任务据此把节拍提到 10ms。 */
bool oled_view_settings_tree(int page);

/** 调试探针（GET /oled 用）：把下屏 4bpp 帧缓冲拷成 256x64 的 8bit 灰度（gray*17）。
   只读快照、不推屏不改状态；返回写入字节数（16384），无 OLED 实例返回 0。 */
size_t oled_view_snapshot_gray8(uint8_t *out);

/* 调试探针（GET /fx 用）：把屏保场景 n 连画 reps 次、不推屏，返回平均微秒；失败 -1。 */
int oled_view_fx_probe(int n, int reps);

/** 过渡动画节拍：装饰任务周期性调用；有进写作页过渡在播则推下一帧，否则立即返回。 */
void oled_view_anim_poll(void);

/** 写作页空屏光标闪烁节拍：装饰任务周期性调用；非会话态按 250ms 翻转光标并推帧。 */
void oled_view_idle_poll(const ui_t *ui);

/** 语音会话态节拍：录音中推声纹动画、识别中推提示文案；装饰任务 50ms 调用。 */
void oled_view_voice_poll(const ui_t *ui);

/** #425 待办提示：居中文案一行推一帧，压过装饰与写作页；文案为空则直接返回。 */
void oled_view_todo_notice(const ui_t *ui);

/** D393 通用两行提示：阻塞型长操作（epub 首次转换）前先推一帧"稍等"。
    只画不管收尾，调用方后续正常的推帧会把这帧盖掉。 */
void oled_view_notice2(const char *l1, const char *l2);

/** #271 待机挂起：置 true 后所有 OLED 推帧接口立即返回，不刷屏；唤醒置 false。 */
void oled_view_set_suspended(bool suspended);

/** D379 待机熄屏前推一帧纯黑：SSD1322 的 display_off 不清 GDDRAM，下次开屏会先
 *  露出关屏前最后一帧（旧行为是"小恐龙 + 时间"，看着像闪了一下默认屏保）。
 *  进入挂起态之前调用。 */
void oled_view_blank(void);

/* ── D505 下屏文字原语（给自包含游戏模块用）──────────────────────────────
 * 16px 字格：中文 18px/字、ASCII 10px/字、字高 16px。
 * gray 是 4bpp 灰阶（0x00 黑 … 0x0F 白），要"擦除"用 0x00 或直接 fill_rect。
 * 注意：必须在本模块的推帧/渲染上下文里调用（内部用 s_oled 实例）。 */
int  oled_view_text(int x, int y, const char *utf8, uint8_t gray);
int  oled_view_text_w(const char *utf8);
