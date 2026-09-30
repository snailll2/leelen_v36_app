/*
 * ic_sps.h - 从码流里取"源分辨率"(喂 ak_vdec 的 sc_width/sc_height)
 *
 * 为什么需要:官方 vdec 样例要求调用方给出**源分辨率**(--resolution),驱动不会自己
 * 从码流里推。RTSP/MJPEG 源的真实尺寸只能从 SPS(或 JPEG SOF)里读出来。
 */
#ifndef _IC_SPS_H_
#define _IC_SPS_H_

/* 从 Annex-B 缓冲里找第一个 H.264 SPS(NAL type 7),解析出宽高。
 * return: 0 成功并写入 w/h; <0 未找到/解析失败 */
int ic_sps_h264_scan(const unsigned char * buf, int len, int * w, int * h);

/* 直接解析一段 SPS NAL 数据(不含起始码,首字节可为 nal header 0x67 或裸 payload)。
 * return: 0 成功; <0 失败 */
int ic_sps_h264_parse(const unsigned char * sps, int len, int * w, int * h);

/* 从 JPEG(基线)里读尺寸(SOF0/SOF2 标记)。
 * return: 0 成功; <0 失败 */
int ic_jpeg_size(const unsigned char * jpg, int len, int * w, int * h);

#endif /* _IC_SPS_H_ */