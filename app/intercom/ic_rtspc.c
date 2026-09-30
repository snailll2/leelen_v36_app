/*
 * ic_rtspc.c - RTSP 客户端实现(见 ic_rtspc.h)
 *
 * 线程模型:一条拉流线程,循环 { 连接 → OPTIONS/DESCRIBE/SETUP/PLAY → 收包解包 }
 * 失败即关闭重连(1.5s 起退避)。回调在拉流线程里调,必须轻量
 * (监控屏拿它直接喂 ic_vdec_push)。
 *
 * 收包:TCP 交织帧 $<ch:1><len:2 BE><payload>;ch0=RTP、ch1=RTCP(丢弃)。
 * 解包:H264 单 NAL / STAP-A / FU-A;H265 单 NAL / AP / FU;MJPEG 累积到 marker。
 *
 * 三个易踩的坑(已处理):
 *  1) PLAY 的 200 应答常与首个 RTP 包粘在一次 recv 里 → 余料必须交回交织解析器
 *     (s_pend),否则第一个包的头会被吃掉。
 *  2) 收超时(0 字节)与对端关闭必须区分,否则断链后死等。
 *  3) 组帧缓冲放堆上,不能放栈(线程栈放不下 512KB)。
 */
#include "ic_rtspc.h"
#include "ic_md5.h"
#include "ic_sps.h"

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

#define IC_RTSPC_URL_MAX   256
#define IC_RTSPC_UA        "leelen-intercom/1.0 (ic_rtspc)"
#define IC_RTSPC_AU_MAX    (512 * 1024)     /* 单访问单元上限(1080p I 帧足够) */
#define IC_RTSPC_PKT_MAX   65536
#define IC_RTSPC_PEND_MAX  8192
#define IC_RTSPC_SDP_MAX   8192
#define IC_RTSPC_RESP_MAX  8192
#define IC_RTSPC_RECV_TO   5                /* socket 收超时(秒) */
#define IC_RTSPC_IDLE_TO   12               /* 连续无 RTP 判定断线(秒) */

/* ---------------------------------------------------------------- 状态 */

static volatile int s_run = 0;
static volatile int s_state = 0;            /* 0 idle 1 connecting 2 playing 3 error */
static pthread_t s_tid;
static int s_tid_ok = 0;
static ic_rtspc_frame_cb s_cb = NULL;
static void * s_cb_ctx = NULL;

static char s_url[IC_RTSPC_URL_MAX];
static char s_user[64], s_pass[64];

static int  s_codec = -1;                   /* 0 H264, 1 H265, 2 MJPEG */
static int  s_pt = -1;
static char s_control[192] = "";
static unsigned char s_sps[128], s_pps[64];
static int s_sps_len = 0, s_pps_len = 0;
static int s_cseq = 1;
static char s_session[64] = "";

/* 组帧/收包缓冲(堆) */
static unsigned char * s_au = NULL;         /* 当前访问单元 */
static unsigned char * s_tmp = NULL;        /* 补参数集时的重排缓冲 */
static unsigned char * s_pkt = NULL;        /* 单包 */
static unsigned char   s_pend[IC_RTSPC_PEND_MAX];
static int  s_pend_len = 0;

static int s_au_len = 0;
static int s_au_key = 0;
static int s_fu_active = 0;
static unsigned long long s_au_ts = 0;
static unsigned short s_last_seq = 0;
static int s_seq_init = 0;

static unsigned long s_pkt_cnt = 0, s_bytes = 0, s_au_cnt = 0, s_err = 0, s_reconn = 0;
static int s_fps = 0;

/* ---------------------------------------------------------------- 小工具 */

static unsigned long now_ms(void)
{
    struct timeval tv;
    gettimeofday(&tv, 0);
    return (unsigned long)tv.tv_sec * 1000UL + (unsigned long)tv.tv_usec / 1000UL;
}

static int lower(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }

/* 大小写无关子串查找(uClibc 下 strcasestr 需 _GNU_SOURCE,自带一份更稳) */
static const char * strci_str(const char * hay, const char * needle)
{
    if (!hay || !needle || !*needle) return NULL;
    for (const char * p = hay; *p; p++) {
        const char * a = p, * b = needle;
        while (*a && *b && lower((unsigned char)*a) == lower((unsigned char)*b)) { a++; b++; }
        if (!*b) return p;
    }
    return NULL;
}

