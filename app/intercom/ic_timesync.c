/* ic_timesync.c - 日期时间自动同步(见 ic_timesync.h)
 *
 * 为什么不用 ntpd/rdate:设备上没有 /etc/resolv.conf(DNS 不可用),拿不到域名;
 * 而 HA 主机是内网 IP、HTTP 响应头自带标准 GMT Date —— 复用它最省事也最可靠。
 */
#include "ic_timesync.h"
#include "ic_config.h"
#include "ic_flight.h"

#include "../ak37e/base.h"
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <time.h>
#include <sys/time.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>

static volatile long s_last_ok;
static int s_started;
static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;

/* 时区:补 CST-8(=UTC+8)。
 * **写 /etc/config/TZ 而不是 /etc/TZ** —— 根文件系统是只读 squashfs,写 /etc 必然失败;
 * 镜像里 /etc/TZ 是指向 /etc/config/TZ 的软链(见 imaging/make_release.sh),
 * 所以写这里等于同时喂给 shell(busybox date)和本进程。 */
#define IC_TZ_FILE      "/etc/config/TZ"
#define IC_RESOLV_FILE  "/etc/config/resolv.conf"

static void ts_ensure_tz(void)
{
    FILE * f = fopen(IC_TZ_FILE, "r");
    char buf[32] = "";
    if (f) { if (fgets(buf, sizeof buf, f) == NULL) buf[0] = 0; fclose(f); }
    if (!buf[0]) {
        f = fopen(IC_TZ_FILE, "w");
        if (f) { fputs("CST-8\n", f); fclose(f); }
    }
    setenv("TZ", "CST-8", 1);                /* 无论有无文件,本进程都按 UTC+8 */
    tzset();
}

/* DNS:udhcpc 的 default.script 已经把 DHCP 下发的 DNS 写进 /etc/config/resolv.conf
 * (RESOLV_CONF 就指这里);只有它是空的/丢了才补一份(网关 + 公共 DNS)。
 * 镜像里 /etc/resolv.conf 指向本文件(见 make_release.sh),解析器才看得到。 */
static void ts_ensure_resolv(void)
{
    char buf[512] = "";
    FILE * f = fopen(IC_RESOLV_FILE, "r");
    if (f) { size_t n = fread(buf, 1, sizeof buf - 1, f); buf[n] = 0; fclose(f); }
    if (strstr(buf, "nameserver")) return;   /* DHCP 已写好,不动它 */
    f = fopen(IC_RESOLV_FILE, "w");
    if (!f) return;
    fputs("nameserver 192.168.50.1\n", f);  /* 网关(局域网 DNS 代理) */
    fputs("nameserver 223.5.5.5\n", f);     /* AliDNS 兜底 */
    fputs("nameserver 119.29.29.29\n", f);  /* DNSPod 兜底 */
    fclose(f);
}

/* RFC1123 "Fri, 19 Sep 2026 11:22:33 GMT" → time_t(UTC)。失败返回 -1。 */
static long ts_parse_date(const char * s)
{
    static const char * mon[] = { "Jan","Feb","Mar","Apr","May","Jun",
                                  "Jul","Aug","Sep","Oct","Nov","Dec" };
    const char * comma = strchr(s, ',');
    if (!comma) return -1;
    int day = 0, year = 0, hh = 0, mm = 0, ss = 0;
    char mon_s[8] = "";
    if (sscanf(comma + 1, " %d %3s %d %d:%d:%d", &day, mon_s, &year, &hh, &mm, &ss) != 6)
        return -1;
    if (year < 2024 || day < 1 || day > 31 || hh > 23 || mm > 59 || ss > 60) return -1;
    int mo = -1;
    for (int i = 0; i < 12; i++) if (!strcmp(mon_s, mon[i])) { mo = i; break; }
    if (mo < 0) return -1;

    /* days since epoch(UTC,不依赖 TZ;年 2024+ 免闰年边界烦恼) */
    long days = 0;
    for (int y = 1970; y < year; y++)
        days += ((y % 4 == 0 && y % 100 != 0) || y % 400 == 0) ? 366 : 365;
    static const int md[] = { 31,28,31,30,31,30,31,31,30,31,30,31 };
    for (int m = 0; m < mo; m++) {
        days += md[m];
        if (m == 1 && ((year % 4 == 0 && year % 100 != 0) || year % 400 == 0)) days++;
    }
    days += day - 1;
    return days * 86400L + hh * 3600L + mm * 60L + ss;
}

