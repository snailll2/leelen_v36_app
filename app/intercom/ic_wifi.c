#include "ic_wifi.h"
#include "ic_config.h"          /* ic_cfg_app()->wifi_auto: 开机自动连接开关 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <time.h>

/* 板上 WiFi 驱动脚本与接口(B 系统标配 atbm6031) */
#define IC_WIFI_IFACE   "wlan0"
#define IC_WIFI_CFG     "/etc/config/wpa_supplicant.conf"
#define IC_WIFI_CONF_BAK "/etc/config/wpa_supplicant.conf.ic"

/* 运行命令,capture 到 out(cap 上限,含 \0)。返回命令退出码。 */
static int ic_wifi_run(const char * cmd, char * out, int cap)
{
    FILE * fp = popen(cmd, "r");
    if (!fp) return -1;
    int n = 0;
    if (out && cap > 0) {
        while (n < cap - 1) {
            int c = fgetc(fp);
            if (c == EOF) break;
            out[n++] = (char)c;
        }
        out[n] = 0;
    }
    int rc = pclose(fp);
    return rc;
}

int ic_wifi_start(void)
{
    /* 后台跑:wifi_driver.sh sta = 上驱动 + wpa_supplicant -B + dhcp */
    int rc = ic_wifi_run("wifi_driver.sh sta >/dev/null 2>&1 & echo $!", NULL, 0);
    /* 自动连接开关关闭:起驱动后立刻断开,避免开机即自动关联已存网络 */
    if (ic_cfg_app()->wifi_auto == 0 && ic_wifi_disconnect() == 0)
        (void)rc;
    return rc;
}

int ic_wifi_stop(void)
{
    return ic_wifi_run("wifi_driver.sh stop >/dev/null 2>&1", NULL, 0);
}

/* 断开当前 Wi-Fi 关联(不删已存网络);设置屏「断开连接」 */
int ic_wifi_disconnect(void)
{
    return ic_wifi_run("wpa_cli -i " IC_WIFI_IFACE " disconnect >/dev/null 2>&1", NULL, 0);
}

/* 忘记当前网络:清空已存 conf(删 network 段)+ 重载,随后不自动重连 */
int ic_wifi_forget(void)
{
    FILE * fp = fopen(IC_WIFI_CFG, "w");
    if (!fp) return -1;
    fprintf(fp, "ctrl_interface=/var/run/wpa_supplicant\nap_scan=1\n");
    fclose(fp);
    ic_wifi_run("wpa_cli -i " IC_WIFI_IFACE " disconnect >/dev/null 2>&1", NULL, 0);
    ic_wifi_run("wpa_cli -i " IC_WIFI_IFACE " reconfigure >/dev/null 2>&1", NULL, 0);
    return 0;
}

/* flags 转加密方式文字,如 "[WPA2-PSK-CCMP][ESS]" -> "WPA2"。 */
static void wifi_flags_to_sec(const char * flags, char * out, int cap)
{
    if (out && cap > 0) out[0] = 0;
    if (!flags) return;
    int w3 = strstr(flags, "WPA3") != NULL;
    int w2 = strstr(flags, "WPA2") != NULL;
    int w1 = strstr(flags, "WPA") != NULL;
    int we = strstr(flags, "WEP") != NULL;
    const char * s = "Open";
    if      (w3 && w2) s = "WPA3/WPA2";
    else if (w3)       s = "WPA3";
    else if (w2 && w1) s = "WPA2/WPA";
    else if (w2)       s = "WPA2";
    else if (w1)       s = "WPA";
    else if (we)       s = "WEP";
    if (out && cap > 0) snprintf(out, (size_t)cap, "%s", s);
}

