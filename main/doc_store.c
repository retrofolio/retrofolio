/**
 * @file doc_store.c
 * @brief 文稿存储：板上索引（SPIFFS）+ 正文一篇一文件落 SD（UTF-8 .txt）实现。
 *
 * 内存数组只存索引元信息（标题/时间/id），正文按 id 存 /sdcard/docs/doc_<id>.txt。
 * 列表/日历/导出选择只读索引；打开、导出时才按 id 读 SD 正文文件。
 */
#include "doc_store.h"

#include "esp_spiffs.h"
#include "esp_partition.h"
#include "esp_log.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "time_sync.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <inttypes.h>
#include <time.h>
#include <dirent.h>
#include <ctype.h>
#include <sys/stat.h>
#include <unistd.h>
#include <errno.h>

static const char *TAG = "doc_store";

#define IDX_MAGIC    0x49434F44u   // "DOCI"
#define IDX_PATH     "/spiffs/docs.idx"
#define LEGACY_PATH  "/spiffs/docs.dat"   // 旧版单文件存档；按口径不迁移，启动清理
#define SD_DOC_DIR   "/sdcard/docs"

/* 索引数组条目小（约 116B），整体放 PSRAM bss，避免占用内部 DRAM。 */
EXT_RAM_BSS_ATTR static doc_meta_t s_docs[DOC_INDEX_MAX];
static int      s_count    = 0;
static uint32_t s_next_id  = 1;
static bool     s_mounted   = false;
static bool     s_sd_ready  = false;

/* ── 内部工具 ─────────────────────────────────────────────────────────────── */

/* 默认标题词“文稿”（第一行为空时使用）；日期前缀由显示名拼接时另加。 */
static void fill_default_title(doc_meta_t *d)
{
    d->title[0] = 0x6587;   // 文
    d->title[1] = 0x7A3F;   // 稿
    d->title_len = 2;
}

/* 码位数组编码为 UTF-8 串；\0 码位视为结束。 */
static int cp_to_utf8(const uint32_t *cp, int len, char *out, int out_len)
{
    int o = 0;
    for (int i = 0; i < len && o < out_len - 4; i++) {
        uint32_t c = cp[i];
        if (c == 0) break;
        if (c < 0x80) {
            out[o++] = (char)c;
        } else if (c < 0x800) {
            out[o++] = (char)(0xC0 | (c >> 6));
            out[o++] = (char)(0x80 | (c & 0x3F));
        } else {
            out[o++] = (char)(0xE0 | (c >> 12));
            out[o++] = (char)(0x80 | ((c >> 6) & 0x3F));
            out[o++] = (char)(0x80 | (c & 0x3F));
        }
    }
    out[o] = '\0';
    return o;
}

/* UTF-8 串解码为码位数组；返回码位数。 */
static int utf8_to_cp(const char *s, uint32_t *cp, int cp_max)
{
    int i = 0, n = 0;
    while (s[i] && n < cp_max) {
        uint8_t b = (uint8_t)s[i];
        int len;
        uint32_t c;
        if (b < 0x80) { c = b; len = 1; }
        else if ((b & 0xE0) == 0xC0) { c = b & 0x1F; len = 2; }
        else if ((b & 0xF0) == 0xE0) { c = b & 0x0F; len = 3; }
        else { c = b & 0x07; len = 4; }
        for (int k = 1; k < len; k++)
            c = (c << 6) | ((uint8_t)s[i + k] & 0x3F);
        cp[n++] = c;
        i += len;
    }
    return n;
}

