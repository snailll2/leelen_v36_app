#include "ic_eth.h"
#include "ic_config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>
#include <netinet/in.h>
#include <arpa/inet.h>

/* =========================================================
 *  实现:busybox 命令 + /etc/config/intercom/eth.conf 持久化。
 *  - DHCP:ifconfig eth0 up + udhcpc -i eth0
 *  - 静态:ifconfig eth0 <ip> netmask <mask> up;
 *          up 时若有网关再加 route add default gw;否则删默认路由
 *          /etc/resolv.conf 写 dns
 *  - 启动时读 conf 决定 DHCP 还是静态。
 *  - 现场网 /16 直达路由(2026-09-29):eth0 所在网段的 /16 超网一律走 eth0 的网关,
 *    开机/换配置自动加,漂移守护每 10s 兜底(见 eth_route16_ensure)。
 * ========================================================= */

typedef struct {
    int    dhcp;              /* 1=DHCP,0=static */
    char   ip[32];
    char   mask[32];
    char   gw[32];
    char   dns[32];
} ic_eth_cfg_t;

/* 前向声明:ic_eth_apply(在下面)也要用它,而它定义在 ic_eth_start 之前 */
static void eth_apply_cfg(ic_eth_cfg_t * c);

#define IC_ETHRUN(cmd) ic_eth_run(cmd)

static int ic_eth_run(const char * cmd)
{
    return system(cmd);
}

/* ---- 读取持久配置;失败返回默认 DHCP ---- */
static void cfg_load(ic_eth_cfg_t * c)
{
    memset(c, 0, sizeof(*c));
    c->dhcp = 1;
    FILE * fp = fopen(IC_ETH_CONF, "r");
    if (!fp) return;
    char key[16], val[64];
    while (fscanf(fp, "%15s %63s", key, val) == 2) {
        if      (strcmp(key, "dhcp") == 0) c->dhcp = atoi(val) ? 1 : 0;
        else if (strcmp(key, "ip")   == 0) snprintf(c->ip,   sizeof(c->ip),   "%s", val);
        else if (strcmp(key, "mask") == 0) snprintf(c->mask, sizeof(c->mask), "%s", val);
        else if (strcmp(key, "gw")   == 0) snprintf(c->gw,   sizeof(c->gw),   "%s", val);
        else if (strcmp(key, "dns")  == 0) snprintf(c->dns,  sizeof(c->dns),  "%s", val);
    }
    fclose(fp);
}

/* ---- 写回持久配置 ---- */
static void cfg_save(const ic_eth_cfg_t * c)
{
    ic_cfg_dir_ensure();
    FILE * fp = fopen(IC_ETH_CONF, "w");
    if (!fp) return;
    fprintf(fp, "dhcp %d\n", c->dhcp);
    if (c->ip[0])   fprintf(fp, "ip   %s\n", c->ip);
    if (c->mask[0]) fprintf(fp, "mask %s\n", c->mask);
    if (c->gw[0])   fprintf(fp, "gw   %s\n", c->gw);
    if (c->dns[0])  fprintf(fp, "dns  %s\n", c->dns);
    fclose(fp);
}

int ic_eth_cfg_get(int * dhcp,
                   char * ip, int ipcap, char * mask, int maskcap,
                   char * gw, int gwcap, char * dns, int dnscap)
{
    ic_eth_cfg_t c;
    cfg_load(&c);
    if (dhcp) *dhcp = c.dhcp;
    if (ip   && ipcap   > 0) snprintf(ip,   (size_t)ipcap,   "%s", c.ip);
    if (mask && maskcap > 0) snprintf(mask, (size_t)maskcap, "%s", c.mask);
    if (gw   && gwcap   > 0) snprintf(gw,   (size_t)gwcap,   "%s", c.gw);
    if (dns  && dnscap  > 0) snprintf(dns,  (size_t)dnscap,  "%s", c.dns);
    return 0;
}

