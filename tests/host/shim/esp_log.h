#pragma once
/* Host 编译桩：ESP_LOGx 在 PC 上落 printf。默认静音，环境变量 IME_LOG=1 打开。 */
#include <stdio.h>
#include <stdlib.h>

extern int g_host_log_on;

#define ESP_LOGI(tag, fmt, ...) do { if (g_host_log_on) fprintf(stderr, "I (%s) " fmt "\n", tag, ##__VA_ARGS__); } while (0)
#define ESP_LOGW(tag, fmt, ...) do { if (g_host_log_on) fprintf(stderr, "W (%s) " fmt "\n", tag, ##__VA_ARGS__); } while (0)
#define ESP_LOGE(tag, fmt, ...) do { fprintf(stderr, "E (%s) " fmt "\n", tag, ##__VA_ARGS__); } while (0)
#define ESP_LOGD(tag, fmt, ...) do { } while (0)
#define ESP_LOGV(tag, fmt, ...) do { } while (0)