/* 日期前缀 YYYYMMDD。ts 为可信 Unix 秒则按本地日历取日；未对时/旧存档回退编译日期占位。 */
static void date_prefix(uint32_t ts, char *out, int len)
{
    if (ts >= TIME_SYNC_VALID_AFTER) {
        struct tm tm;
        time_t t = (time_t)ts;
        localtime_r(&t, &tm);
        snprintf(out, len, "%04d%02d%02d",
                 tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
        return;
    }
    static const char *mon[12] = {
        "Jan", "Feb", "Mar", "Apr", "May", "Jun",
        "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"
    };
    char m[4], dd[4], yy[6];
    int mi = 0;
    sscanf(__DATE__, "%3s %3s %5s", m, dd, yy);
    for (int i = 0; i < 12; i++)
        if (strcmp(m, mon[i]) == 0) mi = i + 1;
    snprintf(out, len, "%s%02d%02d", yy, mi, atoi(dd));
}

/* 正文文件路径：/sdcard/docs/doc_<id>.txt。 */
static void doc_path(uint32_t id, char *buf, int len)
{
    snprintf(buf, len, "%s/doc_%" PRIu32 ".txt", SD_DOC_DIR, id);
}

/* 正文旁侧临时名：必须满足 FAT 8.3。
   sdkconfig 是 CONFIG_FATFS_LFN_NONE=y（不启用长文件名），原来用 "$path.tmp"
   拼出的 /sdcard/docs/doc_4.txt.tmp 是 13 字符、超出 8.3，FATFS 直接建不出名，
   fopen("wb") 返回 NULL —— 表现为"保存必定失败"。这里改成 /sdcard/docs/t<id>.tmp
   （最短 6 字符、最长 "t9999999.tmp" 也是 8.3 合法）。 */
static void doc_tmp_path(uint32_t id, char *buf, size_t tmpcap)
{
    snprintf(buf, tmpcap, "%s/t%" PRIu32 ".tmp", SD_DOC_DIR, id);
}

/* ── 原子落盘：先写旁侧 .tmp，flush/fsync 后 rename 覆盖正式文件；
   掉电中断不会留下写坏一半的正式稿（旧稿在 rename 前保持不动）。 ── */
static void atomic_tmp_path(const char *path, char *tmpbuf, size_t tmpcap)
{
    snprintf(tmpbuf, tmpcap, "%s.tmp", path);
}

static esp_err_t atomic_commit(FILE *f, const char *path, const char *tmp)
{
    if (!f) return ESP_FAIL;
    /* D541：原来 fflush / fsync / fclose 三个调用全裸。SD 写满、卡接触抖动或 I/O 出错时
       它们会失败，但下面照样 rename 覆盖，等于拿一份残缺新稿换掉完好的旧稿。
       现在逐个取返回值（fclose 必须执行，不能用 || 短路），任一失败就丢弃 tmp。 */
    int e_fflush = fflush(f)          != 0 ? errno : 0;
    int e_fsync  = fsync(fileno(f))   != 0 ? errno : 0;
    int e_close  = fclose(f)          != 0 ? errno : 0;
    if (e_fflush || e_fsync || e_close) {
        ESP_LOGE(TAG, "flush/sync/close failed for %s (flush=%d sync=%d close=%d)",
                 tmp, e_fflush, e_fsync, e_close);
        remove(tmp);
        return ESP_FAIL;
    }

    if (rename(tmp, path) == 0)
        return ESP_OK;

    /* FATFS 的 f_rename 与 SPIFFS 的 rename 都不允许覆盖已存在的目标：
       FATFS 返回 FR_EXIST（errno "File exists"），SPIFFS 直接 I/O error。
       原子改名一旦目标存在就必然失败，所以这里退化成"先删目标再改名"。
       掉电窗口内新正文仍完整躺在 tmp 里，由 recover_tmp_files() 在下次启动补回。 */
    int e1 = errno;
    if (remove(path) != 0 && errno != ENOENT) {
        ESP_LOGE(TAG, "rename %s -> %s failed: %s; remove dst failed: %s",
                 tmp, path, strerror(e1), strerror(errno));
        return ESP_FAIL;   /* 保留 tmp 供启动恢复 */
    }
    if (rename(tmp, path) != 0) {
        ESP_LOGE(TAG, "rename %s -> %s failed after remove dst: %s",
                 tmp, path, strerror(errno));
        return ESP_FAIL;   /* 同上：保留 tmp */
    }
    return ESP_OK;
}

/* 启动恢复：上次原子写在 rename 前被打断时，tmp 里才是最新完整正文。
   只在正式文件缺失时补回；正式文件还在就丢弃 tmp，绝不用可能写了一半的
   tmp 盖掉好文件（fsync 完成前掉电的 tmp 是残缺的）。 */
static void recover_tmp_files(void)
{
    /* 索引（SPIFFS） */
    char itmp[40];
    atomic_tmp_path(IDX_PATH, itmp, sizeof(itmp));
    if (access(IDX_PATH, F_OK) != 0 && access(itmp, F_OK) == 0) {
        if (rename(itmp, IDX_PATH) == 0)
            ESP_LOGW(TAG, "recovered index from %s", itmp);
    }

    /* 正文（SD）：扫 t<id>.tmp */
    if (!s_sd_ready) return;
    DIR *d = opendir(SD_DOC_DIR);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        const char *n = e->d_name;
        if (n[0] != 't') continue;
        char *endp = NULL;
        unsigned long id = strtoul(n + 1, &endp, 10);
        if (endp == NULL || strcmp(endp, ".tmp") != 0 || id == 0) continue;

        char path[64], tmp[72];
        doc_path((uint32_t)id, path, sizeof(path));
        doc_tmp_path((uint32_t)id, tmp, sizeof(tmp));
        if (access(path, F_OK) != 0) {
            if (rename(tmp, path) == 0)
                ESP_LOGW(TAG, "recovered body %s", path);
        } else {
            remove(tmp);
        }
    }
    closedir(d);
}

