#pragma once
/* EPUB → 纯文本（一次性转换，结果缓存到 SD，阅读器只认 txt）。

   为什么放设备上做：用户直接把 .epub 丢进 /sdcard/books 就该能看，不用回电脑转。
   ZIP 里的 deflate 复用工程已有的 gz_unzlib()（PNG 壁纸/inflate 那套，puff 风格、
   无 malloc），XHTML 去标签用最小状态机，不引第三方 XML/HTML 库。
   章节顺序照 OPF 的 spine 走（manifest 建 id→href，itemref 按序取），不靠文件名排序。 */

#include <stdbool.h>

/** 转换 epub 到缓存 txt。成功返回 0，并把缓存全路径写进 out（cap 为缓冲区长度）。 */
int epub_prepare(const char *epub_path, char *out, int cap);

/** D363：缓存 txt 是否可用（存在 + 侧车 .toc 的排版版本与当前固件一致）。
    txt_path 是缓存 txt 的全路径，不是 epub 源路径。 */
bool epub_cache_ok(const char *txt_path);