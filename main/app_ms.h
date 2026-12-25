#ifndef APP_MS_H
#define APP_MS_H

#include <stdbool.h>
#include <stdint.h>
#include "hid_kb.h"
#include "oled1322.h"

#ifdef __cplusplus
extern "C" {
#endif

void ms_init(void);
bool ms_active(void);
void ms_enter(void);
void ms_exit(void);
bool ms_key(const kb_event_t *ev);
bool ms_tick(uint32_t now_ms);
void ms_render_epd(uint8_t *fb);
void ms_render_oled(oled1322_t *o);
bool ms_take_epd_dirty(void);

/* D514 结束动画（实现在 app_ms.c 末尾）：踩雷爆炸 / 清完胜利场景。
   由 ms_render_oled 在 anim 态下分派，外部无需直接调用。 */
void ms_boom_frame(oled1322_t *o, int f);
void ms_win_frame(oled1322_t *o, int f);

#ifdef __cplusplus
}
#endif

#endif /* APP_MS_H */