static int b64_val(int c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

static int b64_decode(const char * in, unsigned char * out, int cap)
{
    int n = 0, quad = 0;
    unsigned int acc = 0;
    for (const char * p = in; *p; p++) {
        if (*p == '=' || *p == ',' || *p == ' ' || *p == '"' || *p == '\r' || *p == '\n')
            break;
        int v = b64_val((unsigned char)*p);
        if (v < 0) continue;
        acc = (acc << 6) | (unsigned int)v;
        if (++quad == 4) {
            if (n < cap) out[n++] = (unsigned char)(acc >> 16);
            if (n < cap) out[n++] = (unsigned char)(acc >> 8);
            if (n < cap) out[n++] = (unsigned char)acc;
            acc = 0; quad = 0;
        }
    }
    if (quad == 3) { if (n < cap) out[n++] = (unsigned char)(acc >> 10); if (n < cap) out[n++] = (unsigned char)(acc >> 2); }
    else if (quad == 2) { if (n < cap) out[n++] = (unsigned char)(acc >> 4); }
    return n;
}

static int b64_encode(const unsigned char * in, int len, char * out, int cap)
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
    return o;
}

/* 收满 n 字节:>0 实收(可能少于 n=超时),0=超时无数据,-1=对端关闭/出错 */
static int read_some(int fd, unsigned char * buf, int n, int timeout_ms)
{
    int got = 0;
    unsigned long t0 = now_ms();
    while (got < n) {
        int r = (int)recv(fd, buf + got, (size_t)(n - got), 0);
        if (r > 0) { got += r; continue; }
        if (r == 0) return got > 0 ? got : -1;              /* 对端关闭 */
        if (errno == EINTR) continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            if ((int)(now_ms() - t0) > timeout_ms) return got;
            continue;
        }
        return got > 0 ? got : -1;
    }
    return got;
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

/* 先消费上一条应答的余料,再从 socket 收(保证交织帧不被吃掉) */
static int read_some_pend(int fd, unsigned char * buf, int n, int timeout_ms)
{
    int got = 0;
    if (s_pend_len > 0) {
        int take = s_pend_len < n ? s_pend_len : n;
        memcpy(buf, s_pend, (size_t)take);
        if (take < s_pend_len)
            memmove(s_pend, s_pend + take, (size_t)(s_pend_len - take));
        s_pend_len -= take;
        got = take;
    }
    if (got >= n) return got;
    int r = read_some(fd, buf + got, n - got, timeout_ms);
    if (r < 0) return got > 0 ? got : -1;
    return got + r;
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
            if (n >= pcap2) n = pcap2 - 1;
            if (n < 0) n = 0;
            memcpy(pass, colon + 1, (size_t)n); pass[n] = '\0';
        } else {
            int n = (int)(at - p);
            if (n >= ucap) n = ucap - 1;
            memcpy(user, p, (size_t)n); user[n] = '\0';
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
    *port = colon ? atoi(colon + 1) : 554;
    if (*port <= 0) *port = 554;
    snprintf(path, (size_t)pcap, "%s", slash ? slash : "/");
    return 0;
}

/* ---------------------------------------------------------------- 认证 */

static char s_realm[96] = "";
static char s_nonce[128] = "";
static char s_qop[32] = "";
static int  s_auth_kind = 0;                /* 0 无, 1 Basic, 2 Digest */

/* 从 key="value" / key=value 取值 */
static void pick_param(const char * p, const char * key, char * out, int cap)
{
    const char * k = strstr(p, key);
    if (!k) return;
    k += strlen(key);
    while (*k == ' ' || *k == '=') k++;
    int n = 0;
    if (*k == '"') {
        k++;
        while (k[n] && k[n] != '"' && n < cap - 1) n++;
    } else {
        while (k[n] && k[n] != ',' && k[n] != '\r' && k[n] != '\n' && k[n] != ' ' && n < cap - 1)
            n++;
    }
    memcpy(out, k, (size_t)n);
    out[n] = '\0';
}