/* [D539/D540] SPIFFS 挂载安全阀。以前 format_if_mount_failed 恒为 true：只要掉电把
   文件系统写坏、下次开机挂载失败，就会把整块 8MB 格式化，文稿索引一次全灭。

   D539 第一版想用「分区首 4 字节 == SPIFFS 魔数 0x20140529」判有没有文件系统，
   上机实测失败：有效分区首 4 字节是 00 00 00 00，SPIFFS 的魔数根本不在分区起点，
   于是判定恒为「无签名」→ format_if_mount_failed 恒为 true → 保护完全空转。

   D540 改成不猜内部结构、只看「是不是一片擦干净的空白」：
   SPIFFS 从未格式化的分区整片 0xFF，第一个文件的 lookup 页也必然从 block 0 起始分配，
   所以读首 1KB 判全 0xFF 就足以区分「从未初始化」和「有过数据」。
   另外查过 IDF v5.4.4 components/spiffs/esp_spiffs.c:270，格式化**只**由
   format_if_mount_failed 控制，没有 NOT_A_FS 自动格式化的旁路，所以恒设 false 是安全的。 */
static const esp_partition_t *storage_part(void)
{
    return esp_partition_find_first(ESP_PARTITION_TYPE_DATA,
                                    ESP_PARTITION_SUBTYPE_DATA_SPIFFS, "storage");
}

static bool storage_is_blank(void)
{
    const esp_partition_t *p = storage_part();
    if (!p)
        return false;
    /* D542：探针改成按需申请。这块只在挂载失败时才用到，没必要常驻 1 KB 内部 RAM。
       必须 internal —— 读 flash 时 cache 关闭，PSRAM 缓冲会崩。 */
    uint8_t *buf = (uint8_t *)heap_caps_malloc(1024, MALLOC_CAP_INTERNAL);
    if (!buf)
        return false;   /* 申请不到就按「不空白」处理：宁可拒绝格式化 */
    bool blank = true;
    if (esp_partition_read(p, 0, buf, 1024) != ESP_OK) {
        blank = false;
    } else {
        for (size_t i = 0; i < 1024; i++)
            if (buf[i] != 0xFF) { blank = false; break; }
    }
    heap_caps_free(buf);
    return blank;
}

static esp_err_t mount_storage(void)
{
    if (s_mounted)
        return ESP_OK;

    esp_vfs_spiffs_conf_t conf = {
        .base_path              = "/spiffs",
        .partition_label        = "storage",
        .max_files              = 5,
        .format_if_mount_failed = false,   /* 任何情况下都不许库自己动手格式化 */
    };

    esp_err_t ret = esp_vfs_spiffs_register(&conf);
    if (ret == ESP_OK) {
        s_mounted = true;
        ESP_LOGI(TAG, "SPIFFS mounted");
        return ESP_OK;
    }

    /* 挂不上：只有「整片空白」才认定是全新分区，显式格式化一次；否则报错不挂，
       分区原样留着，可事后串口 dump 0x802000 抢救。 */
    ESP_LOGE(TAG, "SPIFFS mount failed: %s", esp_err_to_name(ret));
    if (!storage_is_blank()) {
        ESP_LOGE(TAG, "分区有数据，拒绝自动格式化（文稿保护）；如需重建请手动 esp_spiffs_format");
        return ret;
    }
    ESP_LOGW(TAG, "分区全 0xFF，视为全新分区，显式格式化一次");
    esp_err_t ferr = esp_spiffs_format("storage");
    if (ferr != ESP_OK) {
        ESP_LOGE(TAG, "format failed: %s", esp_err_to_name(ferr));
        return ferr;
    }
    ret = esp_vfs_spiffs_register(&conf);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "remount after format failed: %s", esp_err_to_name(ret));
        return ret;
    }
    s_mounted = true;
    ESP_LOGI(TAG, "SPIFFS mounted (formatted)");
    return ESP_OK;
}

