/* ic_sdp_server.c - 立林现场网**被叫**监听(来电:INVITE→振铃→ACK→双向音频) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <time.h>
#include "ic_sdp.h"
#include "ic_sdp_client.h"     /* ic_sdp_audio_play_rtp/send_rtp(共享音频) */
#include "ic_sdp_server.h"
#include "ic_audio.h"
#include "ic_action.h"
#include "ic_config.h"
#include "ic_talk.h"           /* ic_talk_notify_*(UI 线程消费的呼入通知) */
#include "ic_monitor.h"        /* ic_monitor_feed_h264/feed_jpeg:来电视频→硬解上屏 */

#define IC_SDP_PT_SIGNAL 5060
#define IC_SDP_PT_AUDIO  7078
#define IC_SDP_PT_VIDEO  9078

typedef struct {
    volatile int run;            /* 线程退出标志:跨线程写读,必须 volatile */
    volatile int exited;         /* 监听线程已跑完(有界 join 用,同 ic_sdp_client) */
    int   state;                 /* 0 空闲 / 1 振铃 / 2 通话 */
    char  peer_ip[32];
    char  peer_num[16];
    uint32_t sid, token;
    int   s5060, a7078, v9078;
    pthread_t tid;
    pthread_mutex_t lock;
    uint32_t aseq, ats, assrc;   /* 上行 RTP(通话中) */
    /* 来电视频(2026-10-01):对端 ACK 协商 Video=H264/90000,接通后对端推 9078。
     * 收包侧状态与 ic_sdp_client.handle_video 同款,简化版(被叫只有一个对端)。 */
    uint32_t vssrc;              /* 主流 SSRC(首包绑定) */
    long long vssrc_ms;          /* 主流最后收包时刻(静默>2s 换绑,门口机续推常见) */
    int h264_ready;              /* IDR/SPS/PPS 卫生闸:见到关键帧才放行 P 帧 */
    long vpkts, vskip;
} ic_sdp_server_t;

static ic_sdp_server_t s;
static pthread_mutex_t s_init = PTHREAD_MUTEX_INITIALIZER;

/* 来电视频消费开关:默认开。★2026-10-01 复核定性:此前"推流必崩"是误判 —— 真相是
 * 负载组合(推流硬解+Web 投屏轮询+推流中抓屏)把 load 打到 12 → web 假死 → supervisor
 * 180s 判死重启;干净环境 90s 推流 load 仅 1.1、PID 零变化,且设备对真门禁 172.168.13.5
 * 的 H.264 会话实收 84MB/71892 包横跨全部"事故"零 FAULT(ic_fault.log md5 前后一致,
 * 那条 SIGBUS 是更早排查期的旧账)。开关保留作运行期降负载手段(/api/sdp/srvvideo)。 */
static volatile int s_srv_video = 1;

int ic_sdp_server_video(int on)
{
    if (on >= 0) {
        s_srv_video = on ? 1 : 0;
        printf("[sdp-srv] 来电视频接屏 = %s\n", s_srv_video ? "ON" : "off");
    }
    return s_srv_video;
}

static const char * srv_my_num(void)
{
    const ic_eng_cfg_t * eng = ic_cfg_eng();
    return (eng && eng->code[0]) ? eng->code : "0006-3001";
}

/* ---- 套接字(与 ic_sdp_client 同式:绑 eth0 + 非阻塞) ---- */
static int udp_bind(int port)
{
    int fd = (int)socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return -1;
    int on = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
    setsockopt(fd, SOL_SOCKET, SO_BINDTODEVICE, "eth0", 5);
    if (port == IC_SDP_PT_AUDIO || port == IC_SDP_PT_VIDEO) {
        int sz = 1 << 20;
        setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &sz, sizeof sz);
    }
    struct sockaddr_in a; memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port = htons((uint16_t)port);
    if (bind(fd, (struct sockaddr *)&a, sizeof a) < 0) { close(fd); return -1; }
    int fl = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    return fd;
}

static void srv_send_pkt(int fd, const char * ip, int port,
                         const unsigned char * pkt, int len)
{
    struct sockaddr_in a; memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = inet_addr(ip);
    a.sin_port = htons((uint16_t)port);
    sendto(fd, pkt, (size_t)len, 0, (struct sockaddr *)&a, sizeof a);
}

