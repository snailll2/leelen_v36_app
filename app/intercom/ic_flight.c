/* ic_flight.c - 黑匣子飞行记录器(见 ic_flight.h)
 *
 * 存储:环形文本缓冲(内存,静态 24KB)+ 同时追加到 /tmp/ic_flight.log 便于 telnet 直接看。
 * 采样线程独立于 UI/实体线程 —— UI 卡死时黑匣子仍要继续记(这正是它存在的意义)。
 */
#include "ic_flight.h"
#include "ic_entity.h"
#include "ic_screen.h"
#include "ic_common.h"

#include "../ak37e/base.h"
#include <pthread.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define FL_LINES_MAX   256                    /* 环形行数上限 */
#define FL_LINE_MAX    200
#define FL_BUF_SIZE    (FL_LINES_MAX * FL_LINE_MAX)
#define FL_LOG_PATH    "/tmp/ic_flight.log"

static char   s_ring[FL_BUF_SIZE];
static int    s_head;                          /* 写入偏移(环形) */
static int    s_used;                          /* 已用字节 */
static int    s_lines;
static int    s_dropped;
static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static int    s_started;
static long   s_last_uptime_ms = -1;
static int    s_last_had_line;

/* 只保留最新:环形写(超长行截断)。写满就覆盖最老的行 —— 丢弃计一行。 */
static void fl_append(const char * line)
{
    int len = (int)strlen(line);
    if (len > FL_LINE_MAX - 2) len = FL_LINE_MAX - 2;
    pthread_mutex_lock(&s_lock);
    if (s_used + len + 1 > FL_BUF_SIZE) {      /* 滚动:丢掉最老的一半 */
        int keep = s_used / 2;
        memmove(s_ring, s_ring + (s_used - keep), (size_t)keep);
        s_used = keep;
        s_dropped += s_lines / 2;
        s_lines -= s_lines / 2;
        s_head = s_used;
    }
    memcpy(s_ring + s_used, line, (size_t)len);
    s_ring[s_used + len] = '\n';
    s_used += len + 1;
    s_lines++;
    pthread_mutex_unlock(&s_lock);

    FILE * f = fopen(FL_LOG_PATH, "a");
    if (f) { fwrite(line, 1, (size_t)len, f); fputc('\n', f); fclose(f); }
}

/* 读 /proc 里的一个整数(找不到返回 -1)。 */
static long proc_int(const char * path, const char * key)
{
    FILE * f = fopen(path, "r");
    if (!f) return -1;
    char buf[4096];
    long v = -1;
    while (fgets(buf, sizeof buf, f)) {
        if (key && !strstr(buf, key)) continue;
        const char * p = buf;
        while (*p && (*p < '0' || *p > '9')) p++;
        if (*p >= '0' && *p <= '9') { v = atol(p); break; }
        if (!key) break;
    }
    fclose(f);
    return v;
}

static void fl_sample(void)
{
    long up_ms = proc_int("/proc/uptime", NULL);       /* 秒.百分秒 → 取整秒即可 */
    long memfree = proc_int("/proc/meminfo", "MemAvailable");
    if (memfree < 0) memfree = proc_int("/proc/meminfo", "MemFree");
    long memtotal = proc_int("/proc/meminfo", "MemTotal");
    long load100 = proc_int("/proc/loadavg", NULL);    /* 首个数字(load1 整数部分) */

    char tbuf[32] = "--:--:--";
    time_t now = time(NULL);
    struct tm tmv;
    if (now != (time_t)-1 && localtime_r(&now, &tmv))
        strftime(tbuf, sizeof tbuf, "%m-%d %H:%M:%S", &tmv);

    char line[FL_LINE_MAX];
    snprintf(line, sizeof line,
             "[%s] up=%lds mem=%ld/%ldKB load=%ld ha=%d ent=%d/%d scr=%d %s",
             tbuf, up_ms, memfree < 0 ? -1 : memfree / 1024,
             memtotal < 0 ? -1 : memtotal / 1024, load100,
             ic_entity_is_ha_connected() ? 1 : 0,
             ic_entity_count(), ic_entity_pool_count(),
             ic_screen_is_on() ? 1 : 0, IC_VERSION_STR);

    /* 重启检出:上一条样本的 uptime 比现在大 → 中途重启过(掉电/看门狗/panic) */
    if (s_last_had_line && s_last_uptime_ms >= 0 && up_ms < s_last_uptime_ms) {
        char rb[FL_LINE_MAX];
        snprintf(rb, sizeof rb,
                 "[%s] !! REBOOT 检出:上一条 uptime=%lds 现在=%lds(内存盘已重置,非正常关机)",
                 tbuf, s_last_uptime_ms, up_ms);
        fl_append(rb);
    }
    s_last_uptime_ms = up_ms;
    s_last_had_line = 1;
    fl_append(line);
}

static void * fl_thread(void * arg)
{
    (void)arg;
    /* 启动即留痕(含进程重启):黑匣子第一行永远是 BOOT */
    fl_sample();
    for (;;) {
        ak_sleep_ms(60000);
        fl_sample();
    }
    return NULL;
}

void ic_flight_start(void)
{
    if (s_started) return;
    s_started = 1;
    char boot[FL_LINE_MAX];
    char tbuf[32] = "--:--:--";
    time_t now = time(NULL);
    struct tm tmv;
    if (now != (time_t)-1 && localtime_r(&now, &tmv))
        strftime(tbuf, sizeof tbuf, "%m-%d %H:%M:%S", &tmv);
    snprintf(boot, sizeof boot, "=== BOOT %s ver=%s ===", tbuf, IC_VERSION_STR);
    fl_append(boot);
    ic_flight_event("flight recorder started(60s 采样,/tmp/ic_flight.log)");

    static ak_pthread_t tid;
    if (0 == ak_thread_create(&tid, fl_thread, NULL,
                              ANYKA_THREAD_MIN_STACK_SIZE, ANYKA_THREAD_PRIO_NORMAL))
        ak_thread_detach(tid);
}

void ic_flight_event(const char * fmt, ...)
{
    char msg[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);

    char tbuf[32] = "--:--:--";
    time_t now = time(NULL);
    struct tm tmv;
    if (now != (time_t)-1 && localtime_r(&now, &tmv))
        strftime(tbuf, sizeof tbuf, "%H:%M:%S", &tmv);
    char line[FL_LINE_MAX];
    snprintf(line, sizeof line, "[%s] * %s", tbuf, msg);
    fl_append(line);
}

int ic_flight_dump(char * out, int cap)
{
    pthread_mutex_lock(&s_lock);
    int n = s_used < cap - 1 ? s_used : cap - 1;
    memcpy(out, s_ring, (size_t)n);
    out[n] = 0;
    pthread_mutex_unlock(&s_lock);
    return n;
}

int  ic_flight_lines(void)   { return s_lines; }
int  ic_flight_dropped(void) { return s_dropped; }

void ic_flight_clear(void)
{
    pthread_mutex_lock(&s_lock);
    s_used = 0; s_lines = 0; s_dropped = 0; s_head = 0;
    pthread_mutex_unlock(&s_lock);
    unlink(FL_LOG_PATH);
    ic_flight_event("flight recorder cleared");
}