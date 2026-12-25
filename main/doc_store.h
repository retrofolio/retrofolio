/**
 * @file doc_store.h
 * @brief 文稿存储模块：板上索引（SPIFFS）+ 正文一篇一文件落 SD（UTF-8 .txt）。
 *
 * 索引条目只存标题码位、创建/修改时间、id 等元信息，驻留 PSRAM；列表/日历/
 * 导出选择页只读索引，不碰 SD。正文在打开进编辑器、或导出时才按 id 从 SD 读回。
 * 保存时先更新编辑器缓存，再把正文写回 SD 文件并刷新板上索引。
 *
 * 新建/打开/保存/删除的 UI 接线见 ui.c / render.c / qr_view.c / wifi_ap.c，
 * 本模块只负责元数据索引与正文文件的读写持久化。
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"
#include "editor.h"

#define DOC_INDEX_MAX  500   // 索引条目上限；条目小，数组驻留 PSRAM（见 doc_store.c）
#define DOC_TITLE_CP   24    // 标题最大码位数

/** 索引条目：不含正文，正文按 id 存 SD 正文文件。 */
typedef struct {
    uint32_t id;
    uint32_t title[DOC_TITLE_CP];
    int      title_len;
    uint32_t ctime;          // 创建 Unix 秒；未对时/旧存档为序号占位（< TIME_SYNC_VALID_AFTER）
    uint32_t mtime;          // 修改 Unix 秒；同上占位
    bool     empty;
} doc_meta_t;

/* 兼容外部（render.c）既有类型声明；正文不再常驻索引。 */
typedef doc_meta_t doc_t;

/** 当前已保存文稿数。 */
int            doc_store_count(void);

/**
 * 按日筛选后的文稿数。day<=0 表示全部；day 为当月日号，匹配指定 year/month。
 * year/month<=0 时回退本机当前年月。未对时时按日筛选结果为空，全部筛选返回全量。
 */
int            doc_store_filtered_count(int year, int month, int day);

/** 取过滤结果中第 k 篇的原始索引；越界返回 -1。 */
int            doc_store_filtered_idx(int year, int month, int day, int k);

/** 取第 idx 篇只读索引指针；越界返回 NULL。 */
const doc_meta_t *doc_store_get(int idx);

/** 生成文库显示名：日期前缀 + 标题（UTF-8 写入 out）；无分隔符。 */
void           doc_store_display_name(int idx, char *out, int out_len);

/** 新建一篇空索引条目，返回索引；已满返回 -1。 */
int            doc_store_new(void);

/**
 * 把编辑器内容保存到文稿。cur_doc<0 表示新稿，新建一条入库；否则覆盖该条目。
 * 正文写 SD 文件、索引落板上闪存；返回落盘后的条目索引；失败返回 -1。
 */
int            doc_store_save_current(const editor_t *ed, int cur_doc);

/** 把第 idx 篇正文从 SD 读入编辑器；成功返回 true。 */
bool           doc_store_load(int idx, editor_t *ed);

/** 删除第 idx 篇：移除 SD 正文文件并更新索引；成功返回 true。 */
bool           doc_store_delete(int idx);

/**
 * 把第 idx 篇从 SD 读回并序列化为 UTF-8 纯文本写入 out：标题行 + 换行 + 正文各行
 * （行间换行，跳过全空行）。返回写入字节数（不含结尾 '\0'）；越界/失败返回 -1。
 * 供 QR 导出分片与 WiFi 下载使用。
 */
int            doc_store_export_utf8(int idx, char *out, int out_len);

/** 注入一篇内置长篇样本文稿（标题查重，已存在则跳过）；返回条目索引，失败 -1。 */
int            doc_store_seed_sample(void);

/** 对时有效后，把仍是序号占位的旧稿时间戳补成当前时间并刷新索引（归入今天）。 */
void           doc_store_archive_legacy_time(void);

/** 板上索引 -> SPIFFS 全量落盘。 */
esp_err_t      doc_store_flush(void);

/** SPIFFS 索引 -> 内存，启动时调用（须在 SD 挂载之后）；无存档时为空集。 */
esp_err_t      doc_store_load_all(void);