/* 确保 SD 正文目录存在；SD 未挂载/建目录失败返回错误。 */
static esp_err_t ensure_doc_dir(void)
{
    DIR *d = opendir(SD_DOC_DIR);
    if (d) { closedir(d); return ESP_OK; }
    if (mkdir(SD_DOC_DIR, 0777) != 0) {
        ESP_LOGW(TAG, "mkdir %s failed (SD mounted?)", SD_DOC_DIR);
        return ESP_FAIL;
    }
    return ESP_OK;
}

/* 去掉行尾 \r \n，返回剩余长度。 */
static int chomp(char *line)
{
    int ll = (int)strlen(line);
    while (ll > 0 && (line[ll - 1] == '\n' || line[ll - 1] == '\r'))
        line[--ll] = '\0';
    return ll;
}

/* 单码位流式编码为 UTF-8 写入文件（正文段内不按行缓冲，避免长段截断）。 */
static void fwrite_cp_utf8(FILE *f, uint32_t c)
{
    unsigned char b[4];
    int n;
    if (c < 0x80) { b[0] = (unsigned char)c; n = 1; }
    else if (c < 0x800) {
        b[0] = (unsigned char)(0xC0 | (c >> 6));
        b[1] = (unsigned char)(0x80 | (c & 0x3F)); n = 2;
    } else {
        b[0] = (unsigned char)(0xE0 | (c >> 12));
        b[1] = (unsigned char)(0x80 | ((c >> 6) & 0x3F));
        b[2] = (unsigned char)(0x80 | (c & 0x3F)); n = 3;
    }
    fwrite(b, 1, n, f);
}

/* 把编辑器正文写入 SD 正文文件：标题行 + 扁平正文（段落分隔写 \n）。 */
static esp_err_t write_doc_file(uint32_t id, const editor_t *ed)
{
    if (!s_sd_ready)
        return ESP_ERR_INVALID_STATE;

    char path[64], tmp[72];
    doc_path(id, path, sizeof(path));
    doc_tmp_path(id, tmp, sizeof(tmp));
    FILE *f = fopen(tmp, "wb");
    if (!f) {
        ESP_LOGE(TAG, "open %s for write failed: %s", tmp, strerror(errno));
        return ESP_FAIL;
    }

    /* 首段为标题：第一个 CP_NL 之前；正文从其后开始。 */
    int te = editor_title_end(ed);
    int body = (te < ed->len) ? te + 1 : te;

    char line[DOC_TITLE_CP * 3 + 1];
    cp_to_utf8(ed->buf, te, line, sizeof(line));
    fputs(line, f);
    fputc('\n', f);

    /* 正文扁平串：CP_NL 落为换行，其余码位流式编码。 */
    for (int i = body; i < ed->len; i++) {
        uint32_t c = ed->buf[i];
        if (c == CP_NL) fputc('\n', f);
        else             fwrite_cp_utf8(f, c);
    }
    fputc('\n', f);

    return atomic_commit(f, path, tmp);
}

/* 从 SD 正文文件读回编辑器：首行标题段，其余为扁平正文流（\n 还原为 CP_NL）。
 * 旧稿每行一个换行，读回时行间插 NL，按“连续非空行降级为段”的既定口径兼容。 */
