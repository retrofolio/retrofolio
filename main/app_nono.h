#ifndef APP_NONO_H
#define APP_NONO_H

#include <stdbool.h>
#include <stdint.h>
#include "hid_kb.h"
#include "oled1322.h"

#ifdef __cplusplus
extern "C" {
#endif

void no_init(void);
bool no_active(void);
void no_enter(void);
void no_exit(void);
bool no_key(const kb_event_t *ev);
bool no_tick(uint32_t now_ms);
void no_render_epd(uint8_t *fb);
void no_render_oled(oled1322_t *o);
bool no_take_epd_dirty(void);

#ifdef __cplusplus
}
#endif

#endif /* APP_NONO_H */