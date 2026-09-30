/*
 * ic_h264_rtp.h - H264 NAL -> RTP 打包(FU-A 分包 + 单 NAL)
 * 纯逻辑、不依赖平台 API,可独立编译做单元测试。
 *
 * 约定:
 *  - 输入:annex-b 裸 H264 流(含 00 00 00 01 / 00 00 01 start code)
 *  - 输出:完整 RTP 报文(含 12 字节 RTP 头),写入用户 buffer
 *  - 一个 NAL 可能被拆成多个 RTP 包,每次产出即回调/返回一段
 */
#ifndef _IC_H264_RTP_H_
#define _IC_H264_RTP_H_

#include <stdint.h>

/* RTP 固定头长度 */
#define IC_RTP_FIXED_HDR     12

/* H264 RTP payload type(与 SDP rtpmap 一致) */
#define IC_H264_PT           96

/* 单包最大承载(考虑 MTU,不含 RTP 头) */
#define IC_H264_MAX_PAYLOAD  1200

/* NAL 单元类型 */
#define IC_NAL_SPS       7
#define IC_NAL_PPS       8
#define IC_NAL_IDR       5
#define IC_NAL_SEI       6

struct ic_rtp_pkt {
    unsigned char *buf;         /* 完整 RTP 报文 */
    int            len;         /* 报文长度 */
    int            is_marker;   /* RTP M 位:一帧最后一个包 */
};

/* RTP 会话发送回调:由调用方提供,每产出一个包调用一次 */
typedef int (*ic_rtp_send_cb)(const unsigned char *rtp_pkt, int len,
                              int is_marker, void *cb_ctx);

/*
 * ic_h264_feed - 喂一帧 annex-b H264(可含多 NAL)。
 * @data: 编码器产出的整帧(起始通常 00 00 00 01 + SPS/PPS + IDR slice 等)
 * @len
 * @frame_ts: RTP timestamp(单位 90kHz,通常 = (pts_ms * 90))
 * @seq_init: 本帧起始 RTP 序号
 * @send: 回调(不能为 NULL)
 * @cb_ctx
 * return: 实际发包数;<=0 出错
 */
int ic_h264_feed_annexb(const unsigned char *data, int len,
                        uint32_t frame_ts, uint16_t seq_init,
                        ic_rtp_send_cb send, void *cb_ctx);

/*
 * 工具:在一段 annex-b 里找下一个 start code
 * 返回偏移(start code 起始),找不到返回 -1
 */
int ic_h264_find_next_nal(const unsigned char *d, int len, int off);

/*
 * 工具:提取 NAL header 的类型(去掉 start code 后第 1 字节 & 0x1f)
 * 返回 -1 若越界
 */
int ic_h264_nal_type(const unsigned char *d, int len, int nal_off);

#endif /* _IC_H264_RTP_H_ */
