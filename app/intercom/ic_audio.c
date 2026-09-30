/*
 * ic_audio.c - 双工对讲:采音(ai) + 放音(ao) + AEC/AGC 回声消除
 *
 * 语义对齐原厂固件: voice_info.is_mask / SPK_RING_OPEN(振铃免打扰)。
 * 真实平台: 定义 IC_PLATFORM_AK 使用 ak_ai/ak_ao;
 * PC 单测模式: 空实现(不改 AK 硬件,仅状态占位)。
 *
 * 完善内容(音视频闭环):
 *   - 通话时强制 AEC/AGC(回声/增音),让对讲扬声器不啸叫;
 *   - 采集帧回调(ic_audio_set_mic_cb):把 mic PCM 外发给对端(RTP/网络),复用 g_ic.audio_hook;
 *   - ic_audio_play_pcm:接收对端 PCM 送入喇叭播放(收话音);
 *   - ic_audio_play_ring:真播 ring wav 文件(免打扰屏蔽时静默),不再只是 printf;
 *   - ic_audio_set_call:呼叫状态机(通话中禁振铃)。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>
#include <sys/stat.h>

#include "ic_common.h"
#include "ic_audio.h"
#include "ic_action.h"

#ifdef IC_PLATFORM_AK
#include "ak_common.h"
#include "ak_log.h"
#include "ak_ai.h"
#include "ak_ao.h"
#include "ak_common_audio.h"
#endif

/* ---------- 状态 ---------- */
static int g_rate = IC_DEF_SAMPLE_RATE;
static int g_bits = IC_DEF_SAMPLE_BIT;
static int g_chn  = IC_DEF_AUDIO_CHN;
static volatile int g_audio_run = 0;
static volatile int g_call_on = 0;       /* 通话中:禁振铃 */
static volatile int g_ring_playing = 0;  /* 振铃线程在跑 */

#ifdef IC_PLATFORM_AK
static int g_ai_id = -1;
static int g_ao_id = -1;
#endif

/* 免打扰:置位则压制振铃(对齐 SPK_RING_OPEN 的反义) */
static volatile int g_disturb = 0;

/* 采集外发回调(对讲/网络),支持多订阅(最多 4 路) */
#define IC_AUDIO_MIC_MAX 4
static ic_audio_mic_cb g_mic_cb[IC_AUDIO_MIC_MAX] = { NULL, NULL, NULL, NULL };
static void *g_mic_opaque[IC_AUDIO_MIC_MAX] = { NULL, NULL, NULL, NULL };

/* 振铃音文件候选路径(真机目录布局) */
static const char * const g_ring_candidates[] = {
    "/usr/ring/ring.wav",
    "/usr/config/ring.wav",
    "/etc/ring.wav",
    "/usr/audio/ring.wav",
};
#define IC_RING_CAND_SIZE \
    (sizeof(g_ring_candidates) / sizeof(g_ring_candidates[0]))

/* ---------- 对外:免打扰 ---------- */
int ic_audio_set_disturb(int on) { g_disturb = on ? 1 : 0; return 0; }

/* ------- 采集外发回调注册(槽0=兼容旧接口) ------- */
int ic_audio_set_mic_cb(ic_audio_mic_cb cb, void *opaque)
{
    g_mic_cb[0] = cb;
    g_mic_opaque[0] = opaque;
    return 0;
}

/* 追加订阅:对讲/网络可并存(各自用 active 标志决定是否发包)。返回槽位或 -1。 */
int ic_audio_mic_add(ic_audio_mic_cb cb, void *opaque)
{
    for (int i = 0; i < IC_AUDIO_MIC_MAX; i++)
        if (!g_mic_cb[i]) { g_mic_cb[i] = cb; g_mic_opaque[i] = opaque; return i; }
    return -1;
}

void ic_audio_mic_del(ic_audio_mic_cb cb)
{
    for (int i = 0; i < IC_AUDIO_MIC_MAX; i++)
        if (g_mic_cb[i] == cb) { g_mic_cb[i] = NULL; g_mic_opaque[i] = NULL; }
}

