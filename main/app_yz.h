#ifndef APP_YZ_H
#define APP_YZ_H

#include <stdbool.h>
#include <stdint.h>
#include "hid_kb.h"
#include "oled1322.h"

#ifdef __cplusplus
extern "C" {
#endif

void yz_init(void);
bool yz_active(void);
void yz_enter(void);
void yz_exit(void);
bool yz_key(const kb_event_t *ev);
bool yz_tick(uint32_t now_ms);
void yz_render_epd(uint8_t *fb);
void yz_render_oled(oled1322_t *o);
bool yz_take_epd_dirty(void);

#ifdef __cplusplus
}
#endif

#endif /* APP_YZ_H */