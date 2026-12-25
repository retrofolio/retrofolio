/**
 * @file feedback.h
 * @brief 操作微反馈脉冲（#377）：保存/删除/连接/失败等事件在 OLED 给短促徽标反馈。
 *
 * 事件方（ui / 连接回调）调 feedback_notify() 置位；OLED 装饰任务周期读取并画徽标，
 * 停留窗过后自动回落常态。跨任务访问用互斥锁；纯反馈状态，不触碰编辑器/输入法。
 * 后续宠物喂食开心等反应脉冲也可复用本通道。
 */
#pragma once

#include <stdbool.h>

/** 反馈类型。 */
typedef enum {
    FB_NONE = 0,   /* 无反馈 */
    FB_OK,         /* 保存 / 操作成功 */
    FB_DEL,        /* 删除 / 移除成功 */
    FB_ERR,        /* 操作失败 */
    FB_CONN_BT,    /* 蓝牙键盘连接成功 */
    FB_CONN_WIFI,  /* WiFi 拿到 IP 连接成功 */
} fb_kind_t;

/** 触发一次微反馈；同类型重复触发刷新停留时刻。 */
void feedback_notify(fb_kind_t kind);

/** 是否处于反馈停留窗内（需要 OLED 画徽标）。 */
bool feedback_active(void);

/** 读取当前反馈类型（只读快照）。 */
fb_kind_t feedback_kind(void);

/** [D421] 徽标播放序号（每播一条自增），用于给多条提示排先后。 */
#include <stdint.h>
uint32_t feedback_seq(void);
