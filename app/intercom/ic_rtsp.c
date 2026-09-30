/*
 * ic_rtsp.c - 极简 RTSP 服务器(H264, RTP/AVP/TCP interleaved)
 * 纯 POSIX(pthread + socket),不依赖平台中间件,可在 PC 编译做协议测试,
 * 也可直接进 BSP 交叉编译上板。行为对齐原厂固件:
 *   - url:  rtsp://ip:port/   (路径 "/")
 *   - 鉴权: Basic (401 + WWW-Authenticate)
 *   - 传输: RTP/AVP/TCP;unicast;interleaved=0-1
 *   - 视频: H264, RTP payload 96, 90kHz 时间戳, SPS/PPS 随流带内发送
 *
 * 线程模型:
 *   - accept 线程: 监听,每个连接起一个 conn 线程
 *   - conn 线程: 解析 RTSP 请求/回复;PLAY 后把自己注册为"会话"
 *   - 会话 writer 线程: 从帧队列取最新 H264 帧 -> 打包 RTP -> interleaved 写回 TCP
 *   - camera 线程(外部)调 ic_rtsp_h264_feed: 仅把帧推入各会话队列(深度 2)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <pthread.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <signal.h>
#include <fcntl.h>

#include "ic_rtsp.h"
#include "ic_h264_rtp.h"

#define IC_RTSP_MAX_CONN    8
#define IC_RTSP_BUF         4096
#define IC_RTSP_FRAME_QDEPTH 2     /* 每会话缓存帧数(丢旧保新) */

struct ic_rtsp_frame {
    unsigned char *data;
    int   len;
    int   is_iframe;
    unsigned long long ts_ms;
    unsigned int rtp_ts;
};

struct ic_rtsp_session {
    int    fd;
    struct sockaddr_in peer;
    int    active;                 /* 已 PLAY */
    int    authed;
    int    cseq;
    pthread_t writer_tid;
    pthread_mutex_t q_lock;
    struct ic_rtsp_frame q[IC_RTSP_FRAME_QDEPTH];
    int    q_head, q_count;
    pthread_cond_t  q_cond;
    int    quit;
    struct ic_rtsp_session *next;
};

/* ---- 全局 ---- */
static int g_port = IC_RTSP_PORT;
static char g_user[32] = "";
static char g_pass[64] = "";
static int g_running = 0;
static int g_listen_fd = -1;
static pthread_t g_accept_tid;

static struct ic_rtsp_session *g_sessions = NULL;   /* active 会话链表 */
static pthread_mutex_t g_list_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_session_count = 0;

/* ---------- 工具 ---------- */
static void *xmalloc(size_t n){ void *p = malloc(n); if(!p){fprintf(stderr,"[rtsp] oom\n"); exit(1);} return p; }

