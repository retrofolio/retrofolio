/**
 * @file qr_view.h
 * @brief 二维码导出视图：把文稿文本分片编码为若干码，每页 3 码，点阵供渲染层翻页绘制。
 *
 * 本轮：V11 封顶、纠错 L、UTF-8 字节模式；doc_store 文稿序列化后分片，
 * 每页 3 码自动分页，翻页 + 页码提示。
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>

#define QR_PER_PAGE   3
#define QR_MAX_SIDE   61    // V11 = 61×61 模块
#define QR_MAX_SEGS   16    // 全量最多段数（约 5 页；超出截断，长文分页后续再扩）

/* 点阵按位打包：1=黑 0=白，行优先。 */
#define QR_MOD_BYTES  ((QR_MAX_SIDE * QR_MAX_SIDE + 7) / 8)

typedef struct {
    int      size;                       // 模块边长 21..61；0=未编码
    uint8_t  modules[QR_MOD_BYTES];
} qr_code_t;

/** 把第 doc_idx 篇文稿序列化后全量分片编码；返回实际段数（码数）。 */
int  qr_view_load_doc(int doc_idx);

/** 把任意字符串编成单个码（配网/密钥/导出入口用）；返回 1=成功，0=失败。
 *  会覆盖文稿分片码，调用时机由页面进入点保证。 */
int  qr_view_load_text(const char *s);

/** 把 n 个字符串各编成一个码（idx 依次 0..n-1），用于"连热点 + 打开页面"双码；
 *  返回成功编码的个数（遇失败即停）。 */
int  qr_view_load_texts(const char *const *arr, int n);

/** 已编码总段数（码数）。 */
int  qr_view_count(void);

/** 总页数（每页 QR_PER_PAGE 码）。 */
int  qr_view_pages(void);

/** 第 idx 码模块边长；越界返回 0。 */
int  qr_view_size(int idx);

/** 第 idx 码 (x,y) 模块是否为黑；越界返回白(false)。 */
bool qr_view_module(int idx, int x, int y);