static void parse_www_auth(const char * resp)
{
    s_realm[0] = s_nonce[0] = s_qop[0] = '\0';
    const char * l = resp;
    const char * p = NULL;
    while (l && *l) {
        if (!strncasecmp(l, "WWW-Authenticate:", 17)) { p = l + 17; break; }
        l = strchr(l, '\n');
        if (l) l++;
    }
    if (!p) return;
    if (strci_str(p, "Digest")) {
        s_auth_kind = 2;
        pick_param(p, "realm", s_realm, sizeof(s_realm));
        pick_param(p, "nonce", s_nonce, sizeof(s_nonce));
        pick_param(p, "qop",   s_qop,   sizeof(s_qop));
        printf("[rtspc] Digest realm=%s nonce=%d字符 qop=%s\n",
               s_realm, (int)strlen(s_nonce), s_qop[0] ? s_qop : "(none)");
    } else if (strci_str(p, "Basic")) {
        s_auth_kind = 1;
        printf("[rtspc] Basic 认证\n");
    }
}

static void build_auth(const char * method, const char * uri, char * out, int cap)
{
    if (s_auth_kind == 1) {
        char raw[160], b64[256];
        snprintf(raw, sizeof(raw), "%s:%s", s_user, s_pass);
        b64_encode((const unsigned char *)raw, (int)strlen(raw), b64, sizeof(b64));
        snprintf(out, (size_t)cap, "Basic %s", b64);
        return;
    }
    if (s_auth_kind == 2) {
        char ha1[33], ha2[33], resp[33], tmp[320];
        snprintf(tmp, sizeof(tmp), "%s:%s:%s", s_user, s_realm, s_pass);
        ic_md5_hex_str(tmp, ha1);
        snprintf(tmp, sizeof(tmp), "%s:%s", method, uri);
        ic_md5_hex_str(tmp, ha2);
        const char * nc = "00000001", * cnonce = "0a4f113b";
        if (s_qop[0]) {
            snprintf(tmp, sizeof(tmp), "%s:%s:%s:%s:%s:%s", ha1, s_nonce, nc, cnonce, s_qop, ha2);
            ic_md5_hex_str(tmp, resp);
            snprintf(out, (size_t)cap,
                "Digest username=\"%s\", realm=\"%s\", nonce=\"%s\", uri=\"%s\", "
                "qop=%s, nc=%s, cnonce=\"%s\", response=\"%s\"",
                s_user, s_realm, s_nonce, uri, s_qop, nc, cnonce, resp);
        } else {
            snprintf(tmp, sizeof(tmp), "%s:%s:%s", ha1, s_nonce, ha2);
            ic_md5_hex_str(tmp, resp);
            snprintf(out, (size_t)cap,
                "Digest username=\"%s\", realm=\"%s\", nonce=\"%s\", uri=\"%s\", response=\"%s\"",
                s_user, s_realm, s_nonce, uri, resp);
        }
        return;
    }
    out[0] = '\0';
}

/* ---------------------------------------------------------------- 请求/应答 */

/* 发一条 RTSP 请求并读回应答(含 body)。返回 HTTP 状态码,<0 出错。
 * 应答之后多读到的字节(通常是紧随的第一个交织帧)转入 s_pend。 */