int ic_wifi_scan(char * out, int cap)
{
    /* 触发扫描 + 稍候 + 取结果(每行: bssid freq signal flags ssid) */
    ic_wifi_run("wpa_cli -i " IC_WIFI_IFACE " scan >/dev/null 2>&1", NULL, 0);
    usleep(1200000);
    char buf[4096];
    int rc = ic_wifi_run("wpa_cli -i " IC_WIFI_IFACE " scan_results", buf, sizeof(buf));
    if (rc == 0 && out && cap > 0) {
        out[0] = 0;
        int n = 0;
        char * line = strtok(buf, "\n");
        while (line && n < (int)sizeof(buf)) {
            char * p = strstr(line, "\t");
            int skip = (line == buf || line[0] == 0);        /* 跳表头/空行 */
            if (!skip && p && p[1] != '\0' && p[1] != '\n') {
                char ssid[64], flags[64];
                int freq = 0, sig = 0;
                /* 段: bssid \t freq \t signal \t flags \t ssid */
                const char * t1 = strchr(line, '\t');               /* freq 首 */
                const char * t2 = t1 ? strchr(t1 + 1, '\t') : NULL; /* signal 首 */
                const char * t3 = t2 ? strchr(t2 + 1, '\t') : NULL; /* flags 首 */
                const char * t4 = t3 ? strchr(t3 + 1, '\t') : NULL; /* ssid 首 */
                if (t1) sscanf(t1, "\t%d", &freq);
                if (t2) sscanf(t2, "\t%d", &sig);
                if (t3) { flags[0]=0; sscanf(t3, "\t%63[^\t\r\n]", flags); }
                if (t4) { ssid[0]=0; sscanf(t4, "\t%63[^\t\r\n]", ssid); }
                /* 不展示隐藏网络(2026-09-18 用户要求):ssid 为空的扫描条目
                 * 即未广播 SSID 的隐藏网,直接跳过;设置屏与 /api/wifi/scan 共用本过滤 */
                if (!ssid[0] || strcmp(ssid, "<hidden>") == 0)
                    skip = 1;
                if (!skip) {
                    /* 加密方式 [WPA2-PSK-CCMP][ESS] -> WPA2 / WPA2/WPA等;仅 [ESS]=Open */
                    char sec[32]; wifi_flags_to_sec(flags, sec, sizeof(sec));
                    int len = snprintf(out + n, (size_t)(cap - n),
                                       "%s|%d|%d|%s\n", ssid, sig, freq, sec);
                    if (len < 0 || n + len >= cap) break;
                    n += len;
                }
            }
            line = strtok(NULL, "\n");
        }
        return n > 0 ? 1 : 0;   /* 返回"有内容";数量由调用方按行统计 */
    }
    return rc;
}

int ic_wifi_connect(const char * ssid, const char * psk)
{
    if (!ssid || !ssid[0]) return -1;
    if (!psk) psk = "";

    /* 断言 ssid/psk 不含破坏 conf 的行结构字符(基本防注入) */
    if (strchr(ssid, '\n') || strchr(ssid, '"')) ssid = NULL;   /* 保守:拒绝 */
    for (const char * q = psk; *q; q++)
        if (*q == '"' || *q == '\n') psk = "";

    FILE * fp = fopen(IC_WIFI_CONF_BAK, "w");              /* 备份旧 conf */
    if (fp) fclose(fp);

    fp = fopen(IC_WIFI_CFG, "w");
    if (!fp) return -2;
    fprintf(fp, "ctrl_interface=/var/run/wpa_supplicant\nap_scan=1\n");
    if (psk[0]) {
        fprintf(fp, "network={\n\tssid=\"%s\"\n\tpsk=\"%s\"\n\tkey_mgmt=WPA-PSK\n"
                    "\tpairwise=CCMP TKIP\n\tgroup=CCMP TKIP\n}\n", ssid, psk);
    } else {
        fprintf(fp, "network={\n\tssid=\"%s\"\n\tkey_mgmt=NONE\n}\n", ssid);
    }
    fclose(fp);

    /* 重载配置 + 确保 dhcp 重取 IP */
    ic_wifi_run("wpa_cli -i " IC_WIFI_IFACE " reconfigure >/dev/null 2>&1", NULL, 0);
    ic_wifi_run("udhcpc -i " IC_WIFI_IFACE " -q 2>/dev/null & echo $!", NULL, 0);
    return 0;
}

