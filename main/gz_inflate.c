/* 极简 gzip 解压（一次性内存解压）。实现见 gz_inflate.h 的头注释。
   已用 gcc 在 host 上对 18 组样本 + 真实和风响应（含 FEXTRA/FNAME 头）逐字节比对通过。
   结构参考 zlib 作者 Mark Adler 的 puff.c（教学实现），改写为定长数组、无 malloc。 */

#include "gz_inflate.h"
#include <string.h>

typedef struct {
    const uint8_t *in;
    int inlen;
    int inpos;
    uint32_t bitbuf;
    int bitcnt;
} gz_br_t;

typedef struct {
    int16_t count[16];
    int16_t symbol[288];
} gz_huff_t;

/* LSB 在前取 need(<=16) 位；输入不够返回 -1 */
static int gz_bits(gz_br_t *b, int need)
{
    while (b->bitcnt < need) {
        if (b->inpos >= b->inlen) return -1;
        b->bitbuf |= (uint32_t)b->in[b->inpos++] << b->bitcnt;
        b->bitcnt += 8;
    }
    int v = (int)(b->bitbuf & ((1u << need) - 1u));
    b->bitbuf >>= need;
    b->bitcnt -= need;
    return v;
}

static int gz_decode(gz_br_t *b, const gz_huff_t *h)
{
    int code = 0, first = 0, index = 0;
    for (int len = 1; len <= 15; len++) {
        int bit = gz_bits(b, 1);
        if (bit < 0) return -1;
        code |= bit;
        int cnt = h->count[len];
        if (code - first < cnt) return h->symbol[index + (code - first)];
        index += cnt;
        first = (first + cnt) << 1;
        code <<= 1;
    }
    return -1;
}

/* 返回 0=完整码，>0=不完整码（仍可解码），<0=非法 */
static int gz_construct(gz_huff_t *h, const uint8_t *len, int n)
{
    for (int i = 0; i < 16; i++) h->count[i] = 0;
    for (int i = 0; i < n; i++) h->count[len[i]]++;
    if (h->count[0] == n) return 0;
    int left = 1;
    for (int l = 1; l <= 15; l++) {
        left <<= 1;
        left -= h->count[l];
        if (left < 0) return -1;
    }
    int16_t offs[16];
    offs[1] = 0;
    for (int l = 1; l < 15; l++) offs[l + 1] = (int16_t)(offs[l] + h->count[l]);
    for (int i = 0; i < n; i++) {
        if (len[i]) h->symbol[offs[len[i]]++] = (int16_t)i;
    }
    return left;
}

static const uint16_t gz_len_base[29] = {
    3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59,
    67, 83, 99, 115, 131, 163, 195, 227, 258,
};
static const uint8_t gz_len_extra[29] = {
    0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0,
};
static const uint16_t gz_dist_base[30] = {
    1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769,
    1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577,
};
static const uint8_t gz_dist_extra[30] = {
    0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13,
};

static int gz_codes(gz_br_t *b, uint8_t *dst, int *out, int cap,
                    const gz_huff_t *lc, const gz_huff_t *dc)
{
    for (;;) {
        int sym = gz_decode(b, lc);
        if (sym < 0) return -1;
        if (sym < 256) {
            if (*out >= cap) return -1;
            dst[(*out)++] = (uint8_t)sym;
        } else if (sym == 256) {
            return 0;
        } else {
            sym -= 257;
            if (sym >= 29) return -1;
            int e = gz_bits(b, gz_len_extra[sym]);
            if (e < 0) return -1;
            int len = gz_len_base[sym] + e;
            int ds = gz_decode(b, dc);
            if (ds < 0 || ds >= 30) return -1;
            int de = gz_bits(b, gz_dist_extra[ds]);
            if (de < 0) return -1;
            int dist = gz_dist_base[ds] + de;
            if (dist > *out) return -1;          /* 回引用越界：不支持跨输出块 */
            if (*out + len > cap) return -1;
            for (int i = 0; i < len; i++, (*out)++) {
                dst[*out] = dst[*out - dist];
            }
        }
    }
}

static int gz_stored(gz_br_t *b, uint8_t *dst, int *out, int cap)
{
    int drop = b->bitcnt & 7;                    /* 对齐到字节边界 */
    if (drop) {
        b->bitbuf >>= drop;
        b->bitcnt -= drop;
    }
    int len = gz_bits(b, 16);
    int nlen = gz_bits(b, 16);
    if (len < 0 || nlen < 0) return -1;
    if ((len ^ 0xFFFF) != nlen) return -1;
    if (*out + len > cap) return -1;
    for (int i = 0; i < len; i++) {
        int c = gz_bits(b, 8);
        if (c < 0) return -1;
        dst[(*out)++] = (uint8_t)c;
    }
    return 0;
}

static int gz_fixed(gz_br_t *b, uint8_t *dst, int *out, int cap)
{
    uint8_t lengths[288 + 30];
    int i = 0;
    for (; i < 144; i++) lengths[i] = 8;
    for (; i < 256; i++) lengths[i] = 9;
    for (; i < 280; i++) lengths[i] = 7;
    for (; i < 288; i++) lengths[i] = 8;
    for (i = 0; i < 30; i++) lengths[288 + i] = 5;
    gz_huff_t lit, dist;
    if (gz_construct(&lit, lengths, 288) < 0) return -1;
    if (gz_construct(&dist, lengths + 288, 30) < 0) return -1;
    return gz_codes(b, dst, out, cap, &lit, &dist);
}