/* ---- 应答/挂断信令(被叫角色 role=0;cmd/mode 对齐 §9.25.4 门口机应答) ---- */
static void srv_send_ack(void)
{
    char text[192];
    snprintf(text, sizeof text,
             "From=%s?1\nTo=\nAudio=PCMA/8000\nAudioPort=7078\n"
             "Video=H264/90000\nVideoPort=9078\nResolution=4\n", srv_my_num());
    unsigned char pkt[600];
    int n = ic_sdp_build(s.sid, s.token, IC_SDP_CMD_ACK, IC_SDP_MODE_ACK, 0,
                         srv_my_num(), s.peer_num, text, pkt, sizeof pkt);
    if (n > 0 && s.s5060 >= 0)
        srv_send_pkt(s.s5060, s.peer_ip, IC_SDP_PT_SIGNAL, pkt, n);
    printf("[sdp-srv] ACK -> %s (%s)\n", s.peer_num, s.peer_ip);
}

static void srv_send_handup(void)
{
    char t[80];
    snprintf(t, sizeof t, "From=%s?1\nTo=%s\n", srv_my_num(), s.peer_num);
    unsigned char pkt[600];
    int n = ic_sdp_build(s.sid, s.token, IC_SDP_CMD_HANDUP, IC_SDP_MODE_ACT, 0,
                         srv_my_num(), s.peer_num, t, pkt, sizeof pkt);
    if (n > 0 && s.s5060 >= 0)
        srv_send_pkt(s.s5060, s.peer_ip, IC_SDP_PT_SIGNAL, pkt, n);
    printf("[sdp-srv] HANDUP -> %s\n", s.peer_num);
}

/* ---- 上行语音:mic PCM → PCMA → RTP(7078) 给对端(通话中才发) ---- */
static void srv_mic_cb(unsigned char * pcm, unsigned int len, void * opaque)
{
    (void)opaque;
    pthread_mutex_lock(&s.lock);
    int act = (s.run && s.state == IC_SDP_SVC_ACTIVE && s.a7078 >= 0);
    const char * ip = s.peer_ip;
    int fd = s.a7078;
    pthread_mutex_unlock(&s.lock);
    if (!act || !ip[0]) return;
    ic_sdp_audio_send_rtp(fd, ip, IC_SDP_PT_AUDIO, &s.aseq, &s.ats, s.assrc,
                          (const short *)pcm, (int)len / 2);
}

/* ---- 挂断收尾(本地/远端共用):reply=1 回发 HANDUP;0=对端已挂,不回发防回环 ---- */
static void srv_hangup_common(int reply)
{
    pthread_mutex_lock(&s.lock);
    int had = (s.state == IC_SDP_SVC_RINGING || s.state == IC_SDP_SVC_ACTIVE);
    s.state = IC_SDP_SVC_IDLE;
    if (had && reply && s.s5060 >= 0) srv_send_handup();
    if (had) { s.vssrc = 0; s.h264_ready = 0; }   /* 视频状态随会话复位 */
    pthread_mutex_unlock(&s.lock);
    if (!had) return;

    ic_audio_mic_del(srv_mic_cb);
    ic_audio_set_call(0);
    ic_audio_stop_play();
    ic_monitor_sdp_set_active(0);      /* 停来电视频消费,对讲屏回落本地预览 */
    ic_action_set_call_state(IC_CALL_IDLE);
    ic_talk_notify_idle();
    printf("[sdp-srv] HUNGUP %s%s\n", s.peer_num, reply ? "" : " (对端挂断)");
}

/* ---- 来电视频(9078,通话中才消费):封装同主叫 handle_video ——
 * 载荷 = 12B RTP + 4B 头 + 2B 长度 + 媒体(H.264 Annex-B 字节流)。
 * 与主叫的差异:被叫只有一个对端,无"第二路门口机"分流,SSRC 只做
 * 静默换绑;H.264 IDR 卫生闸 + JPEG 内容嗅探兜底照搬(真机验证过的两条命)。 */
