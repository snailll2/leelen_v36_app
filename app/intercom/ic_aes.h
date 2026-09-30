/*
 * ic_aes.h - AES-128-CBC + 立林发现报文用的 IV 派生
 *
 * 依据(Ghidra 反汇编,见 docs/VENDOR_INTERCOM_PROTOCOL.md §3):
 *   · 发现报文(FIND/ANSWER/NOTIFY,端口 9876)的**载荷**是 AES-128-CBC:
 *       密钥 = "h9sv5JUzjeJKW81z"(16 字节,镜像 0x8075dc50,原样硬编码)
 *       IV   = f(GroupId)   见 ic_aes_iv_from_gid():逐字节 AND/XOR/OR/ADD 变换
 *       填充 = 无 PKCS#7;长度向上取整到 16 的倍数(构造侧 pad 区是 memset 过的 0)
 *   · 加密入口 FUN_800bb01c(dst, src, len, iv, key),解密入口 FUN_800bb168(...)
 *   · 组 ID 由 config 0xB4 取 8 字节,`set_groupid <十进制>` 写小端
 *
 * 说明:IV 派生的**源字节顺序**由反汇编推得(memcpy(&g[0], &gid, 8) 的 8 个字节依次为
 * g0..g7),尚无真机密文可对照 —— ic_aes_selftest() 只校验 AES 本体(标准向量),
 * IV 那一段需等真机报文回来再核对。
 */
#ifndef _IC_AES_H_
#define _IC_AES_H_

#include <stdint.h>

#define IC_AES_KEY_LEN   16
#define IC_AES_BLOCK     16

/* 发现报文的硬编码密钥(镜像 0x8075dc50) */
extern const unsigned char IC_AES_DISC_KEY[IC_AES_KEY_LEN];

/* 由 GroupId 派生 IV:gid = 8 字节(配置里存的字节序,原样) */
void ic_aes_iv_from_gid(const unsigned char gid[8], unsigned char iv[IC_AES_BLOCK]);

/* CBC 加/解密。长度自动向上取整到 16 的倍数(与构造侧一致,不加 PKCS#7)。
 * out 需 >= ((len+15)/16)*16 字节;返回实际写出的字节数,<0 失败 */
int ic_aes_cbc_encrypt(unsigned char * out, const unsigned char * in, int len,
                       const unsigned char iv[IC_AES_BLOCK], const unsigned char key[IC_AES_KEY_LEN]);
int ic_aes_cbc_decrypt(unsigned char * out, const unsigned char * in, int len,
                       const unsigned char iv[IC_AES_BLOCK], const unsigned char key[IC_AES_KEY_LEN]);

/* ECB(现场网 5060 信令用,无 CBC 链)。填充按 0 补到 16 倍数,返回实际字节数,<0 失败 */
int ic_aes_ecb_encrypt(unsigned char * out, const unsigned char * in, int len,
                       const unsigned char key[IC_AES_KEY_LEN]);
int ic_aes_ecb_decrypt(unsigned char * out, const unsigned char * in, int len,
                       const unsigned char key[IC_AES_KEY_LEN]);

/* 便捷:发现报文载荷解密(key 固定,IV 由 gid 派生) */
int ic_aes_disc_decrypt(unsigned char * out, const unsigned char * in, int len,
                        const unsigned char gid[8]);

/* 自测:FIPS-197 C.1(单块)+ NIST SP 800-38A F.2.1(CBC)。
 * 通过返回 0,失败返回首个失败项编号;打印一行结果 */
int ic_aes_selftest(void);

#endif /* _IC_AES_H_ */