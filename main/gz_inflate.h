#pragma once
/* 极简 gzip 解压（一次性内存解压）。
   为什么要它：和风的 API Host 对 HTTP/1.1 请求无条件回 Content-Encoding: gzip，
   即使显式发 Accept-Encoding: identity 也一样，而本工程没接 zlib。
   只支持 gzip 包装 + 单次 deflate，输出整块放 dst 里当滑动窗口用；
   不做 CRC32/adler32 校验（内容由 cJSON 兜底），不支持多 member 串接。 */

#include <stdint.h>

/* 返回解压后字节数；失败 -1（会检查 gzip 魔数、FEXTRA/FNAME 头、块类型与长度一致性）。 */
int gz_gunzip(const uint8_t *src, int src_len, uint8_t *dst, int dst_cap);

/** 裸 zlib 流（RFC1950，2 字节头 + deflate）：PNG 壁纸的 IDAT 用它解。同样不校验 adler32。 */
int gz_unzlib(const uint8_t *src, int src_len, uint8_t *dst, int dst_cap);

/** 裸 deflate（RFC1951，没有 zlib/gzip 包装）：EPUB 的 ZIP 条目（method=8）用它解。 */
int gz_undeflate(const uint8_t *src, int src_len, uint8_t *dst, int dst_cap);