static bool read_doc_file(uint32_t id, editor_t *ed)
{
    if (!s_sd_ready)
        return false;

    char path[64];
    doc_path(id, path, sizeof(path));
    FILE *f = fopen(path, "rb");
    if (!f) {
        ESP_LOGW(TAG, "body file missing: %s", path);
        return false;
    }

    editor_init(ed);

    uint32_t title_cp[DOC_TITLE_CP];
    int  tlen = 0;
    bool first_line = true;
    int  ch;
    while ((ch = fgetc(f)) != EOF) {
        if (ch == '\r') continue;
        if (ch == '\n') {
            if (first_line) { first_line = false; continue; }
            if (ed->len < ED_BUF_CP) ed->buf[ed->len++] = CP_NL;
            continue;
        }

        uint8_t b = (uint8_t)ch;
        uint32_t c; int need;
        if (b < 0x80)               { c = b;          need = 0; }
        else if ((b & 0xE0) == 0xC0){ c = b & 0x1F;  need = 1; }
        else if ((b & 0xF0) == 0xE0){ c = b & 0x0F;  need = 2; }
        else                        { c = b & 0x07;  need = 3; }
        for (int k = 0; k < need; k++) {
            int c2 = fgetc(f);
            if (c2 == EOF) break;
            c = (c << 6) | (c2 & 0x3F);
        }

        if (first_line) {
            if (tlen < DOC_TITLE_CP) title_cp[tlen++] = c;
        } else {
            if (ed->len < ED_BUF_CP) ed->buf[ed->len++] = c;
        }
    }

    /* 去掉正文末尾多余的段落分隔符。 */
    while (ed->len > 0 && ed->buf[ed->len - 1] == CP_NL) ed->len--;

    /* 把标题段拼回扁平串开头：标题码位 + CP_NL + 正文。 */
    int body_len = ed->len;
    if (body_len == 0 && tlen == 0) {
        ed->len = 0;
    } else if (body_len == 0) {
        /* 仅标题：不带末尾分隔符。 */
        memcpy(ed->buf, title_cp, tlen * sizeof(uint32_t));
        ed->len = tlen;
    } else {
        int head = tlen + 1;   /* 标题码位 + 一个分隔 NL（标题可空） */
        if (head + body_len > ED_BUF_CP) body_len = ED_BUF_CP - head;
        memmove(ed->buf + head, ed->buf, body_len * sizeof(uint32_t));
        memcpy(ed->buf, title_cp, tlen * sizeof(uint32_t));
        ed->buf[tlen] = CP_NL;
        ed->len = head + body_len;
    }

    fclose(f);
    return true;
}

/* ── 对外接口 ──────────────────────────────────────────────────────────────── */

int doc_store_count(void)
{
    return s_count;
}

const doc_meta_t *doc_store_get(int idx)
{
    if (idx < 0 || idx >= s_count)
        return NULL;
    return &s_docs[idx];
}

/* 该文稿时间戳是否落在指定日（day<=0 全部）。旧占位稿仅在全部视图显示。 */
static bool doc_day_matches(uint32_t ts, int year, int month, int day)
{
    if (ts < TIME_SYNC_VALID_AFTER)
        return day <= 0;
    struct tm tm;
    time_t t = (time_t)ts;
    localtime_r(&t, &tm);
    if (day <= 0) return true;
    return (tm.tm_year + 1900 == year && tm.tm_mon + 1 == month && tm.tm_mday == day);
}

/* year/month<=0 时回退本机当前年月；返回是否拿到可信本机时间。 */
static void resolve_ym(int year, int month, int *cy, int *cm)
{
    *cy = year;
    *cm = month;
    struct tm now;
    if ((*cy <= 0 || *cm <= 0) && time_sync_local_tm(&now)) {
        *cy = now.tm_year + 1900;
        *cm = now.tm_mon + 1;
    }
}

int doc_store_filtered_count(int year, int month, int day)
{
    int cy, cm;
    resolve_ym(year, month, &cy, &cm);
    int n = 0;
    for (int i = 0; i < s_count; i++)
        if (doc_day_matches(s_docs[i].mtime, cy, cm, day)) n++;
    return n;
}

int doc_store_filtered_idx(int year, int month, int day, int k)
{
    int cy, cm;
    resolve_ym(year, month, &cy, &cm);
    int n = 0;
    for (int i = 0; i < s_count; i++) {
        if (doc_day_matches(s_docs[i].mtime, cy, cm, day)) {
            if (n == k) return i;
            n++;
        }
    }
    return -1;
}

int doc_store_new(void)
{
    if (s_count >= DOC_INDEX_MAX) {
        ESP_LOGW(TAG, "doc index full (%d)", DOC_INDEX_MAX);
        return -1;
    }
    doc_meta_t *d = &s_docs[s_count];
    memset(d, 0, sizeof(*d));
    d->id     = s_next_id++;
    d->empty  = true;
    uint32_t now = time_sync_now();
    d->ctime  = now ? now : d->id;
    d->mtime  = d->ctime;
    fill_default_title(d);
    s_count++;
    return s_count - 1;
}

