/* ic_scale.c — 等比、分离两趟的面积/线性重采样,见 ic_scale.h 的动机说明。
 *
 * 等比:两轴共用一个缩放比 k = cover ? max(dw/sw, dh/sh) : min(...) (目标/源, 16.16)。
 * 每轴再算"取源图哪一段"的窗口 [w0, w0+wlen)(16.16 源像素):
 *   wlen = dw / k,w0 = (sw - wlen)/2 —— 居中。
 *   cover   → k 取大,wlen <= sw,窗口在图内:两端被裁(铺满不留空);
 *   contain → k 取小,至少一轴 wlen > sw,窗口越界:越界索引钳到边缘像素(外延补边)。
 *
 * 每个输出像素对应窗口上的一个区间(c = w0 + (d+0.5)*k):
 *   区间半宽 = max(k, 1 源像素)/2 —— k>=1(缩小)时覆盖多个源像素,权重=重叠长度
 *   = 面积平均(无锯齿);k<1(放大)时区间恰 1 源像素宽,权重=两侧分数 = 线性插值。
 * 纵向趟把源行按权重累加到一条 strip,横向趟再按权重采样输出;临时内存只留一条 strip。
 */
#include "ic_scale.h"

#include <stdlib.h>
#include <string.h>

#define IC_SCALE_FP     16              /* 定点小数位 */
#define IC_SCALE_ONE    (1 << IC_SCALE_FP)
#define IC_SCALE_MAXTAP 256             /* 单目标像素最多覆盖的源像素数(极端缩小兜底) */

typedef struct { int idx; int w; } ic_tap_t;   /* w: 0..65536(=IC_SCALE_ONE) */

/* c*a/255(四舍五入,无除法:ARMv5 无硬件除法;t<65536 时该式精确) */
static inline unsigned ic_pm(unsigned c, unsigned a)
{
    unsigned t = c * a + 128;
    return (t + (t >> 8)) >> 8;
}

/* 目标像素 d(共 D 个)落在源窗口 [w0, w0+wlen)(16.16)上 → 源像素权重表。
 * 越界索引钳到 [0,S-1](contain 的外延补边)。返回 tap 数;<=0 表示要回退最近邻。 */
static int axis_taps(int d, int D, long long w0, long long wlen, int S, ic_tap_t * tap)
{
    if (wlen <= 0) return -1;
    long long kq   = wlen / D;                              /* 源像素/目标像素,16.16 */
    long long win  = kq > IC_SCALE_ONE ? kq : IC_SCALE_ONE;
    long long cq   = w0 + (long long)d * kq + kq / 2;       /* 中心 = w0 + (d+0.5)*k */
    long long lo   = cq - win / 2;
    long long hi   = lo + win;
    int i0 = (int)(lo >> IC_SCALE_FP);
    int i1 = (int)((hi - 1) >> IC_SCALE_FP);
    if (i1 - i0 + 1 > IC_SCALE_MAXTAP) return -1;

    int n = 0;
    for (int i = i0; i <= i1; i++) {
        long long a = (long long)i << IC_SCALE_FP;
        long long b = a + IC_SCALE_ONE;
        long long s = a > lo ? a : lo;
        long long e = b < hi ? b : hi;
        if (e <= s) continue;
        int wt = (int)((e - s) * IC_SCALE_ONE / win);
        int idx = i < 0 ? 0 : (i >= S ? S - 1 : i);
        if (n > 0 && tap[n - 1].idx == idx) tap[n - 1].w += wt;      /* 钳位后可能重合 */
        else { tap[n].idx = idx; tap[n].w = wt; n++; }
    }
    return n;
}

/* 纵向:src(sw×sh)的窗口行 → 累加缓冲 acc(sw 像素,16.16) */
/* 纵向:src(sw×sh)的窗口行 → 累加缓冲 acc(sw 像素,16.16)。
 * 颜色按 **alpha 预乘**(P = c*a/255)累加,alpha 单独累加 —— 主题 PNG 大面积透明
 * (透明像素 RGB 多为黑),不预乘就会把黑混进边缘,画出黑边。a=255 时 P=c,与
 * 原来的纯平均逐字节相同(不透明图不受影响)。 */
static void vpass(const unsigned char * src, int sw, int sh,
                  int y, int dh, long long w0, long long wlen, int * acc)
{
    ic_tap_t tap[IC_SCALE_MAXTAP];
    int n = axis_taps(y, dh, w0, wlen, sh, tap);
    memset(acc, 0, sizeof(int) * (size_t)sw * 4);
    if (n <= 0) {                                                  /* 兜底:最近邻 */
        int sy = (int)((w0 + ((long long)y * wlen) / dh) >> IC_SCALE_FP);
        if (sy < 0) sy = 0;
        if (sy >= sh) sy = sh - 1;
        const unsigned char * s = src + (size_t)sy * sw * 4;
        for (int x = 0; x < sw; x++) {
            unsigned a = s[x * 4 + 3];
            for (int c = 0; c < 3; c++) acc[x * 4 + c] = ic_pm(s[x * 4 + c], a) << IC_SCALE_FP;
            acc[x * 4 + 3] = (int)a << IC_SCALE_FP;
        }
        return;
    }
    for (int t = 0; t < n; t++) {
        const unsigned char * s = src + (size_t)tap[t].idx * sw * 4;
        int w = tap[t].w;
        for (int x = 0; x < sw; x++) {
            unsigned a = s[x * 4 + 3];
            for (int c = 0; c < 3; c++) acc[x * 4 + c] += ic_pm(s[x * 4 + c], a) * w;
            acc[x * 4 + 3] += (int)a * w;
        }
    }
}

