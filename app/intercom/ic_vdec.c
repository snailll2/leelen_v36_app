/*
 * ic_vdec.c - 硬件视频解码封装(监控屏远端画面)
 * 见 ic_vdec.h 顶部的"三个坑"。此处只记两条实操:
 *  - stream_buf_size 必须 4096 对齐、[300k,96M];给 1MB。
 *  - frame_buf_num:37E [0,2-15](0=3)。
 * 非 IC_PLATFORM_AK(PC 单测)时全部退化,不影响编译。
 */
#include "ic_vdec.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <pthread.h>
#include <sys/time.h>

#ifdef IC_PLATFORM_AK
#include "ak_common.h"
#include "ak_common_video.h"
#include "ak_vdec.h"
#include "../ak37e/vo.h"          /* anyka_vo_put_yuv_to_gui:硬件 YUV→RGB 直写 GUI 层 */
#endif

#define IC_VDEC_DEF_W   640
#define IC_VDEC_DEF_H   360
#define IC_VDEC_DEF_SRC_W 1280   /* 源尺寸未知时的回落 */
#define IC_VDEC_DEF_SRC_H 720
#define IC_VDEC_STREAM_BUF (2 * 1024 * 1024)  /* 样例默认 2M:720p 大 IDR 帧需余量,1M 曾致内存破坏 */

/* 输出字节序 */
#define ORD_BGRA   0      /* 内存 B,G,R,A —— 与 LVGL lv_color32_t 一致,可直通 */
#define ORD_ARGB   1      /* 内存 A,R,G,B —— 需转序 */

static volatile int s_open = 0;
static int s_codec = IC_VDEC_H264;
static int s_pref_out = -1;     /* 见 ic_vdec_set_pref */
/* sc(pref)默认=0:**不缩放**。
 * ★ 2026-09-25 探针实测(imaging/captures/vdec_probe,设备上一发命中):
 *   sc=640x480(标准档) → open ret=0 → **出帧 3ms/帧** ✓
 *   sc=640x360(显示尺寸,非标准) → open ret=0 但 **send_stream 直接返回错误(234881033)、永不吐帧** ✗
 *   ⇒ 厂商 MJPEG 解码器**只接受标准档 sc**。之前改成"缩到显示尺寸 640x360"就是想省 CPU,
 *     结果把硬解彻底弄没了(表现:open 成功、喂帧成功、frames=0)。
 *   要同时拿"标准 sc + 1:1 快速转换",得把**监控视频缓冲改成标准 640x480**(独立改动,见待办)。 */
static int s_pref_sc  = -1;   /* -1=sc 用**源尺寸**(原始行为,也是厂商解码器唯一稳定认的档) */
static int s_out_w = IC_VDEC_DEF_W;
static int s_out_h = IC_VDEC_DEF_H;
static int s_src_w = IC_VDEC_DEF_SRC_W;   /* 源分辨率提示(喂驱动) */
static int s_src_h = IC_VDEC_DEF_SRC_H;

#ifdef IC_PLATFORM_AK
static int s_handle = -1;
static int s_use_argb = 1;             /* 是否拿到了 ARGB8888 输出 */
static int s_order = ORD_BGRA;         /* 首帧自动判定 */
static int s_order_known = 0;
/* 诊断:首帧原始 pitch/data_size 原样留证 */
static int  s_dbg_pitch_w = 0, s_dbg_pitch_h = 0, s_dbg_data_size = 0;
static int  s_dbg_data_type = -1;
#endif

/* 显示缓冲(对齐 LVGL 图源) */
static unsigned char * s_buf = NULL;   /* out_w*out_h*4, B,G,R,A */
static int s_ready = 0;                /* 本次 pull 是否刷新了缓冲 */
static unsigned long long s_ready_ms = 0;  /* s_buf 最近一次被软转更新的时刻(ms);0=还没出过帧 */

static unsigned long long vdec_now_ms(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (unsigned long long)tv.tv_sec * 1000ull + (unsigned long long)tv.tv_usec / 1000ull;
}

/* 硬件上屏目标(ic_vdec_set_gui_target 设定):on=1 时取帧后交 VO 硬转直写 GUI 层,
 * 不再软转进 s_buf。见 ic_vdec_pull_to_gui 注释。 */
static int s_gui_on = 0;
static int s_gx = 0, s_gy = 0, s_gw = 0, s_gh = 0;

/* 统计 */
static unsigned long s_push_au = 0, s_push_bytes = 0;
static unsigned long s_frames = 0, s_noframe = 0, s_errors = 0;
static int s_last_src_w = 0, s_last_src_h = 0;
static unsigned long long s_last_ts = 0;