int doc_store_save_current(const editor_t *ed, int cur_doc)
{
    int idx;
    if (cur_doc < 0 || cur_doc >= s_count) {
        idx = doc_store_new();
        if (idx < 0)
            return -1;
    } else {
        idx = cur_doc;
    }

    doc_meta_t *d = &s_docs[idx];

    // 标题 = 扁平串首段（第一个 CP_NL 之前）。
    int tlen = editor_title_end(ed);
    if (tlen > DOC_TITLE_CP) tlen = DOC_TITLE_CP;
    memcpy(d->title, ed->buf, tlen * sizeof(uint32_t));
    d->title_len = tlen;

    // 正文先落 SD 文件；失败则新建条目回滚，避免只挂索引没正文。
    if (write_doc_file(d->id, ed) != ESP_OK) {
        if (cur_doc < 0 || cur_doc >= s_count) {
            s_count--;
            memset(&s_docs[s_count], 0, sizeof(doc_meta_t));
        }
        return -1;
    }

    d->empty = false;
    uint32_t now = time_sync_now();
    if (d->ctime < TIME_SYNC_VALID_AFTER)
        d->ctime = now ? now : d->id;      // 新稿/旧占位：补创建时间
    /* D542：这里原来写的是 s_next_id++，未对时（离线保存）每存一次都会白白推进
       文档 ID 分配器，导致 id 跳号。和上一行 ctime 一样用 id 本身作占位即可。 */
    d->mtime = now ? now : d->id;
    if (d->title_len == 0)
        fill_default_title(d);

    if (doc_store_flush() != ESP_OK)
        return -1;
    ESP_LOGI(TAG, "saved doc #%d (id %" PRIu32 ")", idx, d->id);
    return idx;
}

bool doc_store_load(int idx, editor_t *ed)
{
    if (idx < 0 || idx >= s_count)
        return false;
    const doc_meta_t *d = &s_docs[idx];
    if (!read_doc_file(d->id, ed))
        return false;
    return true;
}

bool doc_store_delete(int idx)
{
    if (idx < 0 || idx >= s_count)
        return false;

    char path[64];
    doc_path(s_docs[idx].id, path, sizeof(path));
    if (remove(path) != 0)
        ESP_LOGW(TAG, "remove body file failed: %s", path);

    for (int i = idx; i < s_count - 1; i++)
        s_docs[i] = s_docs[i + 1];
    s_count--;
    memset(&s_docs[s_count], 0, sizeof(doc_meta_t));

    if (doc_store_flush() != ESP_OK)
        return false;
    ESP_LOGI(TAG, "deleted doc #%d", idx);
    return true;
}

/* 导出为 UTF-8 纯文本：从 SD 文件读回，标题行 + 正文各行（跳过全空行）。 */
int doc_store_export_utf8(int idx, char *out, int out_len)
{
    if (out == NULL || out_len <= 0) return -1;
    const doc_meta_t *d = doc_store_get(idx);
    if (!d) { out[0] = '\0'; return -1; }
    if (!s_sd_ready) { out[0] = '\0'; return -1; }

    char path[64];
    doc_path(d->id, path, sizeof(path));
    FILE *f = fopen(path, "rb");
    if (!f) {
        ESP_LOGW(TAG, "export: body file missing: %s", path);
        out[0] = '\0';
        return -1;
    }

    int  o = 0;
    char line[512];
    int  row = 0;
    while (fgets(line, sizeof(line), f)) {
        int ll = chomp(line);
        if (row > 0 && ll == 0) { row++; continue; }   // 正文空行跳过
        if (o + ll + 1 >= out_len) break;
        memcpy(out + o, line, ll);
        o += ll;
        out[o++] = '\n';
        row++;
    }
    fclose(f);
    out[o] = '\0';
    return o;
}

/* ── 内置长篇样本文稿（QR 长文分页验证用；标题查重，不重复注入） ─────────── */

static const char *SAMPLE_TITLE = "测试长文";

