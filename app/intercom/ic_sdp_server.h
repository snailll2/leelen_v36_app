#ifndef IC_SDP_SERVER_H
#define IC_SDP_SERVER_H
/* =========================================================
 * ic_sdp_server - 立林现场网**被叫**监听(来电)
 *
 * 主叫(拨号)走 ic_sdp_client;本模块监听 5060 的**呼入 INVITE**:
 *   收到 INVITE(0x01/0x02) → 振铃 + 通知 UI 切对讲屏 →
 *   ic_sdp_server_answer() 回 ACK(0x10, 被叫角色) → 双向 PCMA 音频(7078)
 *   ic_sdp_server_hangup() 回 HANDUP(0x14) → 复位。
 *
 * 与 ic_sdp_client 互斥(端口 5060/7078 唯一占用):
 *   ic_sdp_client_start 内部会先 stop 本模块;client_stop 后由调用方重启本模块。
 * 监听期间即绑定 7078(通话时收对端语音),与客户端一致绑 eth0。
 * ========================================================= */

/* 状态 */
#define IC_SDP_SVC_IDLE     0   /* 空闲监听 */
#define IC_SDP_SVC_RINGING  1   /* 呼入振铃中 */
#define IC_SDP_SVC_ACTIVE   2   /* 通话中 */

/* 起被叫监听(空闲/客户端停后调用)。已运行时无操作。返回 0 成功。 */
int ic_sdp_server_start(void);

/* 停(客户端接管前调用)。活跃/振铃中先发挂断信令并复位音频。 */
void ic_sdp_server_stop(void);

int  ic_sdp_server_running(void);
int  ic_sdp_server_state(void);                        /* 0/1/2 */
int  ic_sdp_server_peer(char * out, int cap);          /* 当前对端号码 */

/* 应答当前呼入:回 ACK + 停振铃 + 开双向音频。无呼入返回 -1。 */
int  ic_sdp_server_answer(void);

/* 挂断当前通话/呼叫:回 0x14 + 停音频,复位到空闲监听。 */
void ic_sdp_server_hangup(void);

/* 来电视频硬解接屏开关(2026-10-01)。on=1 开 / 0 关 / -1 只读,返回设置后的值。
 * ★默认关:推流 10~15s 必 SIGBUS(/data/ic_fault.log,崩在 ld-uClibc —— 疑似
 * "撤销 no-map 后的第二层崩"),真机门口机来电必推流,默认开等于来电必崩。
 * 出画本身已真机实证(door_sim video → 对讲屏 640×360 硬解画面)。
 * POST /api/sdp/srvvideo {"on":1} 运行期开(排障/验收用)。 */
int  ic_sdp_server_video(int on);

#endif /* IC_SDP_SERVER_H */
