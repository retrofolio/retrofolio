/**
 * @file dict_sd.h
 * @brief SD 扩容词库源：从 /sdcard/ime/dict.bin（备 dict.bak.bin）整体读入 PSRAM，
 *        校验 magic/version/CRC32 后供 dict 调度层并入候选。
 *
 * 未加载 / 校验失败时 ready=false，所有访问返回安全默认，会话层回退板上 Flash 层。
 * 本模块只读打开 bundle，绝不写 SD 词库。
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "dict.h"

/* bundle 落盘路径（主 + 双份备份）；网页上传路由复用同一组常量。 */
#define DICT_DIR   "/sdcard/ime"
#define DICT_MAIN  "/sdcard/ime/dict.bin"
#define DICT_BAK   "/sdcard/ime/dict.bak.bin"

/* D454：降级原因。以前只有"回退"一个布尔，卡没挂上和词库文件缺失/损坏在下屏与
   /diag 里长得一模一样，2 号机那次"SD 卡不可用"就是被这个歧义拖了一轮。 */
typedef enum {
    SD_DICT_R_NONE = 0,     /* 正常（SD 层就绪，或本次未降级） */
    SD_DICT_R_NO_MOUNT,     /* /sdcard 没挂上：跟词库内容无关 */
    SD_DICT_R_MISSING,      /* 卡好，但 ime/dict.bin 与 dict.bak.bin 都读不出 */
    SD_DICT_R_CORRUPT,      /* 文件能读出，但 magic/version/CRC 不过 */
    SD_DICT_R_IO,           /* D455：能打开却没读全（PSRAM 不足 / 文件短于头 / 读盘 IO 错） */
} sd_dict_reason_t;

/** 开机尝试加载并校验 SD bundle；失败静默降级（记日志），不阻塞启动。 */
void         sd_dict_load(void);

/** SD 扩容层是否就绪。 */
bool         sd_dict_ready(void);

/** 主备 bundle 均不可用/校验失败、已回退板上库（供下屏提示）。 */
bool         sd_dict_fallback(void);

/** D454：降级原因（供下屏文案与 /diag 区分）。 */
sd_dict_reason_t sd_dict_fallback_code(void);

/** D454：降级原因的可读串（"ok" / "sd not mounted" / "ime/dict.bin missing" / "...corrupt"）。 */
const char  *sd_dict_fallback_reason(void);

/* ── 中文扩容层（拼音升序） ── */
int          sd_dict_cn_count(void);
int          sd_dict_cn_lower_bound(const char *py);
void         sd_dict_cn_at(int idx, dict_word_t *out);
const char  *sd_dict_cn_py(int idx);

/* ── 英文扩容层（字典序） ── */
int          sd_dict_en_count(void);
int          sd_dict_en_lower_bound(const char *pre);
const char  *sd_dict_en_at(int idx);
uint8_t      sd_dict_en_tier(int idx);

/* ── 中文首字母简拼索引（v2 bundle；v1 或未就绪时 count=0） ──
   rec 第二字段是该词在中文表里的序号，取词一律回到 sd_dict_cn_at，
   与拼音索引共用同一个 word_id 空间。 */
int          sd_dict_jp_count(void);
int          sd_dict_jp_lower_bound(const char *jp);
void         sd_dict_jp_at(int idx, dict_word_t *out);
const char  *sd_dict_jp_py(int idx);
int          sd_dict_jp_cn_idx(int idx);