static void srv_handle_video(const unsigned char * buf, int len)
{
    if (!s_srv_video) return;          /* 开关关:包进来直接丢,不喂硬解(必崩路径) */
    int st;
    pthread_mutex_lock(&s.lock); st = s.state; pthread_mutex_unlock(&s.lock);
    if (st != IC_SDP_SVC_ACTIVE || len < 18 + 4) return;

    long long now = (long long)time(0) * 1000;   /* 粒度够用:换绑判据是秒级 */
    int ssrc = (buf[8] << 24) | (buf[9] << 16) | (buf[10] << 8) | buf[11];
    pthread_mutex_lock(&s.lock);
    if (s.vssrc == 0) {
        s.vssrc = (uint32_t)ssrc;
        printf("[sdp-srv] 视频 SSRC 绑定 %#x\n", (uint32_t)ssrc);
    } else if ((uint32_t)ssrc != s.vssrc) {
        if (s.vssrc_ms && now - s.vssrc_ms > 2000) {
            printf("[sdp-srv] 视频 SSRC 换绑 %#x → %#x\n", s.vssrc, (uint32_t)ssrc);
            s.vssrc = (uint32_t)ssrc;
        } else { pthread_mutex_unlock(&s.lock); return; }
    }
    s.vssrc_ms = now;
    s.vpkts++;
    pthread_mutex_unlock(&s.lock);

    const unsigned char * data = buf + 18;
    int n = len - 18;
    /* JPEG 内容嗅探兜底(同主叫:门口机对 H264 请求可能仍推 JPEG) */
    if (n >= 200 && data[0] == 0xFF && data[1] == 0xD8 && data[2] == 0xFF) {
        ic_monitor_feed_jpeg(data, n);
        return;
    }
    /* H.264 卫生闸:未就绪只放行含 SPS/PPS/IDR 的包(对端从 GOP 中间开推时
     * 没有参考帧,喂了也解不出);见到关键帧后放行一切。 */
    int has_kf = 0, k = 0;
    while (k + 4 < n) {
        if (data[k]==0 && data[k+1]==0 && data[k+2]==0 && data[k+3]==1) {
            int t = data[k+4] & 0x1f;
            if (t == 5 || t == 7 || t == 8) { has_kf = 1; break; }
            k += 5;
        } else if (data[k]==0 && data[k+1]==0 && data[k+2]==1) {
            int t = data[k+3] & 0x1f;
            if (t == 5 || t == 7 || t == 8) { has_kf = 1; break; }
            k += 4;
        } else k++;
    }
    pthread_mutex_lock(&s.lock);
    if (!s.h264_ready) {
        if (!has_kf) { s.vskip++; pthread_mutex_unlock(&s.lock); return; }
        s.h264_ready = 1;
        printf("[sdp-srv] 视频 H264 就绪(见关键帧,此前丢 %ld 包)→ 硬解上屏\n", s.vskip);
    }
    pthread_mutex_unlock(&s.lock);
    ic_monitor_feed_h264(data, n);
}

/* ---- 5060 呼入处理 ---- */
static void srv_handle_signal(const unsigned char * buf, int len,
                              const struct sockaddr_in * src)
{
    uint32_t sid = 0, token = 0;
    int mode = -1, cmd = -1;
    char from5[5], to5[5], text[256];
    if (ic_sdp_parse(buf, len, &sid, &mode, from5, to5, &cmd, &token,
                     text, sizeof text) != 0)
        return;

    if ((cmd == IC_SDP_CMD_INVITE || cmd == IC_SDP_CMD_MONITOR) &&
        mode == IC_SDP_MODE_INVITE) {
        char peer[16], ip[32];
        ic_sdp_num5_to_str(from5, peer, sizeof peer);
        inet_ntop(AF_INET, &src->sin_addr, ip, sizeof ip);

        pthread_mutex_lock(&s.lock);
        int state = s.state;
        if (state == IC_SDP_SVC_IDLE) {
            s.sid = sid; s.token = token;
            snprintf(s.peer_num, sizeof s.peer_num, "%s", peer);
            snprintf(s.peer_ip,  sizeof s.peer_ip,  "%s", ip);
            s.state = IC_SDP_SVC_RINGING;
        }
        pthread_mutex_unlock(&s.lock);

        if (state == IC_SDP_SVC_IDLE) {
            printf("[sdp-srv] ★ incoming INVITE from %s (%s) cmd=%#x\n", peer, ip, cmd);
            ic_audio_play_ring(0);             /* 振铃 + IC_CALL_RING 状态 */
            ic_talk_notify_incoming(peer);     /* UI 线程消费:切对讲屏+来电显示 */
        } else {
            printf("[sdp-srv] busy(state=%d) incoming from %s ignored\n", state, peer);
        }
    } else if (cmd == IC_SDP_CMD_HANDUP) {
        /* 对端挂断(2026-09-30 真机实测):此前只打印,门口机挂断后设备永远停在通话/振铃。
         * 收尾同本地挂断但**不回发** 0x14 —— 对端已挂,回发会两边互相挂断打乒乓。 */
        char peer[16];
        ic_sdp_num5_to_str(from5, peer, sizeof peer);
        printf("[sdp-srv] ★ remote HANDUP from %s\n", peer);
        srv_hangup_common(0);
    } else {
        printf("[sdp-srv] signal cmd=%#x mode=%d from=%s\n", cmd, mode, from5);
    }
}

