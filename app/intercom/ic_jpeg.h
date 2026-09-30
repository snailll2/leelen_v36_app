/*
 * ic_jpeg.h - 软件 JPEG 解码(基线),→ LVGL 32bpp 缓冲
 *
 * 为什么需要:外部监控摄像头(MJPEG 流:HTTP-MJPEG 或 RTSP 的 JPEG/90000 —— 后者
 * 正是原厂监视用的载荷)每帧都是独立 JPEG,不依赖 H.264 硬解。
 * 本板硬件解码器当前只开不吐帧(见 docs/ARCHITECTURE.md「监控链路与当前缺口」),
 * 且 MJPEG 软解在 640x360 量级下 CPU 可接受,故 MJPEG 一律走软解,硬解只留给 H264/H265。
 *
 * 解码器用 LVGL 自带 tjpgd(lvgl/src/extra/libs/sjpg/tjpgd.c,R0.03,已在本工程编译),
 * RGB888 输出 + 1/2·1/4·1/8 缩放解码;只支持**基线** JPEG(不支持的渐进式会返回负值)。
 */
#ifndef _IC_JPEG_H_
#define _IC_JPEG_H_

/* 解码 src/len 到 dst(dst_w x dst_h 的 LVGL 32bpp 缓冲:B,G,R,A)。
 * 内部按目标尺寸选缩放比再做最近邻落点,保持宽高比:居中 + 黑边。
 * return: 0 成功并写入 out_w/out_h(实际有效图像区,可为 NULL); <0 失败
 *   -1 参数错 / -2 不是 JPEG / -3 解码失败(非基线等)/ -4 工作区分配失败 */
int ic_jpeg_decode(const unsigned char * src, int len,
                   unsigned char * dst, int dst_w, int dst_h);

/* 同 ic_jpeg_decode,但强制最小缩放比 min_scale(1/2^min_scale):
 * 640x480 源在弱 CPU 上全尺寸(scale=0)IDCT 太慢会拖垮整个进程(实测 web 线程饿死),
 * 强制造 1/2 降采样解码(4x 省 IDCT)再最近邻放大到目标 —— 画质略降但帧率稳。 */
int ic_jpeg_decode_min_scale(const unsigned char * src, int len,
                             unsigned char * dst, int dst_w, int dst_h, int min_scale);

/* 诊断:最近一次解码耗时(ms)与源尺寸 */
int ic_jpeg_last_ms(void);
int ic_jpeg_last_size(int * w, int * h);

#endif /* _IC_JPEG_H_ */