/* ---------------------------------------------------------------- 工具 */

static inline int clamp8(int v) { return v < 0 ? 0 : (v > 255 ? 255 : v); }

static void buf_alloc(void)
{
    if (s_buf) return;
    s_buf = (unsigned char *)malloc((size_t)s_out_w * s_out_h * 4);
    if (s_buf) {
        /* 黑底(不透明) */
        for (size_t i = 0; i < (size_t)s_out_w * s_out_h; i++)
            ((unsigned int *)s_buf)[i] = 0xFF000000u;
    }
}

/* ★收/发**两把锁**(2026-09-27 真机死锁根因):厂商流式解码的官方样例就是
 * "喂流线程 send_stream ∥ 取帧线程 get_frame"**并发**跑(ak_vdec_sample.c,
 * 无任何应用层互斥)。我们原来一把全局锁把收发串行化,且持有者会跨着可能阻塞的
 * send_stream 不放 —— 输出帧池一满,send 忙等不返回,唯一能抽干帧池的取帧线程
 * 又被这把锁挡在门外 ⇒ 确定性互相等死(真机:98 帧后 au/fed 冻结、多个线程
 * wchan=0 忙等、队列 512 打满)。拆锁后 send∥get 并发,与样例一致;
 * 同一侧仍互斥(并发推流/并发取帧各自串行),开关复位同时占两侧。 */
static pthread_mutex_t s_lock_s = PTHREAD_MUTEX_INITIALIZER;   /* 发送侧:push/end_input */
static pthread_mutex_t s_lock_g = PTHREAD_MUTEX_INITIALIZER;   /* 取帧侧:pull/pull_to_gui */
static void vdec_close_locked(void);   /* 前向:open 里要用(已持两侧锁) */

#define VDEC_SLOCK()   pthread_mutex_lock(&s_lock_s)
#define VDEC_SUNLOCK() pthread_mutex_unlock(&s_lock_s)
#define VDEC_GLOCK()   pthread_mutex_lock(&s_lock_g)
#define VDEC_GUNLOCK() pthread_mutex_unlock(&s_lock_g)
/* 开关/复位同时占两侧(固定先 S 后 G 顺序,防反向死锁) */
#define VDEC_LOCK_ALL()   do { pthread_mutex_lock(&s_lock_s); pthread_mutex_lock(&s_lock_g); } while (0)
#define VDEC_UNLOCK_ALL() do { pthread_mutex_unlock(&s_lock_g); pthread_mutex_unlock(&s_lock_s); } while (0)

/* ⚠️锁仍是**无超时**的,持有者会去调闭源厂商接口(ak_vdec_get_frame /
 * ak_vdec_send_stream / ak_vdec_end_stream)。厂商库在异常码流下可能长时间不返回 ——
 * 拆成收/发两把后,"send 卡住"不再连坐取帧/显示,但**发送侧自己**仍可能钉死;
 * 兜底见 ic_monitor.c 的自愈分支:连续救不回来就主动退出让 supervisor 拉一个
 * 干净实例,不再让屏幕永久停住。 */
static int s_lock_to = 0;                 /* 保留字段(诊断行 lockto= 用;当前恒为 0) */
int ic_vdec_lock_timeouts(void) { return s_lock_to; }

/* ---------------------------------------------------------------- 开关 */