/* ---- 主线程:select 5060 + 7078 + 9078 ---- */
static void * srv_thread(void * arg)
{
    (void)arg;
    int fds[3] = { s.s5060, s.a7078, s.v9078 };
    long last_report = 0, t0 = time(0);
    while (s.run) {
        fd_set rs; FD_ZERO(&rs);
        int maxfd = -1;
        for (int i = 0; i < 3; i++) {
            if (fds[i] >= 0) { FD_SET(fds[i], &rs); if (fds[i] > maxfd) maxfd = fds[i]; }
        }
        struct timeval tv = { 0, 200000 };
        int sr = select(maxfd + 1, &rs, NULL, NULL, &tv);
        if (sr > 0) {
            for (int i = 0; i < 3; i++) {
                if (fds[i] < 0 || !FD_ISSET(fds[i], &rs)) continue;
                for (;;) {
                    unsigned char buf[2048];
                    struct sockaddr_in src; socklen_t sl = sizeof src;
                    ssize_t n = recvfrom(fds[i], buf, sizeof buf, 0,
                                         (struct sockaddr *)&src, &sl);
                    if (n <= 0) break;
                    if (fds[i] == s.s5060)
                        srv_handle_signal(buf, (int)n, &src);
                    else if (fds[i] == s.a7078) {
                        int st;
                        pthread_mutex_lock(&s.lock); st = s.state; pthread_mutex_unlock(&s.lock);
                        if (st == IC_SDP_SVC_ACTIVE)
                            ic_sdp_audio_play_rtp(buf, (int)n);   /* 通话中才收话音 */
                    } else
                        srv_handle_video(buf, (int)n);            /* 通话中才消费(内部判) */
                }
            }
        }
        long now = time(0);
        if (now - last_report > 30) {
            int st; long vp, vs;
            pthread_mutex_lock(&s.lock);
            st = s.state; vp = s.vpkts; vs = s.vskip;
            pthread_mutex_unlock(&s.lock);
            printf("[sdp-srv] %lds state=%d peer=%s video %ldpkt(等关键帧丢 %ld)\n",
                   now - t0, st, s.peer_num, vp, vs);
            last_report = now;
        }
    }
    s.exited = 1;                  /* 有界 join 靠它判断线程已退出 */
    return NULL;
}

/* ---- 对外 ---- */
int ic_sdp_server_start(void)
{
    pthread_mutex_lock(&s_init);
    if (s.tid) { pthread_mutex_unlock(&s_init); return 0; }   /* 已在跑 */
    memset(&s, 0, sizeof s);
    s.state = IC_SDP_SVC_IDLE;
    s.s5060 = udp_bind(IC_SDP_PT_SIGNAL);
    s.a7078 = udp_bind(IC_SDP_PT_AUDIO);
    s.v9078 = udp_bind(IC_SDP_PT_VIDEO);
    if (s.s5060 < 0 || s.a7078 < 0 || s.v9078 < 0) {
        printf("[sdp-srv] bind fail(客户端正占用 5060/7078/9078?)\n");
        if (s.s5060 >= 0) close(s.s5060);
        if (s.a7078 >= 0) close(s.a7078);
        if (s.v9078 >= 0) close(s.v9078);
        s.s5060 = s.a7078 = s.v9078 = -1;
        pthread_mutex_unlock(&s_init);
        return -1;
    }
    pthread_mutex_init(&s.lock, NULL);
    s.run = 1;
    s.exited = 0;
    if (pthread_create(&s.tid, NULL, srv_thread, NULL) != 0) {
        s.run = 0;
        close(s.s5060); close(s.a7078); close(s.v9078);
        s.s5060 = s.a7078 = s.v9078 = -1;
        pthread_mutex_unlock(&s_init);
        return -1;
    }
    printf("[sdp-srv] 被叫监听 up (5060/7078/9078)\n");
    pthread_mutex_unlock(&s_init);
    return 0;
}