int ic_eth_apply(int dhcp,
                const char * ip, const char * mask,
                const char * gw, const char * dns)
{
    ic_eth_cfg_t c;
    memset(&c, 0, sizeof(c));
    c.dhcp = dhcp ? 1 : 0;
    if (ip)   snprintf(c.ip,   sizeof(c.ip),   "%s", ip);
    if (mask) snprintf(c.mask, sizeof(c.mask), "%s", mask);
    if (gw)   snprintf(c.gw,   sizeof(c.gw),   "%s", gw);
    if (dns)  snprintf(c.dns,  sizeof(c.dns),  "%s", dns);

    /* 安全:拒绝换行/空格注入 */
    if (strpbrk(c.ip, " \n\"")  && c.ip[0])  return -1;
    if (strpbrk(c.mask," \n\"")  && c.mask[0]) return -1;
    if (strpbrk(c.gw, " \n\"")   && c.gw[0])  return -1;
    if (strpbrk(c.dns, " \n\"")  && c.dns[0])  return -1;

    cfg_save(&c);

    /* 与应用路径共用同一份落地实现 —— 两条路各写一遍正是本次"开机不按配置"的成因。 */
    if (!c.dhcp && !c.ip[0]) return -1;
    eth_apply_cfg(&c);
    return 0;
}

/* 掐掉**本接口**上的 DHCP 客户端(只 eth0,别动 wlan0 的)。
 * ⚠️ 不能用 `pkill -f 'udhcpc -i eth0'`:pkill -f 匹配完整命令行,而执行这条命令的 shell
 *   自己的 cmdline 里就含这个字符串 → 自杀。真机实测(2026-09-25):/api/exec 返回 code=15、
 *   后面的 ifconfig/route 一条都没执行,于是"静态配置永远设不上、守护每 10s 纠一次却总被
 *   顶回"。这里改成扫 /proc,按 PID 排除当前 shell($$),只杀真正的 udhcpc -i eth0。 */
#define ETH_KILL_DHCP_CMD \
    "for p in /proc/[0-9]*; do " \
      "[ \"$p\" = \"/proc/$$\" ] && continue; " \
      "grep -qa udhcpc \"$p/cmdline\" 2>/dev/null || continue; " \
      "grep -qa " IC_ETH_IFACE " \"$p/cmdline\" 2>/dev/null || continue; " \
      "kill \"${p#/proc/}\" 2>/dev/null; " \
    "done; "

/* ---------------- 内部:把配置真正落到接口上 ---------------- */

/* 读某接口的默认网关(/proc/net/route 里 dest=00000000 那一行;gateway 字段是
 * 小端十六进制)。找到返回 1 并把点分十进制写入 gw_out。
 * 为什么按接口读:原来 ic_eth_status 直接抓 "route -n" 里第一个 0.0.0.0,
 * 抓到的是 wlan0 的网关 —— 界面上"网关"看着有值,eth0 其实一条 default 都没有。 */
static int eth_default_gw_on_iface(const char * iface, char * gw_out, size_t cap)
{
    FILE * fp = fopen("/proc/net/route", "r");
    if (!fp) return 0;
    char line[256];
    int found = 0;
    if (!fgets(line, sizeof line, fp)) { fclose(fp); return 0; }   /* 表头 */
    while (fgets(line, sizeof line, fp)) {
        char ifc[32], dest[16], gw[16];
        if (sscanf(line, "%31s %15s %15s", ifc, dest, gw) != 3) continue;
        if (strcmp(ifc, iface) == 0 && strcmp(dest, "00000000") == 0) {
            struct in_addr a;
            a.s_addr = (unsigned int)strtoul(gw, NULL, 16);
            snprintf(gw_out, cap, "%s", inet_ntoa(a));
            found = 1;
            break;
        }
    }
    fclose(fp);
    return found;
}

/* 读接口当前 IPv4(ifconfig 输出里的 "addr:x.x.x.x"),取不到则空串。 */
static void eth_cur_ip(char * out, size_t cap)
{
    out[0] = 0;
    FILE * p = popen("ifconfig " IC_ETH_IFACE " 2>/dev/null", "r");
    if (!p) return;
    char buf[512];
    int n = fread(buf, 1, sizeof(buf) - 1, p);
    pclose(p);
    if (n <= 0) return;
    buf[n] = 0;
    char * s = strstr(buf, "addr:");
    if (s) sscanf(s, "addr:%31[0-9.]", out);
}