int ic_vdec_open(int src_w, int src_h, int codec)
{
    VDEC_LOCK_ALL();
    vdec_close_locked();

    /* 显示缓冲尺寸:输出恒为 IC_VDEC 内部尺寸(默认 640x360),源多大都缩到这里 */
    if (s_out_w <= 0) s_out_w = IC_VDEC_DEF_W;
    if (s_out_h <= 0) s_out_h = IC_VDEC_DEF_H;
    s_codec = codec;
    s_src_w = (src_w > 0) ? src_w : IC_VDEC_DEF_SRC_W;
    s_src_h = (src_h > 0) ? src_h : IC_VDEC_DEF_SRC_H;
#ifdef IC_PLATFORM_AK
    s_order_known = 1;              /* 只有 YUV420SP 一条路,不需要判 ARGB 字节序 */
    s_dbg_pitch_w = s_dbg_pitch_h = s_dbg_data_size = 0;
    s_dbg_data_type = -1;
#endif
    s_push_au = s_push_bytes = s_frames = s_noframe = s_errors = 0;
    s_last_src_w = s_last_src_h = 0;
    s_last_ts = 0;

    buf_alloc();
    if (!s_buf) {
        printf("[vdec] alloc %dx%d fail\n", s_out_w, s_out_h);
        VDEC_UNLOCK_ALL();
        return -2;
    }

#ifndef IC_PLATFORM_AK
    printf("[vdec] (PC) 无平台,解码不可用\n");
    VDEC_UNLOCK_ALL();
    return -1;
#else
    struct ak_vdec_param p;
    memset(&p, 0, sizeof(p));
    switch (codec) {
        case IC_VDEC_H265:  p.vdec_type = HEVC_ENC_TYPE;  break;
        case IC_VDEC_MJPEG: p.vdec_type = MJPEG_ENC_TYPE; break;
        default:            p.vdec_type = H264_ENC_TYPE;  break;
    }
    /* 官方 sample 一律要求源分辨率;缩放输出用 sc(sc=源尺寸) */
    /* sc(pref): 0=不用 sc;-1/1=sc 到源尺寸(现状);**2=让 VPU 直接缩到显示尺寸**
     * (s_out_w/h) —— 这样它吐出来的就是 640x360,我们那趟"逐像素采样缩放"就退化成
     * 1:1 拷贝(配合 copy_nv12 的快速路径,免掉每像素一次除法)。 */
    if (s_pref_sc == 2) {
        p.sc_width  = s_out_w;
        p.sc_height = s_out_h;
    } else if (s_pref_sc == 0) {
        p.sc_width = p.sc_height = 0;
    } else {
        p.sc_width  = s_src_w;
        p.sc_height = s_src_h;
    }
    /* 输出格式:ic_vdec_set_pref(out_kind=0) → 让 **VPU 直接出 ARGB**,省掉我们软件
     * YUV420SP→ARGB 的转换(实测那是硬解之后剩下的主要 CPU 成本,~300ms/帧)。
     * 默认仍 AK_YUV420SP:官方样例强制该格式,而且 ARGB8888 在 ION=4M 时代实测
     * "open 成功但不吐帧"(2026-09-25 ION 改回 20M 后复测;实际以每帧 data_type 为准)。 */
    p.output_type     = (s_pref_out == 0) ? AK_ARGB8888 : AK_YUV420SP;
    /* ★ 2026-09-25:改成**与官方样例完全一致的"用驱动默认"**(样例里 gi_frame_buff_yum=0、
     * gi_stream_buff_size=0 都传 0)。原因:厂商的 JPEG 样例对同一帧稳定出画面,而我们
     * 显式给 5/2M 就一直处于"open 成功、喂帧成功、永不出帧"的状态;逐个对参数,这是最后
     * 一个还没对齐的差异。0 = 驱动默认(37E 帧池 3、流缓冲 2M)。 */
    p.stream_buf_size = 0;                 /* 0=驱动默认(原 IC_VDEC_STREAM_BUF=2M) */
    /* 0=驱动默认(37E 为 3)。**全部用默认**(2026-09-27):H.264 曾为省内存降到 2,
     * 但 720p H.264 参考帧+显示都要占帧池,2 个偏紧 —— 直播 ~100 帧后解码器疑似
     * 帧池饿死停摆(实测 98 帧后 au/fed 冻结);官方样例一律传 0(即 3)。
     * 内存风险交给 mon_mem_valve 兜(见 ic_monitor),不再抠这 1.38MB。 */
    p.frame_buf_num   = 0;

    int h = -1;
    int ret = ak_vdec_open(&p, &h);
    printf("[vdec] open codec=%d src=%dx%d sc=%dx%d out=%dx%d ret=%d handle=%d\n",
           codec, s_src_w, s_src_h, p.sc_width, p.sc_height, s_out_w, s_out_h, ret, h);
    if (ret != AK_SUCCESS || h < 0) {
        printf("[vdec] open FAIL\n");
        VDEC_UNLOCK_ALL();
        return -1;
    }
    s_handle = h;
    s_use_argb = (s_pref_out == 0);        /* 期望值;真正的判定在每帧 data_type */
    s_order_known = s_use_argb ? 0 : 1;    /* ARGB 要判 A 在首字节还是末字节;YUV 不用 */
    s_open = 1;
    VDEC_UNLOCK_ALL();
    return 0;
#endif
}

/* 内部无锁版(调用方已持锁) */
static void vdec_close_locked(void)
{
#ifdef IC_PLATFORM_AK
    if (s_open && s_handle >= 0) {
        ak_vdec_close(s_handle);
        printf("[vdec] closed handle=%d frames=%lu\n", s_handle, s_frames);
    }
#endif
#ifdef IC_PLATFORM_AK
    s_handle = -1;
#endif
    s_open = 0;
    s_ready = 0;
}

