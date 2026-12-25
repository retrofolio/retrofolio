/**
 * @file diag_log.h
 * @brief 诊断日志与复位历史模块。
 *
 * 两块能力：
 *  1. 复位历史：启动早期把本次复位原因 / 堆水位 / uptime / 固件 build 写入 NVS 环形
 *     （最近 DIAG_BOOT_MAX 条），重启后仍可回看，用于区分 panic / 看门狗 / 欠压 / 软重启。
 *  2. 运行日志环形缓冲：链式接管 esp_log 输出，整行缓存最近 DIAG_LOG_MAX 条到 PSRAM，
 *     同时仍输出到 USB-JTAG 串口；供主屏诊断页查看与热点网页 /diag 导出。
 *
 * 隐私：日志只记录系统链路信息，不写入文稿正文、WiFi 密码、ASR Key/Secret。
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DIAG_BOOT_MAX    8
#define DIAG_LOG_MAX      128
#define DIAG_LOG_MSG_LEN  96
#define DIAG_CRUMB_MAX     24
#define DIAG_CRUMB_LEN     30

/** 一次启动的复位记录（NVS 持久化）。 */
typedef struct {
    uint32_t uptime_ms;      /* 本次启动到记录时刻的 uptime */
    uint32_t heap_free;      /* 内部堆空闲字节 */
    uint32_t heap_largest;   /* 内部堆最大连续块 */
    uint16_t reset_reason;   /* esp_reset_reason_t */
    uint16_t fw_build;        /* FW_BUILD */
} diag_boot_rec_t;

/** NVS init 成功后调用一次：记录本次启动复位。 */
void diag_boot_record(void);

/**
 * 取复位历史（最新在前）。
 * @param recs  调用方提供的数组
 * @param max   数组容量
 * @return 实际条数
 */
int diag_boot_history(diag_boot_rec_t *recs, int max);

/**
 * 记一条「崩溃轨迹」。写在 RTC 保留内存里，panic / 看门狗重启后内容还在，
 * 下一个启动周期用 diag_crumb_at() 能倒出重启前的最后几步，用来定位死在哪。
 */
void diag_crumb(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/** 轨迹条数（环形缓冲里现存的，最多 DIAG_CRUMB_MAX 条）。 */
int diag_crumb_count(void);

/** 取第 i 条，0 = 最新。越界返回 NULL。 */
const char *diag_crumb_at(int i);

/** 复位原因短名（英文，稳定可比对）。 */
const char *diag_reset_name(int reason);

/** 安装日志环形缓冲；须在产生关键启动日志之前调用。 */
void diag_log_init(void);

/** 遍历环形日志（最早 → 最新），逐行回调。 */
typedef void (*diag_log_line_cb)(void *ctx, const char *line);
void diag_log_dump(diag_log_line_cb cb, void *ctx);

/** 环形日志当前条数。 */
int diag_log_count(void);

/** 按最早起序号取一条日志消息；越界返回 NULL。 */
const char *diag_log_at(int idx);

/**
 * 拼系统信息文本（版本 / 编译时间 / 芯片 / Flash / PSRAM / MAC / IDF / 堆水位）。
 * @return 写入字节数（不含结尾 '\0'）；缓冲不足返回 -1。
 */
int diag_sysinfo(char *out, int out_len);


#ifdef __cplusplus
}
#endif
