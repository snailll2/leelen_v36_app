/* ic_scale.h — 素材一次性重采样(主题 PNG → 目标盒等大位图)
 *
 * 为什么需要它(2026-09-19):
 *   LVGL8 的 lv_img 在"对象比缩放后的图大"时会**在对象内平铺**图片
 *   (lv_img.c draw_img 里的 coords_tmp 双层循环),所以"offset 居中 + zoom 铺满"
 *   的做法只要整数截断差一个像素就会在边上多刷一条;contain 场景(等比缩放后
 *   只占盒子一部分)更是成片重复 —— 用户看到的"卡片背景图横向平铺"即此。
 *   把素材在加载时直接重采样成与盒子等大的位图,建 lv_img 时 zoom=256、offset=0、
 *   对象尺寸=位图尺寸 → 平铺循环恒走一次,且每帧绘制退化为按行整块拷贝。
 *
 * 语义:
 *   cover=1 等比放大到铺满,居中裁边(不留空,可能裁掉两端);
 *   cover=0 等比缩放到整体可见,居中,四周用边缘像素外延补齐(不重复、不透明)。
 */
#ifndef IC_SCALE_H
#define IC_SCALE_H

/* src/dst 均为 4 字节/像素(RGBA 或 BGRA,本函数按字节搬运,与通道序无关)。
 * 返回 0 成功,-1 参数非法/内存不足。src == dst 不允许。 */
int ic_scale_rgba(const unsigned char * src, int sw, int sh,
                  unsigned char * dst, int dw, int dh, int cover);

#endif