#ifndef IC_NET_AUDIO_H
#define IC_NET_AUDIO_H

/* =========================================================
 * ic_net_audio - 网络化双工对讲音频(UDP 裸 PCM + 抖动缓冲)
 *
 * 在 ic_audio(本机 ai/ao)之上提供跨机对讲:
 *   mic 采集(经 ic_audio_set_mic_cb 回灌本模块) -> UDP 发对端;
 *   UDP 收对端 -> 抖动 FIFO -> ic_audio_play_pcm 播喇叭。
 * 通话时(ic_net_audio_set_active(1))才收发,静默时零流量。
 * 对端地址默认群播到 255.255.255.255:60001,可 ic_net_audio_set_peer 改。
 * ========================================================= */

/* 本地/对端默认端口 */
#define IC_NET_AUDIO_PORT   60001

/*
 * ic_net_audio_start - 建 UDP 监听 + 收/播线程。
 * @local_port: 本机 UDP 端口(<=0 用默认)。return 0 成功。
 */
int ic_net_audio_start(int local_port);

/*
 * ic_net_audio_set_peer - 设定对端地址。ip=NULL 用广播。
 */
void ic_net_audio_set_peer(const char * ip, int port);

/*
 * ic_net_audio_set_active - 通话开关。on=1 收发对讲语音,on=0 静止。
 */
void ic_net_audio_set_active(int on);

/* 停止并释放 */
void ic_net_audio_stop(void);

#endif /* IC_NET_AUDIO_H */