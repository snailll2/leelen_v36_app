/*
 * ic_rtspc.h - 极小 RTSP 客户端(监控屏"看远端门口机/IPC")
 *
 * 为什么自写:目标机是 uClibc/ARMv5、64MB 内存,ffmpeg/live555 都太重;
 * 而 RTSP 收流只要 OPTIONS/DESCRIBE/SETUP/PLAY + TCP 交织 + RTP 解包,
 * 本仓库的服务端(ic_rtsp.c)已经把协议头这套写过一遍,这里是它的反向。
 *
 * 与原厂监视的对应关系(见 docs/VENDOR_INTERCOM_PROTOCOL.md):
 *  - 原厂门口机自带 Anyka RTSP 服务端(anyka_app.ini [rtsp_server]),
 *    所以**用标准 RTSP 客户端就能直接拉流**,不必先解出私有 SDP 信令端口;
 *  - 原厂 RTSP 客户端同样是 TCP 交织 + DIGEST,自写实现与真机行为对齐。
 *
 * 支持:H264 / H265 / MJPEG;TCP 交织(RTP/AVP/TCP);Basic 与 Digest 认证;
 *       SDP sprop-parameter-sets 取 SPS/PPS;断线自动重连。
 */
#ifndef _IC_RTSPC_H_
#define _IC_RTSPC_H_

#include <stdint.h>

/* 访问单元回调:au = Annex-B(H264/H265)或完整 JPEG(MJPEG)。
 * is_key 对 MJPEG 恒为 1。返回非 0 表示调用方要求中止本次会话。 */
typedef int (*ic_rtspc_frame_cb)(void * ctx, const unsigned char * au, int len,
                                 int is_key, int codec, unsigned long long ts_ms);

/* 启动拉流(内部单线程,自带重连)。
 * @url: rtsp://[user:pass@]host[:port][/path]
 * @user/@pass: 可传 NULL(也可直接写在 url 里)
 * return: 0 已启动; <0 参数错 */
int ic_rtspc_start(const char * url, const char * user, const char * pass,
                   ic_rtspc_frame_cb cb, void * ctx);

/* 停止并回收线程(阻塞至多约 1s) */
void ic_rtspc_stop(void);

/* 非阻塞停流:只置标志,线程自行退出(切屏离开用,避免冻 UI) */
void ic_rtspc_stop_async(void);

/* 状态:0=空闲 1=连接中 2=播放中 3=出错重连中 */
int ic_rtspc_state(void);
int ic_rtspc_active(void);                /* 线程在跑 */
int ic_rtspc_codec(void);                 /* -1 未定;0=H264 1=H265 2=MJPEG */
int ic_rtspc_stat(char * out, int cap);   /* 单行诊断 */

/* 源分辨率(从 SDP 的 sprop-parameter-sets 里的 SPS 解析,喂 ak_vdec 的源尺寸提示)。
 * return: 0 已知; <0 未知(此时应让调用方回落) */
int ic_rtspc_video_size(int * w, int * h);
const char * ic_rtspc_url(void);          /* 最近一次启动的 url */
int ic_rtspc_fps(void);                   /* 最近一秒收到的访问单元数 */

#endif /* _IC_RTSPC_H_ */