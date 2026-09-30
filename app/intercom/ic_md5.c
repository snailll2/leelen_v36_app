/*
 * ic_md5.c - MD5(RFC 1321)最小实现,供 RTSP Digest 认证使用
 *
 * 主机自测(测试向量):
 *   ic_md5_hex("")            == d41d8cd98f00b204e9800998ecf8427e
 *   ic_md5_hex("abc")         == 900150983cd24fb0d6963f7d28e17f72
 *   ic_md5_hex("message digest") == f96b697d7cb7938d525a2f31aaf161d0
 */
#include "ic_md5.h"

#include <string.h>

typedef struct {
    unsigned int  state[4];
    unsigned int  count[2];        /* 位数(低/高) */
    unsigned char buf[64];
} md5_ctx;

#define F(x, y, z) (((x) & (y)) | ((~x) & (z)))
#define G(x, y, z) (((x) & (z)) | ((y) & (~z)))
#define H(x, y, z) ((x) ^ (y) ^ (z))
#define I(x, y, z) ((y) ^ ((x) | (~z)))
#define ROTL(v, n) (((v) << (n)) | ((v) >> (32 - (n))))

#define STEP(f, a, b, c, d, x, t, s) \
    (a) += f((b), (c), (d)) + (x) + (t); \
    (a) = ROTL((a), (s)); \
    (a) += (b);

static void md5_transform(unsigned int state[4], const unsigned char block[64])
{
    unsigned int a = state[0], b = state[1], c = state[2], d = state[3];
    unsigned int x[16];

    for (int i = 0; i < 16; i++) {
        x[i] = (unsigned int)block[i * 4]
             | ((unsigned int)block[i * 4 + 1] << 8)
             | ((unsigned int)block[i * 4 + 2] << 16)
             | ((unsigned int)block[i * 4 + 3] << 24);
    }

    /* Round 1 */
    STEP(F, a, b, c, d, x[0],  0xd76aa478, 7)
    STEP(F, d, a, b, c, x[1],  0xe8c7b756, 12)
    STEP(F, c, d, a, b, x[2],  0x242070db, 17)
    STEP(F, b, c, d, a, x[3],  0xc1bdceee, 22)
    STEP(F, a, b, c, d, x[4],  0xf57c0faf, 7)
    STEP(F, d, a, b, c, x[5],  0x4787c62a, 12)
    STEP(F, c, d, a, b, x[6],  0xa8304613, 17)
    STEP(F, b, c, d, a, x[7],  0xfd469501, 22)
    STEP(F, a, b, c, d, x[8],  0x698098d8, 7)
    STEP(F, d, a, b, c, x[9],  0x8b44f7af, 12)
    STEP(F, c, d, a, b, x[10], 0xffff5bb1, 17)
    STEP(F, b, c, d, a, x[11], 0x895cd7be, 22)
    STEP(F, a, b, c, d, x[12], 0x6b901122, 7)
    STEP(F, d, a, b, c, x[13], 0xfd987193, 12)
    STEP(F, c, d, a, b, x[14], 0xa679438e, 17)
    STEP(F, b, c, d, a, x[15], 0x49b40821, 22)

    /* Round 2 */
    STEP(G, a, b, c, d, x[1],  0xf61e2562, 5)
    STEP(G, d, a, b, c, x[6],  0xc040b340, 9)
    STEP(G, c, d, a, b, x[11], 0x265e5a51, 14)
    STEP(G, b, c, d, a, x[0],  0xe9b6c7aa, 20)
    STEP(G, a, b, c, d, x[5],  0xd62f105d, 5)
    STEP(G, d, a, b, c, x[10], 0x02441453, 9)
    STEP(G, c, d, a, b, x[15], 0xd8a1e681, 14)
    STEP(G, b, c, d, a, x[4],  0xe7d3fbc8, 20)
    STEP(G, a, b, c, d, x[9],  0x21e1cde6, 5)
    STEP(G, d, a, b, c, x[14], 0xc33707d6, 9)
    STEP(G, c, d, a, b, x[3],  0xf4d50d87, 14)
    STEP(G, b, c, d, a, x[8],  0x455a14ed, 20)
    STEP(G, a, b, c, d, x[13], 0xa9e3e905, 5)
    STEP(G, d, a, b, c, x[2],  0xfcefa3f8, 9)
    STEP(G, c, d, a, b, x[7],  0x676f02d9, 14)
    STEP(G, b, c, d, a, x[12], 0x8d2a4c8a, 20)

    /* Round 3 */
    STEP(H, a, b, c, d, x[5],  0xfffa3942, 4)
    STEP(H, d, a, b, c, x[8],  0x8771f681, 11)
    STEP(H, c, d, a, b, x[11], 0x6d9d6122, 16)
    STEP(H, b, c, d, a, x[14], 0xfde5380c, 23)
    STEP(H, a, b, c, d, x[1],  0xa4beea44, 4)
    STEP(H, d, a, b, c, x[4],  0x4bdecfa9, 11)
    STEP(H, c, d, a, b, x[7],  0xf6bb4b60, 16)
    STEP(H, b, c, d, a, x[10], 0xbebfbc70, 23)
    STEP(H, a, b, c, d, x[13], 0x289b7ec6, 4)
    STEP(H, d, a, b, c, x[0],  0xeaa127fa, 11)
    STEP(H, c, d, a, b, x[3],  0xd4ef3085, 16)
    STEP(H, b, c, d, a, x[6],  0x04881d05, 23)
    STEP(H, a, b, c, d, x[9],  0xd9d4d039, 4)
    STEP(H, d, a, b, c, x[12], 0xe6db99e5, 11)
    STEP(H, c, d, a, b, x[15], 0x1fa27cf8, 16)
    STEP(H, b, c, d, a, x[2],  0xc4ac5665, 23)

    /* Round 4 */
    STEP(I, a, b, c, d, x[0],  0xf4292244, 6)
    STEP(I, d, a, b, c, x[7],  0x432aff97, 10)
    STEP(I, c, d, a, b, x[14], 0xab9423a7, 15)
    STEP(I, b, c, d, a, x[5],  0xfc93a039, 21)
    STEP(I, a, b, c, d, x[12], 0x655b59c3, 6)
    STEP(I, d, a, b, c, x[3],  0x8f0ccc92, 10)
    STEP(I, c, d, a, b, x[10], 0xffeff47d, 15)
    STEP(I, b, c, d, a, x[1],  0x85845dd1, 21)
    STEP(I, a, b, c, d, x[8],  0x6fa87e4f, 6)
    STEP(I, d, a, b, c, x[15], 0xfe2ce6e0, 10)
    STEP(I, c, d, a, b, x[6],  0xa3014314, 15)
    STEP(I, b, c, d, a, x[13], 0x4e0811a1, 21)
    STEP(I, a, b, c, d, x[4],  0xf7537e82, 6)
    STEP(I, d, a, b, c, x[11], 0xbd3af235, 10)
    STEP(I, c, d, a, b, x[2],  0x2ad7d2bb, 15)
    STEP(I, b, c, d, a, x[9],  0xeb86d391, 21)

    state[0] += a; state[1] += b; state[2] += c; state[3] += d;
}

