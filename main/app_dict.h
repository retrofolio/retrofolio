/**
 * @file app_dict.h
 * @brief 口袋词典（#426 / D210）：SD 卡上的英中 + 中英离线词典，二分查找，整条读出。
 *
 * 数据由 tools/gen_pocket_dict.py 从 ECDICT（英中，MIT）与 CC-CEDICT（中英，CC BY-SA）
 * 生成 dict_en.bin / dict_cn.bin 放在 SD 卡根目录；文件格式见该脚本头注释。
 *
 * 词条字段：
 *   英中：word / phonetic / 释义（含词性与多条，行内以 \n 转义分隔）/ 标签（★ OXF CET4…）
 *   中英：汉字 / 拼音（带调）/ 英文释义
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#define DICT_DIR_EN 0            /* 英→中：键入小写字母 */
#define DICT_DIR_CN 1            /* 中→英：键入无声调拼音，如 daxiongmao */
#define DICT_MAX_HITS 48

typedef struct {
    char word[40];               /* 英中=词头；中英=汉字 */
    char phon[48];               /* 英中=音标；中英=带调拼音 */
    char body[1536];             /* 释义，含 '\n' 分行 */
    char flag[48];               /* 英中=星级/考试标签；中英为空 */
} pdict_entry_t;

/** 探测 SD 上两个词典文件（不全也能用其中一本）；返回有任意一本可用。 */
bool pdict_init(void);

/** 某个方向的文件是否可用（0 英中 / 1 中英）。 */
bool pdict_available(int dir);

/** 前缀查找：把命中写进内部表（最多 DICT_MAX_HITS），返回命中数。q 为小写 ASCII。 */
int pdict_search(int dir, const char *q);

/** 内部命中表条目数（供 UI 计数，不必重复查找）。 */
int pdict_hit_count(void);

/** 命中第 i 条的键（截断到 len），越界返回 false。 */
bool pdict_hit_key(int i, char *out, int len);

/** 读命中第 i 条的完整词条到 pdict_open 的缓冲；失败返回 false。 */
bool pdict_open(int dir, int i);

/** 上一次 pdict_open 的结果。**不持锁**：要把指针读一段时间（跨多次调用）时，
    调用方自行 pdict_lock() / pdict_unlock() 包住。 */
const pdict_entry_t *pdict_entry(void);

/* [D451] 词典全局态的递归互斥。公开入口（search/open/hit_key/hit_count/hist_*）已自带锁，
   普通用法不必关心；只有"拿住 pdict_entry() 指针跨语句使用"的代码需要手动包。
   规则：锁内不做 TCP 发送、不做屏刷；httpd 侧整段词典工作包在锁里，发响应前放锁。 */
void pdict_lock(void);
void pdict_unlock(void);

/** 调试：把字典状态写成一行（文件在不在、条目数），给 /diag 与 /pdict 用。 */
const char *dict_status(void);

/** 关掉某个方向的文件句柄（上传新词库落盘后要重开，不能留旧句柄）。 */
void pdict_close(int dir);

/* ── D357：查词历史（最近 12 个词头，NVS 键 "dhist"） ─────────────────── */

/** 把词头压进历史最前（去重），落 NVS。pdict_open 成功时由模块内部调用。 */
void pdict_hist_push(const char *word);

/** 历史词条数（首次调用读 NVS）。 */
int  pdict_hist_count(void);

/** 第 i 条历史词头（0 = 最近），越界返回 ""。 */
const char *pdict_hist_at(int i);

/** 把历史装进命中表（供空查询时列表显示）；返回条数。 */
int  pdict_hist_fill(void);

/** 当前命中表是不是「历史」（true 时回车应把词填进查询再查，而不是打开词条）。 */
bool pdict_hist_mode(void);