/* 现场网 /16 直达路由(2026-09-29 用户要求,开机自动设置):eth0 所在网段的 /16 超网
 * 一律走 eth0 的网关。背景:本机双网(wlan0=办公 192.168.50.x 上网 / eth0=现场
 * 10.99.x)各有默认路由,内核对 10.99.x 按多路径哈希选出口 —— 同批门口机有的
 * 通有的不通(10.99.11.3 被哈希到 wlan0 直接丢,.15.x 走 eth0)。加一条更精确的
 * /16(如 10.99.0.0/16 → eth0 网关)后,现场网全部互联(11.x 管理网/14.x/15.x)确定性
 * 走有线;其余流量照旧按默认路由出 wlan0。
 * 推导全程零 fork(只读 /proc/net/route):网段 = 直连路由地址砍掉低 16 位(前两段 →
 * A.B.0.0/16),网关 = eth0 自己的默认网关(取不到就不加,不瞎猜)。已存在不重复加。 */
static void eth_route16_ensure(void)
{
    FILE * fp = fopen("/proc/net/route", "r");
    if (!fp) return;
    char line[256];
    unsigned long gw_raw = 0, net16 = 0, have_dest = 0;
    if (!fgets(line, sizeof line, fp)) { fclose(fp); return; }   /* 表头 */
    while (fgets(line, sizeof line, fp)) {
        /* 字段序:Iface Destination Gateway Flags RefCnt Use Metric Mask … —— Mask 是
         * 第 8 段(踩过:当第 4 段读成 Flags,默认路由匹配不上,整条路由永远不加) */
        char ifc[32], dest[16], gw[16], f1[16], f2[16], f3[16], f4[16], mask[16];
        if (sscanf(line, "%31s %15s %15s %15s %15s %15s %15s %15s",
                   ifc, dest, gw, f1, f2, f3, f4, mask) != 8) continue;
        if (strcmp(ifc, IC_ETH_IFACE) != 0) continue;
        unsigned long d = strtoul(dest, NULL, 16);
        unsigned long g = strtoul(gw,   NULL, 16);
        unsigned long m = strtoul(mask, NULL, 16);
        if (d == 0 && m == 0) { gw_raw = g; continue; }          /* 默认路由 → 网关 */
        if (g == 0) { net16 = d & 0x0000FFFFul; continue; }      /* 直连路由 → 网段 */
        if (m == 0x0000FFFFul) have_dest = d;                    /* 已有的 /16 静态路由 */
    }
    fclose(fp);
    if (!gw_raw || !net16) return;          /* 没网关/没直连段:不瞎猜,等下拍 */
    if (have_dest == net16) return;         /* 目标 /16 已在,零开销 */
    char nstr[20], gstr[20];
    struct in_addr a;
    a.s_addr = (unsigned int)net16;
    snprintf(nstr, sizeof nstr, "%s", inet_ntoa(a));
    a.s_addr = (unsigned int)gw_raw;
    snprintf(gstr, sizeof gstr, "%s", inet_ntoa(a));
    char cmd[160];
    snprintf(cmd, sizeof(cmd),
             "route add -net %s netmask 255.255.0.0 gw %s dev " IC_ETH_IFACE " 2>/dev/null",
             nstr, gstr);
    ic_eth_run(cmd);
    printf("[eth] 现场网 /16 直达: %s/16 via %s dev %s\n", nstr, gstr, IC_ETH_IFACE);
}

/* 按配置把 eth0 一次设全:IP/掩码 + 默认路由 + DNS。
 * ★ 2026-09-25 修:启动路径原先只 `ifconfig eth0 <ip> netmask <mask> up` —— 不设网关、
 *   不写 DNS、也不清 DHCP 留下的 default 路由。真机现象:配置写着静态 `gw 10.99.14.1`,
 *   开机后路由表却只有 `default via 192.168.50.1 dev wlan0`(WiFi 那条),现场网出不了网段。
 *   现在"开机"与"Web 改配置"共用这一份实现,两条路行为一致。 */