void ic_vdec_close(void)
{
    VDEC_LOCK_ALL();
    vdec_close_locked();
    VDEC_UNLOCK_ALL();
}

int ic_vdec_is_open(void) { return s_open; }

void ic_vdec_set_out(int w, int h)
{
    if (w > 0) s_out_w = w;
    if (h > 0) s_out_h = h;
}

void ic_vdec_set_pref(int out_kind, int use_sc)
{
    s_pref_out = out_kind;
    s_pref_sc  = use_sc;
}

unsigned char * ic_vdec_buf(void) { return s_buf; }

/* s_buf 是否是"新鲜"画面:最近 max_age_ms 内被 ic_vdec_pull 软转更新过。
 * 用途:对讲屏显示门口机画面时判断该不该用 s_buf —— 解码器在会话结束后**不会关**
 * (见 ic_monitor_sdp_stop),旧会话的末帧会一直留在 s_buf,不判新鲜会把音频对讲
 * 显示成一张冻住的旧门口机画面(应回落本地预览)。0=从没出过帧。 */
int ic_vdec_buf_fresh(int max_age_ms)
{
    if (!s_ready_ms) return 0;
    unsigned long long now = vdec_now_ms();
    if (now < s_ready_ms) return 0;
    return (now - s_ready_ms) <= (unsigned long long)max_age_ms ? 1 : 0;
}
int ic_vdec_w(void) { return s_out_w; }
int ic_vdec_h(void) { return s_out_h; }

/* ---------------------------------------------------------------- 送流 */

int ic_vdec_push(const unsigned char * data, int len)
{
    if (!data || len <= 0) return -1;
    s_push_au++;
    s_push_bytes += (unsigned long)len;
#ifndef IC_PLATFORM_AK
    return -1;
#else
    if (!s_open || s_handle < 0) return -1;
    VDEC_SLOCK();
    /* 官方 sample 的 decode_stream:send_stream 可能**部分接收**(经 cnt 回参返回实际
     * 收下的字节),必须循环把剩余补发完,否则剩余字节被静默丢 → 码流损坏。
     * (之前只发一次、忽略 cnt;真机连续流下存在丢数据风险,2026-09-22 对齐样例修正。) */
    int off = 0, stall = 0;
    while (off < len) {
        int cnt = 0;
        /* 官方 sample:mod 传 1(NONBLOCK);头文件注释说"只支持 block"与样例相反,
         * 以样例(实际跑通的)为准。 */
        int ret = ak_vdec_send_stream(s_handle, data + off, (unsigned int)(len - off),
                                      NONBLOCK, &cnt);
        if (ret != AK_SUCCESS) {
            s_errors++;
            if (s_errors <= 3)
                printf("[vdec] send_stream ret=%d off=%d len=%d cnt=%d\n", ret, off, len, cnt);
            break;
        }
        if (cnt <= 0) {
            /* 零接收(流缓冲满/未就绪):短退避重试,仍无进展则放弃剩余 ——
             * 实时流按帧丢可以,不能死等卡住收流线程。 */
            if (++stall > 3) {
                s_errors++;
                printf("[vdec] send_stream stall off=%d len=%d (drop %d)\n",
                       off, len, len - off);
                break;
            }
            usleep(2 * 1000);
            continue;
        }
        stall = 0;
        off += cnt;
    }
    if (s_push_au <= 3)
        printf("[vdec] send ok len=%d sent=%d\n", len, off);
    VDEC_SUNLOCK();
    return off == len ? 0 : -1;
#endif
}

/* 通知输入结束(有限输入必须调,否则不吐帧) */
void ic_vdec_end_input(void)
{
    VDEC_SLOCK();
#ifdef IC_PLATFORM_AK
    if (s_open && s_handle >= 0) {
        int ret = ak_vdec_end_stream(s_handle);
        printf("[vdec] end_stream ret=%d\n", ret);
    }
#endif
    VDEC_SUNLOCK();
}

/* --------------------------------------------------- ARGB 字节序判定 + 拷贝 */

