/**
 * @file todo_parse.h
 * @brief 待办一句话本地解析（D251）：不联网，直接把「时间 + 事情」拆出来。
 *
 * 背景：原来一句话先送百度 ASR，再把识别文本整个丢给 LLM 拆时间，两条 TLS
 * 链路串起来 6~10s。绝大多数口语（明天下午三点开会 / 周三交水费）其实用固定
 * 词表就能确定，本地解析命中就不必再发 LLM，省掉整条链路。
 *
 * 命中判断：只有出现本地拿不准的模糊时间（月底、下下周三、过两天、每周…）
 * 才返回 false，交回 app_todo 走 LLM 兜底。
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

/**
 * @brief 解析一句口述待办。
 *
 * @param spoken     ASR 出来的原文（UTF-8，可为无时间句）。
 * @param due_out    提醒时刻（Unix 秒）；0 = 不提醒。
 * @param when_out   显示用时间串缓冲（"12-17 15:00"）。
 * @param when_cap   when_out 容量。
 * @param text_out   事由（已去口语前缀、去时间词、截断）。
 * @param text_cap   text_out 容量。
 * @return true = 本地已定论，调用方直接落槽；false = 模糊表达，交 LLM。
 */
bool todo_parse_local(const char *spoken,
                      int32_t *due_out,
                      char *when_out, int when_cap,
                      char *text_out, int text_cap);