static const char *SAMPLE_BODY[] = {
    "这是一篇测试二维码长文导出的样本文字。文稿较长时会自动分成多张二维码。",
    "手机按片号顺序逐张扫描，即可在手机上拼回完整的全文内容。",
    "分页按字符边界切分，不会把一个汉字从中间断开。每张码装约三百字节。",
    "中文一个字占三字节，因此一张码大约容纳一百个汉字上下。",
    "屏幕左右各有一颗驱动芯片，分管半边画面。横屏一行能放下较多文字。",
    "方向键移动光标，退格删除，回车另起一行，操作和普通打字机一致。",
    "拼音输入法在底部弹出候选词，数字键选中，空格取当前高亮的词。",
    "选中的词组逐字上屏，单字则直接写入正文，随后结束拼音会话。",
    "文稿退出时自动保存，回到文库就能看到按日期和标题排列的条目。",
    "点开旧稿可以接着修改，改动退出后同样存回原来的位置。",
    "墨水屏刷新偏慢，局部刷新只更新变化的区域，攒够次数再清一次残影。",
    "日常书写不会被频繁的全屏闪烁打断，阅读体验更接近纸张。",
    "蓝牙键盘开机自动回连已保存设备，有线键盘也可以即插即用。",
    "按键事件进入队列，由页面状态机按当前所在的页面进行解释。",
    "文库左侧显示文稿名，右侧是占位日历。标题过长会按宽度截断。",
    "删除条目需要二次确认，避免误触把还需要的稿子清掉。",
    "导出支持二维码方式，WiFi 传输框架尚未落实，后续再单独接入。",
    "设备端不再保留文本导出，需要拷贝时直接拔卡读取闪存即可。",
    "这一段继续补足篇幅，验证跨页后第二张第三张码内容是否首尾衔接。",
    "检查片号是否连续，有没有缺行、重复段落，或者汉字被切断。",
    "写作时先理清要记录的要点，再落到字上，保持思路连贯。",
    "样本到此结束。在文库看到这一篇，说明种子文稿注入成功。",
};
#define SAMPLE_LINES (sizeof(SAMPLE_BODY) / sizeof(SAMPLE_BODY[0]))

int doc_store_seed_sample(void)
{
    if (!s_mounted) return -1;

    char t[DOC_TITLE_CP * 3 + 1];
    for (int i = 0; i < s_count; i++) {
        cp_to_utf8(s_docs[i].title, s_docs[i].title_len, t, sizeof(t));
        if (strcmp(t, SAMPLE_TITLE) == 0) return i;   // 已注入过，跳过避免反复写盘
    }
    if (s_count >= DOC_INDEX_MAX) return -1;

    doc_meta_t *d = &s_docs[s_count];
    memset(d, 0, sizeof(*d));
    d->title_len = utf8_to_cp(SAMPLE_TITLE, d->title, DOC_TITLE_CP);
    d->id     = s_next_id++;
    uint32_t now = time_sync_now();
    d->ctime  = now ? now : d->id;
    d->mtime  = d->ctime;
    d->empty  = false;

    /* 样本正文写 SD 文件；SD 不可用时仅挂索引，打开/导出会在缺文件时提示。 */
    if (s_sd_ready) {
        char path[64], tmp[72];
        doc_path(d->id, path, sizeof(path));
        doc_tmp_path(d->id, tmp, sizeof(tmp));
        FILE *f = fopen(tmp, "wb");
        if (f) {
            fputs(SAMPLE_TITLE, f);
            fputc('\n', f);
            for (int l = 0; l < SAMPLE_LINES; l++) {
                fputs(SAMPLE_BODY[l], f);
                fputc('\n', f);
            }
            atomic_commit(f, path, tmp);
        } else {
            ESP_LOGW(TAG, "sample body write failed: %s", tmp);
        }
    }

    s_count++;
    if (doc_store_flush() != ESP_OK) {
        s_count--;
        ESP_LOGW(TAG, "seed sample flush failed");
        return -1;
    }
    ESP_LOGI(TAG, "seed sample doc #%d", s_count - 1);
    return s_count - 1;
}

/* 对时有效后，把仍是序号占位的旧稿时间戳补成当前时间并刷新索引（归入今天）。 */
void doc_store_archive_legacy_time(void)
{
    uint32_t now = time_sync_now();
    if (!now) return;

    bool changed = false;
    for (int i = 0; i < s_count; i++) {
        if (s_docs[i].ctime < TIME_SYNC_VALID_AFTER) s_docs[i].ctime = now;
        if (s_docs[i].mtime < TIME_SYNC_VALID_AFTER) {
            s_docs[i].mtime = now;
            changed = true;
        }
    }
    if (changed) {
        if (doc_store_flush() == ESP_OK)
            ESP_LOGI(TAG, "archived legacy docs to today");
        else
            ESP_LOGW(TAG, "archive legacy flush failed");
    }
}

/* 文库显示名：日期前缀 + 标题（直接拼接，无分隔符）；标题为空时内部已存“文稿”。 */
void doc_store_display_name(int idx, char *out, int out_len)
{
    if (out_len > 0) out[0] = '\0';
    const doc_meta_t *d = doc_store_get(idx);
    if (!d) return;

    char prefix[9];
    date_prefix(d->mtime, prefix, sizeof(prefix));
    char title[DOC_TITLE_CP * 3 + 1];
    cp_to_utf8(d->title, d->title_len, title, sizeof(title));
    snprintf(out, out_len, "%s%s", prefix, title);
}

