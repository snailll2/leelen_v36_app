/*
 * ic_camera.c - 视频采集(vi) + H264 编码(venc) 线程
 *
 * 真实平台(AnyCloud37E Linux): 编译时定义 IC_PLATFORM_AK
 *   vi 初始化 -> venc H264 -> 帧回调 ic_rtsp_h264_feed / 抓拍
 * 参考 sample/venc/ak_venc_sample.c 流程。
 *
 * 无平台(PC 协议单测): 未定义 IC_PLATFORM_AK 时本模块退化为
 * 空实现(编译通过、启动即报“无硬件”),方便先在 PC 上联调 RTSP。
 */
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>

#include "ic_common.h"
#include "ic_rtsp.h"
#include "ic_preview.h"

#ifdef IC_PLATFORM_AK
#include "ak_common.h"
#include "ak_log.h"
#include "ak_common_video.h"
#include "ak_venc.h"
#include "ak_vi.h"
#include "ak_thread.h"
#endif

/* venc 通道数 */
#define IC_CAM_MAX_HANDLE   1

static pthread_t g_cam_tid;
static volatile int g_run = 0;
static int g_venc_handle = -1;
static int g_vi_dev = 0;             /* VI_DEV */
static int g_vi_chn = 0;             /* VI_CHN 主通道 */

static char g_sensor_cfg[256] = "";
static int g_w = IC_DEF_WIDTH;
static int g_h = IC_DEF_HEIGHT;
static int g_fps = IC_DEF_FPS;

static void *ic_camera_thread(void *arg);

int ic_camera_start(const char *cfg, int w, int h, int fps)
{
    if (cfg) snprintf(g_sensor_cfg, sizeof(g_sensor_cfg), "%s", cfg);
    if (w > 0) g_w = w;
    if (h > 0) g_h = h;
    if (fps > 0) g_fps = fps;

#ifdef IC_PLATFORM_AK
    /* vi 部分由 camera 线程内按 venc_sample 时序做;此处只起线程 */
#else
    fprintf(stderr, "[ic_camera] 无平台编译,采集不可用(PC 单测模式)\n");
#endif
    g_run = 1;
    return pthread_create(&g_cam_tid, NULL, ic_camera_thread, NULL);
}

void ic_camera_stop(void)
{
    g_run = 0;
}

/* 抓拍一张静态图到 path(24bit BMP)。
 * 复用 ic_preview 的 ARGB8888 缓冲: 免 JPEG 库、免另开编码通道,
 * 由 ic_preview_save_bmp 落地为 BMP,记录页可按 lv_img 直接显示。
 * return: 0 成功; <0 出错 */
int ic_camera_snap(const char *path)
{
    if (!path || !ic_preview_is_on())
        return -1;
    return ic_preview_save_bmp(path);
}

/* ---- 平台实现线程 ---- */
#ifdef IC_PLATFORM_AK
static void *ic_camera_thread(void *arg)
{
    int ret;
    int dev_id = g_vi_dev;
    int chn_main = g_vi_chn;
    struct venc_param ve_param;
    int handle = -1;
    int frame_cnt = 0;

    /* vi 打开 */
    if (ak_vi_open(dev_id)) { printf("[cam] vi open fail\n"); return NULL; }
    if (g_sensor_cfg[0] && ak_vi_load_sensor_cfg(dev_id, g_sensor_cfg))
        printf("[cam] sensor cfg load fail(ignore)\n");

    /* 分辨率与属性 */
    {
        RECTANGLE_S res;
        if (0 == ak_vi_get_sensor_resolution(dev_id, &res)) {
            if (g_w <= 0) g_w = res.width;
            if (g_h <= 0) g_h = res.height;
        }
        /* dev attr */
        VI_DEV_ATTR dev_attr;
        memset(&dev_attr, 0, sizeof(dev_attr));
        /* 按 sample: 由实际 sensor 决定时序, 这里用默认即可通过设置 */
        ret = ak_vi_set_dev_attr(dev_id, &dev_attr);
        if (ret) { printf("[cam] vi set_dev_attr fail %d\n", ret); goto vi_fail; }
    }

    /* venc 参数 */
    memset(&ve_param, 0, sizeof(ve_param));
    ve_param.width  = (unsigned short)g_w;
    ve_param.height = (unsigned short)g_h;
    ve_param.fps    = (unsigned short)g_fps;
    ve_param.goplen = (unsigned short)(g_fps * 2);
    ve_param.target_kbps = IC_DEF_KBPS;
    ve_param.max_kbps    = IC_DEF_KBPS;
    ve_param.profile = PROFILE_MAIN;
    ve_param.br_mode = BR_MODE_CBR;
    ve_param.initqp  = 25;
    ve_param.minqp   = 20;
    ve_param.maxqp   = 48;
    ve_param.enc_out_type = H264_ENC_TYPE;
    ve_param.max_picture_size = (unsigned int)(g_w * g_h * 3 / 2 + 4096);

    ret = ak_venc_open(&ve_param, &handle);
    if (ret || handle < 0) { printf("[cam] venc open fail %d\n", ret); goto vi_fail; }
    g_venc_handle = handle;
    ak_venc_set_stream_buff(handle, 1 * 1024 * 1024);

    /* 使能 vi */
    {
        VI_CHN_ATTR chn_attr;
        memset(&chn_attr, 0, sizeof(chn_attr));
        ak_vi_set_chn_attr(chn_main, &chn_attr);
        if (ak_vi_enable_dev(dev_id)) { printf("[cam] vi enable_dev fail\n"); goto venc_fail; }
        if (ak_vi_enable_chn(chn_main)) { printf("[cam] vi enable_chn fail\n"); goto venc_fail; }
    }

    printf("[cam] camera %dx%d@%d running\n", g_w, g_h, g_fps);

    /* 采集循环 */
    while (g_run) {
        struct video_input_frame frame;
        struct video_stream stream;
        memset(&frame, 0, sizeof(frame));
        if (ak_vi_get_frame(chn_main, &frame)) {
            usleep(2000);
            continue;
        }
        /* 屏上预览(可选):把 NV12 帧按标尺喂给 preview 缓冲 */
        if (ic_preview_is_on())
            ic_preview_feed(frame.vi_frame.data, g_w, g_h);
        memset(&stream, 0, sizeof(stream));
        ret = ak_venc_encode_frame(handle, frame.vi_frame.data,
                                   frame.vi_frame.len, frame.mdinfo, &stream);
        if (ret == 0 && stream.data && stream.len) {
            int is_i = (stream.frame_type == FRAME_TYPE_I);
            /* 推给 RTSP / 抓拍 */
            ic_rtsp_h264_feed(stream.data, stream.len, is_i,
                              (unsigned long long)stream.ts);
            frame_cnt++;
        }
        if (stream.data) ak_venc_release_stream(handle, &stream);
        ak_vi_release_frame(chn_main, &frame);
    }

    ak_vi_disable_chn(chn_main);
    ak_vi_disable_dev(dev_id);
venc_fail:
    ak_venc_close(handle);
vi_fail:
    ak_vi_close(dev_id);
    g_run = 0;
    return NULL;
}
#else
/* 非平台: 空线程占位 */
static void *ic_camera_thread(void *arg)
{
    (void)arg;
    printf("[ic_camera] (PC) 无采集, 睡眠示意\n");
    while (g_run) usleep(200000);
    return NULL;
}
#endif
