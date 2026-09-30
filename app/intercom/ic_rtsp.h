/*
 * ic_rtsp.h - 极简 RTSP 服务器(单路 H264, RTP/AVP/TCP interleaved)
 * 协议行为对齐原厂固件:rtsp://ip[:port]/ ;Basic 鉴权;SETUP Transport 用
 * "RTP/AVP/TCP;unicast;interleaved=0-1"(与真机客户端互通的关键)。
 * 纯 socket 自写,不依赖外部流媒体库。
 */
#ifndef _IC_RTSP_H_
#define _IC_RTSP_H_

#include "ic_common.h"

/*
 * ic_rtsp_server_start - 启动 RTSP 服务器线程.
 * @port: 监听端口(默认 554,<=0 用默认)
 * @user/@pass: Basic 鉴权账号(NULL 或空串=不鉴权)
 * @sdp_sps/@sdp_pps: H264 参数集(用于 DESCRIBE 应答的 SDP),
 *        可为 NULL,在收到首个 IDR 前缓存后补发.
 * @cb_send: 拉流会话建立后,camera 线程通过回调把 H264 帧喂进来:
 *        原型函数从 ic_rtsp_h264_feed 获得.
 * return: 0 成功
 */
int ic_rtsp_server_start(int port, const char *user, const char *pass);

/*
 * ic_rtsp_server_stop
 */
void ic_rtsp_server_stop(void);

/*
 * ic_rtsp_h264_feed - camera 线程把编码帧推给 RTSP 服务器内部打包/发送。
 * @data: annex-b H264 帧
 * @len
 * @is_iframe
 * @ts_ms: 毫秒时间戳(内部转 90kHz)
 * 由 ic_camera 回调里调用,无拉流会话时直接丢弃(轻量)。
 */
void ic_rtsp_h264_feed(const unsigned char *data, int len,
                       int is_iframe, unsigned long long ts_ms);

/* 是否有活跃拉流会话(供抓拍/省电判断) */
int ic_rtsp_has_client(void);

#endif /* _IC_RTSP_H_ */
