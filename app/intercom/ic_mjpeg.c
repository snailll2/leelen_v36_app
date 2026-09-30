/*
 * ic_mjpeg.c - HTTP MJPEG 收流实现(见 ic_mjpeg.h)
 *
 * 线程:一条收流线程,循环 { 连接 → GET → 读头 → 逐帧切 JPEG → 回调 } ,失败退避重连。
 * 回调在收流线程里跑,必须轻量(监控屏拿它直接喂 ic_jpeg_decode)。
 */
#include "ic_mjpeg.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <errno.h>
#include <pthread.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <netdb.h>

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

#define IC_MJ_URL_MAX     320
#define IC_MJ_HDR_MAX     384
#define IC_MJ_RESP_MAX    2048
#define IC_MJ_FRAME_MAX   (2 * 1024 * 1024)
#define IC_MJ_RECV_TO     5
#define IC_MJ_IDLE_TO     15

static volatile int s_run = 0;
static volatile int s_state = 0;
static pthread_t s_tid;
static int s_tid_ok = 0;
static ic_mjpeg_frame_cb s_cb = NULL;
static void * s_cb_ctx = NULL;
static char s_url[IC_MJ_URL_MAX];
static char s_hdr[IC_MJ_HDR_MAX];

static unsigned char   s_pend[8192];       /* 响应头之后已读到的余料(可能是首个 chunk) */
static int  s_pend_len = 0;
static unsigned char * s_frm = NULL;       /* 当前 JPEG 组装缓冲 */
static int s_frm_len = 0;
static int s_in_jpeg = 0;

static unsigned long s_bytes = 0, s_frames = 0, s_err = 0, s_reconn = 0;
static int s_fps = 0;

/* 大小写无关子串查找(自带一份,避免依赖 _GNU_SOURCE 的 strcasestr) */
static int lc(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }

static const char * strci_str_local(const char * hay, const char * needle)
{
    if (!hay || !needle || !*needle) return NULL;
    for (const char * p = hay; *p; p++) {
        const char * a = p, * b = needle;
        while (*a && *b && lc((unsigned char)*a) == lc((unsigned char)*b)) { a++; b++; }
        if (!*b) return p;
    }
    return NULL;
}

static unsigned long now_ms(void)
{
    struct timeval tv;
    gettimeofday(&tv, 0);
    return (unsigned long)tv.tv_sec * 1000UL + (unsigned long)tv.tv_usec / 1000UL;
}

/* 收满 n 字节:>0 实收(可能少于 n=超时),0 超时无数据,-1 对端关闭/出错 */
static int read_some(int fd, unsigned char * buf, int n, int timeout_ms)
{
    int got = 0;
    unsigned long t0 = now_ms();
    while (got < n) {
        int r = (int)recv(fd, buf + got, (size_t)(n - got), 0);
        if (r > 0) { got += r; continue; }
        if (r == 0) return got > 0 ? got : -1;
        if (errno == EINTR) continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            if (!s_run) return got;
            if ((int)(now_ms() - t0) > timeout_ms) return got;
            continue;
        }
        return got > 0 ? got : -1;
    }
    return got;
}

/* 先消费余料,再收 socket(混用会把 chunked 流解析错位:2026-09-19 实测
 * HA 相机代理流返回 200 后丢掉余料,导致一进 chunk 循环就退出、frames=0) */
static int pend_read(int fd, unsigned char * buf, int n, int timeout_ms)
{
    int got = 0;
    if (s_pend_len > 0) {
        int take = s_pend_len < n ? s_pend_len : n;
        memcpy(buf, s_pend, (size_t)take);
        if (take < s_pend_len) memmove(s_pend, s_pend + take, (size_t)(s_pend_len - take));
        s_pend_len -= take;
        got = take;
    }
    if (got >= n) return got;
    int r = read_some(fd, buf + got, n - got, timeout_ms);
    if (r < 0) return got > 0 ? got : -1;
    return got + r;
}

static int write_all(int fd, const char * buf, int len)
{
    int sent = 0;
    while (sent < len) {
        int r = (int)send(fd, buf + sent, (size_t)(len - sent), MSG_NOSIGNAL);
        if (r > 0) { sent += r; continue; }
        if (r < 0 && errno == EINTR) continue;
        return -1;
    }
    return 0;
}

/* ---------------------------------------------------------------- URL 解析 */

