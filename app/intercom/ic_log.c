#include "ic_log.h"
#include "ic_config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>

/* 追加一行:YYYY-MM-DD HH:MM:SS <detail>\n;文件超限截断到后半段 */
static void log_append(const char * path, const char * detail)
{
    time_t now = time(NULL);
    struct tm tmv;
    localtime_r(&now, &tmv);
    char stamp[64];
    strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M:%S", &tmv);

    ic_cfg_dir_ensure();
    FILE * f = fopen(path, "a");
    if (!f) return;
    fprintf(f, "%s %s\n", stamp, detail);
    fclose(f);

    /* 超限截断:保留文件后半段(约一半),避免长期运行写满 flash */
    struct stat st;
    if (stat(path, &st) == 0 && st.st_size > IC_LOG_MAXSIZE) {
        /* 简单法:整读后半段回写 */
        FILE * in = fopen(path, "r");
        if (!in) { remove(path); return; }
        fseek(in, st.st_size / 2, SEEK_SET);
        char buf[IC_LOG_MAXSIZE / 2];
        size_t n = fread(buf, 1, sizeof(buf), in);
        fclose(in);
        FILE * out = fopen(path, "w");
        if (out) { fwrite(buf, 1, n, out); fclose(out); }
    }
}

void ic_log_call(const char * detail)  { log_append(IC_LOGPATH_CALL,  detail); }
void ic_log_alarm(const char * detail) { log_append(IC_LOGPATH_ALARM, detail); }

/* 读最近 max_lines 行,新在前。 */
int ic_log_read(const char * path, char * out, int cap, int max_lines)
{
    if (!out || cap <= 1) return 0;
    out[0] = 0;

    FILE * f = fopen(path, "r");
    if (!f) return 0;
    /* 读到内存(受 IC_LOG_MAXSIZE 约束,文件已截断) */
    char * block = malloc(IC_LOG_MAXSIZE + 1);
    if (!block) { fclose(f); return 0; }
    size_t n = fread(block, 1, IC_LOG_MAXSIZE, f);
    block[n] = 0;
    fclose(f);

    /* 换行分离 */
    char ** lines = malloc(sizeof(char *) * (size_t)max_lines);
    if (!lines) { free(block); return 0; }
    int cnt = 0, i = 0;
    char * tok = block;
    while (tok && cnt < max_lines && i < (int)n) {
        char * nl = strchr(tok, '\n');
        if (!nl) break;
        *nl = 0;
        lines[cnt++] = tok;
        tok = nl + 1;
        i = (int)(tok - block);
    }
    /* 新在前输出 */
    int used = 0;
    for (int k = cnt - 1; k >= 0 && used < cap - 1; k--) {
        int l = snprintf(out + used, (size_t)(cap - used - 1), "%s\n", lines[k]);
        if (l < 0 || used + l >= cap - 1) break;
        used += l;
    }
    free(lines);
    free(block);
    out[used] = 0;
    return used;
}