#ifdef IC_PLATFORM_AK
/* 按“哪一字节恒为 alpha(0xFF)”判定字节序 */
static void detect_order(const unsigned char * p, int samples)
{
    if (s_order_known || !p || samples <= 0) return;
    int b0 = 0, b3 = 0, b2 = 0;
    int n = samples > 4096 ? 4096 : samples;
    for (int i = 0; i < n; i++) {
        const unsigned char * q = p + (size_t)i * 4;
        if (q[0] >= 0xF0) b0++;
        if (q[2] >= 0xF0) b2++;
        if (q[3] >= 0xF0) b3++;
    }
    if (b3 >= n / 2)      s_order = ORD_BGRA;
    else if (b0 >= n / 2) s_order = ORD_ARGB;
    else if (b2 >= n / 2) s_order = ORD_BGRA;   /* 少见:A? 保守按直通 */
    else                  s_order = ORD_BGRA;
    s_order_known = 1;
    printf("[vdec] ARGB order = %s (b0=%d b2=%d b3=%d of %d)\n",
           s_order == ORD_ARGB ? "A,R,G,B(转序)" : "B,G,R,A(直通)", b0, b2, b3, n);
}

/* ARGB8888 源 → LVGL 缓冲。
 * 关键:**一切以驱动给的 data_size 为硬边界** —— 缩放输出时 pitch/size 语义
 * 在各驱动版本里不统一(实测带 sc 的 open 会让 pitch 字段不可信),
 * 少拷/不拷可以,越界读会段错误(2026-09-19 真机踩过)。 */
static void copy_argb(const unsigned char * src, int w, int h, int row_pitch_bytes,
                      int data_size)
{
    const int dw = s_out_w, dh = s_out_h;
    size_t avail = (data_size > 0) ? (size_t)data_size : 0;
    size_t rb = (row_pitch_bytes > 0) ? (size_t)row_pitch_bytes : 0;

    if (avail == 0) return;
    if (rb == 0) rb = (size_t)w * 4;
    if (rb > avail) rb = avail / (size_t)(h > 0 ? h : 1);       /* pitch 明显不合理 → 按行数摊 */
    if (rb < 4) return;

    int cw = (int)(rb / 4);
    if (cw > w)     cw = w;
    if (cw > dw)    cw = dw;
    int max_rows = (int)(avail / rb);
    int ch = h;
    if (ch > dh)      ch = dh;
    if (ch > max_rows) ch = max_rows;

    detect_order(src, cw * ch);
    if (s_order == ORD_BGRA) {
        for (int y = 0; y < ch; y++)
            memcpy(s_buf + (size_t)y * dw * 4, src + (size_t)y * rb, (size_t)cw * 4);
    } else {
        for (int y = 0; y < ch; y++) {
            unsigned int * drow = (unsigned int *)(s_buf + (size_t)y * dw * 4);
            const unsigned char * srow = src + (size_t)y * rb;
            for (int x = 0; x < cw; x++) {
                const unsigned char * q = srow + (size_t)x * 4;   /* a r g b */
                unsigned int a = q[0], r = q[1], g = q[2], b = q[3];
                if (a < 0xF0) a = 0xFF;
                drow[x] = (a << 24) | (r << 16) | (g << 8) | b;
            }
        }
    }
}

/* YUV420SP(NV12)源 → LVGL 缓冲(BT.601 最近邻,与 ic_preview 同式)。
 * 同样按 data_size 硬边界保护。 */
