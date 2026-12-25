/* Host 桩：settings_store.h 里 ime.c 唯一用到的开关（模糊音）。 */
#include "settings_store.h"

static uint8_t g_fuzzy = 1;

uint8_t settings_get_fuzzy(void) { return g_fuzzy; }
void    settings_set_fuzzy(uint8_t v) { g_fuzzy = v ? 1 : 0; }

/* 其余设置项 host 侧用不到，给空实现避免链接噪声 */
uint8_t settings_get_boot(void) { return 0; }
void    settings_set_boot(uint8_t v) { (void)v; }
uint8_t settings_get_refresh_mode(void) { return 0; }
void    settings_set_refresh_mode(uint8_t v) { (void)v; }
uint8_t settings_get_ghost_mode(void) { return 0; }
void    settings_set_ghost_mode(uint8_t v) { (void)v; }
uint8_t settings_get_fullwidth(void) { return 0; }
void    settings_set_fullwidth(uint8_t v) { (void)v; }
uint8_t settings_get_voice_on(void) { return 0; }
void    settings_set_voice_on(uint8_t v) { (void)v; }
bool    settings_get_asr_key(char *buf, int buf_len) { if (buf_len > 0) buf[0] = 0; return false; }
void    settings_set_asr_key(const char *v) { (void)v; }
bool    settings_get_asr_secret(char *buf, int buf_len) { if (buf_len > 0) buf[0] = 0; return false; }
void    settings_set_asr_secret(const char *v) { (void)v; }
uint8_t settings_get_font_family(void) { return 0; }
void    settings_set_font_family(uint8_t v) { (void)v; }
uint8_t settings_get_font_size(void) { return 1; }
void    settings_set_font_size(uint8_t v) { (void)v; }