static void md5_init(md5_ctx * ctx)
{
    ctx->count[0] = ctx->count[1] = 0;
    ctx->state[0] = 0x67452301;
    ctx->state[1] = 0xefcdab89;
    ctx->state[2] = 0x98badcfe;
    ctx->state[3] = 0x10325476;
}

static void md5_update(md5_ctx * ctx, const unsigned char * data, unsigned int len)
{
    unsigned int idx = (ctx->count[0] >> 3) & 0x3F;
    unsigned int part;

    if ((ctx->count[0] += (len << 3)) < (len << 3))
        ctx->count[1]++;
    ctx->count[1] += (len >> 29);

    part = 64 - idx;
    unsigned int i = 0;
    if (len >= part) {
        memcpy(&ctx->buf[idx], data, part);
        md5_transform(ctx->state, ctx->buf);
        for (i = part; i + 63 < len; i += 64)
            md5_transform(ctx->state, &data[i]);
        idx = 0;
    }
    memcpy(&ctx->buf[idx], &data[i], len - i);
}

static void md5_final(md5_ctx * ctx, unsigned char out[16])
{
    static const unsigned char pad[64] = { 0x80 };
    unsigned char bits[8];
    unsigned int  idx = (ctx->count[0] >> 3) & 0x3F;
    unsigned int  padlen = (idx < 56) ? (56 - idx) : (120 - idx);

    for (int i = 0; i < 8; i++)
        bits[i] = (unsigned char)((ctx->count[i >> 2] >> ((i & 3) * 8)) & 0xFF);

    md5_update(ctx, pad, padlen);
    md5_update(ctx, bits, 8);

    for (int i = 0; i < 16; i++)
        out[i] = (unsigned char)((ctx->state[i >> 2] >> ((i & 3) * 8)) & 0xFF);
}

void ic_md5(const unsigned char * data, unsigned int len, unsigned char out[16])
{
    md5_ctx ctx;
    md5_init(&ctx);
    if (data && len) md5_update(&ctx, data, len);
    md5_final(&ctx, out);
}

void ic_md5_hex(const unsigned char * data, unsigned int len, char * out33)
{
    static const char hex[] = "0123456789abcdef";
    unsigned char d[16];
    ic_md5(data, len, d);
    for (int i = 0; i < 16; i++) {
        out33[i * 2]     = hex[d[i] >> 4];
        out33[i * 2 + 1] = hex[d[i] & 0x0F];
    }
    out33[32] = '\0';
}

void ic_md5_hex_str(const char * s, char * out33)
{
    ic_md5_hex((const unsigned char *)s, (unsigned int)(s ? strlen(s) : 0), out33);
}