static void copy_nv12(const unsigned char * src, int w, int h, int y_pitch, int uv_pitch,
                      int data_size)
{
    const int dw = s_out_w, dh = s_out_h;
    size_t avail = (data_size > 0) ? (size_t)data_size : 0;
    if (avail == 0 || h <= 0 || w <= 0) return;

    size_t yp = (size_t)(y_pitch > 0 ? y_pitch : w);
    size_t need_y = yp * (size_t)h;
    if (need_y > avail) { yp = (size_t)w; need_y = yp * (size_t)h; }
    if (need_y > avail) {                                   /* 连紧凑 Y 都放不下:按行数砍 */
        h = (int)(avail / (yp ? yp : 1));
        need_y = yp * (size_t)h;
    }
    if (h < 2) return;
    size_t up = (size_t)(uv_pitch > 0 ? uv_pitch : (int)yp);
    const unsigned char * yplane = src;
    const unsigned char * uvp = src + need_y;

    /* 1:1 快速路径:源尺寸==显示尺寸(例如让 VPU 用 sc 直接缩到 640x360)时,
     * 免掉每像素的采样除法,并按 NV12 的 UV 成对特性一次算两个像素 —— 这是硬解之后
     * 剩下那 ~300ms 成本里最肥的部分(逐像素除法 + 重复读 UV)。 */
    if (w == dw && h == dh) {
        for (int oy = 0; oy < dh; oy++) {
            const unsigned char * yrow  = yplane + (size_t)oy * yp;
            const unsigned char * uvrow = uvp + (size_t)(oy >> 1) * up;
            unsigned int * drow = (unsigned int *)(s_buf + (size_t)oy * dw * 4);
            for (int ox = 0; ox < dw; ox += 2) {
                int u = (int)uvrow[ox & ~1] - 128;
                int v = (int)uvrow[(ox & ~1) + 1] - 128;
                int r0 = 409 * v + 128, g0 = -100 * u - 208 * v + 128, b0 = 516 * u + 128;
                for (int k = 0; k < 2 && ox + k < dw; k++) {
                    int yy = (int)yrow[ox + k] - 16; if (yy < 0) yy = 0;
                    int yv = 298 * yy;
                    drow[ox + k] = 0xFF000000u
                                 | ((unsigned int)clamp8((yv + r0) >> 8) << 16)
                                 | ((unsigned int)clamp8((yv + g0) >> 8) << 8)
                                 |  (unsigned int)clamp8((yv + b0) >> 8);
                }
            }
        }
        return;
    }

    for (int oy = 0; oy < dh && oy < h; oy++) {
        int sy = (oy * h) / dh;
        if (sy >= h - 1) sy = h - 2;
        if (sy < 0) sy = 0;
        const unsigned char * yrow = yplane + (size_t)sy * yp;
        const unsigned char * uvrow = uvp + (size_t)(sy >> 1) * up;
        unsigned int * drow = (unsigned int *)(s_buf + (size_t)oy * dw * 4);
        int cw = (w < dw) ? w : dw;
        for (int ox = 0; ox < cw; ox++) {
            int sx = (ox * w) / dw;
            if (sx >= w - 1) sx = w - 2;
            if (sx < 0) sx = 0;
            int yy = (int)yrow[sx] - 16; if (yy < 0) yy = 0;
            int u  = (int)uvrow[sx & ~1] - 128;
            int v  = (int)uvrow[(sx & ~1) + 1] - 128;
            int r = (298 * yy + 409 * v + 128) >> 8;
            int g = (298 * yy - 100 * u - 208 * v + 128) >> 8;
            int b = (298 * yy + 516 * u + 128) >> 8;
            drow[ox] = 0xFF000000u
                     | ((unsigned int)clamp8(r) << 16)
                     | ((unsigned int)clamp8(g) << 8)
                     |  (unsigned int)clamp8(b);
        }
    }
}

#endif /* IC_PLATFORM_AK */

/* ---------------------------------------------------------------- 取帧 */

int ic_vdec_pull(void)
{
    s_ready = 0;
    /* 早判放在加锁之前:持锁提前 return 会永久泄漏互斥(2026-09-19 踩过,
     * 表现为 UI 定时器 pull 一次后,喂流线程在 ic_vdec_open 上永久阻塞、进程不崩但不动)。 */
#ifndef IC_PLATFORM_AK
    return 0;
#else
    if (!s_open || s_handle < 0) return -1;

    VDEC_GLOCK();

    struct ak_vdec_frame f;
    memset(&f, 0, sizeof(f));
    if (ak_vdec_get_frame(s_handle, &f) != AK_SUCCESS) {
        s_noframe++;
        if (s_noframe == 30 || s_noframe == 120) {
            int fin = -1;
            int gr = ak_vdec_get_decode_finish(s_handle, &fin);
            printf("[vdec] 还没出帧(noframe=%lu) decode_finish rc=%d status=%d\n",
                   s_noframe, gr, fin);
        }
        VDEC_GUNLOCK();
        return 0;
    }
    if (!f.yuv_data.data || f.width <= 0 || f.height <= 0) {
        ak_vdec_release_frame(s_handle, &f);
        VDEC_GUNLOCK();
        return 0;
    }

    s_last_src_w = f.width;
    s_last_src_h = f.height;
    s_last_ts = f.ts;
    if (!s_dbg_data_size) {
        s_dbg_pitch_w   = f.yuv_data.pitch_width;
        s_dbg_pitch_h   = f.yuv_data.pitch_height;
        s_dbg_data_size = f.yuv_data.data_size;
        s_dbg_data_type = (int)f.data_type;
        printf("[vdec] first frame src=%dx%d pitch=%dx%d data_size=%d type=%d\n",
               f.width, f.height, f.yuv_data.pitch_width, f.yuv_data.pitch_height,
               f.yuv_data.data_size, (int)f.data_type);
    }

    {
        int pw = f.yuv_data.pitch_width;
        int ds = f.yuv_data.data_size;
        /* 按**每帧的 data_type** 选路子(不靠静态假设 —— 驱动给什么就按什么处理):
         *   AK_ARGB8888 → 直接按像素拷(copy_argb 自带字节序判定与边界保护)
         *   其他(YUV420SP) → 我们自己软转 BT.601。
         * 两者都以驱动给的 data_size 为硬边界,越界读会段错误(踩过)。 */
        int is_argb = (f.data_type == AK_ARGB8888) ||
                      (s_use_argb && f.data_type == AK_YUV420SP && ds >= f.width * f.height * 3);
        if (is_argb) {
            /* pitch_width 按像素算(YUV 那套也是像素:640 宽 → pw=640、ds=w*h*1.5) */
            copy_argb(f.yuv_data.data, f.width, f.height,
                      (pw > 0 ? pw * 4 : f.width * 4), ds);
            s_use_argb = 1;
        } else {
            copy_nv12(f.yuv_data.data, f.width, f.height,
                      (pw > 0 ? pw : f.width), (pw > 0 ? pw : f.width), ds);
        }
    }

    ak_vdec_release_frame(s_handle, &f);
    s_frames++;
    s_ready = 1;
    s_ready_ms = vdec_now_ms();
    VDEC_GUNLOCK();
    return 1;
#endif
}