static int gz_dynamic(gz_br_t *b, uint8_t *dst, int *out, int cap)
{
    static const uint8_t order[19] = {
        16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15,
    };
    int nlen = gz_bits(b, 5);
    int ndist = gz_bits(b, 5);
    int ncode = gz_bits(b, 4);
    if (nlen < 0 || ndist < 0 || ncode < 0) return -1;
    nlen += 257;
    ndist += 1;
    ncode += 4;
    if (nlen > 286 || ndist > 30) return -1;

    uint8_t clens[19];
    memset(clens, 0, sizeof(clens));
    for (int i = 0; i < ncode; i++) {
        int v = gz_bits(b, 3);
        if (v < 0) return -1;
        clens[order[i]] = (uint8_t)v;
    }
    gz_huff_t lencode;
    if (gz_construct(&lencode, clens, 19) < 0) return -1;

    uint8_t lengths[286 + 30];
    int idx = 0;
    while (idx < nlen + ndist) {
        int sym = gz_decode(b, &lencode);
        if (sym < 0) return -1;
        if (sym < 16) {
            lengths[idx++] = (uint8_t)sym;
        } else {
            int rep, val = 0;
            if (sym == 16) {
                if (idx == 0) return -1;
                val = lengths[idx - 1];
                int g = gz_bits(b, 2);
                if (g < 0) return -1;
                rep = 3 + g;
            } else if (sym == 17) {
                int g = gz_bits(b, 3);
                if (g < 0) return -1;
                rep = 3 + g;
            } else {
                int g = gz_bits(b, 7);
                if (g < 0) return -1;
                rep = 11 + g;
            }
            if (idx + rep > nlen + ndist) return -1;
            while (rep--) lengths[idx++] = (uint8_t)val;
        }
    }

    gz_huff_t lit, dist;
    if (gz_construct(&lit, lengths, nlen) < 0) return -1;
    if (gz_construct(&dist, lengths + nlen, ndist) < 0) return -1;
    return gz_codes(b, dst, out, cap, &lit, &dist);
}

static int gz_inflate_raw(gz_br_t *b, uint8_t *dst, int cap)
{
    int out = 0;
    int final = 0;
    do {
        final = gz_bits(b, 1);
        int type = gz_bits(b, 2);
        if (final < 0 || type < 0) return -1;
        int rc;
        if (type == 0) rc = gz_stored(b, dst, &out, cap);
        else if (type == 1) rc = gz_fixed(b, dst, &out, cap);
        else if (type == 2) rc = gz_dynamic(b, dst, &out, cap);
        else return -1;
        if (rc != 0) return -1;
    } while (!final);
    return out;
}

int gz_undeflate(const uint8_t *src, int src_len, uint8_t *dst, int dst_cap)
{
    if (src_len < 2) return -1;
    gz_br_t b;
    b.in = src;
    b.inlen = src_len;
    b.inpos = 0;              /* ZIP 条目是裸 deflate，没有 zlib 头 */
    b.bitbuf = 0;
    b.bitcnt = 0;
    return gz_inflate_raw(&b, dst, dst_cap);
}

int gz_unzlib(const uint8_t *src, int src_len, uint8_t *dst, int dst_cap)
{
    if (src_len < 8) return -1;
    int cmf = src[0], flg = src[1];
    if ((cmf & 0x0f) != 8) return -1;            /* 只认 deflate */
    if (((cmf << 8) | flg) % 31 != 0) return -1; /* FCHECK */
    if (flg & 0x20) return -1;                   /* FDICT 未使用 */

    gz_br_t b;
    b.in = src;
    b.inlen = src_len;
    b.inpos = 2;
    b.bitbuf = 0;
    b.bitcnt = 0;
    return gz_inflate_raw(&b, dst, dst_cap);
}

int gz_gunzip(const uint8_t *src, int src_len, uint8_t *dst, int dst_cap)
{
    if (src_len < 18) return -1;
    if (src[0] != 0x1f || src[1] != 0x8b || src[2] != 8) return -1;
    int flg = src[3];
    int p = 10;
    if (flg & 4) {                               /* FEXTRA */
        if (p + 2 > src_len) return -1;
        int xlen = src[p] | (src[p + 1] << 8);
        p += 2 + xlen;
    }
    if (flg & 8) {                               /* FNAME */
        while (p < src_len && src[p]) p++;
        p++;
    }
    if (flg & 16) {                              /* FCOMMENT */
        while (p < src_len && src[p]) p++;
        p++;
    }
    if (flg & 2) p += 2;                         /* FHCRC */
    if (p >= src_len) return -1;

    gz_br_t b;
    b.in = src;
    b.inlen = src_len;
    b.inpos = p;
    b.bitbuf = 0;
    b.bitcnt = 0;
    return gz_inflate_raw(&b, dst, dst_cap);
}