static int rtsp_request(int fd, const char * method, const char * uri, const char * extra,
                        char * resp, int respcap, char * body, int bodycap)
{
    char req[1024];
    int n = snprintf(req, sizeof(req),
                     "%s %s RTSP/1.0\r\nCSeq: %d\r\nUser-Agent: %s\r\n",
                     method, uri, s_cseq++, IC_RTSPC_UA);
    if (s_session[0])
        n += snprintf(req + n, sizeof(req) - (size_t)n, "Session: %s\r\n", s_session);
    if (extra && *extra)
        n += snprintf(req + n, sizeof(req) - (size_t)n, "%s\r\n", extra);
    if (s_user[0] && s_auth_kind) {
        char auth[512];
        build_auth(method, uri, auth, sizeof(auth));
        if (auth[0])
            n += snprintf(req + n, sizeof(req) - (size_t)n, "Authorization: %s\r\n", auth);
    }
    n += snprintf(req + n, sizeof(req) - (size_t)n, "\r\n");
    if (write_all(fd, req, n)) return -1;

    int got = 0, hdr_end = -1;
    unsigned long t0 = now_ms();
    if (!s_run) return -1;
    while (got < respcap - 1) {
        int r = (int)recv(fd, resp + got, (size_t)(respcap - 1 - got), 0);
        if (r > 0) {
            got += r;
            resp[got] = '\0';
            char * e = strstr(resp, "\r\n\r\n");
            if (e) { hdr_end = (int)(e - resp) + 4; break; }
            continue;
        }
        if (r == 0) break;
        if (errno == EINTR) continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            if (!s_run) return -1;
            if ((int)(now_ms() - t0) > IC_RTSPC_RECV_TO * 1000) break;
            continue;
        }
        return -1;
    }
    if (hdr_end < 0) return -1;
    resp[got] = '\0';

    int code = 0;
    { const char * sp = strchr(resp, ' '); if (sp) code = atoi(sp + 1); }

    int clen = -1;
    {
        const char * l = resp;
        while (l && *l) {
            if (!strncasecmp(l, "Content-Length:", 15)) { clen = atoi(l + 15); break; }
            l = strchr(l, '\n');
            if (l) l++;
        }
    }

    int have = got - hdr_end;
    if (have < 0) have = 0;
    if (body && bodycap > 0) {
        int cp = have < bodycap - 1 ? have : bodycap - 1;
        if (cp > 0) memcpy(body, resp + hdr_end, (size_t)cp);
        if (clen > 0 && have < clen) {                 /* body 还没读全 */
            int want = clen - have;
            int room = bodycap - 1 - have;
            if (want > room) want = room;
            int r = read_some(fd, (unsigned char *)body + have, want, IC_RTSPC_RECV_TO * 1000);
            if (r > 0) { have += r; cp = have < bodycap - 1 ? have : bodycap - 1; }
        }
        body[cp > 0 ? cp : 0] = '\0';
    }

    /* 余料交回 */
    int consumed = (clen > 0) ? (hdr_end + clen) : hdr_end;
    if (got > consumed) {
        int extra = got - consumed;
        if (s_pend_len + extra <= IC_RTSPC_PEND_MAX) {
            memcpy(s_pend + s_pend_len, resp + consumed, (size_t)extra);
            s_pend_len += extra;
        } else {
            printf("[rtspc] pend 溢出,丢 %d 字节\n", extra);
        }
    }
    return code;
}

/* ---------------------------------------------------------------- SDP */

static void parse_sdp(const char * sdp)
{
    s_codec = -1;
    s_pt = -1;
    s_control[0] = '\0';
    s_sps_len = s_pps_len = 0;

    const char * l = sdp;
    while (l && *l) {
        const char * e = strchr(l, '\n');
        int len = e ? (int)(e - l) : (int)strlen(l);

        if (len >= 7 && !strncmp(l, "m=video", 7)) {
            char tmp[160];
            int n = len < 159 ? len : 159;
            memcpy(tmp, l, (size_t)n); tmp[n] = '\0';
            char * last = tmp + n;
            while (last > tmp && (last[-1] == '\r' || last[-1] == ' ')) last--;
            *last = '\0';
            char * sp = strrchr(tmp, ' ');
            if (sp) s_pt = atoi(sp + 1);
        } else if (len >= 9 && !strncmp(l, "a=rtpmap:", 9)) {
            const char * name = memchr(l, ' ', (size_t)len);
            if (name) {
                name++;
                if (!strncasecmp(name, "H264", 4)) s_codec = 0;
                else if (!strncasecmp(name, "H265", 4) || !strncasecmp(name, "HEVC", 4)) s_codec = 1;
                else if (!strncasecmp(name, "JPEG", 4) || !strncasecmp(name, "MJPEG", 5)) s_codec = 2;
            }
        } else if (len >= 10 && !strncmp(l, "a=control:", 10)) {
            const char * v = l + 10;
            int n = len - 10;
            while (n > 0 && (v[n - 1] == '\r' || v[n - 1] == ' ')) n--;
            if (n > 0 && n < (int)sizeof(s_control)) {
                memcpy(s_control, v, (size_t)n);
                s_control[n] = '\0';
            }
        } else if (len >= 7 && !strncmp(l, "a=fmtp:", 7)) {
            const char * k = strstr(l, "sprop-parameter-sets=");
            if (k) {
                k += 21;
                const char * comma = memchr(k, ',', (size_t)(l + len - k));
                char one[256];
                int n = comma ? (int)(comma - k) : (int)(l + len - k);
                while (n > 0 && (k[n - 1] == '\r' || k[n - 1] == ' ')) n--;
                if (n > 255) n = 255;
                memcpy(one, k, (size_t)n); one[n] = '\0';
                s_sps_len = b64_decode(one, s_sps, (int)sizeof(s_sps));
                if (comma) {
                    char two[256];
                    const char * q = comma + 1;
                    int m = (int)(l + len - q);
                    while (m > 0 && (q[m - 1] == '\r' || q[m - 1] == ' ')) m--;
                    if (m > 255) m = 255;
                    memcpy(two, q, (size_t)m); two[m] = '\0';
                    s_pps_len = b64_decode(two, s_pps, (int)sizeof(s_pps));
                }
            }
        }
        l = e ? e + 1 : NULL;
    }
}

