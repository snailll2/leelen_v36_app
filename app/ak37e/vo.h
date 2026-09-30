#ifndef ANYKA_VO_H
#define ANYKA_VO_H

#include "base.h"

#include "include/ak_vo.h"
#include "include/ak_tde.h"

/* 立林对讲机 ACTUAL PANEL: SAT070BO30H21R23, MIPI 4-lane, 1024x600 横屏 RGB888.
 * 由初始 BSP 模板默认 800x1280(竖屏)改为生产屏尺寸(2026-09,任务#8)。 */
#define ANYKA_LCD_W 1024
#define ANYKA_LCD_H 600

typedef struct uint888
{
    unsigned char a;
    unsigned char b;
    unsigned char c;
}uint888;

extern struct ak_vo_layer_out anyka_gui_info; //gui图层结构体，包含图层的内存地址

//操控Anyka有关LCD屏幕接口，初始化相关内容，最后在LCD屏幕中创建一个GUI图层，用于用户绘画
void anyka_vo_init();

//打印LCD分辨率
void anyka_vo_print_resolution();

/* ---- 硬件视频层(VO VIDEO layer):YUV 帧直接交硬件缩放+合成,不做软件转色 ----
 * 依据 SDK 样例 ak_vdec_sample.c(demo_play_func + ak_vo_create_video_layer);
 * 用于监控页:省掉"软件 YUV→ARGB + LVGL 大图合成"这两步 CPU 大头。 */
int anyka_vo_video_layer_create(int w, int h, int left, int top);
int anyka_vo_video_layer_destroy(void);
/* 交一帧 YUV420SP(yuv=虚拟地址;pitch_* = 源 buffer 尺寸;w/h = 有效区;
 * left/top/dst_w/dst_h = 目标矩形)。返回 0 成功。 */
int anyka_vo_put_yuv(void * yuv, int pitch_w, int pitch_h, int w, int h,
                     int left, int top, int dst_w, int dst_h);
/* ★监控视频上屏的正式通路:YUV420SP 硬件转换+缩放后**直接写进 GUI 层**
 * (yuv 须为 DMA 内存;left/top/dst_w/dst_h = 目标矩形)。返回 0 成功。
 * 2026-09-25 真机实证:转换正确(BT.601 对得上)、UI 无损、判据可远程看 /api/snap。 */
int anyka_vo_put_yuv_to_gui(void * yuv, int pitch_w, int pitch_h, int w, int h,
                            int left, int top, int dst_w, int dst_h);
/* 同上,但用自建图案缓冲(探针,判据在 GUI 层缓冲里⇒截图可自证)。 */
int anyka_vo_probe_yuv_to_gui(void);
/* 重建 GUI 层:key_on=1 时带 colorkey(把键色像素判为透明 → 露出下面的视频层),
 * key_on=0 为普通层(回退)。用于验证"GUI 层不透明挡住视频层"这个判断。 */
int anyka_vo_gui_layer_recreate(int key_on);
/* 运行时开/关 GUI 层的 colorkey(走 ak_vo_set_layer_colorkey;建层时传的字段驱动可能忽略)。 */
int anyka_vo_gui_layer_set_ck(int on);
/* 挪 GUI 图层位置(实测"视频层是否被 GUI 层遮挡"用;移回 (0,0) 即恢复)。 */
int anyka_vo_gui_layer_shift(int left, int top);
/* 往 GUI 层填一块纯色矩形(键色测试用;VO 的 FILLRECT)。 */
int anyka_vo_fill_rect(int left, int top, int w, int h, unsigned int rgb);
/* 探针:GUI 层改 ARGB8888 + 视频窗 alpha=0(逐像素 alpha 透明)。判据看**面板**;
 * 探完用 anyka_vo_gui_layer_recreate(0) 回 RGB888。 */
int anyka_vo_probe_argb_alpha(int left, int top, int w, int h);

#endif