/* ------- 通话开关:通话中禁振铃;强制 AEC/AGC ------- */
int ic_audio_set_call(int on)
{
    g_call_on = on ? 1 : 0;
    if (!g_call_on) ic_audio_stop_play();   /* 挂断停止放音 */
#ifdef IC_PLATFORM_AK
    if (g_ai_id >= 0) {
        struct ak_audio_aec_attr aec;
        memset(&aec, 0, sizeof(aec));
        aec.enable = on ? 1 : 1;            /* AEC 常开,通话必须 */
        aec.tail = 0;                       /* 0 = 使用默认 */
        ak_ai_set_aec_attr(g_ai_id, &aec);
        ak_ai_enable_agc(g_ai_id, 1);
    }
#endif
    return 0;
}

/* ------- 一小段 wav 播放:振铃/提示音 ------- */
static void *ring_wav_thread(void *arg)
{
    (void)arg;
#ifdef IC_PLATFORM_AK
    const char *path = NULL;
    int i;
    struct stat st;
    for (i = 0; i < (int)IC_RING_CAND_SIZE; i++) {
        if (stat(g_ring_candidates[i], &st) == 0 && st.st_size > 64) {
            path = g_ring_candidates[i]; break;
        }
    }
    if (path && g_ao_id >= 0) {
        unsigned char *buf = malloc((size_t)st.st_size);
        if (buf) {
            FILE *fp = fopen(path, "rb");
            if (fp) {
                size_t n = fread(buf, 1, (size_t)st.st_size, fp);
                fclose(fp);
                /* 跳过 44 字节 WAV 头,后续逐块送 ao */
                unsigned char *p = buf + 44;
                size_t remain = n > 44 ? n - 44 : 0;
                while (remain > 0 && g_ring_playing && g_audio_run) {
                    int chunk = remain > 4096 ? 4096 : (int)remain;
                    int sent = 0;
                    ak_ao_send_frame(g_ao_id, p, chunk, &sent);
                    p += chunk; remain -= (size_t)chunk;
                    usleep(20000);
                }
            }
            free(buf);
        }
    }
#endif
    g_ring_playing = 0;
    ic_action_set_call_state(IC_CALL_IDLE);
    return NULL;
}

/* 振铃:disturb=1 屏蔽或通话中不响;真正振铃时上报 call_state=ring */
int ic_audio_play_ring(int disturb)
{
    if (disturb || g_call_on || g_ring_playing) return 0;
    g_ring_playing = 1;
    ic_action_set_call_state(IC_CALL_RING);
#ifndef IC_PLATFORM_AK
    printf("[audio] (PC) ring beep\n");
    g_ring_playing = 0;
    ic_action_set_call_state(IC_CALL_IDLE);
#else
    pthread_t tid;
    pthread_create(&tid, NULL, ring_wav_thread, NULL);
    pthread_detach(tid);
#endif
    return 0;
}

int ic_audio_stop_play(void)
{
    if (g_ring_playing) ic_action_set_call_state(IC_CALL_IDLE);
    g_ring_playing = 0;
#ifdef IC_PLATFORM_AK
    if (g_ao_id >= 0) ak_ao_clear_frame_buffer(g_ao_id);
#endif
    return 0;
}

/* 对端接收的话音 PCM 送喇叭播放 */
int ic_audio_play_pcm(const unsigned char *pcm, unsigned int len)
{
#ifdef IC_PLATFORM_AK
    if (!pcm || len == 0 || g_ao_id < 0) return -1;
    int sent = 0;
    return ak_ao_send_frame(g_ao_id, (unsigned char *)pcm, (int)len, &sent);
#else
    (void)pcm; (void)len;
    return 0;
#endif
}

