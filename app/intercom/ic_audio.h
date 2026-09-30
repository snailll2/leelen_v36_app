/*
 * ic_audio.h - 双工对讲:采音(ai) + 放音(ao) + AEC 回声消除
 * 语义对齐原厂:voice_info[voice].is_mask == SPK_RING_OPEN 表示振铃/免打扰状态。
 * 链路(参考 ak_ai_sample/ak_ao_sample):
 *   ai: ak_ai_open -> set_source(MIC) -> set_aec/nr/agc -> start_capture
 *       -> get_frame(pcm) -> release_frame
 *   ao: ak_ao_open -> ak_ao_send_frame(pcm)
 */
#ifndef _IC_AUDIO_H_
#define _IC_AUDIO_H_

#include "ic_common.h"

/*
 * ic_audio_start - 启动双工音频.
 * @rate: 采样率(8000/16000)
 * @bits / @chn
 * return: 0 成功
 */
int ic_audio_start(int rate, int bits, int chn);

/* 停止 */
void ic_audio_stop(void);

/*
 * ic_audio_play_ring - 播放振铃/提示音(对接文件播放抽象)。
 * @disturb: 1=免打扰屏蔽(不响), 0=正常响 —— 对齐 SPK_RING_OPEN。
 * return: 0 成功
 */
int ic_audio_play_ring(int disturb);

/* 停止放音/静音(通话挂断等) */
int ic_audio_stop_play(void);

/* 对讲帧线程的主循环体,内部调 ai/ao;外部每帧轮询调用或线程自跑 */
void ic_audio_intercom_loop(void);

/*
 * ic_audio_set_call - 呼叫状态开关。
 * on=1 进入通话(禁振铃、强制 AEC/AGC);on=0 挂断并停止放音。
 */
int ic_audio_set_call(int on);

/* 采集外发回调:每帧 mic PCM 交给对端(网络/RTP 对讲)。
 * 支持**多订阅**:ic_audio_set_mic_cb(槽0,兼容旧)/ ic_audio_mic_add(追加)。
 * 网络对讲与 SDP 现场网对讲可并存,各自用 active 标志决定是否发包。 */
typedef void (*ic_audio_mic_cb)(unsigned char *pcm, unsigned int len, void *opaque);
int ic_audio_set_mic_cb(ic_audio_mic_cb cb, void *opaque);
int ic_audio_mic_add(ic_audio_mic_cb cb, void *opaque);   /* 追加订阅,返回槽位/-1 */
void ic_audio_mic_del(ic_audio_mic_cb cb);                 /* 取消订阅 */

/* 把对端来的话音 PCM(<=4096B)送入喇叭播放。return 0 成功。 */
int ic_audio_play_pcm(const unsigned char *pcm, unsigned int len);

#endif /* _IC_AUDIO_H_ */
