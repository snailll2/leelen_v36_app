/* ic_sdp.c - 立林现场网 SDP 协议核心(监控/对讲/解锁),见 ic_sdp.h 头注释 */
#include <string.h>
#include <stdio.h>
#include "ic_sdp.h"
#include "ic_aes.h"

/* ---------------- 5B 号码 ---------------- */
void ic_sdp_num5_encode(const char * s, unsigned char out5[5])
{
    unsigned char d[10];
    int nd = 0, i;
    for (i = 0; s[i] && nd < 10; i++)
        if (s[i] >= '0' && s[i] <= '9') d[nd++] = (unsigned char)(s[i] - '0');
    for (i = 0; i < 5; i++) out5[i] = 0;
    if (nd <= 8) {
        out5[0] = 0xFF;
        out5[1] = (unsigned char)(d[6] * 10 + d[7]);
        out5[2] = (unsigned char)(d[4] * 10 + d[5]);
        out5[3] = (unsigned char)(d[2] * 10 + d[3]);
        out5[4] = (unsigned char)(d[0] * 10 + d[1]);
    } else {
        out5[0] = d[8];
        out5[1] = (unsigned char)(d[6] * 10 + d[7]);
        out5[2] = (unsigned char)(d[4] * 10 + d[5]);
        out5[3] = (unsigned char)(d[2] * 10 + d[3]);
        out5[4] = (unsigned char)(d[0] * 10 + d[1]);
    }
}

void ic_sdp_num5_to_str(const unsigned char in5[5], char * out, int cap)
{
    char buf[16];
    /* 编码是"低位对在前": [4]=d0d1 [3]=d2d3 [2]=d4d5 [1]=d6d7(8位FF前缀时)
     * 8 位 → "%02d%02d-%02d%02d" (由 [4][3] 组前半, [2][1] 组后半)
     * 9 位 → 前面多个个位 in5[0] */
    if (in5[0] == 0xFF)
        snprintf(buf, sizeof buf, "%02d%02d-%02d%02d", in5[4], in5[3], in5[2], in5[1]);
    else
        snprintf(buf, sizeof buf, "%02d%02d-%02d%02d-%d", in5[4], in5[3], in5[2], in5[1], in5[0]);
    if (cap > 0) snprintf(out, (size_t)cap, "%s", buf);
}

/* ---------------- AES 密钥派生(FUN_8001da70) ---------------- */
void ic_sdp_key_from_sid(uint32_t sid, unsigned char key[16])
{
    unsigned char b0 = (unsigned char)(sid & 0xff);
    unsigned char b1 = (unsigned char)((sid >> 8) & 0xff);
    unsigned char b2 = (unsigned char)((sid >> 16) & 0xff);
    unsigned char b3 = (unsigned char)((sid >> 24) & 0xff);
    key[0]  = (unsigned char)(b1 & 0x6c);
    key[1]  = (unsigned char)(b1 & 0x65);
    key[2]  = (unsigned char)(b1 & 0x6e);
    key[3]  = (unsigned char)(b1 & 0x2e);
    key[4]  = (unsigned char)(b3 ^ 0x3c);
    key[5]  = (unsigned char)(b3 ^ 0x61);
    key[6]  = (unsigned char)(b3 ^ 0x65);
    key[7]  = (unsigned char)(b3 ^ 0x73);
    key[8]  = (unsigned char)(b0 | 0x63);
    key[9]  = (unsigned char)(b0 | 0x6f);
    key[10] = (unsigned char)(b0 | 0x6d);
    key[11] = (unsigned char)(b0 | 0x3e);
    key[12] = (unsigned char)((b2 + 0x40) & 0xff);
    key[13] = (unsigned char)((b2 + 0x6c) & 0xff);
    key[14] = (unsigned char)((b2 + 0x65) & 0xff);
    key[15] = (unsigned char)((b2 + 0x65) & 0xff);
}

