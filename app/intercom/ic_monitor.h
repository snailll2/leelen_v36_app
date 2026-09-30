#ifndef IC_MONITOR_H
#define IC_MONITOR_H

/* =========================================================
 * ic_monitor - 监控屏(屏上摄像头预览)
 *
 * 进入本屏打开 ic_preview(由 camera 线程喂帧),LVGL 定时器
 * 周期性刷新 lv_img;离开时关闭以省 CPU。
 *
 *   ic_monitor_init()    初始化预览缓冲 + LVGL 图源/定时器
 *   ic_monitor_on_enter() 打开预览(切到 Monitor 时)
 *   ic_monitor_on_leave() 关闭预览(切走 Monitor 时)
 * ========================================================= */

/* 诊断(GET /api/monitor):当前镜头/源 + 拉流与解码状态一行文本 */
int  ic_monitor_stat(char * out, int cap);
/* H.264 队列/喂送诊断行(telnet 不稳,/api/monitor 是排查这类问题的唯一稳定通道) */
int  ic_monitor_h264_stat(char * out, int cap);

/* 抓拍一次当前监视画面(本机预览或远端解码缓冲),落盘到相册目录。
 * 返回 0 成功;path_out 收到落地文件路径(可 NULL)。 */
int  ic_monitor_snap_now(char * path_out, int cap);

/* 异步请求(HTTP 线程安全):open>0 打开监控屏;lens>=0 切到该镜头。
 * 实际动作在 UI 线程的常驻定时器里执行。 */
void ic_monitor_request(int open, int lens);

/* 诊断:把本地 Annex-B 裸流文件当监视画面回放(H264/H265),用于在没有
 * 摄像头/远端源时验证"硬件解码 → 屏上显示 → 抓拍"这条链。
 * 需在 UI 线程调用(内部会创建喂流线程)。返回 0 成功。 */
int  ic_monitor_play_file(const char * path, int fps);

/* 异步版(HTTP 线程安全):请求 UI 线程执行文件回放 */
void ic_monitor_request_file(const char * path, int fps);

/* 诊断:选解码器输出格式/是否缩放(见 ic_vdec_set_pref 语义) */
void ic_monitor_set_vdec_pref(int out_kind, int use_sc);

/* H264/H265 硬件解码开关(默认关:本 BSP 的 VDEC 实测会让内核崩;MJPEG 软解不受影响) */
void ic_monitor_set_hw(int on);
/* SDP MJPEG 硬解运行期开关(实验用;默认关=纯软解) */
void ic_monitor_set_mjhw(int on);
/* ★VO 硬转上屏运行期开关:1=解码帧交 VO 做 YUV→RGB888+缩放直接写进 GUI 层(省 CPU),
 * 0=老路径(自己软转 ARGB 塞 LVGL)。默认由 env IC_VO_GUI 决定(未设=关)。 */
void ic_monitor_set_vogui(int on);
void ic_monitor_stop_file(void);

/* 外部源(ic_sdp_client 现场网监控等)喂一帧 JPEG 到监控屏:软解→显示缓冲→请求刷新。
 * 线程安全(只置标志,UI 定时器消费);未开监控屏时静默丢弃。 */
void ic_monitor_feed_jpeg(const unsigned char * jpg, int len);

/* SDP 现场网 H.264 帧(完整 AU,Annex-B)喂入:硬解上屏。收流线程调;取帧在 UI 定时器。 */
void ic_monitor_feed_h264(const unsigned char * au, int len);

/* SDP 现场网监控专用:切到监控屏 + 激活硬解消费(不切镜头,避免 refresh_source 关硬解)。 */
void ic_monitor_sdp_start(void);
void ic_monitor_sdp_stop(void);

/* 对讲(CALL)用:只开/关 SDP 视频消费,不切监控屏(对讲屏显示门口机画面)。 */
void ic_monitor_sdp_set_active(int on);
/* 对讲屏轮询 SDP 视频(UI 线程):有解码缓冲拉一帧并返回 32bpp 缓冲;否则 NULL。 */
unsigned char * ic_monitor_sdp_poll(void);

/* Web /api/door/stream:最近一帧原始 JPEG 缓冲(预览用)。len 经 len_out 带出。
 * ⚠️该指针随时可能被生产者 realloc 换掉(use-after-free)—— Web 侧请用下面的 copy 版。 */
const unsigned char * ic_monitor_last_jpeg(int * len_out);
/* Web 侧安全取帧:锁内拷贝一份出来(调用方 free)。返回 0 成功,-1 无帧/内存不足。
 * 门禁预览流、/api/snap、Web 投屏"复用原始帧"三条路都走这里。 */
int ic_monitor_copy_last_jpeg(unsigned char ** out, int * len_out);
/* 丢掉缓存原始帧(切门禁/停会话):否则 Web 预览/投屏还拿上一台的画面 */
void ic_monitor_forget_cached_frame(void);
/* Web 投屏用:门禁/远端视频此刻在屏上的落点(矩形)。
 * return 1 = 有正在上屏的门禁画面(带出矩形);0 = 没有 ⇒ Web 端别走"复用原始帧"。 */
int ic_monitor_video_rect(int * x, int * y, int * w, int * h);
/* Web MJPEG 多帧流用:最近一帧单调序号(帧到就 +1)。 */
long ic_monitor_last_jpeg_seq(void);
/* 现在是否是"H.264 硬解直显"的活会话(无门口机原始 JPEG 可复用 → 预览需补帧)。 */
int ic_monitor_hw_preview_active(void);
/* H.264 会话预览补帧:VENC 抓屏上视频窗区域 → JPEG,并缓存进 lastjpg(seq/ms 更新)。
 * 返回 malloc 缓冲(调用方 free),失败 NULL。调用方须持 ic_web 的 s_heavy_mx。 */
unsigned char * ic_monitor_preview_capture(int * outlen);

void ic_monitor_init(void);
void ic_monitor_on_enter(void);
void ic_monitor_on_leave(void);

#endif /* IC_MONITOR_H */