/* ---------------------------------------------------------------- 组帧 */

static void au_reset(void)
{
    s_au_len = 0;
    s_au_key = 0;
    s_fu_active = 0;
}

static void au_put(const unsigned char * d, int n)
{
    if (!s_au || n <= 0) return;
    if (s_au_len + n > IC_RTSPC_AU_MAX) return;
    memcpy(s_au + s_au_len, d, (size_t)n);
    s_au_len += n;
}

static void au_put_nal(const unsigned char * d, int n)
{
    static const unsigned char sc[4] = { 0, 0, 0, 1 };
    au_put(sc, 4);
    au_put(d, n);
}

static int au_has_nal_h264(int type)
{
    for (int i = 0; i + 4 < s_au_len; i++)
        if (s_au[i] == 0 && s_au[i + 1] == 0 && s_au[i + 2] == 1
            && (s_au[i + 3] & 0x1F) == type)
            return 1;
    return 0;
}

static void frame_classify(void)
{
    if (s_codec == 0) {
        if (au_has_nal_h264(5) || au_has_nal_h264(7)) s_au_key = 1;
    } else if (s_codec == 1) {
        for (int i = 0; i + 5 < s_au_len; i++) {
            if (s_au[i] == 0 && s_au[i + 1] == 0 && s_au[i + 2] == 1) {
                int t = (s_au[i + 3] >> 1) & 0x3F;
                if ((t >= 16 && t <= 21) || t == 32 || t == 33 || t == 34) { s_au_key = 1; return; }
            }
        }
    } else {
        s_au_key = 1;                     /* MJPEG 每帧独立可解 */
    }
}

static void au_emit(void)
{
    if (s_au_len <= 0) { au_reset(); return; }
    frame_classify();

    /* 关键帧且流内没有 SPS 时,把 SDP 带来的参数集补在最前面(解码器起解需要) */
    if (s_codec == 0 && s_sps_len && !au_has_nal_h264(7) && s_tmp) {
        int need = s_au_len + s_sps_len + s_pps_len + 16;
        if (need <= IC_RTSPC_AU_MAX) {
            static const unsigned char sc[4] = { 0, 0, 0, 1 };
            int n = 0;
            memcpy(s_tmp + n, sc, 4); n += 4;
            memcpy(s_tmp + n, s_sps, (size_t)s_sps_len); n += s_sps_len;
            if (s_pps_len) {
                memcpy(s_tmp + n, sc, 4); n += 4;
                memcpy(s_tmp + n, s_pps, (size_t)s_pps_len); n += s_pps_len;
            }
            memcpy(s_tmp + n, s_au, (size_t)s_au_len); n += s_au_len;
            memcpy(s_au, s_tmp, (size_t)n);
            s_au_len = n;
        }
    }

    if (s_cb)
        s_cb(s_cb_ctx, s_au, s_au_len, s_au_key, s_codec < 0 ? 0 : s_codec, s_au_ts);
    s_au_cnt++;
    au_reset();
}

