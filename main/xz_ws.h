/**
 * @file xz_ws.h
 * @brief 极简 WebSocket over esp_tls 客户端（移植自 oracle154 main/net/ws.c）。
 *
 * 只做小智协议需要的那点事：握手带头（Authorization / Device-Id / Client-Id）、
 * 文本帧与二进制帧收发、ping→pong、分片拼接。不引 esp_websocket_client，
 * 省下一个组件的 flash 与内部 RAM。
 *
 * 线程模型：xzws_open 同步建立连接并起一个接收任务；回调都在接收任务里跑，
 * 不要在回调里做大块耗时操作。
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*xzws_text_cb)(const char *json, int len);
typedef void (*xzws_bin_cb)(const uint8_t *data, int len);
typedef void (*xzws_close_cb)(void);

/** 连接并握手；成功返回 true。url 形如 wss://host:port/path。 */
bool xzws_open(const char *url, const char *bearer, const char *device_id,
               const char *client_id, const char *ua,
               xzws_text_cb on_text, xzws_bin_cb on_bin, xzws_close_cb on_close);

/** 主动断开（幂等）。 */
void xzws_close(void);

/** 当前是否连着。 */
bool xzws_is_open(void);

/** 发一帧文本 / 二进制；失败返回 false。 */
bool xzws_send_text(const char *s);
bool xzws_send_bin(const uint8_t *d, int n);

#ifdef __cplusplus
}
#endif