/* WiFi 状态采集(2026-09-28 拆出:字符串版 ic_wifi_status 与 JSON 版
 * ic_wifi_status_json 共用,设置屏与 Web /api/wifi/status 行为一致)。 */
typedef struct {
    char ssid[64], state[32], ip[32];
    char band[16], sec[32], rssi[16];
} wifi_status_t;

static void wifi_status_fill(wifi_status_t * w)
{
    memset(w, 0, sizeof(*w));
    char buf[2048];
    ic_wifi_run("wpa_cli -i " IC_WIFI_IFACE " status", buf, sizeof(buf));
    /* 行首匹配(前导 \n)取 wpa_cli status 的 "ssid=<name>" 的 key 行:
     * busybox wpa_cli 每行以 \n 结尾,而 "bssid=..." 行内含 "ssid=" 子串,
     * 裸 strstr 会先命中 bssid 行把 MAC 当网络名(2026-09-18 Web
     * /api/wifi/status 实测 SSID=xx:xx:xx:xx:xx:xx)。只信 \nssid= 精确行。 */
    char * p = strstr(buf, "\nssid=");
    if (p) { p++; sscanf(p, "ssid=%63s", w->ssid); }
    p = strstr(buf, "wpa_state=");       if (p) sscanf(p, "wpa_state=%31s", w->state);
    /* 频段: status 里有 freq=<MHz> */
    int freq = 0;
    p = strstr(buf, "freq=");            if (p) sscanf(p, "freq=%d", &freq);
    if (p) {
        if (freq >= 5150 && freq <= 5925) snprintf(w->band, sizeof(w->band), "5G");
        else if (freq >= 2400 && freq <= 2500) snprintf(w->band, sizeof(w->band), "2.4G");
    }
    /* 加密: status 里的 key_mgmt=(WPA2-PSK 等)+ pairwise */
    char km[64] = "";
    p = strstr(buf, "key_mgmt=");        if (p) sscanf(p, "key_mgmt=%63s", km);
    wifi_flags_to_sec(km, w->sec, sizeof(w->sec));   /* WPA2-PSK -> WPA2;NONE -> Open */
    if (km[0] && strstr(km, "NONE") == NULL && !w->sec[0])
        snprintf(w->sec, sizeof(w->sec), "%s", km);
    /* 信号强度: 单独 signal_poll(RSSI=-20) */
    char sb[256] = "";
    ic_wifi_run("wpa_cli -i " IC_WIFI_IFACE " signal_poll", sb, sizeof(sb));
    p = strstr(sb, "RSSI=");             if (p) sscanf(p, "RSSI=%15s", w->rssi);
    ic_wifi_run("ifconfig " IC_WIFI_IFACE " | grep inet", buf, sizeof(buf));
    p = strstr(buf, "inet addr:");       if (p) sscanf(p, "inet addr:%31s", w->ip);
}

int ic_wifi_status(char * out, int cap)
{
    wifi_status_t w;
    wifi_status_fill(&w);
    if (out && cap > 0)
        snprintf(out, (size_t)cap, "SSID=%s IP=%s state=%s band=%s sec=%s rssi=%s",
                 w.ssid, w.ip, w.state, w.band, w.sec, w.rssi);
    return (strcmp(w.state, "COMPLETED") == 0) ? 0 : 1;
}

/* 结构化状态(Web /api/wifi/status):字段各自独立,前端按格子展示,
 * 不再把整串塞进一个 span(窄屏被裁切 → "wifi 信息没展示")。 */
int ic_wifi_status_json(char * out, int cap)
{
    wifi_status_t w;
    wifi_status_fill(&w);
    if (!out || cap <= 0) return 1;
    snprintf(out, (size_t)cap,
             "{\"ssid\":\"%s\",\"ip\":\"%s\",\"state\":\"%s\","
             "\"band\":\"%s\",\"sec\":\"%s\",\"rssi\":\"%s\",\"connected\":%d}",
             w.ssid, w.ip, w.state, w.band, w.sec, w.rssi,
             strcmp(w.state, "COMPLETED") == 0 ? 1 : 0);
    return (strcmp(w.state, "COMPLETED") == 0) ? 0 : 1;
}