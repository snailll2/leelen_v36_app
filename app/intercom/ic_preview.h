#ifndef IC_PREVIEW_H
#define IC_PREVIEW_H

/* =========================================================
 * ic_preview - 屏上摄像头预览缓冲
 *
 * camera 线程抓到的 YUV420SP(NV12)帧,按最近邻缩放后
 * 转 ARGB8888 写入本模块固定缓冲(LVGL lv_color_t 的 32bit
 * 内存布局 B,G,R,A),供 LVGL 的 lv_img 直接当图源渲染。
 * 纯软件转换,作为无 TDE/VO 视频层的保底方案;CPU 可接受下
 * 用于屏上监看,其它场景可被硬件叠层替代。
 * ========================================================= */

/* 预览目标分辨率(可按需调小省 CPU) */
#define IC_PREV_W   640
#define IC_PREV_H   360

/* 初始化(清零缓冲、复位开关)。 */
void ic_preview_init(void);

/* 使能/关闭预览。返回上一状态。 */
int  ic_preview_set_enable(int on);
int  ic_preview_is_on(void);

/* camera 线程逐帧调用:仅当使能且达到分发节奏时才真正转换。
 * nv12 = 一帧 YUV420SP(Y + 交织UV),src_w/src_h 为源分辨率。
 * 返回 1 表示本帧已刷新预览缓冲,0 表示跳过。 */
int  ic_preview_feed(const unsigned char *nv12, int src_w, int src_h);

/* 取 ARGB8888 预览缓冲(大小 = IC_PREV_W*IC_PREV_H*4)。重复调用同指针。 */
unsigned char * ic_preview_buf(void);

/* 把当前预览缓冲存为 24bit BMP 到 path。返回 0 成功。
 * 抓拍落地用(无需 JPEG 库,记录页直接按 BMP 显示)。 */
int ic_preview_save_bmp(const char * path);

/* 通用版:把任意 ARGB8888(B,G,R,A)缓冲存为 24bit BMP。
 * 监控屏的**远端**画面(ic_vdec 解出的缓冲)走这里落地,与本地抓拍同格式。 */
int ic_preview_save_bmp_ex(const char * path, const unsigned char * argb, int w, int h);

/* 把预览缓冲清成黑底(切到远端镜头时避免留上一帧残影) */
void ic_preview_clear(void);

#endif /* IC_PREVIEW_H */