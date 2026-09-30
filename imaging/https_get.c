/* https_get - 极简 HTTPS GET(AK3760E/armv5 专用,2026-10-01)
 *
 * 背景:设备无 wget/curl;Aqara 项目发布的静态 curl 是 SSD202D(Cortex-A7,hard-float)
 * 编的,在本机(ARM926EJ-S v5TE soft-float)上内核 ENOEXEC 拒绝 —— 架构不兼容。
 * 厂方 busybox 自带 ssl_client(内置 TLS),但它要求 -s 一个**已连接 socket fd**,
 * shell 层造不出来 —— 本工具用 C 补上:connect() 后 fork ssl_client,管道喂 HTTP。
 *
 * 用法: https_get <host> <path> [outfile] [--max N]
 *   outfile 缺省 = 打到 stdout(前 512B,探针模式);
 *   --max N      = body 上限字节(默认 16MB,防失控);
 *   30x 自动跟随(最多 3 跳);
 *   退出码: 0=HTTP 200 / 3=非 200 / 其他=网络或 TLS 失败。
 * HTTP/1.0 + Connection: close:强制非 chunked,响应头之后全是 body。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/wait.h>

/* 大小写不敏感子串(busybox/uclibc 无 strcasestr,自己写避免隐式声明) */
static const char * ci_str(const char * hay, const char * needle)
{
    size_t nl = strlen(needle);
    for (; *hay; hay++)
        if (!strncasecmp(hay, needle, nl)) return hay;
    return NULL;
}

/* DNS + TCP connect。★设备有双默认路由(eth0 现场网/wlan0),内核按哈希选出口会
 * "时通时不通" —— 遍历解析出的**所有**地址,逐个试连,谁通用谁。成功返回 fd。 */
static int tcp_connect(const char * host)
{
    struct hostent * he = gethostbyname(host);
    if (!he) { fprintf(stderr, "dns fail %s\n", host); return -1; }
    int i;
    for (i = 0; he->h_addr_list[i]; i++) {
        int sock = socket(AF_INET, SOCK_STREAM, 0);
        struct sockaddr_in a; memset(&a, 0, sizeof a);
        a.sin_family = AF_INET;
        a.sin_port = htons(443);
        memcpy(&a.sin_addr, he->h_addr_list[i], sizeof(struct in_addr));
        if (connect(sock, (struct sockaddr *)&a, sizeof a) == 0) return sock;
        fprintf(stderr, "connect %s fail: %s\n", inet_ntoa(a.sin_addr), strerror(errno));
        close(sock);
    }
    return -1;
}

/* 从 fd 读到 HTTP 头结束(\r\n\r\n),头存 hdr,之后收到的字节(可能已是 body)塞 spill */
static int read_header(int fd, char * hdr, int hcap, unsigned char * spill, int scap, int * nspill)
{
    int n = 0, got;
    *nspill = 0;
    while (n < hcap - 1) {
        got = read(fd, hdr + n, 1);
        if (got <= 0) return -1;
        n += got;
        if (n >= 4 && !memcmp(hdr + n - 4, "\r\n\r\n", 4)) {
            hdr[n] = '\0';
            return n;
        }
    }
    return -2;                                   /* 头超长 */
}

