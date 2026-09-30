#include "ic_preview.h"

#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#if defined(__linux__) || defined(IC_PLATFORM_AK)
#include <sys/time.h>
#endif

/* =========================================================
 *  实现说明
 *  - 目标缓冲:固定 640x360 的 ARGB8888(内存字节序 B,G,R,A,
 *    与 LVGL lv_color32_t 一致,`full`=0xAARRGGBB)。
 *  - 颜色转换:BT.601 YUV->RGB(定点整数)。
 *  - 缩放:最近邻采样(输入按 2:1 抽行抽列),省 CPU。
 *  - 分发节奏:内部节流 ~8fps,避免在 ARM926 上占满 CPU。
 * ========================================================= */

/* ★按需分配(2026-09-26 省内存):原来是 640x360x4 = 900KB 的静态数组,而
 * ic_preview_init() 会在启动时就 ic_preview_clear() 把它整块写黑 ⇒ 这 900KB
 * 从开机第一秒起就常驻 RSS(设备 smaps 实测是常驻第二大项,仅次于 LVGL 绘制缓冲)。
 * 本机总内存才 19.5MB(ION 占 20MB),不该为"本机镜头预览"这条在门口机场景下
 * 基本不走的路径常驻 900KB。改成第一次真正要用时才 malloc,之后一直复用
 * (不释放:它会被当成 LVGL 图像源 g_dsc.data,释放即悬垂)。 */
static uint8_t * g_buf = NULL;
static volatile int g_on = 0;

/* 取/建缓冲;失败返回 NULL —— 所有调用点都必须容忍 NULL(不画、不保存即可)。 */
static uint8_t * prev_buf(void)
{
    if (!g_buf) g_buf = (uint8_t *)malloc((size_t)IC_PREV_W * IC_PREV_H * 4);
    return g_buf;
}
static volatile unsigned long g_last_ms = 0;

#define PREV_INTERVAL_MS  120    /* ~8fps 预览节奏 */
#define PREV_FRAME_RATE   8

static inline int clamp8(int v)
{
    if (v < 0)   return 0;
    if (v > 255) return 255;
    return v;
}

static unsigned long now_ms(void)
{
    /* 无平台时间时也可用:简单读系统单调时长。embedded 下调用 gettimeofday。 */
#if defined(__linux__) || defined(IC_PLATFORM_AK)
    struct timeval tv; gettimeofday(&tv, 0);
    return (unsigned long)tv.tv_sec * 1000UL + tv.tv_usec / 1000UL;
#else
    return 0;
#endif
}

void ic_preview_init(void)
{
    g_on = 0;
    g_last_ms = 0;
    /* 不在这里 clear:那会把 900KB 缓冲无条件拉进 RSS(见 g_buf 注释)。
     * 真正启用本条路径时(ic_preview_set_enable(1))才建缓冲并清黑。 */
}

/* 清黑(切远端镜头时用,避免屏上留着上一帧本地画面)。
 * ★只清"已经存在的"缓冲:没有缓冲 ⇒ 屏上不可能有本机预览画面,没必要为了清黑
 * 把这 900KB 拉起来(切远端镜头那条路正是内存最紧的时候,见 g_buf 注释)。 */
void ic_preview_clear(void)
{
    uint32_t * b = (uint32_t *)g_buf;
    if (!b) return;
    for (int i = 0; i < IC_PREV_W * IC_PREV_H; i++)
        b[i] = 0xFF000000u;
}

int ic_preview_set_enable(int on)
{
    int prev = (int)g_on;
    g_on = on ? 1 : 0;
    if (g_on) { prev_buf(); ic_preview_clear(); }   /* 启用:建缓冲+清黑(免得显示未初始化内存) */
    return prev;
}

int ic_preview_is_on(void)
{
    return (int)g_on;
}