static int parse_url(const char * url, char * host, int hcap, int * port,
                     char * path, int pcap, char * user, int ucap, char * pass, int pcap2)
{
    const char * p = strstr(url, "://");
    if (!p) return -1;
    p += 3;
    const char * slash = strchr(p, '/');
    const char * at = strchr(p, '@');
    if (at && (!slash || at < slash)) {
        const char * colon = memchr(p, ':', (size_t)(at - p));
        if (colon) {
            int n = (int)(colon - p);
            if (n >= ucap) n = ucap - 1;
            memcpy(user, p, (size_t)n); user[n] = '\0';
            n = (int)(at - colon - 1);
            if (n < 0) n = 0;
            if (n >= pcap2) n = pcap2 - 1;
            memcpy(pass, colon + 1, (size_t)n); pass[n] = '\0';
        }
        p = at + 1;
        slash = strchr(p, '/');
    }
    const char * end = slash ? slash : p + strlen(p);
    const char * colon = NULL;
    for (const char * q = p; q < end; q++)
        if (*q == ':') colon = q;
    int hn = colon ? (int)(colon - p) : (int)(end - p);
    if (hn <= 0 || hn >= hcap) return -1;
    memcpy(host, p, (size_t)hn); host[hn] = '\0';
    *port = colon ? atoi(colon + 1) : 80;
    if (*port <= 0) *port = 80;
    snprintf(path, (size_t)pcap, "%s", slash ? slash : "/");
    return 0;
}

static void b64(const unsigned char * in, int len, char * out, int cap)
{
    static const char * t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    int o = 0, i = 0;
    while (i < len && o + 4 < cap) {
        unsigned int v = (unsigned int)in[i] << 16;
        int rem = len - i;
        if (rem > 1) v |= (unsigned int)in[i + 1] << 8;
        if (rem > 2) v |= (unsigned int)in[i + 2];
        out[o++] = t[(v >> 18) & 0x3F];
        out[o++] = t[(v >> 12) & 0x3F];
        out[o++] = (rem > 1) ? t[(v >> 6) & 0x3F] : '=';
        out[o++] = (rem > 2) ? t[v & 0x3F] : '=';
        i += 3;
    }
    out[o] = '\0';
}

/* ---------------------------------------------------------------- 组帧 */

/* 把一段网络字节喂进 JPEG 组装器,凑齐 SOI..EOI 就回调 */
static int feed_bytes(const unsigned char * p, int n, unsigned long long ts)
{
    for (int i = 0; i < n; i++) {
        unsigned char c = p[i];
        if (!s_in_jpeg) {
            if (c == 0xFF) {
                /* 可能是 SOI 的第一个字节,记下等下一字节;简单起见先塞进缓冲 */
                s_frm_len = 0;
                s_frm[s_frm_len++] = c;
            } else if (s_frm_len == 1 && s_frm[0] == 0xFF && c == 0xD8) {
                s_frm[s_frm_len++] = c;
                s_in_jpeg = 1;
            } else {
                s_frm_len = 0;
            }
            continue;
        }
        if (s_frm_len < IC_MJ_FRAME_MAX) s_frm[s_frm_len++] = c;
        /* EOI 判定:FF D9 */
        if (s_frm_len >= 2 && s_frm[s_frm_len - 2] == 0xFF && s_frm[s_frm_len - 1] == 0xD9) {
            if (s_cb && s_cb(s_cb_ctx, s_frm, s_frm_len, ts) != 0) {
                s_in_jpeg = 0; s_frm_len = 0;
                return 1;                      /* 调用方要求中止 */
            }
            s_frames++;
            s_in_jpeg = 0;
            s_frm_len = 0;
        }
        if (s_frm_len >= IC_MJ_FRAME_MAX) { s_in_jpeg = 0; s_frm_len = 0; }
    }
    return 0;
}

/* ---------------------------------------------------------------- 一次会话 */