/* 向 HA 发一个 GET,只取响应头里的 Date。成功返回解析出的 unix 秒。 */
static long ts_from_ha(void)
{
    const ic_ha_cfg_t * cfg = ic_cfg_ha();
    if (!cfg->enabled || !cfg->host[0]) return -1;

    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return -1;
    struct timeval tv = { 4, 0 };
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);

    struct sockaddr_in sa;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_port = htons((unsigned short)cfg->port);
    sa.sin_addr.s_addr = inet_addr(cfg->host);
    if (sa.sin_addr.s_addr == INADDR_NONE) { close(s); return -1; }
    if (connect(s, (struct sockaddr *)&sa, sizeof sa) != 0) { close(s); return -1; }

    char req[512];
    int rl = snprintf(req, sizeof req,
        "GET /api/ HTTP/1.1\r\nHost: %s:%d\r\nAuthorization: Bearer %s\r\n"
        "Connection: close\r\n\r\n", cfg->host, cfg->port, cfg->token);
    if (send(s, req, rl, 0) <= 0) { close(s); return -1; }

    char rb[2048];
    int n = (int)recv(s, rb, sizeof rb - 1, 0);
    close(s);
    if (n <= 0) return -1;
    rb[n] = 0;
    char * d = strstr(rb, "\r\nDate:");
    if (!d) d = strstr(rb, "\ndate:");
    if (!d) return -1;
    return ts_parse_date(d);
}

int ic_timesync_once(void)
{
    long t = ts_from_ha();
    if (t < 0) return 0;
    struct timeval now = { (time_t)t, 0 };
    if (settimeofday(&now, NULL) != 0) return 0;
    tzset();                                   /* 让 localtime 立刻用上时区 */
    system("hwclock -w 2>/dev/null");          /* 写 RTC:重启后开机即是正确时间 */
    pthread_mutex_lock(&s_lock);
    s_last_ok = t;
    pthread_mutex_unlock(&s_lock);

    char buf[64];
    struct tm tmv;
    time_t tt = (time_t)t;
    localtime_r(&tt, &tmv);
    strftime(buf, sizeof buf, "%Y-%m-%d %H:%M:%S", &tmv);
    printf("[timesync] 已对时(HA Date 头): %s\n", buf);
    ic_flight_event("时间同步: %s(来源 HA HTTP Date)", buf);
    return 1;
}

long ic_timesync_last_ok(void)
{
    pthread_mutex_lock(&s_lock);
    long v = s_last_ok;
    pthread_mutex_unlock(&s_lock);
    return v;
}

static void * ts_thread(void * arg)
{
    (void)arg;
    /* 首次:30s 一次重试(HA 还没连上也能成,HTTP 不依赖 WS) */
    while (!ic_timesync_once()) ak_sleep_ms(30000);
    for (;;) {
        ak_sleep_ms(6 * 3600 * 1000);           /* 之后每 6 小时校一次 */
        ic_timesync_once();
    }
    return NULL;
}

void ic_timesync_start(void)
{
    if (s_started) return;
    s_started = 1;
    ts_ensure_tz();
    ts_ensure_resolv();
    static ak_pthread_t tid;
    if (0 == ak_thread_create(&tid, ts_thread, NULL,
                              ANYKA_THREAD_MIN_STACK_SIZE, ANYKA_THREAD_PRIO_NORMAL))
        ak_thread_detach(tid);
    printf("[timesync] thread started(源:HA HTTP Date)\n");
}