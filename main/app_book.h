/**
 * @file app_book.h
 * @brief 书架（D343）：读 SD 卡 /sdcard/books 下的纯文本，整本进 PSRAM 折行分页。
 *
 * 素材：UTF-8 的 .txt / .md，单本上限 BOOK_MAX_BYTES（2MB）；
 * 折行按屏宽 768px、半角 14px / 全角 28px 累计，与 render.c 的 menu_cp_pitch 同口径，
 * 所以版面不会被折到屏外。折行结果（行 offset/长度表）留在 PSRAM，翻页只是改页码，
 * 不再重排、不重复读卡，翻页无延迟。
 *
 * 进度：本次开机内按书记住页码（book_page_set 落，book_open 恢复），不写 NVS——
 * 书架是随手翻的东西，开关机回到第一页比"莫名其妙停在第 87 页"更省心。
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#define BOOK_MAX        320         /* 书目表容量（挂在 PSRAM 上，约 100KB） */
#define BOOK_PATH_MAX   272         /* 全路径 "/sdcard/books/" + 255 字节长名 + NUL */
#define BOOK_NAME_MAX   88          /* 显示名（去扩展名），中文约 29 字 */
#define BOOK_ROWS       7           /* 每页正文行数（D348：状态条搬下屏，正文多一行） */
#define BOOK_TOC_MAX    400         /* 目录最大章节数 */
#define BOOK_BM_MAX     8           /* 每本书最多书签数 */
#define BOOK_BM_BOOKS   32          /* 带书签的书本数上限 */
#define BOOK_TEXT_W     768         /* 正文可用宽（792 - 2×12 边距） */
#define BOOK_ASC_W      14          /* 半角字距，同 menu_cp_pitch */
#define BOOK_CJK_W      28          /* 全角字距，同 menu_cp_pitch */
#define BOOK_MAX_BYTES  (2 * 1024 * 1024)
#define BOOK_MAX_LINES  60000u      /* 行表上限（≈480KB PSRAM），约合 1.6MB 正文 */

/** 扫 /sdcard/books（不存在则建目录）；返回可用的书本数，0 表示没有书或未挂 SD。 */
int  book_scan(void);

/** 开机调用：确保 /sdcard/books 存在。mkD 放主任务里做（httpd 任务里 mkdir 会回 EIO）。 */
void book_boot_init(void);

/** 上次 book_scan 的结果条数。 */
int  book_count(void);

/** 第 i 本的显示名（去目录、去扩展名），越界返回 ""。 */
const char *book_name(int i);

/** 第 i 本的字节数，越界返回 0。 */
int  book_size(int i);

/** 打开第 i 本：读入 PSRAM + 折行分页；成功返回 true（并恢复该书上次页码）。 */
bool book_open(int i);

/** 关掉当前书，释放 PSRAM。 */
void book_close(void);

/** 是否有书处于打开状态。 */
bool book_opened(void);

/** 当前书显示名，未打开返回 ""。 */
const char *book_open_name(void);

/** 当前书总页数（至少 1）。 */
int  book_pages(void);

/** 当前页码（0 起）。 */
int  book_page(void);

/** 跳页（自动夹到 0..pages-1），并记住为该书的进度。 */
void book_page_set(int p);

/** 取第 page 页第 row 行文本写进 out（UTF-8，NUL 结尾）；空行返回 0，越界返回 -1。 */
int  book_line(int page, int row, char *out, int cap);

/** D358：该行是段落首行且需要两字缩进（渲染时行起始 x 右移 2 个字宽）。 */
bool book_line_para(int page, int row);

/** D359：第 i 本读了多少：0 未读 / 1..100 百分比 / -1 比例未知（老进度条目）。 */
int  book_progress_pct(int i);

/** D369：第 i 本读到第几页的文本（"12/86" / "12" / 空串）。 */
void book_progress_text(int i, char *buf, int cap);

/** D362：书架静置 5s 后后台把未缓存的 epub 预转好；in_list=停在书架列表页，idle_ms=距上次按键。 */
void book_preconv_poll(bool in_list, uint32_t idle_ms);

/** D362：本次上电已预转好的本数（0 表示还没干过活）。 */
int  book_preconv_done(void);

/** 调试：一行状态（书目数/当前书/页数），给 /diag 与日志用。 */
const char *book_status(void);

/* ── D348：正在阅读 / 拼音检索 / 目录 ───────────────────────────────── */

/** 最近阅读条数（按 NVS 进度串顺序，只算 SD 上还在的书）。 */
int  book_recent_count(void);

/** 最近阅读第 k 项对应的书目下标（越界返回 -1）。 */
int  book_recent_at(int k);

/**
 * 拼音检索：q 为小写字母/数字串，按「书名首字母前缀或包含」匹配。
 * 命中的书目下标写进 out（最多 cap 条），返回条数；q 为空返回 0。
 */
int  book_search(const char *q, int *out, int cap);

/* ── D355：排序 / 删除 ────────────────────────────────────────────────── */

/** 当前排序模式：0 名称升序 · 1 大小降序 · 2 最近阅读在前。 */
int  book_sort_mode(void);

/** 循环切到下一个排序模式并重排书目表，返回新模式。 */
int  book_sort_cycle(void);

/** 删除第 i 本书（SD 文件 + 进度 + 书签），成功后重扫书目表。 */
bool book_delete(int i);

/** 当前书目录章节数（非 epub 或没解析出目录返回 0）。 */
int  book_toc_count(void);

/** 第 i 个章节标题（越界返回 ""）。 */
const char *book_toc_title(int i);

/** 第 i 个章节所在的页号（0 起，越界返回 0）。 */
int  book_toc_page(int i);

/** 取当前页所在或最近的前置章节下标（无目录返回 -1）。 */
int  book_toc_current(void);

/** 第 i 个章节的层级（0=顶层，1=子节…）。旧版两列 .toc 一律返回 0。 */
int  book_toc_level(int i);

/* ── D353：书签（每本最多 BOOK_BM_MAX 个，全局最多 BOOK_BM_BOOKS 本） ─────── */

/** 当前书的书签数（未打开返回 0）。 */
int  book_bm_count(void);

/** 当前书第 i 个书签的页号（升序，越界返回 -1）。 */
int  book_bm_page(int i);

/** 当前页是否已有书签。 */
bool book_bm_has(int page);

/** 翻转当前页书签：有则删、无则加。返回翻转后的状态（true=现在有）。 */
bool book_bm_toggle(int page);