static int write_all(int fd, const void *buf, size_t n)
{
    const unsigned char *p = buf;
    size_t off = 0;
    while (off < n) {
        ssize_t w = send(fd, p + off, n - off, MSG_NOSIGNAL);
        if (w < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        off += (size_t)w;
    }
    return 0;
}

/* 读一行(以 \r\n 结尾),返回长度(含\r\n),不含则 -1 */
static int read_line(int fd, char *buf, int cap)
{
    int n = 0;
    while (n < cap - 1) {
        char c;
        ssize_t r = recv(fd, &c, 1, 0);
        if (r <= 0) return -1;
        buf[n++] = c;
        if (n >= 2 && buf[n-2] == '\r' && buf[n-1] == '\n') {
            buf[n] = '\0';
            return n;
        }
    }
    return -1;
}

/* ---------- Basic 鉴权 ---------- */
static int auth_check(const char *auth_header)
{
    const char *b64;
    char raw[128];
    char expect[128];
    size_t wl, wi, ri;
    unsigned int acc; int nbits;
    static const char *al = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

    if (!g_user[0]) return 1;                          /* 未启用鉴权 */
    if (!auth_header || strncmp(auth_header, "Basic ", 6) != 0) return 0;
    b64 = auth_header + 6;

    /* base64 解码 Authorization: Basic <b64(user:pass)> */
    wl = strlen(b64); wi = 0; ri = 0; acc = 0; nbits = 0;
    while (wi < wl && b64[wi] != '=') {
        const char *c = strchr(al, b64[wi]);
        if (!c) { wi++; continue; }
        acc = (acc << 6) | (unsigned int)(c - al);
        nbits += 6;
        if (nbits >= 8 && ri < sizeof(raw)-1) {
            raw[ri++] = (char)((acc >> (nbits - 8)) & 0xff);
            nbits -= 8;
        }
        wi++;
    }
    raw[ri] = '\0';
    snprintf(expect, sizeof(expect), "%s:%s", g_user, g_pass);
    return (strcmp(raw, expect) == 0) ? 1 : 0;
}

/* ---------- SDP ---------- */
static void make_sdp(char *buf, int cap)
{
    snprintf(buf, cap,
        "v=0\r\n"
        "o=- 0 0 IN IP4 0.0.0.0\r\n"
        "s=Intercom\r\n"
        "c=IN IP4 0.0.0.0\r\n"
        "t=0 0\r\n"
        "m=video 0 RTP/AVP 96\r\n"
        "a=rtpmap:96 H264/90000\r\n"
        "a=fmtp:96 packetization-mode=1;profile-level-id=42001f\r\n"
        "a=control:track1\r\n"
        "a=recvonly\r\n");
}

/* ---------- RTSP 响应 ---------- */
static void rtsp_reply(struct ic_rtsp_session *s, int code, const char *reason,
                       const char *extra_headers, const char *body)
{
    char resp[IC_RTSP_BUF];
    int n;
    n = snprintf(resp, sizeof(resp),
                 "RTSP/1.0 %d %s\r\nCSeq: %d\r\n%s%s\r\n",
                 code, reason, s->cseq,
                 extra_headers ? extra_headers : "",
                 body ? body : "");
    write_all(s->fd, resp, strlen(resp));
}

/* 注册会话(PLAY 后) */
static void session_add(struct ic_rtsp_session *s)
{
    pthread_mutex_lock(&g_list_lock);
    s->next = g_sessions;
    g_sessions = s;
    g_session_count++;
    pthread_mutex_unlock(&g_list_lock);
}
static void session_remove(struct ic_rtsp_session *s)
{
    pthread_mutex_lock(&g_list_lock);
    {
        struct ic_rtsp_session **pp = &g_sessions;
        while (*pp) {
            if (*pp == s) { *pp = s->next; g_session_count--; break; }
            pp = &(*pp)->next;
        }
    }
    pthread_mutex_unlock(&g_list_lock);
}

/* ---------- 会话 writer: 消费帧队列 -> RTP interleaved ---------- */
/* 发送回调:把一个 RTP 报文以 interleaved 帧格式写回 TCP(channel 0) */
struct send_ctx { struct ic_rtsp_session *s; int err; };

static int session_send_rtp(const unsigned char *rtp, int len, int is_marker,
                            void *cb_ctx)
{
    struct send_ctx *sc = cb_ctx;
    struct ic_rtsp_session *s = sc->s;
    unsigned char hdr[4];
    (void)is_marker;
    hdr[0] = '$';
    hdr[1] = 0;                                   /* channel 0: video */
    hdr[2] = (unsigned char)((len >> 8) & 0xff);
    hdr[3] = (unsigned char)(len & 0xff);
    if (write_all(s->fd, hdr, 4) < 0) { sc->err = -1; return -1; }
    if (write_all(s->fd, rtp, len) < 0) { sc->err = -1; return -1; }
    return 0;
}

static void *session_writer(void *arg)
{
    struct ic_rtsp_session *s = arg;
    while (!s->quit) {
        struct ic_rtsp_frame f;
        int got = 0;
        pthread_mutex_lock(&s->q_lock);
        while (s->q_count == 0 && !s->quit)
            pthread_cond_wait(&s->q_cond, &s->q_lock);
        if (s->quit) { pthread_mutex_unlock(&s->q_lock); break; }
        f = s->q[s->q_head];
        s->q_head = (s->q_head + 1) % IC_RTSP_FRAME_QDEPTH;
        s->q_count--;
        got = 1;
        pthread_mutex_unlock(&s->q_lock);
        if (!got) continue;

        if (f.len > 0 && f.data) {
            struct send_ctx sc;
            sc.s = s; sc.err = 0;
            ic_h264_feed_annexb(f.data, f.len, f.rtp_ts,
                                (uint16_t)(f.ts_ms & 0xffff),
                                session_send_rtp, &sc);
            if (sc.err) s->quit = 1;      /* 对端断,退出 writer */
        }
        free(f.data);
    }
    return NULL;
}

int ic_rtsp_has_client(void)
{
    int n;
    pthread_mutex_lock(&g_list_lock);
    n = g_session_count;
    pthread_mutex_unlock(&g_list_lock);
    return n > 0;
}

void ic_rtsp_h264_feed(const unsigned char *data, int len,
                       int is_iframe, unsigned long long ts_ms)
{
    struct ic_rtsp_session *s;
    pthread_mutex_lock(&g_list_lock);
    for (s = g_sessions; s; s = s->next) {
        /* 推入队列(丢旧保新) */
        pthread_mutex_lock(&s->q_lock);
        if (s->q_count >= IC_RTSP_FRAME_QDEPTH) {
            /* 丢最旧 */
            int drop = s->q_head;
            free(s->q[drop].data);
            s->q_head = (s->q_head + 1) % IC_RTSP_FRAME_QDEPTH;
            s->q_count--;
        }
        {
            int slot = (s->q_head + s->q_count) % IC_RTSP_FRAME_QDEPTH;
            s->q[slot].data = xmalloc(len);
            memcpy(s->q[slot].data, data, len);
            s->q[slot].len = len;
            s->q[slot].is_iframe = is_iframe;
            s->q[slot].ts_ms = ts_ms;
            s->q[slot].rtp_ts = (unsigned int)(ts_ms * 90);
            s->q_count++;
        }
        pthread_cond_signal(&s->q_cond);
        pthread_mutex_unlock(&s->q_lock);
    }
    pthread_mutex_unlock(&g_list_lock);
}

/* 读头部(到空行),逐个 key:value 回调。返回该请求的 method/cseq 已在主行解析。 */
static int read_headers(int fd, char *cseq_buf, int cseq_cap,
                        const char *need_key, char *need_val, int need_cap)
{
    char line[IC_RTSP_BUF];
    while (1) {
        int r = read_line(fd, line, sizeof(line));
        if (r <= 0) return -1;                    /* 连接断/超时 */
        if (r <= 2) return 0;                     /* 空行: 头结束 */
        if (strncasecmp(line, "CSeq:", 5) == 0 && cseq_buf)
            snprintf(cseq_buf, cseq_cap, "%s", line + 5);
        if (need_key && strncasecmp(line, need_key, strlen(need_key)) == 0) {
            const char *v = line + strlen(need_key);
            while (*v == ' ') v++;
            if (need_val) snprintf(need_val, need_cap, "%s", v);
        }
    }
}

/* ---------- 连接处理:一个连接生命周期内持续读 RTSP 命令 ---------- */
static void *conn_thread(void *arg)
{
    struct ic_rtsp_session *s = arg;
    char line[IC_RTSP_BUF];
    char cseq_str[64];
    char sdp[1024];
    int started = 0;          /* 已 PLAY,media 线程已启动 */

    while (!s->quit) {
        char auth[256] = "";
        char method[32];
        if (read_line(s->fd, line, sizeof(line)) <= 0) break;
        sscanf(line, "%31s", method);

        cseq_str[0] = '\0';
        if (read_headers(s->fd, cseq_str, sizeof(cseq_str),
                         "Authorization:", auth, sizeof(auth)) < 0)
            break;
        if (cseq_str[0]) s->cseq = atoi(cseq_str);

        if (strcmp(method, "OPTIONS") == 0) {
            rtsp_reply(s, 200, "OK",
                       "Public: OPTIONS, DESCRIBE, SETUP, PLAY, TEARDOWN\r\n", NULL);
        } else if (strcmp(method, "DESCRIBE") == 0) {
            if (!auth_check(auth)) {
                rtsp_reply(s, 401, "Unauthorized",
                           "WWW-Authenticate: Basic realm=\"intercom\"\r\n", NULL);
            } else {
                char extra[512];
                make_sdp(sdp, sizeof(sdp));
                snprintf(extra, sizeof(extra),
                         "Content-Base: rtsp://%s/\r\n"
                         "Content-Type: application/sdp\r\n"
                         "Content-Length: %d\r\n",
                         inet_ntoa(s->peer.sin_addr), (int)strlen(sdp));
                rtsp_reply(s, 200, "OK", extra, sdp);
            }
        } else if (strcmp(method, "SETUP") == 0) {
            rtsp_reply(s, 200, "OK",
                       "Transport: RTP/AVP/TCP;unicast;interleaved=0-1\r\n"
                       "Session: 1\r\n", NULL);
        } else if (strcmp(method, "PLAY") == 0) {
            if (!started) {
                session_add(s);              /* 注册为活跃会话 */
                pthread_create(&s->writer_tid, NULL, session_writer, s);
                started = 1;
            }
            rtsp_reply(s, 200, "OK", "Session: 1\r\n", NULL);
        } else if (strcmp(method, "TEARDOWN") == 0) {
            s->quit = 1;
            rtsp_reply(s, 200, "OK", "Session: 1\r\n", NULL);
            break;
        } else {
            rtsp_reply(s, 405, "Method Not Allowed", NULL, NULL);
        }
    }

    s->quit = 1;
    session_remove(s);
    /* 清理队列 */
    pthread_mutex_lock(&s->q_lock);
    for (int i = 0; i < IC_RTSP_FRAME_QDEPTH; i++)
        if (s->q[i].data) free(s->q[i].data);
    s->q_count = 0;
    pthread_cond_broadcast(&s->q_cond);
    pthread_mutex_unlock(&s->q_lock);
    if (s->fd >= 0) close(s->fd);
    free(s);
    return NULL;
}

static void *accept_thread(void *arg)
{
    (void)arg;
    while (g_running) {
        struct sockaddr_in cli;
        socklen_t cl = sizeof(cli);
        int cfd = accept(g_listen_fd, (struct sockaddr*)&cli, &cl);
        if (cfd < 0) {
            if (!g_running) break;
            continue;
        }
        if (g_session_count >= IC_RTSP_MAX_CONN) { close(cfd); continue; }
        {
            struct ic_rtsp_session *s = xmalloc(sizeof(*s));
            memset(s, 0, sizeof(*s));
            s->fd = cfd;
            s->peer = cli;
            s->cseq = 0;
            s->active = 1;
            pthread_mutex_init(&s->q_lock, NULL);
            pthread_cond_init(&s->q_cond, NULL);
            pthread_create(&s->writer_tid, NULL, conn_thread, s);
        }
    }
    return NULL;
}

int ic_rtsp_server_start(int port, const char *user, const char *pass)
{
    int fd, on = 1;
    struct sockaddr_in addr;

    g_port = (port > 0) ? port : IC_RTSP_PORT;
    if (user) snprintf(g_user, sizeof(g_user), "%s", user);
    if (pass) snprintf(g_pass, sizeof(g_pass), "%s", pass);

    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons((unsigned short)g_port);
    if (bind(fd, (struct sockaddr*)&addr, sizeof(addr)) < 0) {
        close(fd); return -2;
    }
    if (listen(fd, 8) < 0) { close(fd); return -3; }
    g_listen_fd = fd;
    g_running = 1;
    pthread_create(&g_accept_tid, NULL, accept_thread, NULL);
    printf("[ic_rtsp] listening rtsp://0.0.0.0:%d/ (user=%s)\n", g_port,
           g_user[0] ? g_user : "(none)");
    return 0;
}

void ic_rtsp_server_stop(void)
{
    g_running = 0;
    if (g_listen_fd >= 0) { shutdown(g_listen_fd, SHUT_RDWR); close(g_listen_fd); g_listen_fd = -1; }
}