static int http_session(const char * url)
{
    char host[96], path[256], u2[64] = "", p2[64] = "";
    int port = 80;
    if (parse_url(url, host, sizeof(host), &port, path, sizeof(path),
                  u2, sizeof(u2), p2, sizeof(p2)) != 0) {
        printf("[mjpeg] bad url: %s\n", url);
        return -1;
    }

    s_state = 1;
    s_pend_len = 0;
    struct addrinfo hints, * res = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    char svc[16];
    snprintf(svc, sizeof(svc), "%d", port);
    if (getaddrinfo(host, svc, &hints, &res) != 0 || !res) {
        printf("[mjpeg] resolv %s fail\n", host);
        s_err++;
        return -1;
    }
    int fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (fd < 0) { freeaddrinfo(res); s_err++; return -1; }
    struct timeval tv; tv.tv_sec = IC_MJ_RECV_TO; tv.tv_usec = 0;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    if (connect(fd, res->ai_addr, res->ai_addrlen) != 0) {
        printf("[mjpeg] connect %s:%d fail (%s)\n", host, port, strerror(errno));
        close(fd); freeaddrinfo(res); s_err++;
        return -1;
    }
    freeaddrinfo(res);

    /* 请求 */
    char req[1024];
    int n = snprintf(req, sizeof(req),
                     "GET %s HTTP/1.1\r\nHost: %s:%d\r\nUser-Agent: leelen-intercom/1.0\r\n"
                     "Accept: multipart/x-mixed-replace, image/jpeg\r\nConnection: close\r\n",
                     path, host, port);
    if (u2[0]) {
        char raw[160], enc[256];
        snprintf(raw, sizeof(raw), "%s:%s", u2, p2);
        b64((const unsigned char *)raw, (int)strlen(raw), enc, sizeof(enc));
        n += snprintf(req + n, sizeof(req) - (size_t)n, "Authorization: Basic %s\r\n", enc);
    }
    if (s_hdr[0])
        n += snprintf(req + n, sizeof(req) - (size_t)n, "%s\r\n", s_hdr);
    n += snprintf(req + n, sizeof(req) - (size_t)n, "\r\n");
    if (write_all(fd, req, n)) { close(fd); s_err++; return -1; }

    /* 响应头 */
    static char resp[IC_MJ_RESP_MAX];
    int got = 0, hdr_end = -1;
    unsigned long t0 = now_ms();
    while (got < IC_MJ_RESP_MAX - 1) {
        int r = (int)recv(fd, resp + got, (size_t)(IC_MJ_RESP_MAX - 1 - got), 0);
        if (r > 0) {
            got += r; resp[got] = '\0';
            char * e = strstr(resp, "\r\n\r\n");
            if (e) { hdr_end = (int)(e - resp) + 4; break; }
            continue;
        }
        if (r == 0) break;
        if (errno == EINTR) continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            if (!s_run) { close(fd); return -1; }
            if ((int)(now_ms() - t0) > IC_MJ_RECV_TO * 1000) break;
            continue;
        }
        close(fd); s_err++; return -1;
    }
    if (hdr_end < 0) {
        printf("[mjpeg] 响应头读取失败(%d B)\n", got);
        close(fd); s_err++; return -1;
    }
    int code = 0;
    { const char * sp = strchr(resp, ' '); if (sp) code = atoi(sp + 1); }
    int chunked = (strci_str_local(resp, "Transfer-Encoding: chunked") != NULL);
    const char * ct = strci_str_local(resp, "Content-Type:");
    printf("[mjpeg] %s -> HTTP %d chunked=%d ct=%.48s\n", url, code, chunked, ct ? ct + 13 : "?");
    if (code != 200) {
        close(fd); s_err++;
        return -1;
    }

    s_state = 2;
    s_in_jpeg = 0; s_frm_len = 0;

    /* 头之后的余料一律塞回 pend —— 它通常是首个 chunk 的头/数据,
     * 丢掉就会与 chunked 流错位(实测症状:一进循环就退出、frames=0) */
    int left = got - hdr_end;
    if (left > 0) {
        if (left > (int)sizeof(s_pend)) left = (int)sizeof(s_pend);
        memcpy(s_pend, resp + hdr_end, (size_t)left);
        s_pend_len = left;
    }

    unsigned long t_data = now_ms(), t_fps = now_ms();
    unsigned long frames_at = s_frames;
    int stop = 0;

    unsigned char buf[8192];
    while (s_run && !stop) {
        int r;
        if (chunked) {
            /* chunk: <hex size>CRLF <data>CRLF ... 0CRLFCRLF */
            char szline[32];
            int sl = 0;
            while (sl < (int)sizeof(szline) - 1) {
                int k = pend_read(fd, (unsigned char *)szline + sl, 1, IC_MJ_RECV_TO * 1000);
                if (k <= 0) { sl = -1; break; }
                if (szline[sl] == '\n') break;
                sl++;
            }
            if (sl <= 0) break;
            szline[sl] = '\0';
            int csz = (int)strtol(szline, NULL, 16);
            if (csz <= 0) break;                       /* 结束 chunk */
            int need = csz;
            while (need > 0 && s_run) {
                int want = need > (int)sizeof(buf) ? (int)sizeof(buf) : need;
                r = pend_read(fd, buf, want, IC_MJ_RECV_TO * 1000);
                if (r <= 0) { need = 0; stop = 1; break; }
                t_data = now_ms();
                s_bytes += (unsigned long)r;
                if (feed_bytes(buf, r, (unsigned long long)now_ms())) { stop = 1; break; }
                need -= r;
            }
            /* chunk 尾 CRLF */
            pend_read(fd, buf, 2, 1000);
        } else {
            r = pend_read(fd, buf, (int)sizeof(buf), 1000);
            if (r < 0) break;
            if (r == 0) {
                if ((long)(now_ms() - t_data) > IC_MJ_IDLE_TO * 1000L) {
                    printf("[mjpeg] %ds 无数据,重连\n", IC_MJ_IDLE_TO);
                    break;
                }
                continue;
            }
            t_data = now_ms();
            s_bytes += (unsigned long)r;
            if (feed_bytes(buf, r, (unsigned long long)now_ms())) break;
        }
        if ((long)(now_ms() - t_fps) >= 1000) {
            s_fps = (int)(s_frames - frames_at);
            frames_at = s_frames;
            t_fps = now_ms();
        }
    }

    close(fd);
    s_state = 0;
    printf("[mjpeg] 会话结束 frames=%lu bytes=%lu\n", s_frames, s_bytes);
    return 0;
}

