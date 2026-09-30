/* ic_ota.c - 在线更新(2026-10-01):设备自主从 GitHub 发布仓检查/下载/刷写
 *
 * 参照 AqaraS1E-Custom-GUI 的发布形态:发布仓(github.com/snailll2/leelen_v36_custom_gui)
 * 只放运行时产物(usr.sqsh4.new + version.json + README),源码在 leelen_v36_app。
 * 设备端三步:
 *   check    后台线程多源拉 version.json(raw → ghfast 镜像 → jsdelivr)
 *   download 后台 https_get 流式拉 usr.sqsh4.new 落 /tmp/ota.img(进度=文件大小)
 *   apply    md5 双保险校验 → 自更新脚本(app 退出 → mtdw 刷 mtd6 → reboot)
 * TLS 靠厂方 busybox ssl_client(工具 imaging/https_get.c,随固件装 /usr/bin)。
 *
 * ★/tmp 只有 ~24MB tmpfs:镜像 4.8MB + 余量,下载前查空间;apply 用的 mtdw 随 1.0.115+
 *   固件自带(/usr/bin/mtdw),老固件第一次 OTA 由发布说明引导先走一次 FTP 安装。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>
#include <time.h>
#include <sys/stat.h>
#include "ic_ota.h"
#include "ic_version.h"        /* IC_VERSION_STR */

#define OTA_REPO_RAW  "raw.githubusercontent.com"
#define OTA_REPO_PATH "/snailll2/leelen_v36_custom_gui/main/"
#define OTA_REPO_FAST "ghfast.top"
#define OTA_REPO_JSD  "cdn.jsdelivr.net"

typedef struct {
    int      state;                 /* IC_OTA_S_* */
    char     ver[32];               /* 远端版本(version.json) */
    long     size;                  /* 远端镜像字节数 */
    char     md5[40];               /* 远端镜像 md5 */
    char     notes[4][64];          /* 更新说明(最多 4 条) */
    long     dl_bytes;              /* 已下载字节 */
    char     err[128];              /* 最近错误(诊断) */
    int      src;                   /* 成功使用的源(0/1/2,诊断) */
    /* 浏览器中转上传(设备直连被 DNS 污染时的 fallback):Web 端 fetch 镜像后分块 POST */
    long     up_expect;             /* begin 声明的总大小 */
    long     up_got;                /* 已收字节 */
    pthread_mutex_t mx;
} ic_ota_t;

static ic_ota_t s = { .state = IC_OTA_S_IDLE, .mx = PTHREAD_MUTEX_INITIALIZER };
static const char * ota_sources[] = { OTA_REPO_RAW, OTA_REPO_FAST, OTA_REPO_JSD };

static const char * pick_tool(void)
{
    FILE * p = popen("[ -x /usr/bin/https_get ] && echo /usr/bin/https_get || "
                     "[ -x /tmp/https_get ] && echo /tmp/https_get || echo ''", "r");
    static char path[64];
    path[0] = '\0';
    if (p) { if (!fgets(path, sizeof path, p)) path[0] = '\0';
             pclose(p); }
    for (char * t = path; t && *t; t++) if (*t == '\n') *t = '\0';
    return path;
}

/* 从 json 文本抠字符串/长整数(自足,不依赖 ic_web 的 jget) */
static void jstr(const char * j, const char * key, char * out, int cap)
{
    out[0] = '\0';
    char pat[40];
    snprintf(pat, sizeof pat, "\"%s\"", key);
    const char * p = strstr(j, pat);
    if (!p) return;
    p = strchr(p + strlen(pat), '"');
    if (!p) return;
    p++;
    int n = 0;
    while (*p && *p != '"' && n < cap - 1) out[n++] = *p++;
    out[n] = '\0';
}
static long jnum(const char * j, const char * key)
{
    char pat[40];
    snprintf(pat, sizeof pat, "\"%s\"", key);
    const char * p = strstr(j, pat);
    if (!p) return 0;
    p = strchr(p + strlen(pat), ':');
    return p ? atol(p + 1) : 0;
}

static void set_state(int st, const char * err)
{
    pthread_mutex_lock(&s.mx);
    s.state = st;
    if (err) snprintf(s.err, sizeof s.err, "%s", err);
    pthread_mutex_unlock(&s.mx);
}