/* ---------------- 组包 ---------------- */
int ic_sdp_build(uint32_t sid, uint32_t token, int cmd, int mode, int role,
                 const char * my, const char * peer, const char * text,
                 unsigned char * out, int cap)
{
    if (!out || !text || !my || !peer || cap < 64) return -1;
    int tlen = (int)strlen(text);
    unsigned char pt[512];
    if (12 + tlen > (int)sizeof pt) return -1;

    /* 明文 = 12B 子头 + SDP 文本 */
    pt[0] = (unsigned char)((tlen + 9) & 0xff);
    pt[1] = (unsigned char)(((tlen + 9) >> 8) & 0xff);
    pt[2] = pt[3] = 0;
    pt[4] = (unsigned char)cmd;
    pt[5] = (unsigned char)mode;
    pt[6] = (unsigned char)(role & 0xff);
    pt[7] = (unsigned char)((role >> 8) & 0xff);
    pt[8]  = (unsigned char)(token & 0xff);
    pt[9]  = (unsigned char)((token >> 8) & 0xff);
    pt[10] = (unsigned char)((token >> 16) & 0xff);
    pt[11] = (unsigned char)((token >> 24) & 0xff);
    memcpy(pt + 12, text, (size_t)tlen);

    unsigned char key[16];
    ic_sdp_key_from_sid(sid, key);
    int ctlen = ic_aes_ecb_encrypt(out + 27, pt, 12 + tlen, key);
    if (ctlen < 0) return -1;

    int total = IC_SDP_HDR + ctlen + 1;
    if (total > cap) return -1;

    out[0] = IC_SDP_MAGIC_A; out[1] = IC_SDP_MAGIC_B; out[2] = IC_SDP_MAGIC_C;
    out[3] = 0x01; out[4] = 0x04;               /* 0x0401 LE */
    out[5] = 0xFF; out[6] = 0xFF;
    out[7]  = (unsigned char)(sid & 0xff);
    out[8]  = (unsigned char)((sid >> 8) & 0xff);
    out[9]  = (unsigned char)((sid >> 16) & 0xff);
    out[10] = (unsigned char)((sid >> 24) & 0xff);
    out[11] = (unsigned char)mode;
    out[12] = 0x11;
    out[13] = (unsigned char)(total & 0xff);
    out[14] = (unsigned char)((total >> 8) & 0xff);
    out[15] = (unsigned char)((total >> 16) & 0xff);
    out[16] = (unsigned char)((total >> 24) & 0xff);
    ic_sdp_num5_encode(my, out + 17);
    ic_sdp_num5_encode(peer, out + 22);

    /* LRC = -sum(整包前 total-1 字节) */
    unsigned sum = 0;
    for (int i = 0; i < total - 1; i++) sum += out[i];
    out[total - 1] = (unsigned char)(0 - sum);
    return total;
}

/* ---------------- 解析 ---------------- */
int ic_sdp_parse(const unsigned char * pkt, int len,
                 uint32_t * sid_out, int * mode_out,
                 char from5[5], char to5[5],
                 int * cmd_out, uint32_t * token_out,
                 char * text_out, int text_cap)
{
    if (!pkt || len < IC_SDP_HDR + 17) return -1;
    if (pkt[0] != IC_SDP_MAGIC_A || pkt[1] != IC_SDP_MAGIC_B || pkt[2] != IC_SDP_MAGIC_C)
        return -1;

    /* LRC */
    unsigned sum = 0;
    for (int i = 0; i < len - 1; i++) sum += pkt[i];
    if (pkt[len - 1] != (unsigned char)(0 - sum)) return -2;

    int ctlen = len - IC_SDP_HDR - 1;
    if (ctlen < 16 || (ctlen & 15)) return -3;

    uint32_t sid = (uint32_t)pkt[7] | ((uint32_t)pkt[8] << 8) |
                   ((uint32_t)pkt[9] << 16) | ((uint32_t)pkt[10] << 24);
    unsigned char key[16];
    ic_sdp_key_from_sid(sid, key);
    unsigned char pt[512];
    if (ctlen > (int)sizeof pt) return -4;
    ic_aes_ecb_decrypt(pt, pkt + IC_SDP_HDR, ctlen, key);

    if (sid_out) *sid_out = sid;
    if (mode_out) *mode_out = pkt[11];
    if (from5) memcpy(from5, pkt + 17, 5);
    if (to5)   memcpy(to5,   pkt + 22, 5);
    if (cmd_out) *cmd_out = pt[4];
    if (token_out)
        *token_out = (uint32_t)pt[8] | ((uint32_t)pt[9] << 8) |
                     ((uint32_t)pt[10] << 16) | ((uint32_t)pt[11] << 24);

    if (text_out && text_cap > 0) {
        int tl = ctlen - 12;
        if (tl > text_cap - 1) tl = text_cap - 1;
        memcpy(text_out, pt + 12, (size_t)tl);
        text_out[tl] = 0;
        /* 去掉尾部 0x00 */
        while (tl > 0 && text_out[tl - 1] == 0) text_out[--tl] = 0;
    }
    return 0;
}

/* ---------------- 自检(真机样本) ---------------- */
/* 样本取自 2026-09-21 pac.pcapng 抓包,逐字节与固件组包对照验证。 */
static const char V_INVITE_HEX[] =
    "d1d2d50104ffff0a0000000011bc000000ff011e0600ff01000600"
    "23ab25c7a0f61f02a40cb1be5b5ece009a638b46f3f991517a152b05976c265057"
    "b002dbe5004b6cd842b6b4b6a9f0a8429f6fabddfbe905fa29acb77677c9a9d3ded"
    "bc9ba48c57da4f72bd698f479bc21af8885db13c7b9162cacda4711b1fe50c3bf4d"
    "ed7d2c5e99181905fd2cf962fc88e5c9d382de72b96145e66d074559dbd4f2ea5ac9"
    "52da128dd4e8c432496152faa25635418aae507761544ba326c03d";
