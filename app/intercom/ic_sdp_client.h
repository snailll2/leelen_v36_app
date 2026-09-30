#ifndef IC_SDP_CLIENT_H
#define IC_SDP_CLIENT_H
/* =========================================================
 * ic_sdp_client - 立林现场网监控/对讲/解锁客户端(设备侧 UDP)
 *
 * 协议见 ic_sdp.h / docs §9.25~§9.27。本模块跑一个后台线程,单会话:
 *   INVITE(0x0001 呼叫 / 0x0002 监视) → 门口机应答 →
 *   收视频 RTP(9078,明文 H.264)落盘 + 每 5s 发 RTCP RR →
 *   断流 >3s 自动重发 INVITE → 0x0216 解锁 / 0x0214 挂断。
 *
 * 依赖设备现场网 eth0 的现场 IP(与门口机同网段)。
 * ========================================================= */
#include <stdint.h>

/* 会话类型 */
enum ic_sdp_kind { IC_SDP_KIND_MONITOR = 0, IC_SDP_KIND_CALL = 1 };

/* 视频编码模式:协商用。
 *  JPEG=1  **默认(安全)**:只请求 JPEG,门禁屏软解 + Web MJPEG 预览,640x480@~9fps。
 *          ★ 2026-09-22 真机实测:H.264 硬解(AUTO/H264)会**打崩内核整机重启**,
 *            即使参数对齐官方样例、取帧只留 UI 线程也一样。故默认 JPEG。
 *  AUTO=0  发 H264+JPEG 双编码(原厂做法,协商落 H264)→ **会触发硬解崩溃,仅实验用**
 *  H264=2  强制按 H264 → 同上,仅实验用
 */
#define IC_SDP_CODEC_AUTO 0
#define IC_SDP_CODEC_JPEG 1
#define IC_SDP_CODEC_H264 2
/* H264_ONLY=3:INVITE 只写一条 Video=H264/90000(不带 JPEG 那条)。
 * 2026-09-23 实机:门禁 0006-0001 对"H264+JPEG 双条"回 **0x11 短 ACK(不给媒体)**,
 * 而当初 Mac 探针真拿到 720p H.264 用的就是单条(sdp_vendor_probe.py:91)。
 * 用于判定"H.264 到底能不能协商起来" —— 崩溃与否另说。 */
#define IC_SDP_CODEC_H264_ONLY 3

/* 设置视频编码模式(须在 ic_sdp_client_start 前调用;默认 AUTO)。 */
void ic_sdp_client_set_codec(int codec);
/* 每 7s 的 LISTEN/保活开关与子头 cmd(on<0=不改;默认开/sub=0x0216)。 */
void ic_sdp_client_set_keepalive(int on, int sub);

/* 设置 INVITE 的 Resolution 档(测试门禁 JPEG 编码采样用;默认 "4,3,0")。 */
void ic_sdp_client_set_resolution(const char * r);

/* 起会话(阻塞建线程,立即返回)。peer_ip 为门口机 IP,my_num/peer_num 为号码。
 * outfile 为视频落盘路径(NULL 不落盘;Phase4 接入显示屏后可去掉)。
 * 返回 0 成功。 */
int ic_sdp_client_start(const char * peer_ip, const char * peer_num,
                        const char * my_num, int kind, const char * outfile);

/* 开门解锁(发 0x0216)。 */
void ic_sdp_client_unlock(void);

/* 解锁指定门禁(临时会话解锁,Web 独立用):
 *   - 当前会话 peer 相同且已应答 → 直接解锁,返回 0
 *   - 无会话 → 临时 INVITE→ACK→0x0216→挂断→停止,返回 0
 *   - 有会话但对端不同 → 不打扰当前监控,返回 -2
 *   - 建会话/等 ACK 失败 → -1
 * ip/peer/my 需预先解析(peer=门口机号码,my=本机号码)。 */
int ic_sdp_client_unlock_num(const char * ip, const char * peer, const char * my);

/* 挂断(发 0x0214)并复位会话。 */
void ic_sdp_client_hangup(void);

/* 停止会话并释放线程/套接字。 */
void ic_sdp_client_stop(void);

/* 一行状态(线程安全):当前阶段/包数/字节/重拉次数。 */
int ic_sdp_client_status(char * out, int cap);

/* 便捷访问器(线程安全,供 UI 状态渲染) */
int  ic_sdp_client_running(void);
/* 当前会话实际在对哪台门口机;未运行返回空串(见实现注释:切门禁判据必须用它) */
const char * ic_sdp_client_peer_num(void);
/* 当前会话种类:0 监视 / 1 对讲;未运行 -1(见实现注释) */
int  ic_sdp_client_kind(void);
/* 当前会话协商(实际)视频编码:IC_SDP_CODEC_JPEG/H264;0=未知/未运行 */
int  ic_sdp_client_codec(void);
/* 主动向门禁发 HOOK(0x15) 查能力清单(疑含 GroupId):回包由收包日志打印 */
void ic_sdp_client_hook(void);
int  ic_sdp_client_call_connected(void);   /* 会话运行且对端已应答(呼叫接通) */
long ic_sdp_client_pkts(void);
long ic_sdp_client_bytes(void);

/* ---- 对讲双向音频(PCMA/8000, RTP 7078) ----
 * 下行:把对端来的 RTP 音频包(12B RTP + A-law)解码成 PCM 送喇叭。
 * 上行:把本端 mic 的 16bit PCM 编码成 A-law,打成 RTP(PT=8)发给对端。
 * 两者均被 ic_sdp_client(CALL 主叫)与 ic_sdp_server(被叫)复用。 */
int  ic_sdp_audio_play_rtp(const unsigned char * rtp, int len);
void ic_sdp_audio_send_rtp(int fd, const char * ip, int port,
                           uint32_t * seq, uint32_t * ts, uint32_t ssrc,
                           const short * pcm, int nsamples);

#endif /* IC_SDP_CLIENT_H */