void ic_sdp_server_stop(void)
{
    pthread_mutex_lock(&s_init);
    if (!s.run && !s.tid) { pthread_mutex_unlock(&s_init); return; }

    pthread_mutex_lock(&s.lock);
    int had = (s.state == IC_SDP_SVC_RINGING || s.state == IC_SDP_SVC_ACTIVE);
    s.state = IC_SDP_SVC_IDLE;
    if (had && s.s5060 >= 0) srv_send_handup();
    pthread_mutex_unlock(&s.lock);

    ic_audio_mic_del(srv_mic_cb);
    ic_audio_set_call(0);
    ic_audio_stop_play();
    ic_action_set_call_state(IC_CALL_IDLE);
    ic_talk_notify_idle();

    s.run = 0;
    /* 有界 join(最多 2s):监听线程里有闭源的音频/vdec 调用,可能不返回 —— 无界 join 会把
     * 调用者(web 线程)永久挂住。超时就 detach 继续,保证 API 可用(同 ic_sdp_client_stop)。 */
    if (s.s5060 >= 0) shutdown(s.s5060, SHUT_RDWR);
    if (s.a7078 >= 0) shutdown(s.a7078, SHUT_RDWR);
    if (s.v9078 >= 0) shutdown(s.v9078, SHUT_RDWR);
    if (s.tid) {
        for (int i = 0; i < 20 && !s.exited; i++) usleep(100000);
        if (s.exited) { pthread_join(s.tid, NULL); }
        else { printf("[sdp-srv] warn: 监听线程 2s 未退出,detach 后继续\n"); pthread_detach(s.tid); }
        s.tid = 0;
    }
    if (s.s5060 >= 0) close(s.s5060);
    if (s.a7078 >= 0) close(s.a7078);
    if (s.v9078 >= 0) close(s.v9078);
    s.s5060 = s.a7078 = s.v9078 = -1;
    pthread_mutex_unlock(&s_init);
    printf("[sdp-srv] 被叫监听 down\n");
}

int ic_sdp_server_running(void)
{
    int r;
    pthread_mutex_lock(&s.lock);
    r = s.run && s.tid;
    pthread_mutex_unlock(&s.lock);
    return r;
}

int ic_sdp_server_state(void)
{
    int st;
    pthread_mutex_lock(&s.lock);
    st = s.state;
    pthread_mutex_unlock(&s.lock);
    return st;
}

int ic_sdp_server_peer(char * out, int cap)
{
    if (!out || cap <= 0) return -1;
    pthread_mutex_lock(&s.lock);
    snprintf(out, (size_t)cap, "%s", s.peer_num);
    pthread_mutex_unlock(&s.lock);
    return 0;
}

int ic_sdp_server_answer(void)
{
    pthread_mutex_lock(&s.lock);
    if (s.state != IC_SDP_SVC_RINGING || !s.run) {
        pthread_mutex_unlock(&s.lock);
        return -1;
    }
    s.state = IC_SDP_SVC_ACTIVE;
    s.aseq = 0; s.ats = 0;
    s.assrc = ((uint32_t)rand() & 0xffff) | 0x40000000u;
    s.vssrc = 0; s.h264_ready = 0;     /* 来电视频状态复位:等对端首包重绑 */
    pthread_mutex_unlock(&s.lock);

    ic_audio_stop_play();              /* 停振铃 */
    ic_audio_set_call(1);              /* 通话中:禁振铃 + AEC 双工 */
    ic_audio_mic_add(srv_mic_cb, NULL);
    if (s_srv_video)
        ic_monitor_sdp_set_active(1);  /* 放行来电视频消费(对讲屏 sdp_poll 自动上屏) */
    ic_action_set_call_state(IC_CALL_ACTIVE);
    ic_talk_notify_active();

    srv_send_ack();
    printf("[sdp-srv] ANSWERED %s\n", s.peer_num);
    return 0;
}

void ic_sdp_server_hangup(void)
{
    srv_hangup_common(1);
}
