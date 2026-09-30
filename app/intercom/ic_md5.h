/*
 * ic_md5.h - 极简 MD5(RTSP Digest 认证用)
 *
 * 只为一处用途:算 RTSP/HTTP Digest 的 response。不对外暴露其它能力。
 * 主机可编译(无平台依赖),便于用测试向量自测。
 */
#ifndef _IC_MD5_H_
#define _IC_MD5_H_

/* 输出 16 字节二进制摘要到 out(长度不足 33 的文本缓冲请用 ic_md5_hex) */
void ic_md5(const unsigned char * data, unsigned int len, unsigned char out[16]);

/* 输出 32 字节小写十六进制 + '\0',out 至少 33 字节 */
void ic_md5_hex(const unsigned char * data, unsigned int len, char * out33);

/* 便捷:对 C 字符串做 md5 十六进制(等价 ic_md5_hex(s, strlen(s), out)) */
void ic_md5_hex_str(const char * s, char * out33);

#endif /* _IC_MD5_H_ */