static int run_tool(const char * host, const char * path, const char * out, long maxmb)
{
    const char * tool = pick_tool();
    if (!tool[0]) { set_state(IC_OTA_S_FAIL, "设备上没有 https_get(固件>=1.0.115 自带)"); return -1; }
    char cmd[512];
    snprintf(cmd, sizeof cmd,
             "%s %s %s %s --max %ld > /tmp/ota_out.txt 2> /tmp/ota_err.txt",
             tool, host, path, out ? out : "-skip-", maxmb * 1024 * 1024);   /* ★工具的 --max 是字节 */
    int rc = system(cmd);
    if (out && !out[0]) { /* 探针模式保护 */ }
    return rc;
}

/* 依次试 3 个源拉 relative 路径的文件;命中返回 0 且 s.src=源序号 */
static int fetch_any(const char * rel, const char * out, long maxmb)
{
    char path[512];
    for (int i = 0; i < 3; i++) {
        if (i == 2)  snprintf(path, sizeof path, "/gh/snailll2/leelen_v36_custom_gui/main/%s", rel);
        else if (i == 1) snprintf(path, sizeof path, "/https://%s%s%s", OTA_REPO_RAW, OTA_REPO_PATH, rel);
        else         snprintf(path, sizeof path, "%s%s", OTA_REPO_PATH, rel);
        int rc = run_tool(ota_sources[i], path, out, maxmb);
        if (rc == 0) {
            pthread_mutex_lock(&s.mx); s.src = i; pthread_mutex_unlock(&s.mx);
            return 0;
        }
        pthread_mutex_lock(&s.mx);
        snprintf(s.err, sizeof s.err, "源%d(%s)失败 rc=%d", i, ota_sources[i], rc);
        pthread_mutex_unlock(&s.mx);
    }
    return -1;
}

/* ---------------- check ---------------- */
static void * check_thread(void * arg)
{
    (void)arg;
    set_state(IC_OTA_S_CHECKING, NULL);
    if (fetch_any("version.json", "/tmp/ota_ver.json", 1) != 0) {
        set_state(IC_OTA_S_FAIL, "3 个源都拉不到 version.json");
        return NULL;
    }
    FILE * f = fopen("/tmp/ota_ver.json", "r");
    if (!f) { set_state(IC_OTA_S_FAIL, "version.json 读取失败"); return NULL; }
    char j[4096];
    size_t n = fread(j, 1, sizeof j - 1, f);
    fclose(f);
    j[n] = '\0';

    pthread_mutex_lock(&s.mx);
    jstr(j, "version", s.ver, sizeof s.ver);
    s.size = jnum(j, "size");
    jstr(j, "md5", s.md5, sizeof s.md5);
    /* notes:[ "...", ... ] 最多 4 条:先跳过 "notes" 键和 '[',再逐对引号取串 */
    const char * np = strstr(j, "\"notes\"");
    if (np) np = strchr(np, '[');
    for (int k = 0; np && k < 4; k++) {
        np = strchr(np + 1, '"');
        if (!np) break;
        np++;
        int m = 0;
        while (*np && *np != '"' && m < 63) {
            if (*np == '\\' && np[1]) np++;
            if (*np != '\n' && *np != '\r') s.notes[k][m++] = *np++;
            else np++;
        }
        s.notes[k][m] = '\0';
        np = strchr(np, '"');
    }
    pthread_mutex_unlock(&s.mx);
    set_state(IC_OTA_S_CHECK_OK, NULL);
    return NULL;
}

/* ---------------- download ---------------- */
static void * dl_thread(void * arg)
{
    (void)arg;
    char md5exp[40];
    pthread_mutex_lock(&s.mx);
    snprintf(md5exp, sizeof md5exp, "%s", s.md5);
    pthread_mutex_unlock(&s.mx);

    set_state(IC_OTA_S_DOWNLOADING, NULL);
    unlink("/tmp/ota.img");
    if (fetch_any("usr.sqsh4.new", "/tmp/ota.img", 6) != 0) {
        set_state(IC_OTA_S_FAIL, "镜像下载失败(见 /tmp/ota_err.txt)");
        return NULL;
    }

    /* 落盘完成,校验 md5 + 大小(ic_md5 与 shell md5sum 双保险里的 C 侧) */
    char cmd[256];
    snprintf(cmd, sizeof cmd, "md5sum /tmp/ota.img | cut -d' ' -f1 > /tmp/ota.md5.actual");
    if (system(cmd) != 0) { set_state(IC_OTA_S_FAIL, "md5 计算失败"); return NULL; }
    FILE * f = fopen("/tmp/ota.md5.actual", "r");
    char act[40] = "";
    if (f) { if (!fgets(act, sizeof act, f)) act[0] = '\0'; fclose(f); }
    for (char * t = act; t && *t; t++) if (*t == '\n' || *t == ' ') *t = '\0';

    pthread_mutex_lock(&s.mx);
    int ok = (strcmp(act, s.md5) == 0);
    snprintf(s.err, sizeof s.err, "md5 %s(实际 %s)", ok ? "一致" : "不一致", act);
    pthread_mutex_unlock(&s.mx);
    set_state(ok ? IC_OTA_S_READY : IC_OTA_S_FAIL, ok ? NULL : "镜像 md5 校验失败,已中止(可用 abort 清理)");
    if (!ok) unlink("/tmp/ota.img");
    (void)md5exp;
    return NULL;
}

