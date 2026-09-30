/*
 * ic_vdec.h - 硬件视频解码(Anyka AKV/mpi_vdec) → LVGL 可直接显示的 32bpp 缓冲
 *
 * 用途:监控屏看**远端**画面(门口机/IPC 推来的 H264/H265/MJPEG)。
 * 写法严格对齐 AnyCloud37E SDK 官方样例
 * (anycloud_bsp/.../platform/sample/vdec/ak_vdec_sample.c):
 *   ak_vdec_open(vdec_type=H264/MJPEG/HEVC, output_type=**AK_YUV420SP**,
 *                sc_width/sc_height = **源分辨率**, frame_buf_num=3,
 *                stream_buf_size=[300k,96M] 且 4k 对齐)
 *   ak_vdec_send_stream(单元, NONBLOCK(1)) → ak_vdec_get_frame → release_frame
 *   **有限输入(文件/单张 JPEG)必须先 ak_vdec_end_stream 才会吐帧**
 * 三个"想当然"的坑(2026-09-19 实测):
 *   1) output_type 用 ARGB8888 → 只在应用内 open 成功但永不吐帧;样例一律 YUV420SP;
 *   2) sc_width/height 传显示尺寸 → 错,那是**源**尺寸;传错等于配置无效;
 *   3) 自己"按文档"加 ak_vdec_frame_decode 强制出帧 → 会把进程带崩,样例从不调用。
 */
#ifndef _IC_VDEC_H_
#define _IC_VDEC_H_

#include <stdint.h>

/* 编解码类型(与 ak_common_video.h 的 encode_output_type 对齐) */
#define IC_VDEC_H264   0
#define IC_VDEC_H265   1
#define IC_VDEC_MJPEG  2

/* 运行期偏好(诊断用,须在 open 前设置):
 * @out_kind: 保留(当前固定 AK_YUV420SP,与官方 sample 一致)
 * @use_sc:   -1=自动 0=不用缩放(sc=0) 1=用 sc 缩放到目标尺寸 */
void ic_vdec_set_pref(int out_kind, int use_sc);

/* 设置显示缓冲尺寸(须在 open 前;默认 640x360)。
 * 解码器按**源尺寸**出帧,本模块负责缩放到这个尺寸。 */
void ic_vdec_set_out(int w, int h);

/* 打开解码器。
 * @src_w/@src_h: **源分辨率提示**(官方 sample 的 --resolution,驱动需要它;
 *                传 0 表示未知 → 回落 1280x720)
 * 输出 AK_YUV420SP(官方 sample 实测的内存输出格式),内部软转 LVGL 32bpp。 */
int ic_vdec_open(int src_w, int src_h, int codec);

void ic_vdec_close(void);
int  ic_vdec_is_open(void);

/* 送一个访问单元(Annex-B:H264/H265 含起始码;MJPEG 为完整 JPEG 帧)。
 * return: 0 已送入; <0 失败(未打开/缓冲不足) */
int ic_vdec_push(const unsigned char * data, int len);

/* 取一帧并写入内部显示缓冲。返回 1 = 本缓冲已刷新(调用方 invalidate 显示);
 * 0 = 当前无新帧; <0 = 解码出错 */
int ic_vdec_pull(void);

/* 喂一帧并同线程立刻取回(见实现注释:必须同线程,否则 UI 忙时永远取不到) */
int ic_vdec_feed_get(const unsigned char * data, int len);

/* ★硬件上屏通路:取一帧后**不软转**,直接把解码器那块 DMA YUV 交给 VO 做
 * YUV→RGB888 转换+缩放,写进 GUI 图层缓冲(left/top/dst_w/dst_h = 目标矩形)。
 * return: 1 已上屏;0 无新帧;-1 未打开;-2 VO 失败(调用方应回落 ic_vdec_pull 软转)。
 * 用法:UI 线程定时器里代替 ic_vdec_pull()(省掉曾占 300-600ms/帧的软转+软缩放)。 */
int ic_vdec_pull_to_gui(int left, int top, int dst_w, int dst_h);

/* 给"喂帧线程"那条路(MJPEG/SDP 门禁:mon_jpeg_cb → ic_vdec_feed_get)设定硬件上屏目标。
 * on=1 时 feed_get 不再软转,改走 ic_vdec_pull_to_gui(on=0 恢复软转)。 */
void ic_vdec_set_gui_target(int on, int left, int top, int w, int h);
/* Web 投屏用:解码帧此刻在屏上的落点(硬转直写 GUI 层的矩形)。
 * return 1 = 视频窗活着(带出矩形);0 = 没有活动视频窗(Web 端别走"复用原始帧"那条)。 */
int  ic_vdec_gui_rect(int * x, int * y, int * w, int * h);
/* ★停滞自愈用:尝试关掉解码器(万一解码线程卡在厂商库里、正持着互斥,则**不阻塞**直接返回 0)
 * 下一次喂帧时 ic_vdec 会自己重开(见 ic_monitor 的帧停滞看门狗)。return 1=已关,0=没关掉。 */
int ic_vdec_trylock_reopen(void);

/* 通知"输入结束"(对应 ak_vdec_end_stream):源是**有限文件/单张 JPEG** 时必须调,
 * 否则解码器不吐帧(官方 sample 就是发完文件先 end_stream 再 get_frame)。
 * 直播流(RTSP)不需要调。 */
void ic_vdec_end_input(void);

/* 内部显示缓冲(LVGL TRUE_COLOR 32bpp,大小 out_w*out_h*4) */
unsigned char * ic_vdec_buf(void);
int  ic_vdec_w(void);
int  ic_vdec_h(void);
/* s_buf 在最近 max_age_ms 内被 ic_vdec_pull 更新过?(0=没有/从没出过帧)
 * 对讲屏拿它区分"正在来的门口机画面"与"旧会话残留的末帧"。 */
int  ic_vdec_buf_fresh(int max_age_ms);

/* 统计/诊断文本(单行,供 /api/monitor 与日志) */
int  ic_vdec_stat(char * out, int cap);

#endif /* _IC_VDEC_H_ */