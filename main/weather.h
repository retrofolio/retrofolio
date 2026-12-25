#pragma once

/* 和风天气取数（#419）：进入天气页 / 回车刷新时后台拉一次，
   拿 now + 3d 两条接口，结果存静态结构，渲染端只读不阻塞。

   配置沿用 settings_store 的 wxkey / wxhost / wxcity（默认值来自 oracle154，
   key 与 oracle154 共用）。wxcity 可以是 LocationID（如 101020100）
   或中文城市名；填名字时先走 geo 查坐标。 */

#include <stdbool.h>
#include <stdint.h>

#define WX_CITY_MAX  20
#define WX_TEXT_MAX  24
#define WX_DAY_N     6            /* 0=今天（左侧大块），1~5=右侧五列预报（12-17 ~ 12-21） */

typedef struct {
    char date[8];                 /* "12-16" */
    char text[WX_TEXT_MAX];       /* 晴 / 多云 / 小雨 */
    char icon[6];                 /* 和风 icon code，如 "100" */
    char tmin[6];
    char tmax[6];
} wx_day_t;

typedef struct {
    bool valid;                   /* 有过一次成功数据 */
    char city[WX_CITY_MAX];
    char text[WX_TEXT_MAX];
    char icon[6];
    char temp[6];                 /* "-5" / "18" */
    char humidity[6];
    char wind_dir[16];
    char wind_scale[4];
    char sunrise[8];
    char sunset[8];
    char upd[8];                  /* "14:00" 观测时间 */
    wx_day_t days[WX_DAY_N];
    int  err;                     /* 0 正常；负数为失败码，见 wx_err_text() */
} wx_data_t;

/** 起后台请求；已有数据且 1 小时内过期的调用会被忽略（force=true 强制刷新）。 */
bool weather_start(bool force);

/** 把和风 Key/Host/城市 从 NVS 预热到 RAM（只能在内部栈任务里调）。 */
void weather_preload_cfg(void);

/** 缓存是否还新鲜（1 小时内且同一天），渲染端据此决定要不要显示"可能过期"提示。 */
bool weather_fresh(void);

/** 是否正在请求（主循环据此检测完成沿，自动重绘）。 */
bool weather_busy(void);

/** 开机流程走完（BLE 已 init）后才允许联网：之后由 main 调一次 weather_set_ready(true)。
    启动早期跑 TLS 会把内部堆吃光，导致 BLE_INIT malloc 失败并断言重启。 */
void weather_set_ready(bool on);

/** 把待落盘的天气缓存写进 NVS。必须由内部栈任务（主循环）调用——
    天气任务栈在 PSRAM，PSRAM 栈上做 Flash 写会断言重启。 */
void weather_flush_cache(void);

/** 只读数据快照。 */
const wx_data_t *weather_data(void);

/** 失败码 → 一行中文 / 英文（i18n 之外的运行期细节，不参与双语表）。 */
const char *wx_err_text(int err);

/** 和风 icon code → weather_icons.h 里的 WX_ICON_* 索引。 */
int weather_icon_index(const char *code);