esp_err_t doc_store_flush(void)
{
    if (!s_mounted)
        return ESP_ERR_INVALID_STATE;

    char tmp[40];
    atomic_tmp_path(IDX_PATH, tmp, sizeof(tmp));
    FILE *f = fopen(tmp, "wb");
    if (!f) {
        ESP_LOGE(TAG, "open %s for write failed", tmp);
        return ESP_FAIL;
    }

    uint32_t hdr[3] = { IDX_MAGIC, (uint32_t)s_count, s_next_id };
    size_t wr = fwrite(hdr, sizeof(hdr), 1, f);
    for (int i = 0; i < s_count; i++)
        wr += fwrite(&s_docs[i], sizeof(doc_meta_t), 1, f);

    if (wr != 1 + (size_t)s_count) {
        fclose(f);
        remove(tmp);
        ESP_LOGE(TAG, "index write incomplete");
        return ESP_FAIL;
    }
    return atomic_commit(f, IDX_PATH, tmp);
}

/* D541：索引丢了（首次烧录、SPIFFS 被格式化、magic 校验失败）时不能把 next_id 留在 1。
   正文在 SD 上，doc_1.txt 往往还在，next_id=1 会让下一次保存直接覆盖它。
   这里扫 /sdcard/docs/ 的 doc_<id>.txt 与 t<id>.tmp，取最大 id + 1。 */
static void scan_next_id_from_sd(void)
{
    if (!s_sd_ready) return;
    DIR *d = opendir(SD_DOC_DIR);
    if (!d) return;
    uint32_t max_id = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        const char *n = e->d_name;
        const char *digits = NULL;
        if (strncmp(n, "doc_", 4) == 0)      digits = n + 4;
        else if (n[0] == 't')                digits = n + 1;
        else continue;
        if (!isdigit((unsigned char)digits[0])) continue;
        unsigned long id = strtoul(digits, NULL, 10);
        if (id > max_id && id < 1000000UL) max_id = (uint32_t)id;
    }
    closedir(d);
    if (max_id > 0) {
        s_next_id = max_id + 1;
        ESP_LOGW(TAG, "index missing/corrupt: scanned SD, next_id -> %" PRIu32, s_next_id);
    }
}

esp_err_t doc_store_load_all(void)
{
    s_count   = 0;
    s_next_id = 1;

    esp_err_t ret = mount_storage();
    if (ret != ESP_OK)
        return ret;

    /* 确保 SD 正文目录；SD 未挂则索引仍可用，打开/导出在缺文件时失败。 */
    s_sd_ready = (ensure_doc_dir() == ESP_OK);

    /* 旧版单文件存档按口径不迁移，直接清理释放 SPIFFS 空间。 */
    remove(LEGACY_PATH);

    /* 上次原子写被打断（rename 前掉电 / 目标已存在导致改名失败）时补回 tmp。 */
    recover_tmp_files();

    FILE *f = fopen(IDX_PATH, "rb");
    if (!f) {
        ESP_LOGI(TAG, "no stored index, start empty (sd=%d)", s_sd_ready);
        scan_next_id_from_sd();   /* D541：别让 next_id=1 覆盖 SD 上已有的 doc_1.txt */
        return ESP_OK;
    }

    uint32_t hdr[3];
    size_t rd = fread(hdr, sizeof(hdr), 1, f);
    if (rd != 1 || hdr[0] != IDX_MAGIC) {
        ESP_LOGW(TAG, "index corrupt, start empty");
        fclose(f);
        scan_next_id_from_sd();   /* D541：同上 */
        return ESP_OK;
    }

    int cnt = (int)hdr[1];
    if (cnt > DOC_INDEX_MAX)
        cnt = DOC_INDEX_MAX;
    for (int i = 0; i < cnt; i++) {
        if (fread(&s_docs[i], sizeof(doc_meta_t), 1, f) != 1)
            break;
        s_count++;
    }
    s_next_id = hdr[2] ? hdr[2] : (uint32_t)s_count + 1;
    fclose(f);

    ESP_LOGI(TAG, "loaded %d doc index(es), next_id %" PRIu32 ", sd=%d",
             s_count, s_next_id, s_sd_ready);
    return ESP_OK;
}