/* ---------- 对讲主循环:采->发/回放、收->放 ---------- */
static void audio_frame_capture_play_loop(void)
{
#ifdef IC_PLATFORM_AK
    struct frame pcm;
    int ai_len = 0;
    if (g_ai_id >= 0) ak_ai_get_frame_length(g_ai_id, &ai_len);
    while (g_audio_run) {
        memset(&pcm, 0, sizeof(pcm));
        if (g_ai_id >= 0 && ak_ai_get_frame(g_ai_id, &pcm, 0) == 0) {
            /* 外发:先把 mic PCM 交回调(网络/RTP 对端),再本地环回便于 AEC 验证 */
            if (pcm.data && pcm.len > 0) {
                int any = 0;
                for (int i = 0; i < IC_AUDIO_MIC_MAX; i++)
                    if (g_mic_cb[i]) {
                        g_mic_cb[i](pcm.data, (unsigned int)pcm.len, g_mic_opaque[i]);
                        any = 1;
                    }
                if (!any && g_ao_id >= 0) {
                    int sent = 0;
                    ak_ao_send_frame(g_ao_id, pcm.data, pcm.len, &sent);
                }
            }
            ak_ai_release_frame(g_ai_id, &pcm);
        }
        else {
            /* 无非阻塞帧可读时让出 CPU:否则 while(g_audio_run) 会对
             * ak_ai_get_frame(blocking=0) 死忙等,烧满单核 100% CPU,
             * 饿死 LVGL/触摸线程,整机界面卡死(返回点不动/触摸失灵)。 */
            usleep(4000);
        }
    }
#else
    while (g_audio_run) {
        usleep(100000);
        static unsigned char z[320];
        for (int i = 0; i < IC_AUDIO_MIC_MAX; i++)
            if (g_mic_cb[i]) g_mic_cb[i](z, sizeof(z), g_mic_opaque[i]);
    }
#endif
}

static void *audio_thread_main(void *arg)
{
    (void)arg;
    audio_frame_capture_play_loop();
    return NULL;
}

int ic_audio_start(int rate, int bits, int chn)
{
    if (rate > 0) g_rate = rate;
    if (bits > 0) g_bits = bits;
    if (chn  > 0) g_chn  = chn;

#ifdef IC_PLATFORM_AK
    {
        struct ak_audio_in_param ai_p;
        struct ak_audio_out_param ao_p;
        struct ak_audio_aec_attr aec;
        int id;

        memset(&ai_p, 0, sizeof(ai_p));
        ai_p.pcm_data_attr.sample_rate = (enum ak_audio_sample_rate)g_rate;
        ai_p.pcm_data_attr.sample_bits = AK_AUDIO_SMPLE_BIT_16;
        ai_p.pcm_data_attr.channel_num =
            (g_chn >= 2) ? AUDIO_CHANNEL_STEREO : AUDIO_CHANNEL_MONO;
        ai_p.dev_id = DEV_ADC;
        if (ak_ai_open(&ai_p, &id)) { printf("[audio] ai open fail\n"); return -1; }
        g_ai_id = id;
        ak_ai_set_source(id, AI_SOURCE_MIC);

        /* AEC/AGC 常开:对讲双工必须避免啸叫 */
        memset(&aec, 0, sizeof(aec));
        aec.enable = 1;
        aec.tail = 0;
        ak_ai_set_aec_attr(id, &aec);
        ak_ai_enable_agc(id, 1);

        memset(&ao_p, 0, sizeof(ao_p));
        ao_p.pcm_data_attr.sample_rate = (enum ak_audio_sample_rate)g_rate;
        ao_p.pcm_data_attr.sample_bits = AK_AUDIO_SMPLE_BIT_16;
        ao_p.pcm_data_attr.channel_num =
            (g_chn >= 2) ? AUDIO_CHANNEL_STEREO : AUDIO_CHANNEL_MONO;
        ao_p.dev_id = DEV_DAC;
        if (ak_ao_open(&ao_p, &id)) { printf("[audio] ao open fail\n"); return -1; }
        g_ao_id = id;

        if (ak_ai_start_capture(g_ai_id)) { printf("[audio] ai start fail\n"); return -1; }
        g_audio_run = 1;
        pthread_t tid;
        pthread_create(&tid, NULL, audio_thread_main, NULL);
        pthread_detach(tid);
        printf("[audio] duplex %dHz/%dbit started (aec+agc on)\n", g_rate, g_bits);
    }
#else
    g_audio_run = 1;
    pthread_t tid;
    pthread_create(&tid, NULL, audio_thread_main, NULL);
    pthread_detach(tid);
    printf("[audio] (PC) duplex stub started\n");
#endif
    return 0;
}

void ic_audio_stop(void)
{
    g_audio_run = 0;
    g_ring_playing = 0;
#ifdef IC_PLATFORM_AK
    if (g_ai_id >= 0) { ak_ai_stop_capture(g_ai_id); ak_ai_close(g_ai_id); g_ai_id = -1; }
    if (g_ao_id >= 0) { ak_ao_close(g_ao_id); g_ao_id = -1; }
#endif
}

void ic_audio_intercom_loop(void)
{
    /* 由主循环周期性调用触发双工调度(轻量,现由独立采集线程自跑) */
}