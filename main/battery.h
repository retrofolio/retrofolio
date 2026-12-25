/**
 * @file battery.h
 * @brief 电池电量检测模块（IO3/ADC1_CH2，板载 ×2 分压）。
 *
 * 职责：周期采样电池电压，曲线拟合校准后换算 mV，分段映射 0..100% SOC；
 * 并预留 CHRG 充电状态飞线脚（板上当前未引出，见 board_config.h）。
 *
 * 资源约束：不使用 IRAM_ATTR；ADC 句柄与校准句柄常驻，无大缓冲。
 * 采样在 battery_poll() 内完成，由上层低频节拍调用；读取经 battery_get_state()。
 * BAT_ADC_ENABLE=0 时 init/poll 空转，state 标记无效。
 */
#pragma once

#include "esp_err.h"
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/** 最近一次采样结果缓存。 */
typedef struct {
    int  voltage_mv;   // 电池电压 mV（已乘分压比）；无效为 0
    int  soc;          // 0..100 百分比；无效为 -1
    bool charging;     // 充电/外接 USB 中（USJ 主机枚举判定；CHRG 飞线接入后相或）
    bool valid;        // ADC 读到有效数据
} battery_state_t;

/** 初始化 ADC oneshot 单元、通道与曲线拟合校准；配置 CHRG 输入脚（若已接）。 */
esp_err_t battery_init(void);

/** 周期采样一次：多次读数平均、低通平滑、换算电压与 SOC、刷新充电脚电平。 */
void battery_poll(void);

/** 返回最近一次采样结果的只读指针（线程安全：缓存为单值，读用快照字段）。 */
const battery_state_t *battery_get_state(void);

/** 一次待机的前后电压快照（D562）。
 *  为什么不能只靠日志：待机时 WiFi 已 stop，唤醒后按需模式也不自动连，
 *  所以"/diag 的 enter standby 那条"在设备联网前读不到；期间一旦重启或
 *  被键盘 HID 刷满 128 条环，账就没了。这两条落在 RTC 保留内存里
 *  （软重启不丢、待机不丢），什么时候联网就什么时候能读出来。 */
typedef struct {
    int  mv_in;    // 进待机瞬间 vbat mV
    int  soc_in;
    int  mv_out;   // 出待机首采 vbat mV（射频还没起，最干净）
    int  soc_out;
    bool has_in;
    bool has_out;
} battery_standby_t;

/** 进待机时调用：把当前 vbat/soc 记入 RTC 保留内存（同时清掉上一次的终点）。 */
void battery_mark_standby_in(void);

/** 出待机时调用：把唤醒首采的 vbat/soc 记入 RTC 保留内存。 */
void battery_mark_standby_out(void);

/** 读最近一次待机的记账快照（只读）。 */
const battery_standby_t *battery_standby(void);

/** 调试探针（GET /bat 用，只读不改状态）：导出显示滞回内部变量与 CHRG 脚电平。
 *  验证"插充电头识别不到""充电期电量冻结"这类问题时，只看 SOC 不够，
 *  要同时看到 shown_soc / shown_mv / hits / dir 与两个充电判据。 */
void battery_debug(int *soc_shown, int *mv_shown, int *hits, int *dir, bool *chrg_pin);

#ifdef __cplusplus
}
#endif