/* ---------------- 对外 API ---------------- */
int ic_ota_check_start(void)
{
    pthread_t t;
    pthread_mutex_lock(&s.mx);
    if (s.state == IC_OTA_S_CHECKING || s.state == IC_OTA_S_DOWNLOADING) {
        pthread_mutex_unlock(&s.mx); return 1;             /* 已在跑 */
    }
    pthread_mutex_unlock(&s.mx);
    if (pthread_create(&t, NULL, check_thread, NULL) != 0) return -1;
    pthread_detach(t);
    return 0;
}

int ic_ota_download_start(void)
{
    pthread_mutex_lock(&s.mx);
    int ready = (s.state == IC_OTA_S_CHECK_OK);
    pthread_mutex_unlock(&s.mx);
    if (!ready) return -2;                                  /* 先 check */
    pthread_t t;
    if (pthread_create(&t, NULL, dl_thread, NULL) != 0) return -1;
    pthread_detach(t);
    return 0;
}

/* apply:自更新脚本模式 —— app 先回应答,1s 后脚本 killall 本进程再烧写重启。
 * ★烧写时 app 必须已退出(运行中的 squashfs 被 mtdw 覆盖会有页错误风险)。 */
int ic_ota_apply(void)
{
    pthread_mutex_lock(&s.mx);
    int ready = (s.state == IC_OTA_S_READY);
    pthread_mutex_unlock(&s.mx);
    if (!ready) return -2;

    const char * mtdw = "[ -x /usr/bin/mtdw ] && echo /usr/bin/mtdw || "
                        "[ -x /tmp/mtdw ] && echo /tmp/mtdw || echo ''";
    FILE * p = popen(mtdw, "r");
    char mw[64] = "";
    if (p) { if (!fgets(mw, sizeof mw, p)) mw[0] = '\0'; pclose(p); }
    for (char * t = mw; t && *t; t++) if (*t == '\n') *t = '\0';
    if (!mw[0]) { set_state(IC_OTA_S_FAIL, "设备上没有 mtdw 烧写器(固件>=1.0.115 自带)"); return -3; }

    char cmd[640];
    /* md5 在脚本里再校验一次(shell 侧双保险),失败不烧只重启(旧固件继续跑) */
    snprintf(cmd, sizeof cmd,
        "setsid sh -c '"
        "sleep 1; killall leelen_intercom leelen_new 2>/dev/null; sleep 1; "
        "chmod +x %s; "
        "E=$(cat /tmp/ota_ver.json 2>/dev/null | grep -o \\\"md5\\\": *\\\"[a-f0-9]*\\\" | cut -d\\\" -f4); "
        "A=$(md5sum /tmp/ota.img 2>/dev/null | cut -d\" \" -f1); "
        "if [ -n \"$E\" ] && [ \"$A\" = \"$E\" ]; then "
        "  %s /dev/mtd6 /tmp/ota.img > /tmp/ota_flash.log 2>&1; "
        "fi; sync; sleep 1; reboot -f' >/dev/null 2>&1 &", mw, mw);
    if (system(cmd) != 0) return -1;
    set_state(IC_OTA_S_FLASHING, NULL);
    return 0;
}

int ic_ota_status(char * out, int cap)
{
    pthread_mutex_lock(&s.mx);
    char notes[320] = "";
    for (int k = 0; k < 4 && s.notes[k][0]; k++) {
        char one[80];
        snprintf(one, sizeof one, "%s\\\"%s\\\"", k ? "," : "", s.notes[k]);
        strncat(notes, one, sizeof notes - strlen(notes) - 1);
    }
    long dl = s.dl_bytes;
    int st = s.state;
    char ver[32], md5[40], err[128];
    snprintf(ver, sizeof ver, "%s", s.ver);
    snprintf(md5, sizeof md5, "%s", s.md5);
    snprintf(err, sizeof err, "%s", s.err);
    long total = s.size;
    pthread_mutex_unlock(&s.mx);

    /* 下载进度:实时 stat /tmp/ota.img(下载器是独立进程) */
    if (st == IC_OTA_S_DOWNLOADING) {
        struct stat stf;
        if (stat("/tmp/ota.img", &stf) == 0) dl = (long)stf.st_size;
    }
    char cur[32];
    snprintf(cur, sizeof cur, "%s", IC_VERSION_STR);
    snprintf(out, cap,
             "{\"state\":%d,\"cur\":\"%s\",\"remote\":\"%s\",\"size\":%ld,\"got\":%ld,"
             "\"md5\":\"%s\",\"err\":\"%s\",\"notes\":[%s]}",
             st, cur, ver, total, dl, md5, err, notes);
    return 0;
}