static void handle_rtp(const unsigned char * p, int len)
{
    if (len < 12 || !s_au || !s_pkt) return;
    if (s_pt >= 0 && (p[1] & 0x7F) != s_pt) return;
    int marker = p[1] & 0x80;
    s_au_ts = ((unsigned long long)p[4] << 24) | ((unsigned long long)p[5] << 16)
            | ((unsigned long long)p[6] << 8) | p[7];

    unsigned short seq = (unsigned short)((p[2] << 8) | p[3]);
    if (s_seq_init && (unsigned short)(s_last_seq + 1) != seq && s_au_len > 0) {
        au_reset();                       /* 丢包:本单元作废,等下一关键帧 */
    }
    s_last_seq = seq;
    s_seq_init = 1;

    const unsigned char * rtp = p + 12;
    int rl = len - 12;
    if (rl <= 0) return;
    s_pkt_cnt++;

    if (s_codec == 2) {                   /* MJPEG:累积到 marker */
        au_put(rtp, rl);
        if (marker) au_emit();
        return;
    }

    if (s_codec == 1) {                   /* H265 */
        int nal = (rtp[0] >> 1) & 0x3F;
        if (nal <= 47) {
            au_put_nal(rtp, rl);
        } else if (nal == 48) {           /* AP */
            int i = 2;
            while (i + 2 <= rl) {
                int l = (rtp[i] << 8) | rtp[i + 1];
                i += 2;
                if (l <= 0 || i + l > rl) break;
                au_put_nal(rtp + i, l);
                i += l;
            }
        } else if (nal == 49) {           /* FU */
            if (rl < 3) return;
            int fuh = rtp[2];
            if (fuh & 0x80) {
                unsigned char hdr[2];
                hdr[0] = (unsigned char)((rtp[0] & 0x81) | ((fuh & 0x3F) << 1));
                hdr[1] = rtp[1];
                au_put_nal(hdr, 2);
                s_fu_active = 1;
            }
            if (s_fu_active) au_put(rtp + 3, rl - 3);
        }
        if (marker) au_emit();
        return;
    }

    int nal = rtp[0] & 0x1F;              /* 默认 H264 */
    if (nal >= 1 && nal <= 23) {
        au_put_nal(rtp, rl);
    } else if (nal == 24) {               /* STAP-A */
        int i = 1;
        while (i + 2 <= rl) {
            int l = (rtp[i] << 8) | rtp[i + 1];
            i += 2;
            if (l <= 0 || i + l > rl) break;
            au_put_nal(rtp + i, l);
            i += l;
        }
    } else if (nal == 28) {               /* FU-A */
        if (rl < 2) return;
        int fuh = rtp[1];
        if (fuh & 0x80) {
            unsigned char hdr = (unsigned char)((rtp[0] & 0xE0) | (fuh & 0x1F));
            au_put_nal(&hdr, 1);
            s_fu_active = 1;
        }
        if (s_fu_active) au_put(rtp + 2, rl - 2);
    }
    if (marker) au_emit();
}

/* ---------------------------------------------------------------- 一次会话 */

static int tcp_connect(const char * host, int port)
{
    struct addrinfo hints, * res = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    char svc[16];
    snprintf(svc, sizeof(svc), "%d", port);
    if (getaddrinfo(host, svc, &hints, &res) != 0 || !res) {
        printf("[rtspc] resolv %s fail\n", host);
        return -1;
    }
    int fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (fd < 0) { freeaddrinfo(res); return -1; }

    struct timeval tv; tv.tv_sec = IC_RTSPC_RECV_TO; tv.tv_usec = 0;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));

    if (connect(fd, res->ai_addr, res->ai_addrlen) != 0) {
        printf("[rtspc] connect %s:%d fail (%s)\n", host, port, strerror(errno));
        close(fd); freeaddrinfo(res); return -1;
    }
    freeaddrinfo(res);
    return fd;
}