static void eth_apply_cfg(ic_eth_cfg_t * c)
{
    char cmd[640];   /* 掐 DHCP 的那段 shell 就有 ~180 字符,别抠 */
    if (c->dhcp) {
        snprintf(cmd, sizeof(cmd),
                 "ifconfig " IC_ETH_IFACE " up 2>/dev/null; "
                 ETH_KILL_DHCP_CMD
                 "udhcpc -i " IC_ETH_IFACE " -b -q >/dev/null 2>&1 &");
        ic_eth_run(cmd);
        eth_route16_ensure();   /* 租约可能还没到:此拍没加上,漂移守护 10s 内会补 */
        return;
    }
    if (!c->ip[0]) return;
    if (!c->mask[0]) snprintf(c->mask, sizeof(c->mask), "255.255.255.0");
    if (!c->gw[0]) {
        /* 网关没填:按 ip 同网段取 .1 */
        char base[32];
        snprintf(base, sizeof(base), "%s", c->ip);
        char * last = strrchr(base, '.');
        if (last) { last[1] = 0; snprintf(c->gw, sizeof(c->gw), "%s1", base); }
    }
    if (!c->dns[0]) snprintf(c->dns, sizeof(c->dns), "%s", c->gw[0] ? c->gw : "8.8.8.8");
    /* 先掐掉本接口的 DHCP 客户端:否则 udhcpc 晚一步拿到租约会把静态 IP/路由顶掉
     * (只掐 eth0 那条,wlan0 的 udhcpc 不动)。然后设静态、清旧 default、加新 default。
     *
     * ★DNS 不在这里写了(2026-09-25 用户决定:**DNS 以 wlan0 为准**)。
     * 原先这里把配置里的 dns 写进 /etc/resolv.conf,而 wlan0 的 udhcpc 每几秒又改回办公网
     * DNS → 守护每 6~10s 判"被顶掉"并重新应用(每次 fork ifconfig/route/echo 四个进程),
     * 在 64MB 本机上把 load 顶到 3+、sys 时间吃满,界面都跟着卡(真机实测 1 分钟触发 10 次)。
     * 现在只认 wlan0 下发的 DNS,链路两端不再打架。门口机/HA 都是按 IP 直连(配置里就是 IP),
     * 不依赖现场网 DNS。 */
    snprintf(cmd, sizeof(cmd),
             ETH_KILL_DHCP_CMD
             "ifconfig " IC_ETH_IFACE " %s netmask %s up 2>/dev/null; "
             "route del default 2>/dev/null; "
             "route add default gw %s 2>/dev/null",
             c->ip, c->mask, c->gw);
    ic_eth_run(cmd);
    eth_route16_ensure();
}

/* 读 /etc/resolv.conf 里第一条 nameserver(去掉空白),取不到返回空串。
 * 注:自 2026-09-25 起 DNS 以 wlan0 为准(见 eth_apply_cfg 注释),本机不再比对/下发它,
 * 这个读取函数只留给"看一眼当前实际 DNS"时手工用(如 /api/eth 状态排查)。 */
static void eth_cur_dns(char * out, size_t cap) __attribute__((unused));
static void eth_cur_dns(char * out, size_t cap)
{
    out[0] = 0;
    FILE * fp = fopen("/etc/resolv.conf", "r");
    if (!fp) return;
    char line[128];
    while (fgets(line, sizeof line, fp)) {
        if (strncmp(line, "nameserver", 10) != 0) continue;
        char * p = line + 10;
        while (*p == ' ' || *p == '\t') p++;
        int i = 0;
        while (p[i] && p[i] != '\n' && p[i] != '\r' && p[i] != ' ' && i < (int)cap - 1) { out[i] = p[i]; i++; }
        out[i] = 0;
        break;
    }
    fclose(fp);
}

/* 漂移守护:静态模式下每 10s 核对一次接口实况。开机时序里 rc.local / 厂方脚本可能比
 * app 晚一步跑 udhcpc 把静态配置顶掉;这里发现不一致就立刻纠回来 —— 这就是"每次启动都
 * 按配置生效"的保证(不依赖谁先谁后)。 */