/* 喂一帧(MJPEG)并**在同一个线程里**立刻取回(对齐官方样例 vdec_solo_frame 的顺序:
 * send_stream → end_stream → 轮询 get_frame → 拷贝 → release)。
 * 为什么必须同线程:我们原先"发送在一个线程、取帧在 UI 定时器" —— UI 忙时永远取不到,
 * 真机表现为 open/send 都成功但 `frames=0`、`noframe` 持续增长、日志无 `first frame`;
 * 而厂商样例(同线程立刻取)对**同一帧**能正常出画面(2026-09-25 实测对照)。
 * 返回 1=取到并已上屏缓冲,0=没取到(超时),<0=发送失败。 */
int ic_vdec_feed_get(const unsigned char * data, int len)
{
    if (ic_vdec_push(data, len) != 0) return -1;
    ic_vdec_end_input();                       /* 单张模式:通知输入结束 */
    for (int i = 0; i < 25; i++) {             /* ~500ms 窗口(样例是 retry 次 20ms) */
        int r = s_gui_on                        /* 硬件上屏目标已设 → 不软转 */
              ? ic_vdec_pull_to_gui(s_gx, s_gy, s_gw, s_gh)
              : ic_vdec_pull();                 /* 内部:get_frame + 转存 + release */
        if (r > 0) return 1;
        usleep(20 * 1000);
    }
    return 0;
}

/* 硬件上屏目标(供 feed_get 用;on=0 时恢复软转)。 */
void ic_vdec_set_gui_target(int on, int left, int top, int w, int h)
{
    s_gui_on = on ? 1 : 0;
    s_gx = left; s_gy = top; s_gw = w; s_gh = h;
}

/* Web 投屏用:解码帧此刻在**屏上**的落点(硬转直写 GUI 层的那个矩形)。
 * return 1 = 视频窗活着(解码器开着且目标是 GUI 硬写),矩形经参数带出;
 *        0 = 没有活动的视频窗 —— Web 端就不要走"复用门口机原始帧"那条路。
 * 不加锁读:这几个量只在开关会话时写、读的就是 5 个 int,而调用方是 web 线程 ——
 * 为它去等 VDEC_LOCK(取帧可占几十 ms)不值得,读到上一版矩形也无害(最多慢一帧)。 */
int ic_vdec_gui_rect(int * x, int * y, int * w, int * h)
{
    if (!(s_open && s_gui_on && s_gw > 0 && s_gh > 0)) return 0;
    if (x) *x = s_gx;
    if (y) *y = s_gy;
    if (w) *w = s_gw;
    if (h) *h = s_gh;
    return 1;
}

/* ------------------------------------------------- 硬件上屏(VO 写进 GUI 层) ----
 * 与 ic_vdec_pull 的唯一区别:不做软件 YUV→ARGB,而是把解码器那块 **DMA YUV 帧**
 * 交给 anyka_vo_put_yuv_to_gui,由 VO 硬件做转换+缩放并写进 GUI 图层缓冲。
 * 实测(2026-09-25 探针 11)该转换在硬件里正确完成(BT.601 对得上),省掉软转+软缩放
 * (真机上这两步曾占 300-600ms/帧、把 CPU 吃到 100%)。
 *
 * 帧生命周期:blit 用 ak_vo_add_obj(同步 ioctl)下发后才 release,与官方样例
 * (ak_vdec_sample.c demo_play_func:get_frame → add_obj → release_frame)一致。
 * 只处理 YUV420SP 帧;若驱动某帧给的是 ARGB 或尺寸异常,返回 -2 让调用方回落软转。 */