int main(int argc, char ** argv)
{
    if (argc < 3) { fprintf(stderr, "usage: %s host path [outfile] [--max N]\n", argv[0]); return 2; }
    const char * outfile = NULL;
    long max_body = 16 * 1024 * 1024;
    int i;
    for (i = 3; i < argc; i++) {
        if (!strcmp(argv[i], "--max") && i + 1 < argc) max_body = atol(argv[++i]);
        else outfile = argv[i];
    }
    char host_buf[128], path_buf[512];
    snprintf(host_buf, sizeof host_buf, "%s", argv[1]);
    snprintf(path_buf, sizeof path_buf, "%s", argv[2]);

    FILE * out = outfile ? fopen(outfile, "wb") : NULL;
    long cap = outfile ? max_body : 512;
    long total = 0;
    int status = 0;

    for (int hop = 0; hop < 4; hop++) {          /* 最多跟 3 次 30x */
        int sock = tcp_connect(host_buf);
        if (sock < 0) return 1;

        int req[2], rsp[2];
        if (pipe(req) || pipe(rsp)) { perror("pipe"); return 1; }
        pid_t pid = fork();
        if (pid < 0) { perror("fork"); return 1; }
        if (pid == 0) {
            dup2(sock, 3);
            dup2(req[0], 0);
            dup2(rsp[1], 1);
            close(req[1]); close(rsp[0]);
            char fds[8]; snprintf(fds, sizeof fds, "%d", 3);
            execlp("ssl_client", "ssl_client", "-s", fds, (char *)0);
            _exit(127);
        }
        close(sock); close(req[0]); close(rsp[1]);

        char rq[640];
        int rn = snprintf(rq, sizeof rq,
                          "GET %s HTTP/1.0\r\nHost: %s\r\nUser-Agent: leelen-ota/1.0\r\n"
                          "Connection: close\r\nAccept: */*\r\n\r\n", path_buf, host_buf);
        if (write(req[1], rq, rn) != rn) { fprintf(stderr, "tls write fail\n"); return 1; }

        char hdr[8192];
        unsigned char spill[4096];
        int nspill = 0;
        if (read_header(rsp[0], hdr, sizeof hdr, spill, sizeof spill, &nspill) < 0) {
            fprintf(stderr, "tls/header fail(握手或响应中断)\n");
            return 1;
        }
        status = 0;
        if (sscanf(strstr(hdr, "HTTP/"), "HTTP/%*d.%*d %d", &status) != 1) status = 0;
        fprintf(stderr, "[%s] HTTP %d\n", host_buf, status);

        if ((status == 301 || status == 302 || status == 307 || status == 308) && hop < 3) {
            char * loc = (char *)ci_str(hdr, "\r\nLocation: ");
            if (loc) {
                loc += 12;
                char * e = strstr(loc, "\r\n");
                if (e) {
                    *e = '\0';
                    while (*loc == ' ') loc++;
                    if (!strncmp(loc, "http://", 7) || !strncmp(loc, "https://", 8)) {
                        const char * p = strstr(loc + 8, "/");
                        const char * hp = loc + (strncmp(loc, "https://", 8) ? 7 : 8);
                        char hb[128];
                        size_t hl = (p ? (size_t)(p - hp) : strlen(hp));
                        if (hl >= sizeof hb) hl = sizeof hb - 1;
                        memcpy(hb, hp, hl); hb[hl] = '\0';
                        snprintf(host_buf, sizeof host_buf, "%s", hb);
                        snprintf(path_buf, sizeof path_buf, "%s", p ? p : "/");
                    } else {
                        snprintf(path_buf, sizeof path_buf, "%s", loc);
                    }
                    fprintf(stderr, "redirect -> %s%s\n", host_buf, path_buf);
                    close(req[1]); close(rsp[0]);
                    waitpid(pid, NULL, 0);
                    continue;                        /* 下一跳 */
                }
            }
        }
        fprintf(stderr, "%s", hdr);

        total = nspill;
        long take = nspill > cap ? cap : nspill;
        if (out) fwrite(spill, 1, take, out);
        else fwrite(spill, 1, take, stdout);
        fprintf(stderr, "[dbg] spill=%d status=%d\n", nspill, status);
        unsigned char buf[16384];
        int r;
        while ((r = read(rsp[0], buf, sizeof buf)) > 0) {
            fprintf(stderr, "[dbg] read %d\n", r);
            take = total + r > cap ? (long)(cap - total) : r;
            if (take > 0) { if (out) fwrite(buf, 1, take, out); else fwrite(buf, 1, take, stdout); }
            total += r;
            if (total >= cap) break;
        }
        fprintf(stderr, "[dbg] read ended r=%d errno=%d total=%ld\n", r, errno, total);
        {
            int wst = 0;
            waitpid(pid, &wst, 0);
            fprintf(stderr, "[dbg] ssl_client wait=%#x(exited=%d code=%d sig=%d)\n",
                    wst, WIFEXITED(wst), WIFEXITED(wst) ? WEXITSTATUS(wst) : -1,
                    WIFSIGNALED(wst) ? WTERMSIG(wst) : -1);
        }
        close(req[1]); close(rsp[0]);
        break;
    }
    if (out) fclose(out);
    fprintf(stderr, "body=%ld bytes\n", total);
    return (status == 200) ? 0 : 3;
}