static void * eth_guard_thread(void * arg)
{
    (void)arg;
    for (;;) {
        sleep(10);
        /* /16 直达路由兜底:与模式无关(静态/DHCP 都管)。DHCP 重绑/漂移把路由冲掉后
         * 这里 10s 内补回。已存在时本函数只读 /proc 不 fork,零开销。 */
        eth_route16_ensure();
        ic_eth_cfg_t c;
        cfg_load(&c);
        if (c.dhcp || !c.ip[0]) continue;
        char cur[32], gw[32] = "";
        eth_cur_ip(cur, sizeof(cur));
        int has_gw = eth_default_gw_on_iface(IC_ETH_IFACE, gw, sizeof(gw));
        int ip_ok  = (strcmp(cur, c.ip) == 0);
        int gw_ok  = !c.gw[0]  || (has_gw && strcmp(gw, c.gw) == 0);
        /* ★不再比对 DNS(用户决定 DNS 以 wlan0 为准):wlan0 的 udhcpc 每几秒会把
         * /etc/resolv.conf 写成办公网 DNS,原先据此判"被顶掉"→ 每 6~10s 重新应用一次
         * (每次 fork 四个进程),真机把 load 顶到 3+、界面卡顿。现在只管 IP 与默认网关。 */
        if (ip_ok && gw_ok) continue;
        printf("[eth] 静态配置被顶掉(现 ip=%s gw=%s,应 ip=%s gw=%s) → 重新应用\n",
               cur[0] ? cur : "-", has_gw ? gw : "-",
               c.ip, c.gw[0] ? c.gw : "-");
        eth_apply_cfg(&c);
    }
    return NULL;
}

int ic_eth_start(void)
{
    static int guard_started = 0;
    ic_eth_cfg_t c;
    cfg_load(&c);
    /* 按持久配置一次设全(IP/掩码/默认路由/DNS) —— 见 eth_apply_cfg 的注释:
     * 这里原先只 ifconfig ip netmask up,导致"配置里写静态+网关,开机后路由表里没有"。 */
    eth_apply_cfg(&c);

    if (!guard_started) {           /* 漂移守护只起一个(ic_settings 也会调本函数) */
        pthread_t t;
        guard_started = 1;
        if (pthread_create(&t, NULL, eth_guard_thread, NULL) == 0) pthread_detach(t);
        else guard_started = 0;
    }
    return 0;
}

int ic_eth_status(char * out, int cap)
{
    char buf[512];
    char ip[32] = "", mask[32] = "", gw[32] = "", link[8] = "down", mac[32] = "";
    /* link + mac */
    FILE * p = popen("ifconfig " IC_ETH_IFACE " 2>/dev/null", "r");
    if (p) {
        int n = fread(buf, 1, sizeof(buf)-1, p); if (n>=0) buf[n]=0; else buf[0]=0;
        pclose(p);
        char * s = strstr(buf, "addr:");
        if (s) sscanf(s, "addr:%31[0-9.]", ip);
        s = strstr(buf, "Mask:"); if (s) sscanf(s, "Mask:%31[0-9.]", mask);
        s = strstr(buf, "HWaddr");
        if (s) sscanf(s, "HWaddr %31[A-Fa-f0-9:]", mac);
        s = strstr(buf, "UP"); if (s) strcpy(link, "up");
    }
    /* gw:只认**本接口**的默认网关。
     * (原实现抓 "route -n" 里第一个 0.0.0.0 —— 抓到的常是 wlan0 的网关,于是界面上
     *  "网关"看着有值,eth0 却一条 default 都没有,正是 2026-09-25 那个"开机不按配置"的迷雾。) */
    if (!eth_default_gw_on_iface(IC_ETH_IFACE, gw, sizeof(gw))) gw[0] = 0;
    if (out && cap > 0)
        snprintf(out, (size_t)cap, "link=%s ip=%s mask=%s gw=%s mac=%s",
                link, ip, mask, gw, mac);
    return (link[0]=='u' && ip[0]) ? 0 : 1;
}