static int rtsp_session(const char * url)
{
    char host[96], path[192], u2[64] = "", p2[64] = "";
    int  port = 554;
    if (parse_url(url, host, sizeof(host), &port, path, sizeof(path),
                  u2, sizeof(u2), p2, sizeof(p2)) != 0) {
        printf("[rtspc] bad url: %s\n", url);
        return -1;
    }
    if (!s_user[0] && u2[0]) snprintf(s_user, sizeof(s_user), "%s", u2);
    if (!s_pass[0] && p2[0]) snprintf(s_pass, sizeof(s_pass), "%s", p2);

    s_pend_len = 0;
    s_state = 1;
    int fd = tcp_connect(host, port);
    if (fd < 0) { s_err++; return -1; }

    static char resp[IC_RTSPC_RESP_MAX];
    static char body[IC_RTSPC_SDP_MAX];
    s_auth_kind = 0;

    /* 先裸探一次:401 时取 realm/nonce */
    int code = rtsp_request(fd, "DESCRIBE", url, "Accept: application/sdp",
                            resp, sizeof(resp), NULL, 0);
    if (code == 401) parse_www_auth(resp);
    code = rtsp_request(fd, "DESCRIBE", url, "Accept: application/sdp",
                        resp, sizeof(resp), body, sizeof(body));
    if (code != 200) {
        printf("[rtspc] DESCRIBE -> %d (auth=%d)\n", code, s_auth_kind);
        s_err++; close(fd); return -1;
    }
    parse_sdp(body);
    if (s_codec < 0 || s_pt < 0) {
        printf("[rtspc] SDP 未识别 codec=%d pt=%d\n", s_codec, s_pt);
        s_err++; close(fd); return -1;
    }
    printf("[rtspc] %s codec=%s pt=%d control=%s sps=%d pps=%d\n", url,
           s_codec == 0 ? "H264" : (s_codec == 1 ? "H265" : "MJPEG"),
           s_pt, s_control[0] ? s_control : "(base)", s_sps_len, s_pps_len);

    char setup_uri[512];
    if (s_control[0] && strstr(s_control, "rtsp://")) {
        snprintf(setup_uri, sizeof(setup_uri), "%s", s_control);
    } else if (s_control[0]) {
        const char * base = url + strlen("rtsp://");
        const char * uat = strchr(base, '@');
        const char * slash = strchr(base, '/');
        char prefix[288];
        if (uat && (!slash || uat < slash)) { base = uat + 1; slash = strchr(base, '/'); }
        if (slash) snprintf(prefix, sizeof(prefix), "rtsp://%.*s", (int)(slash - base), base);
        else       snprintf(prefix, sizeof(prefix), "%s", url);
        snprintf(setup_uri, sizeof(setup_uri), "%s/%s", prefix, s_control);
    } else {
        snprintf(setup_uri, sizeof(setup_uri), "%s", url);
    }

    code = rtsp_request(fd, "SETUP", setup_uri,
                        "Transport: RTP/AVP/TCP;unicast;interleaved=0-1",
                        resp, sizeof(resp), NULL, 0);
    if (code != 200) {
        printf("[rtspc] SETUP -> %d (uri=%s)\n", code, setup_uri);
        s_err++; close(fd); return -1;
    }
    {
        const char * l = resp;
        while (l && *l) {
            if (!strncasecmp(l, "Session:", 8)) { sscanf(l + 8, "%63[^;\r\n]", s_session); break; }
            l = strchr(l, '\n');
            if (l) l++;
        }
    }

    code = rtsp_request(fd, "PLAY", url, "Range: npt=0.000-", resp, sizeof(resp), NULL, 0);
    if (code != 200 && code != 202) {
        printf("[rtspc] PLAY -> %d\n", code);
        s_err++; close(fd); return -1;
    }

    au_reset();
    s_seq_init = 0;
    s_state = 2;
    printf("[rtspc] playing %s\n", url);

    unsigned char hdr[4];
    unsigned long t_data = now_ms(), t_fps = now_ms(), au_at_fps = s_au_cnt;
    int fail = 0;

    while (s_run) {
        int r = read_some_pend(fd, hdr, 4, 300);
        if (r < 0) { fail = 1; break; }               /* 对端关闭/出错 */
        if (r == 0) {                                 /* 超时 */
            if ((long)(now_ms() - t_data) > IC_RTSPC_IDLE_TO * 1000L) {
                printf("[rtspc] %ds 无数据,重连\n", IC_RTSPC_IDLE_TO);
                break;
            }
            continue;
        }
        if (r < 4) break;
        if (hdr[0] != '$') { t_data = now_ms(); continue; }   /* 非交织数据:忽略 */

        int ch  = hdr[1];
        int len = (hdr[2] << 8) | hdr[3];
        if (len <= 0 || len > IC_RTSPC_PKT_MAX) break;

        int got = read_some_pend(fd, s_pkt, len, IC_RTSPC_RECV_TO * 1000);
        if (got != len) { fail = 1; break; }
        t_data = now_ms();
        s_bytes += (unsigned long)len;
        if (ch == 0) handle_rtp(s_pkt, len);

        if ((long)(now_ms() - t_fps) >= 1000) {
            s_fps = (int)(s_au_cnt - au_at_fps);
            au_at_fps = s_au_cnt;
            t_fps = now_ms();
        }
    }

    rtsp_request(fd, "TEARDOWN", url, NULL, resp, sizeof(resp), NULL, 0);
    close(fd);
    s_state = 0;
    s_session[0] = '\0';
    printf("[rtspc] session end(%s) au=%lu pkt=%lu bytes=%lu\n",
           fail ? "fail" : "closed", s_au_cnt, s_pkt_cnt, s_bytes);
    return fail ? -1 : 0;
}