int ic_preview_feed(const unsigned char *nv12, int src_w, int src_h)
{
    if (!nv12 || src_w <= 0 || src_h <= 0 || !g_on)
        return 0;

    /* 节流:不到节奏不刷 */
    if (src_w != 2 * IC_PREV_W || src_h != 2 * IC_PREV_H) {
        /* 非 2:1 时仍允许,但按目标缩放的最近邻逻辑通用 */
    }
    unsigned long t = now_ms();
    if (t - g_last_ms < PREV_INTERVAL_MS) return 0;
    g_last_ms = t;

    const unsigned char *yplane = nv12;
    const unsigned char *uvplane = nv12 + (size_t)src_w * src_h;

    const int dw = IC_PREV_W, dh = IC_PREV_H;
    uint32_t *dst = (uint32_t *)prev_buf();
    if (!dst) return 0;

    /* 最近邻采样:输出(ox,oy)取输入(sy=oy*src_h/dh, sx=ox*src_w/dw) */
    for (int oy = 0; oy < dh; oy++) {
        int sy = (oy * src_h) / dh;
        if (sy >= src_h - 1) sy = src_h - 2;
        const unsigned char *yrow = yplane + (size_t)sy * src_w;
        int uvrow_off  = (sy >> 1) * src_w;
        for (int ox = 0; ox < dw; ox++) {
            int sx = (ox * src_w) / dw;
            if (sx >= src_w - 1) sx = src_w - 2;
            int y  = yrow[sx];
            /* 邻近 UV(取与 sx 对齐的偶数通道交错采样) */
            int uvi = (sx & ~1);
            int u  = uvplane[uvrow_off + uvi];
            int v  = uvplane[uvrow_off + uvi + 1];
            int yy = (int)y - 16; if (yy < 0) yy = 0;
            int uu = (int)u - 128;
            int vv = (int)v - 128;

            int r = (298*yy + 409*vv + 128) >> 8;
            int g = (298*yy - 100*uu - 208*vv + 128) >> 8;
            int b = (298*yy + 516*uu + 128) >> 8;

            *dst++ = 0xFF000000
                   | ((uint32_t)clamp8(r) << 16)
                   | ((uint32_t)clamp8(g) << 8)
                   |  (uint32_t)clamp8(b);
        }
    }
    return 1;
}

unsigned char * ic_preview_buf(void)
{
    /* 调用方会把它当 LVGL 图像源(g_dsc.data)用 —— 这里就要保证非 NULL,
     * 所以是"取/建"而不是"只取"。 */
    return prev_buf();
}

int ic_preview_save_bmp(const char * path)
{
    unsigned char * b = prev_buf();
    if (!b) return -1;
    return ic_preview_save_bmp_ex(path, b, IC_PREV_W, IC_PREV_H);
}

int ic_preview_save_bmp_ex(const char * path, const unsigned char * argb, int w, int h)
{
    if (!path || !argb || w <= 0 || h <= 0) return -1;
    const int pitch = ((24 * w + 31) / 32) * 4;       /* 每行 4 字节对齐 */
    const int img_sz = pitch * h;
    const int file_sz = 54 + img_sz;

    unsigned char hdr[54];
    memset(hdr, 0, sizeof(hdr));
    hdr[0]='B'; hdr[1]='M';
    hdr[2]=(unsigned char)file_sz; hdr[3]=(unsigned char)(file_sz>>8);
    hdr[4]=(unsigned char)(file_sz>>16); hdr[5]=(unsigned char)(file_sz>>24);
    hdr[10]=54;
    hdr[14]=40;
    hdr[18]=(unsigned char)w; hdr[19]=(unsigned char)(w>>8); hdr[20]=(unsigned char)(w>>16); hdr[21]=(unsigned char)(w>>24);
    hdr[22]=(unsigned char)h; hdr[23]=(unsigned char)(h>>8); hdr[24]=(unsigned char)(h>>16); hdr[25]=(unsigned char)(h>>24);
    hdr[26]=1;               /* planes */
    hdr[28]=24;              /* bpp */

    FILE * fp = fopen(path, "wb");
    if (!fp) return -2;
    fwrite(hdr, 1, 54, fp);

    /* ARGB8888(每像素 4B) -> BGR24(3B,自下而上) */
    unsigned char * row = malloc((size_t)pitch);
    if (!row) { fclose(fp); return -3; }
    for (int y = h - 1; y >= 0; y--) {
        const unsigned char * src = argb + (size_t)y * w * 4;
        unsigned char * r = row;
        for (int x = 0; x < w; x++) {
            r[0] = src[0];          /* B */
            r[1] = src[1];          /* G */
            r[2] = src[2];          /* R */
            r += 3; src += 4;
        }
        fwrite(row, 1, (size_t)pitch, fp);
    }
    free(row);
    fclose(fp);
    return 0;
}