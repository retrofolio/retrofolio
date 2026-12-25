#pragma once
/* host 测试用：esp_err_t / ESP_OK 直接映射成 0。 */
#include <stdint.h>
typedef int esp_err_t;
#ifndef ESP_OK
#define ESP_OK 0
#endif
#ifndef ESP_FAIL
#define ESP_FAIL -1
#endif