static void * rtspc_thread(void * arg)
{
    (void)arg;
    int backoff = 1;
    while (s_run) {
        rtsp_session(s_url);
        if (!s_run) break;
        s_state = 3;
        s_reconn++;
        int wait_ms = backoff * 1500;
        if (backoff < 6) backoff++;
        printf("[rtspc] 重连等待 %dms (#%lu)\n", wait_ms, s_reconn);
        for (int i = 0; i < wait_ms / 100 && s_run; i++) usleep(100 * 1000);
    }
    s_state = 0;
    return NULL;
}

/* ---------------------------------------------------------------- 对外 */

int ic_rtspc_start(const char * url, const char * user, const char * pass,
                   ic_rtspc_frame_cb cb, void * ctx)
{
    if (!url || !*url) return -1;
    ic_rtspc_stop();

    if (!s_au) {
        s_au  = (unsigned char *)malloc(IC_RTSPC_AU_MAX);
        s_tmp = (unsigned char *)malloc(IC_RTSPC_AU_MAX);
        s_pkt = (unsigned char *)malloc(IC_RTSPC_PKT_MAX);
        if (!s_au || !s_tmp || !s_pkt) {
            printf("[rtspc] buf alloc fail\n");
            return -2;
        }
    }
    snprintf(s_url, sizeof(s_url), "%s", url);
    s_user[0] = s_pass[0] = '\0';
    if (user) snprintf(s_user, sizeof(s_user), "%s", user);
    if (pass) snprintf(s_pass, sizeof(s_pass), "%s", pass);
    s_cb = cb;
    s_cb_ctx = ctx;
    s_codec = -1; s_pt = -1; s_control[0] = '\0';
    s_sps_len = s_pps_len = 0;
    s_pkt_cnt = s_bytes = s_au_cnt = s_err = s_reconn = 0;
    s_fps = 0;
    s_cseq = 1;
    s_pend_len = 0;
    s_session[0] = '\0';
    au_reset();

    s_run = 1;
    if (pthread_create(&s_tid, NULL, rtspc_thread, NULL) != 0) {
        s_run = 0;
        printf("[rtspc] thread create fail\n");
        return -3;
    }
    s_tid_ok = 1;
    return 0;
}

void ic_rtspc_stop_async(void)
{
    s_run = 0;                 /* 线程在下一次超时(<=300ms)或请求返回后自退 */
}

void ic_rtspc_stop(void)
{
    if (!s_run && !s_tid_ok) return;
    s_run = 0;
    if (s_tid_ok) {
        if (pthread_self() == s_tid) { s_tid_ok = 0; return; }   /* 线程内调用:只置标志 */
        pthread_join(s_tid, NULL);
        s_tid_ok = 0;
    }
    s_state = 0;
}

int ic_rtspc_state(void) { return s_state; }
int ic_rtspc_active(void) { return s_run; }
int ic_rtspc_codec(void) { return s_codec; }
int ic_rtspc_fps(void) { return s_fps; }

/* 源分辨率:SPS 来自 SDP 的 sprop-parameter-sets(H264) */
int ic_rtspc_video_size(int * w, int * h)
{
    if (!w || !h) return -1;
    if (s_codec == 0 && s_sps_len > 0)
        return ic_sps_h264_parse(s_sps, s_sps_len, w, h);
    return -1;
}
const char * ic_rtspc_url(void) { return s_url; }

int ic_rtspc_stat(char * out, int cap)
{
    if (!out || cap <= 0) return 0;
    return snprintf(out, (size_t)cap,
        "state=%d playing=%d codec=%d pt=%d fps=%d au=%lu pkt=%lu bytes=%lu err=%lu reconn=%lu url=%s",
        s_state, s_state == 2, s_codec, s_pt, s_fps,
        s_au_cnt, s_pkt_cnt, s_bytes, s_err, s_reconn, s_url);
}