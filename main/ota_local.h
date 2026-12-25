/**
 * @file ota_local.h
 * @brief 本地热点 OTA：把电脑经设备热点上传的固件镜像写入备选 OTA 槽，
 *        校验通过后切槽重启。不依赖外网 / 固件服务器。
 *
 * 流程：ota_local_begin() → 多次 ota_local_write() → ota_local_finish()
 *        （校验 + 切槽）→ ota_local_reboot_to_new()。
 *        任一步失败调 ota_local_abort() 释放句柄。
 */
#pragma once

#include <stddef.h>
#include <esp_err.h>

typedef enum {
    OTA_STATE_IDLE = 0,   /* 空闲，无进行中的升级 */
    OTA_STATE_BEGIN,       /* 已打开 OTA 句柄 */
    OTA_STATE_RECEIVING,   /* 正在接收镜像数据 */
    OTA_STATE_DONE,        /* 校验通过并已切槽，待重启 */
    OTA_STATE_FAIL,        /* 本次升级失败 */
} ota_state_t;

/** 选择下一待更新槽并打开 OTA 句柄。image_size 传 OTA_SIZE_UNKNOWN 亦可。 */
esp_err_t ota_local_begin(size_t image_size);

/** 写入一段固件镜像数据。 */
esp_err_t ota_local_write(const void *data, size_t len);

/** 结束写入并校验镜像；成功后把启动分区切到新槽（不立即重启）。 */
esp_err_t ota_local_finish(void);

/** 放弃本次升级，关闭并释放 OTA 句柄。 */
void ota_local_abort(void);

/** 当前升级状态。 */
ota_state_t ota_local_state(void);

/** 本次升级已接收字节数。 */
size_t ota_local_received(void);

/** 切到新槽后软重启（仅在 finish 成功后调用）。 */
void ota_local_reboot_to_new(void);

/**
 * 检查待启动槽是否已有校验通过的镜像（本地版“检查更新”）。
 * @param latest     输出版本字符串缓冲
 * @param latest_len 缓冲长度
 * @return 0=无待启动镜像（已是最新）；1=有待启动镜像（有更新）；<0=检查失败
 */
int ota_local_check_update(char *latest, int latest_len);
