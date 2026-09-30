/*
 * ic_mjpeg.h - HTTP MJPEG / 单帧 JPEG 收流(外部监控摄像头)
 *
 * 用途:外部摄像头预览的两条常见取流方式都走这里
 *   1) 摄像头自带的 MJPEG-over-HTTP(如 http://ip/video.mjpg、?action=stream);
 *   2) **HA 相机代理流**:http://<ha>:8123/api/camera_proxy_stream/<entity_id>
 *      (需要 Authorization: Bearer <长期令牌>,由调用方通过 hdr 传入)。
 * HA 这条特别有用:监控列表里已有的 camera.xxx 实体无需另外配置就能出画面。
 *
 * 实现:一次 GET + 顺序读取响应体,按 SOI(FFD8)..EOI(FFD9) 切出每帧 JPEG;
 * 支持 Transfer-Encoding: chunked(IP 摄像头与 HA 都用)与直接连续流;
 * multipart/x-mixed-replace 的边界字节会被自动忽略(不在 SOI..EOI 内)。
 * 断线自动重连(1.5s 起退避)。
 */
#ifndef _IC_MJPEG_H_
#define _IC_MJPEG_H_

/* 一帧 JPEG(完整,含 SOI/EOI)。返回非 0 表示调用方要求中止本次会话。 */
typedef int (*ic_mjpeg_frame_cb)(void * ctx, const unsigned char * jpg, int len,
                                 unsigned long long ts_ms);

/* 启动取流(内部单线程,自带重连)。
 * @url: http://[user:pass@]host[:port]/path[?query]
 * @hdr: 额外请求头一行(可为 NULL),如 "Authorization: Bearer xxxxx"
 * return: 0 已启动; <0 参数错 */
int  ic_mjpeg_start(const char * url, const char * hdr, ic_mjpeg_frame_cb cb, void * ctx);

/* 阻塞停止(至多约 1s) */
void ic_mjpeg_stop(void);
/* 非阻塞停止:只置标志,线程自行退出(切屏离开用,避免冻 UI) */
void ic_mjpeg_stop_async(void);

int  ic_mjpeg_state(void);                 /* 0 空闲 1 连接中 2 收流中 3 出错重连 */
int  ic_mjpeg_active(void);
int  ic_mjpeg_fps(void);
int  ic_mjpeg_stat(char * out, int cap);
const char * ic_mjpeg_url(void);

#endif /* _IC_MJPEG_H_ */