static const char V_REPLY_HEX[] =
    "d1d2d50104ffffc5008e1a01114c000000ff01000600ff00000000"
    "53f2889fa9d44ea37d7a809feb914e5ed190022570ebdbf859c6f7e901d3f3c825e8"
    "41ce56b7861920923872f6f84c06f5";
static const char V_UNLOCK_HEX[] =
    "d1d2d50104ffff0300000002114c000000ff011e0600ff01000600"
    "ea57142578d59e4f97d05cebdf9961db5b74098492e0c2f159784f7a864b43bdc4eb"
    "45d4b842491e9c7b3101143f8e8321";

static int hex2bin(const char * h, unsigned char * out, int cap)
{
    int n = 0;
    for (; h[0] && h[1] && n < cap; h += 2) {
        unsigned v = 0;
        for (int k = 0; k < 2; k++) {
            char c = h[k];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= (unsigned)(c - '0');
            else if (c >= 'a' && c <= 'f') v |= (unsigned)(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v |= (unsigned)(c - 'A' + 10);
        }
        out[n++] = (unsigned char)v;
    }
    return n;
}

int ic_sdp_selftest(void)
{
    int fail = 0;

    /* 1) 密钥派生: sid=10 → 0x00000000 3c616573 6b6f6f3e 406c6565 */
    {
        unsigned char k[16];
        ic_sdp_key_from_sid(10, k);
        static const unsigned char want[16] = {0x00,0x00,0x00,0x00,0x3c,0x61,0x65,0x73,
                                               0x6b,0x6f,0x6f,0x3e,0x40,0x6c,0x65,0x65};
        if (memcmp(k, want, 16) != 0) return 1;
    }

    /* 2) 5B 编码 */
    {
        unsigned char n5[5];
        ic_sdp_num5_encode("0006-3001", n5);
        static const unsigned char want[5] = {0xff, 0x01, 0x1e, 0x06, 0x00};
        if (memcmp(n5, want, 5) != 0) return 2;
        ic_sdp_num5_encode("0006-0001", n5);
        static const unsigned char want2[5] = {0xff, 0x01, 0x00, 0x06, 0x00};
        if (memcmp(n5, want2, 5) != 0) return 3;
        char s[16];
        ic_sdp_num5_to_str(want, s, sizeof s);
        if (strcmp(s, "0006-3001") != 0) return 4;
    }

    /* 3) build 逐字节复现真机 INVITE(sid=10, cmd=0x02 监视, 188B) */
    {
        unsigned char want[512];
        int wl = hex2bin(V_INVITE_HEX, want, sizeof want);
        unsigned char got[512];
        static const char text[] =
            "From=0006-3001?1\nTo=0006-0001\nAudio=PCMA/8000\nAudioPort=7078\n"
            "Video=H264/90000\nVideo=JPEG/90000\nVideoPort=9078\n"
            "Resolution=4,3,0\nGroupId=0\n";
        int gl = ic_sdp_build(10, 0x0fa4cc16, IC_SDP_CMD_MONITOR, IC_SDP_MODE_INVITE,
                              0xFFFF, "0006-3001", "0006-0001", text, got, sizeof got);
        if (gl != wl || memcmp(got, want, (size_t)wl) != 0) {
            printf("[sdp] selftest: INVITE 重建不一致 (build=%d want=%d)\n", gl, wl);
            return 5;
        }
    }

    /* 4) build 逐字节复现真机解锁(sid=3, cmd=0x16 open, 76B) */
    {
        unsigned char want[256];
        int wl = hex2bin(V_UNLOCK_HEX, want, sizeof want);
        unsigned char got[256];
        static const char text[] = "From=0006-3001?1\nTo=0006-0001\n";
        int gl = ic_sdp_build(3, 0x5c2f5144, IC_SDP_CMD_OPEN, IC_SDP_MODE_ACT,
                              0xFFFF, "0006-3001", "0006-0001", text, got, sizeof got);
        if (gl != wl || memcmp(got, want, (size_t)wl) != 0) {
            printf("[sdp] selftest: UNLOCK 重建不一致 (build=%d want=%d)\n", gl, wl);
            return 6;
        }
    }

    /* 5) parse 恢复真机应答(sid=445513925, cmd=0x10 ack, 76B) */
    {
        unsigned char pkt[256];
        int pl = hex2bin(V_REPLY_HEX, pkt, sizeof pkt);
        uint32_t sid = 0, token = 0;
        int mode = -1, cmd = -1;
        char from5[5], to5[5], text[128];
        if (ic_sdp_parse(pkt, pl, &sid, &mode, from5, to5, &cmd, &token, text, sizeof text) != 0)
            return 7;
        if (sid != 445513925) return 8;
        if (cmd != IC_SDP_CMD_ACK || mode != IC_SDP_MODE_ACK) return 9;
        if (strstr(text, "From=0006-0001?4") == NULL) return 10;
    }

    printf("[sdp] selftest OK (真机样本 INVITE/UNLOCK/应答 逐字节复现)\n");
    return fail;
}