int ic_vdec_pull_to_gui(int left, int top, int dst_w, int dst_h)
{
#ifndef IC_PLATFORM_AK
    (void)left; (void)top; (void)dst_w; (void)dst_h;
    return -1;
#else
    if (!s_open || s_handle < 0) return -1;

    VDEC_GLOCK();
    struct ak_vdec_frame f;
    memset(&f, 0, sizeof(f));
    if (ak_vdec_get_frame(s_handle, &f) != AK_SUCCESS) {
        s_noframe++;
        VDEC_GUNLOCK();
        return 0;
    }
    int r = 1;
    if (!f.yuv_data.data || f.width <= 0 || f.height <= 0 || f.data_type == AK_ARGB8888) {
        r = -2;                                  /* 非 YUV 帧 → 交给软转路径 */
    } else {
        int pw = f.yuv_data.pitch_width;  if (pw <= 0) pw = f.width;
        int ph = f.yuv_data.pitch_height; if (ph <= 0) ph = f.height;
        if (anyka_vo_put_yuv_to_gui(f.yuv_data.data, pw, ph, f.width, f.height,
                                    left, top, dst_w, dst_h) != 0)
            r = -2;
        else {
            s_last_src_w = f.width; s_last_src_h = f.height; s_last_ts = f.ts;
            s_frames++; s_ready = 0;             /* 不置 ready:软转缓冲这次没更新 */
        }
    }
    ak_vdec_release_frame(s_handle, &f);
    VDEC_GUNLOCK();
    return r;
#endif
}

/* 停滞自愈:trylock 后关解码器(任一侧拿不到=有线程卡在厂商库里 → 不动,返回 0)。 */
int ic_vdec_trylock_reopen(void)
{
    if (!s_open || s_handle < 0) return 0;
    if (pthread_mutex_trylock(&s_lock_s) != 0) return 0;   /* 卡着 → 别阻塞自愈线程 */
    if (pthread_mutex_trylock(&s_lock_g) != 0) { pthread_mutex_unlock(&s_lock_s); return 0; }
    /* 复用 close 的内部逻辑:直接调用会二次加锁,这里按同一套顺序收尾 */
    int h = s_handle;
    s_handle = -1; s_open = 0; s_ready = 0; s_noframe = 0;
#ifdef IC_PLATFORM_AK
    ak_vdec_close(h);
#endif
    pthread_mutex_unlock(&s_lock_g);
    pthread_mutex_unlock(&s_lock_s);
    printf("[vdec] 解码器已复位关闭(等下一帧重开),累计帧=%lu\n", s_frames);
    return 1;
}

/* ---------------------------------------------------------------- 统计 */

int ic_vdec_stat(char * out, int cap)
{
    if (!out || cap <= 0) return 0;
    /* ★codec 打印**名字**而不是数字(2026-09-26 用户被坑过一次):
     * ic_vdec 的枚举是 0=H264 1=H265 2=MJPEG,而 ic_sdp_client 的枚举是 1=JPEG 2=H264
     * —— 同一个 "codec=2" 在两处含义相反,日志里极易读成"H.264"。 */
    const char * cn = (s_codec == IC_VDEC_H264) ? "H264"
                    : (s_codec == IC_VDEC_H265) ? "H265"
                    : (s_codec == IC_VDEC_MJPEG) ? "MJPEG" : "none";
    return snprintf(out, (size_t)cap,
        "open=%d codec=%s src=%dx%d out=%dx%d argb=%d order=%d ready=%d lockto=%d "
        "au=%lu bytes=%lu frames=%lu noframe=%lu err=%lu "
        "src=%dx%d pitch=%dx%d dsize=%d dtype=%d ts=%llu",
        s_open, cn, s_src_w, s_src_h, s_out_w, s_out_h,
#ifdef IC_PLATFORM_AK
        s_use_argb, s_order,
#else
        0, 0,
#endif
        s_ready, s_lock_to, s_push_au, s_push_bytes, s_frames, s_noframe, s_errors,
        s_last_src_w, s_last_src_h,
#ifdef IC_PLATFORM_AK
        s_dbg_pitch_w, s_dbg_pitch_h, s_dbg_data_size, s_dbg_data_type,
#else
        0, 0, 0, -1,
#endif
        s_last_ts);
}