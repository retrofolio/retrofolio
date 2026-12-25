/**
 * @file llm_client.h
 * @brief OpenAI 兼容 /chat/completions 最小客户端（移植自 oracle154 main/net/llm.c）。
 *
 * 只做一件事：一段 system + 一段 user 发过去，把 choices[0].message.content
 * 抠成纯文本返回。不引 cJSON，手写解析，省 flash 与栈。
 *
 * 三家服务商按「上次赢的 → 硅基流动 → 智谱 → 备用家」轮流打，一轮被 429/401
 * 就立刻换下一个，两轮内谁先答上来用谁；401/402/403 那家记 10 分钟不再试。
 * 配置在 settings_store（llmurl/llmkey/llmmodel/llmalt + 2、3 组）。
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

/** 至少一家把 url/key/model 填齐才算就绪。 */
bool llm_ready(void);

/** 把三家服务商配置从 NVS 预热到 RAM（只能在内部栈任务里调）。 */
void llm_client_preload(void);

/** 是否有请求正在算（别的页面占用）：抢不到就提前返回，别硬叠一个 TLS。 */
bool llm_busy(void);

/**
 * 同步请求一次，正文抠进 out（UTF-8，已处理 \" \\ \n 转义）。
 * @return HTTP 状态码；<0 表示链路层失败：
 *   -2 未配置  -3 无网  -4 参数错  -5 内存不足  -6 等锁超时  -7 内部堆仍不够
 *   -8 锁创建失败  -9 已被更新的请求取代（丢弃即可，不算失败）
 */
int llm_chat(const char *system, const char *user, char *out, size_t cap);

/** 上次成功答回来的模型名（没成功过返回 "-"）。 */
const char *llm_last_model(void);

/** 上一次请求的三段耗时（ms）：conn=TCP+TLS 握手完，hdr=响应头到，body=收完。 */
int llm_phase_ms(int *conn, int *hdr, int *body);

/** perform 返回时刻 / cleanup 完成时刻（ms，同样相对请求开始）。 */
int llm_phase2_ms(int *perf, int *clean);

/** 把返回码翻成一句给人看的中文说明（下屏提示用；200 返回空串）。 */
const char *llm_status_text(int status);