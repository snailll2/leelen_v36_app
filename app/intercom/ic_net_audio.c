#include "ic_net_audio.h"
#include "ic_audio.h"
#include "ic_common.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>
#include <errno.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

/* =========================================================
 * 跨机双工对讲:UDP 裸 PCM(<2KB/包) + 小抖动缓冲。
 * 头部: len(2B 小端) 即整段净荷长度;紧随其后是 PCM。
 * 收端按 len 校验后入 FIFO,播放线程节流送 ao,丢旧保新。
 * ========================================================= */

#define IC_NA_UDP_MAX   2048          /* 单包上限(含头),ai 帧 ~320B 足够 */
#define IC_NA_FIFO_DEPTH 16           /* 抖动缓冲帧数(约 320ms@20ms/帧) */
#define IC_NA_FRAME_MAX 1024          /* 单帧 PCM 上限 */
#define IC_NA_PLAY_MS    20           /* 播放节流 */

typedef struct {
    unsigned char data[IC_NA_FRAME_MAX];
    int len;
} na_pcm_t;

static volatile int g_run = 0;
static volatile int g_active = 0;
static int g_sock = -1;
static struct sockaddr_in g_peer;

static pthread_t g_recv_tid, g_play_tid;

static na_pcm_t g_fifo[IC_NA_FIFO_DEPTH];
static int g_fifo_head = 0, g_fifo_count = 0;
static pthread_mutex_t g_flock = PTHREAD_MUTEX_INITIALIZER;

/* 对端默认:局域网广播 */
static void peer_default(void)
{
    g_peer.sin_family = AF_INET;
    g_peer.sin_port = htons((uint16_t)IC_NET_AUDIO_PORT);
    inet_pton(AF_INET, "255.255.255.255", &g_peer.sin_addr);
}

static void net_send_pcm(unsigned char *pcm, unsigned int len, void *opaque)
{
    (void)opaque;
    if (!g_active || g_sock < 0 || !pcm || len == 0) return;
    if (len > IC_NA_FRAME_MAX) len = IC_NA_FRAME_MAX;

    /* [len 2B 小端] + PCM */
    unsigned char buf[IC_NA_UDP_MAX];
    if (2u + len > sizeof(buf)) return;
    buf[0] = (unsigned char)(len & 0xff);
    buf[1] = (unsigned char)((len >> 8) & 0xff);
    memcpy(buf + 2, pcm, len);
    sendto(g_sock, buf, 2 + len, 0,
           (struct sockaddr *)&g_peer, sizeof(g_peer));
}

/* 播放线程:从 FIFO 取帧送给 ao */
static void *play_thread(void *arg)
{
    (void)arg;
    while (g_run) {
        pthread_mutex_lock(&g_flock);
        while (g_fifo_count == 0 && g_run) {
            pthread_mutex_unlock(&g_flock);
            usleep(IC_NA_PLAY_MS * 1000);
            pthread_mutex_lock(&g_flock);
        }
        if (!g_run) { pthread_mutex_unlock(&g_flock); break; }
        na_pcm_t *f = &g_fifo[g_fifo_head];
        int len = f->len; unsigned char *data = f->data;
        g_fifo_head = (g_fifo_head + 1) % IC_NA_FIFO_DEPTH;
        g_fifo_count--;
        pthread_mutex_unlock(&g_flock);

        if (g_active && len > 0)
            ic_audio_play_pcm(data, (unsigned int)len);
    }
    return NULL;
}

/* 接收线程:收包入 FIFO */
static void *recv_thread(void *arg)
{
    (void)arg;
    unsigned char buf[IC_NA_UDP_MAX];
    while (g_run) {
        ssize_t n = recvfrom(g_sock, buf, sizeof(buf), 0, NULL, NULL);
        if (n < 0) { usleep(20000); continue; }
        if (n < 2) continue;
        int len = buf[0] | (buf[1] << 8);
        if (len <= 0 || len > IC_NA_FRAME_MAX || (size_t)(2 + len) > (size_t)n)
            continue;

        pthread_mutex_lock(&g_flock);
        if (g_fifo_count >= IC_NA_FIFO_DEPTH) {          /* 丢旧保新 */
            g_fifo_head = (g_fifo_head + 1) % IC_NA_FIFO_DEPTH;
            g_fifo_count--;
        }
        {
            int slot = (g_fifo_head + g_fifo_count) % IC_NA_FIFO_DEPTH;
            memcpy(g_fifo[slot].data, buf + 2, (size_t)len);
            g_fifo[slot].len = len;
            g_fifo_count++;
        }
        pthread_mutex_unlock(&g_flock);
    }
    return NULL;
}

int ic_net_audio_start(int local_port)
{
    if (g_sock >= 0) return 0;
    if (local_port <= 0) local_port = IC_NET_AUDIO_PORT;

    peer_default();
    g_sock = (int)socket(AF_INET, SOCK_DGRAM, 0);
    if (g_sock < 0) return -1;

    int on = 1;
    setsockopt(g_sock, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
    setsockopt(g_sock, SOL_SOCKET, SO_BROADCAST, &on, sizeof(on));

    struct sockaddr_in bind_a; memset(&bind_a, 0, sizeof(bind_a));
    bind_a.sin_family = AF_INET;
    bind_a.sin_addr.s_addr = htonl(INADDR_ANY);
    bind_a.sin_port = htons((uint16_t)local_port);
    if (bind(g_sock, (struct sockaddr *)&bind_a, sizeof(bind_a)) < 0) {
        close(g_sock); g_sock = -1; return -2;
    }

    g_fifo_head = g_fifo_count = 0;
    g_run = 1;
    pthread_create(&g_recv_tid, NULL, recv_thread, NULL);
    pthread_create(&g_play_tid, NULL, play_thread, NULL);
    pthread_detach(g_recv_tid);
    pthread_detach(g_play_tid);

    /* mic 采集 -> 本模块发出 */
    ic_audio_set_mic_cb(net_send_pcm, NULL);
    printf("[ic_net_audio] udp %d, peer %s:%d\n",
           local_port, inet_ntoa(g_peer.sin_addr), (int)ntohs(g_peer.sin_port));
    return 0;
}

void ic_net_audio_set_peer(const char * ip, int port)
{
    if (ip && ip[0])
        inet_pton(AF_INET, ip, &g_peer.sin_addr);
    if (port > 0)
        g_peer.sin_port = htons((uint16_t)port);
}

void ic_net_audio_set_active(int on)
{
    g_active = on ? 1 : 0;
    if (!g_active) {            /* 挂断:清抖动缓冲 */
        pthread_mutex_lock(&g_flock);
        g_fifo_head = g_fifo_count = 0;
        pthread_mutex_unlock(&g_flock);
    }
}

void ic_net_audio_stop(void)
{
    g_run = 0;
    if (g_sock >= 0) { shutdown(g_sock, SHUT_RDWR); close(g_sock); g_sock = -1; }
    g_active = 0;
}