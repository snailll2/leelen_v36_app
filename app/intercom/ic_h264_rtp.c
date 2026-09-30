/*
 * ic_h264_rtp.c - H264 NAL -> RTP(FU-A / 单包) 纯逻辑实现
 * 独立于平台可单测。
 */
#include <string.h>
#include <stdio.h>
#include "ic_h264_rtp.h"

/* 找 start code;支持 4 字节(0x00000001)与 3 字节(0x000001) */
static int find_start_code(const unsigned char *d, int len, int off)
{
    int i;
    if (off < 0) off = 0;
    for (i = off; i + 3 < len; i++) {
        if (d[i] == 0 && d[i+1] == 0) {
            if (d[i+2] == 1) return i;                    /* 00 00 01 */
            if (d[i+2] == 0 && i+3 < len && d[i+3] == 1)  /* 00 00 00 01 */
                return i;
        }
    }
    return -1;
}

int ic_h264_find_next_nal(const unsigned char *d, int len, int off)
{
    return find_start_code(d, len, off);
}

int ic_h264_nal_type(const unsigned char *d, int len, int nal_off)
{
    int sc_len;
    if (nal_off < 0 || nal_off >= len) return -1;
    /* 跳过 start code 前缀 */
    sc_len = 4;
    if (nal_off + 3 < len && d[nal_off+3] == 1) sc_len = 3; /* 4字节码则sc_len=4已含在+3处 */
    if (d[nal_off+2] == 1) sc_len = 3;
    if (nal_off + sc_len >= len) return -1;
    return d[nal_off + sc_len] & 0x1f;
}

/* 本 NAL 的 payload 起始(越过 start code)与长度 */
static int nal_payload(const unsigned char *d, int len, int sc_off, int *payload_len)
{
    int sc = 3;
    if (sc_off + 3 < len && d[sc_off+3] == 1) sc = 4;
    else if (sc_off + 2 < len && d[sc_off+2] == 1) sc = 3;
    *payload_len = len - (sc_off + sc);
    return sc_off + sc;   /* payload 偏移(含 NAL header 1 字节) */
}

/* 写 12 字节 RTP 头(小端字节序输出网络序统一用大端写) */
static void rtp_write_header(unsigned char *b,
                             uint16_t seq, uint32_t ts,
                             uint32_t ssrc, int marker,
                             unsigned char pt)
{
    b[0] = 0x80;                                 /* v2, no P/X/CC */
    b[1] = (unsigned char)((marker ? 0x80 : 0) | (pt & 0x7f));
    b[2] = (unsigned char)(seq >> 8);
    b[3] = (unsigned char)(seq & 0xff);
    b[4] = (unsigned char)(ts >> 24);
    b[5] = (unsigned char)((ts >> 16) & 0xff);
    b[6] = (unsigned char)((ts >> 8) & 0xff);
    b[7] = (unsigned char)(ts & 0xff);
    b[8]  = (unsigned char)(ssrc >> 24);
    b[9]  = (unsigned char)((ssrc >> 16) & 0xff);
    b[10] = (unsigned char)((ssrc >> 8) & 0xff);
    b[11] = (unsigned char)(ssrc & 0xff);
}

/* 组装并回调一个包 */
static int emit(const unsigned char *rtp, int rtp_len, int marker,
                ic_rtp_send_cb send, void *cb_ctx)
{
    if (!send) return -1;
    return send(rtp, rtp_len, marker, cb_ctx);
}

/*
 * 打包一个 NAL payload(已含 1 字节 NAL header)。
 * nal_type != FU 类型时:若整包可装下则单包;否则 FU-A。
 */
static int pack_nal(const unsigned char *nal, int nal_len, int nal_type,
                    uint16_t *seq, uint32_t ts, uint32_t ssrc,
                    ic_rtp_send_cb send, void *cb_ctx)
{
    unsigned char rtp[IC_RTP_FIXED_HDR + IC_H264_MAX_PAYLOAD + 64];
    int count = 0;

    /* 整包放得下 => 单 NAL 单元 */
    if (nal_len <= IC_H264_MAX_PAYLOAD) {
        rtp_write_header(rtp, (*seq)++, ts, ssrc, 1, IC_H264_PT);
        memcpy(rtp + IC_RTP_FIXED_HDR, nal, nal_len);
        if (emit(rtp, IC_RTP_FIXED_HDR + nal_len, 1, send, cb_ctx) < 0) return -1;
        return 1;
    }

    /* FU-A 分包 */
    {
        unsigned char fu_hdr = (unsigned char)((nal[0] & 0xe0) | 28); /* F,A + FU-A */
        unsigned char fu_ind = (unsigned char)(0x80 | (nal[0] & 0x1f));/* S=1 + type */
        int off = 1;
        while (off < nal_len) {
            int chunk = IC_H264_MAX_PAYLOAD;
            if (nal_len - off <= IC_H264_MAX_PAYLOAD)
                chunk = nal_len - off;
            rtp_write_header(rtp, (*seq)++, ts, ssrc, 0, IC_H264_PT);
            rtp[IC_RTP_FIXED_HDR] = fu_hdr;
            rtp[IC_RTP_FIXED_HDR + 1] = fu_ind;
            memcpy(rtp + IC_RTP_FIXED_HDR + 2, nal + off, chunk);
            /* 最后一个分片:清 S 置 E + M */
            if (off + chunk >= nal_len) {
                rtp[IC_RTP_FIXED_HDR] = (unsigned char)(fu_hdr & ~0x80);
                rtp[IC_RTP_FIXED_HDR + 1] = (unsigned char)(fu_ind & ~0x80);
                emit(rtp, IC_RTP_FIXED_HDR + 2 + chunk, 1, send, cb_ctx);
            } else {
                emit(rtp, IC_RTP_FIXED_HDR + 2 + chunk, 0, send, cb_ctx);
            }
            off += chunk;
            count++;
        }
    }
    return count;
}

int ic_h264_feed_annexb(const unsigned char *data, int len,
                        uint32_t frame_ts, uint16_t seq_init,
                        ic_rtp_send_cb send, void *cb_ctx)
{
    int off = 0, total = 0, sc;
    uint16_t seq = seq_init;
    uint32_t ssrc = 0x1111aaaa;

    while ((sc = find_start_code(data, len, off)) >= 0) {
        int payload_len;
        int nal_off = nal_payload(data, len, sc, &payload_len);
        int nal_type;
        int next = find_start_code(data, len, sc + 3);
        /* NAL 结束 = 下一个 start code;可能截断于帧尾 */
        if (next >= 0) payload_len = next - nal_off;
        else payload_len = len - nal_off;
        if (payload_len <= 0) { off = sc + 4; continue; }

        nal_type = data[nal_off] & 0x1f;
        /* SPS/PPS 等非视频编码数据也照发,便于解码器上线 */
        {
            int n = pack_nal(data + nal_off, payload_len, nal_type,
                             &seq, frame_ts, ssrc, send, cb_ctx);
            if (n < 0) return -1;
            total += n;
        }
        off = sc + 4;
        if (next < 0) break;
    }
    return total;
}
