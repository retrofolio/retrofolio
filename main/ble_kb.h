/**
 * @file ble_kb.h
 * @brief BLE 蓝牙键盘（HID Host）输入模块。
 *
 * 基于内置 esp_hid 组件做 BLE HID Host。栈在 ble_kb_start 初始化；
 * 扫描由上层（设置页蓝牙二级页）通过 ble_kb_scan_start() 触发，结果缓存为
 * 设备列表供 UI 渲染；选中后由 ble_kb_connect() 连接。按键报告翻译后送入与
 * USB 键盘相同的事件队列，上层无感知。配对/绑定由 GAP 层完成，密钥存 NVS。
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"
#include "freertos/queue.h"

#ifdef __cplusplus
extern "C" {
#endif

/** BLE Host 连接/扫描状态。 */
typedef enum {
    BLE_KB_IDLE = 0,      /**< 空闲，未扫描 */
    BLE_KB_SCANNING,      /**< 正在扫描 */
    BLE_KB_DONE,          /**< 扫描完成，列表可用 */
    BLE_KB_CONNECTING,    /**< 正在连接选中设备 */
    BLE_KB_CONNECTED,     /**< 已连接一把键盘 */
} ble_kb_state_t;

/** 缓存的一个扫描到的 BLE 设备。 */
typedef struct {
    char     name[32];        /**< 广播名（可能为空串） */
    uint8_t  bda[6];          /**< 蓝牙地址 */
    uint8_t  addr_type;       /**< BLE 地址类型 */
    uint16_t appearance;      /**< BLE appearance（0x3C1 键盘） */
    int8_t   rssi;            /**< 信号强度 dBm */
    bool     is_keyboard;     /**< 是否判定为键盘 */
} ble_dev_t;

/** 列表最大缓存条数。 */
#define BLE_DEV_MAX 16

/** 已保存（已配对）设备最大条数。 */
#define BT_SAVED_MAX 8

/** 初始化 BLE HID Host 栈（不自动扫描/连接）；按键事件送入 queue。 */
esp_err_t ble_kb_start(QueueHandle_t queue);

/** 触发一次后台扫描；结果写入内部列表。扫描中重复调用忽略。 */
void ble_kb_scan_start(void);
/* 用户在页面上主动点"扫描"：与后台守护扫描区分开，界面只在这是真的时显示"扫描中…"。 */
void ble_kb_scan_request(void);
void ble_kb_user_release(void);
bool ble_kb_user_scanning(void);
uint32_t ble_kb_dev_gen(void);

/** 当前扫描缓存设备数（线程安全）。 */
int ble_kb_dev_count(void);

/** 拷贝第 idx 个扫描设备到 out；越界返回 false。 */
bool ble_kb_dev_copy(int idx, ble_dev_t *out);

/** 连接扫描列表中第 idx 个设备。 */
esp_err_t ble_kb_connect(int idx);

/* ── 已保存（已配对）设备：NVS 持久化，连接成功自动入库，可删除 ─────────────── */

/** 已保存设备数。 */
int ble_kb_saved_count(void);

/** 拷贝第 idx 个已保存设备到 out；越界返回 false。 */
bool ble_kb_saved_copy(int idx, ble_dev_t *out);

/** 连接已保存列表中第 idx 个设备。 */
esp_err_t ble_kb_connect_saved(int idx);

/** 删除已保存设备；若它正是当前连接设备则先断开。 */
esp_err_t ble_kb_saved_remove(int idx);

/** 第 idx 个已保存设备是否为当前连接设备。 */
bool ble_kb_saved_is_connected(int idx);

/** 当前模块状态。 */
ble_kb_state_t ble_kb_state(void);

/** [D448] 链路是否正忙（已连接或正在连）。单链路设计下，此时不该再切共存偏好/抢射频。 */
bool ble_kb_link_busy(void);

/** 是否正在扫描。联网请求前先等它结束，避免 BLE 扫描抢空口把 TLS 打断。 */
bool ble_kb_scan_busy(void);

/** 当前已连接设备名（未连接返回空串）。 */
const char *ble_kb_conn_name(void);

/** WiFi 起射频期间放宽 BLE 连接口径：true=让位（40..60ms/12s），false=常态（25..40ms/8s）。
    未连接时只记标志，不影响后续连接。 */
void ble_kb_radio_guard(bool on);

/* D329：诊断用——主动断开当前键盘链路（/bledrop），走与真实掉线相同的回连流程。 */
void ble_kb_drop_link(void);

/* D375：待机静默开关。true=断开链路并彻底停扫（键盘睡着时扫描纯耗电）；
   false=唤醒后立刻恢复回连扫描（已配对设备头 20s 高占空比）。 */
void ble_kb_radio_off(bool off);

/* [D570] 丢键计数快照（BLE 组件内部）：
   rx=收到的通知份数  down=解析出的按下事件  up=抬起事件  qdrop=事件队列满丢弃。
   判读：按 N 个键应有 rx≈2N、down≈N；rx 少=链路没送到；down 少=解析吞了；
   qdrop>0=组件内队列溢出。 */
void ble_kb_stats(unsigned *rx, unsigned *down, unsigned *up, unsigned *qdrop);

/* [D571] 解析层吞键细分：rollover=含 0x01..0x03 整份丢弃的份数、rokeys=那些报告里
   一共含多少个非零键（≈丢几个键）、dupdown=去重跳过次数（释放报告丢失导致同键再按
   被当"还按着"）、lenbad=长度不认识的份数、l2/l7/l8/l11=各长度报告份数。 */
void ble_kb_stats2(unsigned *rollover, unsigned *rokeys, unsigned *dupdown,
                   unsigned *lenbad, unsigned *l2, unsigned *l7,
                   unsigned *l8, unsigned *l11);

/* [D571] 最近几次 rollover 报告的原文，hex 写入 out；返回写入长度。 */
int ble_kb_rollover_raw(char *out, int cap);

/* [D577] 当前实际协商到的连接间隔（ms），未连接返回 0。
   用来确认"请求 15ms"有没有真的落地——键盘可以回自己的参数。 */
unsigned ble_kb_conn_itvl_ms(void);

#ifdef __cplusplus
}
#endif
