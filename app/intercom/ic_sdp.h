#ifndef IC_SDP_H
#define IC_SDP_H
/* =========================================================
 * ic_sdp - 立林现场网监控/对讲/解锁协议核心(2026-09-21 逆向)
 *
 * 依据 docs/VENDOR_INTERCOM_PROTOCOL.md §4(真机抓包 + 固件反汇编双证):
 *
 *   UDP:5060 载荷 =
 *     [0..26]  27B 明文头:
 *               [0..2]  D1 D2 D5
 *               [3..4]  01 04        u16 LE 0x0401
 *               [5..6]  FF FF        u16 LE 0xFFFF
 *               [7..10] 会话号 u32 LE ★ AES-128-ECB 密钥由它派生
 *               [11]    mode         (0=INVITE族 1=ACK族 2=动作族)
 *               [12]    11           常量
 *               [13..16] 总长 u32 LE
 *               [17..21] From 5B 号码
 *               [22..26] To   5B 号码
 *     [27..-2] AES-128-ECB( 12B 子头 + SDP文本 + 0x00 补零到 16 倍数 )
 *               子头: [0..3]=len(文本)+9 | [4]=cmd | [5]=mode | [6..7]=role(主叫ffff/被叫0) | [8..11]=token
 *     [-1]     LRC = (-sum(整包前 len-1 字节)) & 0xff
 *
 *   命令码 cmd: 0x01 呼叫INVITE / 0x02 监视INVITE / 0x10 ACK / 0x11 短ACK
 *               0x14 挂断 / 0x15 hook(门口机能力清单) / 0x16 开门解锁 / 0x17 rec
 *
 *   AES 密钥(固件 FUN_8001da70,素材 ASCII "<aes@leelen.com>" 重排):
 *     b0..b3 = sid 的 4 字节(小端)
 *     key[0..3]  = b1 & {0x6c,0x65,0x6e,0x2e}
 *     key[4..7]  = b3 ^ {0x3c,0x61,0x65,0x73}
 *     key[8..11] = b0 | {0x63,0x6f,0x6d,0x3e}
 *     key[12..15]= b2 + {0x40,0x6c,0x65,0x65}
 *
 *   5B 号码: 8 位 = FF + 4 对 BCD; 9 位 = 个位(无 FF)+ 4 对 BCD(低位在前)。
 *
 * 本模块只做"协议编解码",无平台依赖(仅用 ic_aes 的 ECB),可独立编译自测。
 * ========================================================= */
#include <stdint.h>

#define IC_SDP_HDR        27
#define IC_SDP_MAGIC_A    0xD1
#define IC_SDP_MAGIC_B    0xD2
#define IC_SDP_MAGIC_C    0xD5

/* 命令码(子头 [4] ) */
#define IC_SDP_CMD_INVITE   0x01   /* 呼叫/对讲 */
#define IC_SDP_CMD_MONITOR  0x02   /* 监视 */
#define IC_SDP_CMD_ACK      0x10   /* 应答 */
#define IC_SDP_CMD_ACK_SHORT 0x11  /* 短应答 */
#define IC_SDP_CMD_HANDUP   0x14   /* 挂断 */
#define IC_SDP_CMD_HOOK     0x15   /* hook(门口机能力清单) */
#define IC_SDP_CMD_OPEN     0x16   /* 开门解锁 */
#define IC_SDP_CMD_REC      0x17

/* mode(线头 [11] 与子头 [5] ) */
#define IC_SDP_MODE_INVITE  0
#define IC_SDP_MODE_ACK     1
#define IC_SDP_MODE_ACT     2

/* 号码字符串 → 5B 编码(FF 前缀 8 位 / 无 FF 9 位)。s 形如 "0006-0001"。 */
void ic_sdp_num5_encode(const char * s, unsigned char out5[5]);

/* 5B → 号码字符串,写 out(cap ≥ 16)。 */
void ic_sdp_num5_to_str(const unsigned char in5[5], char * out, int cap);

/* AES-128-ECB 密钥:由会话号 sid 派生(素材 "<aes@leelen.com>" 重排,见头注释)。 */
void ic_sdp_key_from_sid(uint32_t sid, unsigned char key[16]);

/* 组包:mode/cmd 由调用方给,role=0xFFFF(主叫)/0x0000(被叫)。
 * text 即 SDP 文本(如 "From=0006-3001?1\nTo=0006-0001\n")。
 * out 需 ≥ 27 + ((12+strlen(text)+15)&~15) + 1;返回整包长度(==头里长度字段)。 */
int ic_sdp_build(uint32_t sid, uint32_t token, int cmd, int mode, int role,
                 const char * my, const char * peer, const char * text,
                 unsigned char * out, int cap);

/* 解析:校验 magic + LRC,解密,回填字段。成功 0;错误返回负值(-1 格式/-2 LRC/-3 长度)。 */
int ic_sdp_parse(const unsigned char * pkt, int len,
                 uint32_t * sid_out, int * mode_out,
                 char from5[5], char to5[5],
                 int * cmd_out, uint32_t * token_out,
                 char * text_out, int text_cap);

/* 自检:用真机抓包样本(2026-09-21 pac.pcapng)验证 build/parse/key/num5。
 * 全部通过返回 0,否则返回首个失败项编号。 */
int ic_sdp_selftest(void);

#endif /* IC_SDP_H */
