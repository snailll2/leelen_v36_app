/*
 * ic_jpeg.c - 软件 JPEG 解码(LVGL 自带 tjpgd R0.03)+ 落点缩放
 *
 * 用途:外部监控摄像头的 MJPEG 帧(HA 相机代理流 / HTTP-MJPEG / RTSP 的 JPEG/90000)
 * 不经过 VPU 硬解 —— 本 BSP 的硬件解码器实测会把内核带崩
 * (见 docs/ARCHITECTURE.md「监控链路与当前缺口」),而 MJPEG 软解在 640x360 量级
 * CPU 可接受,且这正是原厂监视用的载荷。
 *
 * 缩放比选择:解码时用 tjpgd 的 1/2·1/4·1/8 缩放(省 IDCT),再最近邻落点到
 * 目标尺寸(保持宽高比,居中,余量填黑)。
 */
#include "ic_jpeg.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <sys/time.h>

#include "../lvgl/src/extra/libs/sjpg/tjpgd.h"

#define ICJ_WORK_POOL  8192      /* tjpgd 工作区(JD_FASTDECODE=0/JD_TBLCLIP=1 够用) */

typedef struct {
    const unsigned char * src;
    int   len;
    int   pos;
    /* 落点 */
    unsigned char * dst;
    int   dst_w, dst_h;
    int   img_w, img_h;          /* 缩放后图像尺寸 */
    int   off_x, off_y;          /* 居中偏移 */
} icj_ctx_t;

static unsigned char * s_pool = NULL;
static int s_last_ms = 0;
static int s_last_w = 0, s_last_h = 0;

static unsigned long now_ms(void)
{
    struct timeval tv;
    gettimeofday(&tv, 0);
    return (unsigned long)tv.tv_sec * 1000UL + (unsigned long)tv.tv_usec / 1000UL;
}

/* tjpgd 输入回调 */
static size_t icj_in(JDEC * jd, uint8_t * buff, size_t nbytes)
{
    icj_ctx_t * c = (icj_ctx_t *)jd->device;
    size_t n = (size_t)(c->len - c->pos);
    if (n > nbytes) n = nbytes;
    if (buff) {
        if (n) memcpy(buff, c->src + c->pos, n);
    } else {
        /* 跳读(JD_USE_SCALE 会跳过大块数据) */
    }
    c->pos += (int)n;
    return n;
}

/* tjpgd 输出回调:bitmap 为 RGB888(JD_FORMAT=0),rect 是缩放后坐标 */
static int icj_out(JDEC * jd, void * bitmap, JRECT * rect)
{
    icj_ctx_t * c = (icj_ctx_t *)jd->device;
    const unsigned char * src = (const unsigned char *)bitmap;
    int rw = rect->right - rect->left + 1;
    int rh = rect->bottom - rect->top + 1;

    for (int y = 0; y < rh; y++) {
        int sy = rect->top + y;
        /* 映射到目标:按比例(最近邻) */
        int dy = c->off_y + (int)((long)sy * c->img_h / (c->img_h ? c->img_h : 1));
        if (dy < 0 || dy >= c->dst_h) continue;
        unsigned int * drow = (unsigned int *)(c->dst + (size_t)dy * c->dst_w * 4);
        const unsigned char * srow = src + (size_t)y * rw * 3;
        for (int x = 0; x < rw; x++) {
            int sx = rect->left + x;
            int dx = c->off_x + (int)((long)sx * c->img_w / (c->img_w ? c->img_w : 1));
            if (dx < 0 || dx >= c->dst_w) continue;
            const unsigned char * p = srow + (size_t)x * 3;
            /* RGB888 → LVGL 32bpp(B,G,R,A) */
            drow[dx] = 0xFF000000u | ((unsigned int)p[0] << 16)
                     | ((unsigned int)p[1] << 8) | (unsigned int)p[2];
        }
    }
    return 1;                     /* 继续 */
}

/* 选择解码缩放比:让缩放后的尺寸不超过目标的 2 倍(限 CPU),又不小于目标的 1/2 */
static int pick_scale(int w, int h, int dw, int dh)
{
    for (int s = 0; s <= 3; s++) {
        int sw = w >> s, sh = h >> s;
        if (sw <= dw * 2 && sh <= dh * 2) return s;
    }
    return 3;
}

int ic_jpeg_decode_min_scale(const unsigned char * src, int len,
                             unsigned char * dst, int dst_w, int dst_h, int min_scale)
{
    if (!src || len < 4 || !dst || dst_w <= 0 || dst_h <= 0) return -1;
    if (src[0] != 0xFF || src[1] != 0xD8) return -2;
    if (!s_pool) {
        s_pool = (unsigned char *)malloc(ICJ_WORK_POOL);
        if (!s_pool) return -4;
    }

    /* 先清黑(每帧都清,避免上一帧残影) */
    for (size_t i = 0; i < (size_t)dst_w * dst_h; i++)
        ((unsigned int *)dst)[i] = 0xFF000000u;

    JDEC jd;
    icj_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.src = src; ctx.len = len;
    ctx.dst = dst; ctx.dst_w = dst_w; ctx.dst_h = dst_h;

    unsigned long t0 = now_ms();
    JRESULT r = jd_prepare(&jd, icj_in, s_pool, ICJ_WORK_POOL, &ctx);
    if (r != JDR_OK) {
        printf("[jpeg] prepare fail r=%d (非基线 JPEG? 只支持基线)\n", (int)r);
        return -3;
    }
    s_last_w = (int)jd.width;
    s_last_h = (int)jd.height;

    int scale = pick_scale((int)jd.width, (int)jd.height, dst_w, dst_h);
    if (scale < min_scale) scale = min_scale;   /* 弱 CPU:强制更低分辨率解码 */
    int sw = (int)jd.width >> scale;
    int sh = (int)jd.height >> scale;
    /* 保持宽高比居中 */
    int fit_w = dst_w, fit_h = (int)((long)sh * dst_w / (sw ? sw : 1));
    if (fit_h > dst_h) { fit_h = dst_h; fit_w = (int)((long)sw * dst_h / (sh ? sh : 1)); }
    ctx.img_w = fit_w > 0 ? fit_w : sw;
    ctx.img_h = fit_h > 0 ? fit_h : sh;
    ctx.off_x = (dst_w - ctx.img_w) / 2;
    ctx.off_y = (dst_h - ctx.img_h) / 2;

    r = jd_decomp(&jd, icj_out, (uint8_t)scale);
    s_last_ms = (int)(now_ms() - t0);
    if (r != JDR_OK) {
        printf("[jpeg] decomp fail r=%d scale=%d %ux%u\n", (int)r, scale, jd.width, jd.height);
        return -3;
    }
    if (scale > 0)
        printf("[jpeg] %ux%u scale=1/%d -> 落点 %dx%d @(%d,%d) %dms\n",
               jd.width, jd.height, 1 << scale, ctx.img_w, ctx.img_h,
               ctx.off_x, ctx.off_y, s_last_ms);
    return 0;
}

int ic_jpeg_decode(const unsigned char * src, int len,
                   unsigned char * dst, int dst_w, int dst_h)
{
    return ic_jpeg_decode_min_scale(src, len, dst, dst_w, dst_h, 0);
}

int ic_jpeg_last_ms(void) { return s_last_ms; }
int ic_jpeg_last_size(int * w, int * h)
{
    if (w) *w = s_last_w;
    if (h) *h = s_last_h;
    return 0;
}