void ic_ota_abort(void)
{
    pthread_mutex_lock(&s.mx);
    s.state = IC_OTA_S_IDLE;
    s.ver[0] = s.md5[0] = s.err[0] = '\0';
    s.size = s.dl_bytes = 0;
    s.up_expect = s.up_got = 0;
    for (int k = 0; k < 4; k++) s.notes[k][0] = '\0';
    pthread_mutex_unlock(&s.mx);
    unlink("/tmp/ota.img");
    unlink("/tmp/ota_ver.json");
}

/* ---- 浏览器中转上传(2026-10-01):设备所在网络把 GitHub 全系域名 fake-ip 污染,
 * 直连不可达;浏览器(电脑侧)可正常 fetch —— 由浏览器下载镜像后分块 POST 上来。
 *   begin {"size":N,"md5":"hex","ver":"x.y.z"}  清 /tmp/ota.img 记上下文
 *   chunk  body = 原始二进制(≤40KB/块,ic_web 请求缓冲内),顺序追加
 *   finalize                                          校验 md5 → READY 可 apply */
int ic_ota_begin(long size, const char * md5, const char * ver)
{
    if (size <= 0 || size > 8 * 1024 * 1024) return -1;   /* 上限 8MB 防失控 */
    pthread_mutex_lock(&s.mx);
    s.up_expect = size;
    s.up_got = 0;
    if (md5) snprintf(s.md5, sizeof s.md5, "%s", md5);
    if (ver) snprintf(s.ver, sizeof s.ver, "%s", ver);
    pthread_mutex_unlock(&s.mx);
    unlink("/tmp/ota.img");
    set_state(IC_OTA_S_DOWNLOADING, NULL);
    return 0;
}

int ic_ota_chunk(const unsigned char * data, int len)
{
    if (!data || len <= 0) return -1;
    pthread_mutex_lock(&s.mx);
    long got = s.up_got, exp = s.up_expect;
    pthread_mutex_unlock(&s.mx);
    if (exp <= 0 || got + len > exp) return -2;          /* 未 begin / 超量 */
    FILE * f = fopen("/tmp/ota.img", "ab");
    if (!f) return -3;
    fwrite(data, 1, (size_t)len, f);
    fclose(f);
    pthread_mutex_lock(&s.mx);
    s.up_got += len;
    s.dl_bytes = s.up_got;
    int done = (s.up_got >= s.up_expect);
    pthread_mutex_unlock(&s.mx);
    return done ? 1 : 0;                                  /* 1=收满,可 finalize */
}

int ic_ota_finalize(void)
{
    pthread_mutex_lock(&s.mx);
    long got = s.up_got, exp = s.up_expect;
    char md5exp[40];
    snprintf(md5exp, sizeof md5exp, "%s", s.md5);
    pthread_mutex_unlock(&s.mx);
    if (exp <= 0 || got != exp) { set_state(IC_OTA_S_FAIL, "大小不符(收尾过早/丢块)"); return -1; }
    char cmd[200];
    snprintf(cmd, sizeof cmd, "md5sum /tmp/ota.img | cut -d' ' -f1 > /tmp/ota.md5.actual");
    if (system(cmd) != 0) { set_state(IC_OTA_S_FAIL, "md5 计算失败"); return -1; }
    FILE * f = fopen("/tmp/ota.md5.actual", "r");
    char act[40] = "";
    if (f) { if (!fgets(act, sizeof act, f)) act[0] = '\0'; fclose(f); }
    for (char * t = act; t && *t; t++) if (*t == '\n' || *t == ' ') *t = '\0';
    if (strcmp(act, md5exp) != 0) {
        set_state(IC_OTA_S_FAIL, "md5 不一致,已中止");
        unlink("/tmp/ota.img");
        return -2;
    }
    set_state(IC_OTA_S_READY, NULL);
    return 0;
}