static void * mjpeg_thread(void * arg)
{
    (void)arg;
    int backoff = 1;
    while (s_run) {
        http_session(s_url);
        if (!s_run) break;
        s_state = 3;
        s_reconn++;
        int wait_ms = backoff * 1500;
        if (backoff < 6) backoff++;
        printf("[mjpeg] 重连等待 %dms (#%lu)\n", wait_ms, s_reconn);
        for (int i = 0; i < wait_ms / 100 && s_run; i++) usleep(100 * 1000);
    }
    s_state = 0;
    return NULL;
}

/* ---------------------------------------------------------------- 对外 */

int ic_mjpeg_start(const char * url, const char * hdr, ic_mjpeg_frame_cb cb, void * ctx)
{
    if (!url || !*url) return -1;
    ic_mjpeg_stop();

    if (!s_frm) {
        s_frm = (unsigned char *)malloc(IC_MJ_FRAME_MAX);
        if (!s_frm) { printf("[mjpeg] frame buf alloc fail\n"); return -2; }
    }
    snprintf(s_url, sizeof(s_url), "%s", url);
    s_hdr[0] = '\0';
    if (hdr) snprintf(s_hdr, sizeof(s_hdr), "%s", hdr);
    s_cb = cb;
    s_cb_ctx = ctx;
    s_bytes = s_frames = s_err = s_reconn = 0;
    s_fps = 0;
    s_frm_len = 0;
    s_in_jpeg = 0;

    s_run = 1;
    if (pthread_create(&s_tid, NULL, mjpeg_thread, NULL) != 0) {
        s_run = 0;
        printf("[mjpeg] thread create fail\n");
        return -3;
    }
    s_tid_ok = 1;
    return 0;
}

void ic_mjpeg_stop_async(void) { s_run = 0; }

void ic_mjpeg_stop(void)
{
    if (!s_run && !s_tid_ok) return;
    s_run = 0;
    if (s_tid_ok) {
        if (pthread_self() == s_tid) { s_tid_ok = 0; return; }
        pthread_join(s_tid, NULL);
        s_tid_ok = 0;
    }
    s_state = 0;
}

int ic_mjpeg_state(void) { return s_state; }
int ic_mjpeg_active(void) { return s_run; }
int ic_mjpeg_fps(void) { return s_fps; }
const char * ic_mjpeg_url(void) { return s_url; }

int ic_mjpeg_stat(char * out, int cap)
{
    if (!out || cap <= 0) return 0;
    return snprintf(out, (size_t)cap,
        "state=%d streaming=%d fps=%d frames=%lu bytes=%lu err=%lu reconn=%lu url=%s",
        s_state, s_state == 2, s_fps, s_frames, s_bytes, s_err, s_reconn, s_url);
}