/* 横向:strip 行(sw,已预乘)→ dst(dw)[未预乘 RGBA] */
static void hpass(const unsigned char * tmp, int sw, unsigned char * dst, int dw,
                  long long w0, long long wlen)
{
    ic_tap_t tap[IC_SCALE_MAXTAP];
    for (int d = 0; d < dw; d++) {
        unsigned char * o = dst + (size_t)d * 4;
        int n = axis_taps(d, dw, w0, wlen, sw, tap);
        if (n <= 0) {                                               /* 兜底:最近邻 */
            int sx = (int)((w0 + ((long long)d * wlen) / dw) >> IC_SCALE_FP);
            if (sx < 0) sx = 0;
            if (sx >= sw) sx = sw - 1;
            memcpy(o, tmp + (size_t)sx * 4, 4);
            continue;
        }
        int sumP[3] = {0, 0, 0}, sumA = 0;
        for (int t = 0; t < n; t++) {
            const unsigned char * p = tmp + (size_t)tap[t].idx * 4;
            int w = tap[t].w;
            sumP[0] += (int)p[0] * w;
            sumP[1] += (int)p[1] * w;
            sumP[2] += (int)p[2] * w;
            sumA    += (int)p[3] * w;
        }
        unsigned a = (unsigned)((sumA + (IC_SCALE_ONE / 2)) >> IC_SCALE_FP);
        /* 反预乘:c = 255*Σ(P*w) / Σ(a*w)(透明像素不参与 → 无黑边) */
        for (int c = 0; c < 3; c++) {
            long long num = (long long)sumP[c] * 255 + (sumA >> 1);
            int v = sumA > 0 ? (int)(num / sumA) : 0;
            o[c] = (unsigned char)(v > 255 ? 255 : v);
        }
        o[3] = (unsigned char)(a > 255 ? 255 : a);
    }
}

int ic_scale_rgba(const unsigned char * src, int sw, int sh,
                  unsigned char * dst, int dw, int dh, int cover)
{
    if (!src || !dst || sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return -1;
    if (src == dst) return -1;

    /* 等比缩放比(目标/源,16.16):cover 取大(铺满裁边),contain 取小(整体可见) */
    long long kh = ((long long)dw << IC_SCALE_FP) / sw;
    long long kv = ((long long)dh << IC_SCALE_FP) / sh;
    long long k  = cover ? (kh > kv ? kh : kv) : (kh < kv ? kh : kv);
    if (k <= 0) k = 1;

    /* 每轴取源图的窗口(16.16 源像素),居中 */
    long long wlen_x = ((long long)dw << (2 * IC_SCALE_FP)) / k;
    long long wlen_y = ((long long)dh << (2 * IC_SCALE_FP)) / k;
    long long w0_x = (((long long)sw << IC_SCALE_FP) - wlen_x) / 2;
    long long w0_y = (((long long)sh << IC_SCALE_FP) - wlen_y) / 2;

    int strip_h = 32;
    while (strip_h > 1 && (long long)sw * strip_h * 4 > (1 << 20)) strip_h--;

    int * acc = (int *)malloc(sizeof(int) * (size_t)sw * 4);
    if (!acc) return -1;
    unsigned char * tmp = (unsigned char *)malloc((size_t)sw * strip_h * 4);
    if (!tmp) { free(acc); return -1; }

    for (int y0 = 0; y0 < dh; y0 += strip_h) {
        int rows = dh - y0 < strip_h ? dh - y0 : strip_h;
        for (int r = 0; r < rows; r++) {
            vpass(src, sw, sh, y0 + r, dh, w0_y, wlen_y, acc);
            unsigned char * trow = tmp + (size_t)r * sw * 4;
            for (int i = 0; i < sw * 4; i++) {
                int v = (acc[i] + (IC_SCALE_ONE / 2)) >> IC_SCALE_FP;
                trow[i] = (unsigned char)(v > 255 ? 255 : v);
            }
        }
        for (int r = 0; r < rows; r++)
            hpass(tmp + (size_t)r * sw * 4, sw,
                  dst + (size_t)(y0 + r) * dw * 4, dw, w0_x, wlen_x);
    }
    free(tmp);
    free(acc);
    return 0;
}