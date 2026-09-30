/*
 * ic_addr.c - 原厂 addr_tab 复现(号码 → IP)
 * 见 ic_addr.h 顶部的反编译依据。要点:
 *   · CRC8 用原厂那张 256 项表(非标准多项式),表从镜像 0x8075db50 原样抄来;
 *   · 查询报文 36 字节、无载荷、不加密(AES 只在有载荷时才用);
 *   · 发送到组播 239.0.0.10 端口 9876,连发两次(原厂就是发两次);
 *   · 收到的应答原样记十六进制,便于与真机核对(解析器按 C5C6 魔数 + TLV 宽松提取)。
 *
 * 非 IC_PLATFORM_AK 也能编译(纯 socket),便于主机侧单测。
 */
#include "ic_addr.h"
#include "ic_config.h"
#include "ic_aes.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <time.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#define IC_ADDR_GRP      "239.0.0.10"
#define IC_ADDR_PORT     9876
#define IC_ADDR_STATIC   "/usr/addrtable/addrtab.txt"
#define IC_ADDR_STATIC2  "/etc/config/intercom/addrtab.txt"   /* 备用(可写分区) */

/* ---- 原厂 CRC8 表(镜像 0x8075db50,256 字节,逐字节抄录)---- */
static const unsigned char s_crc8[256] = {
    0x00,0xfe,0xff,0x01,0xfd,0x03,0x02,0xfc,0xf9,0x07,0x06,0xf8,0x04,0xfa,0xfb,0x05,
    0xf1,0x0f,0x0e,0xf0,0x0c,0xf2,0xf3,0x0d,0x08,0xf6,0xf7,0x09,0xf5,0x0b,0x0a,0xf4,
    0xe1,0x1f,0x1e,0xe0,0x1c,0xe2,0xe3,0x1d,0x18,0xe6,0xe7,0x19,0xe5,0x1b,0x1a,0xe4,
    0x10,0xee,0xef,0x11,0xed,0x13,0x12,0xec,0xe9,0x17,0x16,0xe8,0x14,0xea,0xeb,0x15,
    0xc1,0x3f,0x3e,0xc0,0x3c,0xc2,0xc3,0x3d,0x38,0xc6,0xc7,0x39,0xc5,0x3b,0x3a,0xc4,
    0x30,0xce,0xcf,0x31,0xcd,0x33,0x32,0xcc,0xc9,0x37,0x36,0xc8,0x34,0xca,0xcb,0x35,
    0x20,0xde,0xdf,0x21,0xdd,0x23,0x22,0xdc,0xd9,0x27,0x26,0xd8,0x24,0xda,0xdb,0x25,
    0xd1,0x2f,0x2e,0xd0,0x2c,0xd2,0xd3,0x2d,0x28,0xd6,0xd7,0x29,0xd5,0x2b,0x2a,0xd4,
    0x81,0x7f,0x7e,0x80,0x7c,0x82,0x83,0x7d,0x78,0x86,0x87,0x79,0x85,0x7b,0x7a,0x84,
    0x70,0x8e,0x8f,0x71,0x8d,0x73,0x72,0x8c,0x89,0x77,0x76,0x88,0x74,0x8a,0x8b,0x75,
    0x60,0x9e,0x9f,0x61,0x9d,0x63,0x62,0x9c,0x99,0x67,0x66,0x98,0x64,0x9a,0x9b,0x65,
    0x91,0x6f,0x6e,0x90,0x6c,0x92,0x93,0x6d,0x68,0x96,0x97,0x69,0x95,0x6b,0x6a,0x94,
    0x41,0xbf,0xbe,0x40,0xbc,0x42,0x43,0xbd,0xb8,0x46,0x47,0xb9,0x45,0xbb,0xba,0x44,
    0xb0,0x4e,0x4f,0xb1,0x4d,0xb3,0xb2,0x4c,0x49,0xb7,0xb6,0x48,0xb4,0x4a,0x4b,0xb5,
    0xa0,0x5e,0x5f,0xa1,0x5d,0xa3,0xa2,0x5c,0x59,0xa7,0xa6,0x58,0xa4,0x5a,0x5b,0xa5,
    0x51,0xaf,0xae,0x50,0xac,0x52,0x53,0xad,0xa8,0x56,0x57,0xa9,0x55,0xab,0xaa,0x54
};

static unsigned char crc8(const unsigned char * p, int n)
{
    unsigned char c = 0;
    for (int i = 0; i < n; i++) c = s_crc8[(c ^ p[i]) & 0xFF];
    return c;
}

/* ---------------------------------------------------------------- 表 */

static ic_addr_ent_t s_tab[IC_ADDR_MAX];
static int s_n = 0;
static int s_sock = -1;
static unsigned short s_seq = 0;
static unsigned int s_tick = 0;
static char s_last_tx[200];          /* 最近发送报文(hex) */
static char s_last_rx[400];          /* 最近应答(hex) */

/* ---- 发现身份:原厂配置 0xB4 dev_groupid / 0xB5 dev_number + dev_type ---- */
#define IC_ADDR_CFG_PATH  IC_CFG_DIR "/addr.cfg"
#define IC_ADDR_DEV_TYPE  0x1002      /* 原厂查询报文里的 dev_type(= 字节 10 02 大端) */

static unsigned char s_gid[8];        /* dev_groupid:云/工程下发,原样上线 */
static int           s_has_gid = 0;
static unsigned char s_dev[5];        /* dev_number:本机号码编码 */
static int           s_has_dev = 0;
static int           s_devtype = IC_ADDR_DEV_TYPE;
static char          s_peer_gid[24];  /* 观测到的对端 GroupId(诊断:抓到即知本小区组 ID) */
static unsigned int  s_self_ip;       /* 本机 IP(过滤自己的广播回环) */
static unsigned int  s_mcast_if;      /* 组播/发现出接口地址(0 = 内核默认;多网卡设备必须指定) */
static unsigned int  s_bcast2;        /* 追加的定向广播地址(如 eth0 的 10.99.31.255) */

static void hex_enc(const unsigned char * b, int n, char * out)
{
    for (int i = 0; i < n; i++) sprintf(out + i * 2, "%02x", b[i]);
    out[n * 2] = 0;
}

static int hex_dec(const char * s, unsigned char * out, int n)
{
    for (int i = 0; i < n; i++) {
        int hi = s[i * 2], lo = s[i * 2 + 1];
        if (!hi || !lo) return -1;
        hi = (hi <= '9') ? hi - '0' : ((hi | 0x20) - 'a' + 10);
        lo = (lo <= '9') ? lo - '0' : ((lo | 0x20) - 'a' + 10);
        if (hi < 0 || hi > 15 || lo < 0 || lo > 15) return -1;
        out[i] = (unsigned char)((hi << 4) | lo);
    }
    return 0;
}

int ic_addr_set_groupid_hex(const char * hex16)
{
    if (!hex16 || strlen(hex16) < 16) return -1;
    if (hex_dec(hex16, s_gid, 8) != 0) return -2;
    s_has_gid = 1;
    return 0;
}

int ic_addr_groupid_hex(char * out, int cap)
{
    if (!out || cap < 17) return -1;
    hex_enc(s_gid, 8, out);
    return 0;
}

int ic_addr_groupid_set(void) { return s_has_gid; }

int ic_addr_set_devnum_hex(const char * hex10)
{
    if (!hex10 || strlen(hex10) < 10) return -1;
    if (hex_dec(hex10, s_dev, 5) != 0) return -2;
    s_has_dev = 1;
    return 0;
}

const unsigned char * ic_addr_devnum(void) { return s_dev; }

void ic_addr_set_devtype(int t) { s_devtype = t; }
int  ic_addr_devtype(void) { return s_devtype; }

int ic_addr_peer_gid_hex(char * out, int cap)
{
    if (!out || cap < 1) return -1;
    snprintf(out, (size_t)cap, "%s", s_peer_gid[0] ? s_peer_gid : "");
    return s_peer_gid[0] ? 0 : -1;
}

static void cfg_load(void)
{
    FILE * f = fopen(IC_ADDR_CFG_PATH, "r");
    if (!f) return;
    char line[128];
    while (fgets(line, sizeof(line), f)) {
        char * eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        char * v = eq + 1;
        while (*v == ' ' || *v == '\t') v++;
        char * e = v + strlen(v);
        while (e > v && (e[-1] == '\n' || e[-1] == '\r' || e[-1] == ' ' || e[-1] == '\t')) *--e = 0;
        if (strcmp(line, "groupid") == 0 && strlen(v) >= 16) {
            if (hex_dec(v, s_gid, 8) == 0) s_has_gid = 1;
        } else if (strcmp(line, "devnum") == 0 && strlen(v) >= 10) {
            if (hex_dec(v, s_dev, 5) == 0) s_has_dev = 1;
        } else if (strcmp(line, "devtype") == 0) {
            s_devtype = (int)strtol(v, NULL, 16);
        }
    }
    fclose(f);
    if (s_has_gid || s_has_dev) {
        char gh[24]; hex_enc(s_gid, 8, gh);
        char dh[16]; hex_enc(s_dev, 5, dh);
        printf("[addr] 身份配置: groupid=%s%s devnum=%s dev_type=0x%04x\n",
               gh, s_has_gid ? "" : "(未设置)", dh, s_devtype);
    }
}

int ic_addr_cfg_save(void)
{
    FILE * f = fopen(IC_ADDR_CFG_PATH, "w");
    if (!f) return -1;
    char h[40];
    fprintf(f, "# 立林地址发现身份(原厂配置 0xB4 dev_groupid / 0xB5 dev_number)\n");
    fprintf(f, "# 组 ID 由平台/工程下发;抓到一次真机发现交换即可填入(见 /api/monitor 的 peer_gid)\n");
    hex_enc(s_gid, 8, h); fprintf(f, "groupid=%s\n", h);
    hex_enc(s_dev, 5, h); fprintf(f, "devnum=%s\n", h);
    fprintf(f, "devtype=%04x\n", s_devtype);
    fclose(f);
    return 0;
}

/* 未配置本机号码时:用工程配置里的本机编码(设置屏「本机地址」)推导 */
static void cfg_default(void)
{
    if (!s_has_dev) {
        const ic_eng_cfg_t * eng = ic_cfg_eng();
        if (eng && eng->code[0] && ic_addr_num_encode(eng->code, s_dev) == 0)
            s_has_dev = 1;
    }
}

static unsigned int now_ms(void)
{
    struct timeval tv; gettimeofday(&tv, 0);
    return (unsigned int)(tv.tv_sec * 1000UL + tv.tv_usec / 1000UL);
}

static ic_addr_ent_t * ent_get(const char * num, int create)
{
    for (int i = 0; i < s_n; i++)
        if (strcmp(s_tab[i].num, num) == 0) return &s_tab[i];
    if (!create || s_n >= IC_ADDR_MAX) return NULL;
    ic_addr_ent_t * e = &s_tab[s_n++];
    memset(e, 0, sizeof(*e));
    snprintf(e->num, sizeof(e->num), "%s", num);
    ic_addr_num_encode(num, e->nb);
    return e;
}

int ic_addr_num_encode(const char * num, unsigned char nb[5])
{
    unsigned char d[10];
    int nd = 0;
    if (!num || !nb) return -1;
    memset(nb, 0, 5);
    /* 从右往左取数字(非数字字符跳过,与 FUN_800ad10c 一致) */
    int len = (int)strlen(num);
    for (int i = len - 1; i >= 0 && nd < 10; i--) {
        if (num[i] >= '0' && num[i] <= '9') d[nd++] = (unsigned char)(num[i] - '0');
    }
    if (nd < 8) return -1;
    nb[0] = 0xFF;                                   /* 号码形式标记 */
    if (nd == 9) {
        nb[1] = (unsigned char)(d[1] + d[2] * 10);
        nb[2] = (unsigned char)(d[3] + d[4] * 10);
        nb[3] = (unsigned char)(d[5] + d[6] * 10);
        nb[4] = (unsigned char)(d[7] + d[8] * 10);
    } else {
        nb[1] = (unsigned char)(d[0] + d[1] * 10);
        nb[2] = (unsigned char)(d[2] + d[3] * 10);
        nb[3] = (unsigned char)(d[4] + d[5] * 10);
        nb[4] = (unsigned char)(d[6] + d[7] * 10);
    }
    return 0;
}

int ic_addr_set(const char * num, unsigned int ip, int src)
{
    ic_addr_ent_t * e = ent_get(num, 1);
    if (!e) return -1;
    if (e->ip != ip) {
        char a[24], b[24];
        struct in_addr ia; ia.s_addr = htonl(ip);
        snprintf(a, sizeof(a), "%s", inet_ntoa(ia));
        ia.s_addr = htonl(e->ip ? e->ip : 0xFFFFFFFFu);
        snprintf(b, sizeof(b), "%s", inet_ntoa(ia));
        printf("[addr] %s : %s -> %s (src=%d)\n", num, e->ip ? b : "-", a, src);
    }
    e->ip = ip;
    e->src = src;
    e->t_ms = now_ms();
    return 0;
}

unsigned int ic_addr_ip(const char * num)
{
    ic_addr_ent_t * e = ent_get(num, 0);
    return e ? e->ip : 0;
}

/* ---------------------------------------------------------------- 静态表 */

/* 静态表格式(宽松):
 *   10.99.15.161?0006-2902        ← 与原厂报文串 "%d.%d.%d.%d?%s%c" 同形
 *   0006-2902 10.99.15.161
 *   # 注释
 */
static void load_static_file(const char * path)
{
    FILE * f = fopen(path, "r");
    if (!f) return;
    char line[128];
    int n = 0;
    while (fgets(line, sizeof(line), f)) {
        char * p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '#' || *p == '\n' || !*p) continue;
        char ip[32] = "", num[IC_ADDR_NUM_LEN] = "";
        char * q = strchr(p, '?');
        if (q) {                                    /* <ip>?<num> */
            *q = 0;
            snprintf(ip, sizeof(ip), "%s", p);
            snprintf(num, sizeof(num), "%s", q + 1);
        } else {
            char * sp = strpbrk(p, " \t");
            if (!sp) continue;
            *sp = 0;
            snprintf(num, sizeof(num), "%s", p);
            snprintf(ip, sizeof(ip), "%s", sp + 1);
        }
        for (char * r = ip; *r; r++) if (*r == '\r' || *r == '\n') *r = 0;
        for (char * r = num; *r; r++) if (*r == '\r' || *r == '\n') *r = 0;
        struct in_addr ia;
        if (inet_aton(ip, &ia))
            if (ic_addr_set(num, ntohl(ia.s_addr), IC_ADDR_SRC_STATIC) == 0) n++;
    }
    fclose(f);
    if (n) printf("[addr] 静态表 %s 载入 %d 条\n", path, n);
}



/* 多网卡设备:指定发现报文的出接口(组播 join/send 都用它),并可追加一个定向广播地址 */
void ic_addr_set_mcast_if(const char * ip)
{
    struct in_addr ia;
    s_mcast_if = (ip && inet_aton(ip, &ia)) ? ntohl(ia.s_addr) : 0;
}
void ic_addr_add_bcast(const char * ip)
{
    struct in_addr ia;
    s_bcast2 = (ip && inet_aton(ip, &ia)) ? ntohl(ia.s_addr) : 0;
}

/* 取本机出口 IP:UDP connect 不发包,只让内核选路(无默认路由时退回组播地址) */
static unsigned int local_ip(void)
{
    if (s_self_ip) return s_self_ip;
    static const char * probes[] = { "8.8.8.8", IC_ADDR_GRP };
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return 0;
    for (int i = 0; i < 2 && !s_self_ip; i++) {
        struct sockaddr_in d; memset(&d, 0, sizeof(d));
        d.sin_family = AF_INET; d.sin_port = htons(53);
        if (!inet_aton(probes[i], &d.sin_addr)) continue;
        if (connect(fd, (struct sockaddr *)&d, sizeof(d)) != 0) continue;
        struct sockaddr_in me; socklen_t ml = sizeof(me);
        if (getsockname(fd, (struct sockaddr *)&me, &ml) == 0)
            s_self_ip = ntohl(me.sin_addr.s_addr);
    }
    close(fd);
    return s_self_ip;
}

/* ---------------------------------------------------------------- 组播 */

int ic_addr_build_msg(const char * num, unsigned short msg_type,
                      const unsigned char * payload, int payload_len,
                      unsigned char * out, int cap)
{
    unsigned char nb[5];
    if (!out || cap < 64) return -1;
    if (ic_addr_num_encode(num, nb) != 0) return -2;      /* 号码不合法(需 ≥8 位数字) */
    const unsigned char * self = s_has_dev ? s_dev : nb;  /* 本机号码:未配置则退化为被查号码 */
    static unsigned char enc[1024];
    int n = 0;
    out[n++] = 0xC5; out[n++] = 0xC6;                      /* 魔数 */
    out[n++] = 0x1E; out[n++] = 0x00; out[n++] = 0x00; out[n++] = 0x00;  /* 长度域 u32 LE = 30 */
    out[n++] = 0x01; out[n++] = 0x00;                      /* 版本 u16 LE = 1 */
    out[n++] = 0x00;                                       /* 保留 */
    memcpy(out + n, s_gid, 8); n += 8;                     /* ★ GroupId(原厂取配置 0xB4) */
    out[n++] = (unsigned char)((s_devtype >> 8) & 0xFF);   /* ★ dev_type 0x1002(大端) */
    out[n++] = (unsigned char)(s_devtype & 0xFF);
    out[n++] = self[2];                                    /* 本机号码编码 [2] */
    out[n++] = self[1];                                    /* 本机号码编码 [1] */
    out[n++] = nb[1]; out[n++] = nb[2]; out[n++] = nb[3]; out[n++] = nb[4]; /* 目标号码 4 字节 */
    out[n++] = (unsigned char)(msg_type & 0xFF);           /* 消息类型 u16 LE */
    out[n++] = (unsigned char)(msg_type >> 8);
    s_seq++;
    out[n++] = (unsigned char)(s_seq & 0xFF);              /* 序号(2B LE) */
    out[n++] = (unsigned char)(s_seq >> 8);
    out[n++] = 0x01;
    out[n++] = 0x01;
    /* 载荷:原厂有载荷时用 AES-128-CBC(IV=f(GroupId)),长度向上取整到 16 的倍数 */
    int elen = 0;
    if (payload && payload_len > 0) {
        unsigned char iv[16];
        if (payload_len > (int)sizeof(enc) - 16) return -3;
        ic_aes_iv_from_gid(s_gid, iv);
        elen = ic_aes_cbc_encrypt(enc, payload, payload_len, iv, IC_AES_DISC_KEY);
        if (elen < 0) return -4;
    }
    out[n++] = (unsigned char)(elen & 0xFF);               /* 载荷长度 u32 LE */
    out[n++] = (unsigned char)((elen >> 8) & 0xFF);
    out[n++] = (unsigned char)((elen >> 16) & 0xFF);
    out[n++] = (unsigned char)((elen >> 24) & 0xFF);
    if (elen > 0) { memcpy(out + n, enc, (size_t)elen); n += elen; }
    {
        unsigned char c = crc8(out, n);                    /* CRC8(前 n 字节,不含自身) */
        out[n++] = c;
    }
    return n;
}

int ic_addr_build_query(const char * num, unsigned char * out, int cap)
{
    return ic_addr_build_msg(num, 0x0101, NULL, 0, out, cap);
}

/* 按原厂规则解析应答/通知:
 *   C5C6 → CRC8 → GroupId(报文 [9..16],大端)必须与本机一致 → dev_type([17..18] 大端)
 *   ∈{0x1002,0xFFFF} → 目标号码([21..24] 去前缀)匹配 → 取**源 IP** 入表。
 * 任何一步不过,原厂都是丢弃 + 日志;这里照做,并把对端 GroupId 记进诊断。 */
static void parse_reply(const unsigned char * p, int n, unsigned int from_ip)
{
    char hex[3 * 48 + 4] = "";
    int hn = n < 48 ? n : 48;
    for (int i = 0; i < hn; i++) snprintf(hex + i * 3, 4, "%02x ", p[i]);
    snprintf(s_last_rx, sizeof(s_last_rx), "%s", hex);

    /* ★ 广播(255.255.255.255)会被本机自己收到,与 IP_MULTICAST_LOOP 无关(实测):
     * 不过滤的话会把"自己发的查询"当成对端报文。原厂同样按源地址规避。 */
    if (from_ip == s_self_ip) {
        printf("[addr] 忽略本机自己的广播回环(%d.%d.%d.%d)\n",
               (from_ip >> 24) & 0xFF, (from_ip >> 16) & 0xFF, (from_ip >> 8) & 0xFF, from_ip & 0xFF);
        return;
    }
    if (n < 36 || p[0] != 0xC5 || p[1] != 0xC6) {
        printf("[addr] 收到非本协议包 %d 字节: %s\n", n, hex);
        return;
    }
    if (p[n - 1] != crc8(p, n - 1)) {
        printf("[addr] CRC8 校验失败(%d 字节): %s\n", n, hex);
        return;
    }
    {
        unsigned short type = (unsigned short)(p[25] | (p[26] << 8));
        unsigned short dt   = (unsigned short)((p[17] << 8) | p[18]);   /* 大端 */
        char gh[24];
        hex_enc(p + 9, 8, gh);
        if (s_has_gid && memcmp(p + 9, s_gid, 8) != 0) {
            /* ★ 原厂在这里丢弃(groupid error!);把对端组 ID 记下来 —— 本小区组 ID 即此值 */
            snprintf(s_peer_gid, sizeof(s_peer_gid), "%s", gh);
            printf("[addr] 对端 groupid=%s 与本机不符,按原厂规则丢弃(填回 addr.cfg 即可互通)\n", gh);
            return;
        }
        if (dt != IC_ADDR_DEV_TYPE && dt != 0xFFFF) {
            printf("[addr] dev_type=0x%04x 非原厂允许值(0x1002/0xFFFF),丢弃\n", dt);
            return;
        }
        printf("[addr] <- 报文 ok: type=0x%04x groupid=%s dev_type=0x%04x 源 %d.%d.%d.%d:%d\n",
               type, gh, dt,
               (from_ip >> 24) & 0xFF, (from_ip >> 16) & 0xFF, (from_ip >> 8) & 0xFF, from_ip & 0xFF,
               (int)(p[6] | (p[7] << 8)));
        /* 载荷(若有):AES-128-CBC,key 固定,IV = f(GroupId)。原厂应答的 JSON 明细在这里 */
        {
            unsigned int plen = (unsigned)p[31] | ((unsigned)p[32] << 8) |
                                ((unsigned)p[33] << 16) | ((unsigned)p[34] << 24);
            if (plen > 0 && plen <= 1000 && 35 + (int)plen <= n - 1) {
                static unsigned char plain[1024];
                int m = ic_aes_disc_decrypt(plain, p + 35, (int)plen, p + 9);
                if (m > 0) {
                    int shown = m < 400 ? m : 400;
                    plain[shown] = 0;
                    for (int i = 0; i < shown; i++)
                        if (plain[i] < 32 || plain[i] > 126) plain[i] = '.';
                    printf("[addr] 载荷解密(%d 字节): %s\n", m, (char *)plain);
                } else {
                    printf("[addr] 载荷解密失败(len=%u)\n", plen);
                }
            }
        }
        /* 目标号码([21..24] = 编码去 0xFF 前缀)→ 匹配表内号码 */
        if (type == 0x0101) {
            printf("[addr] (查询报文,不是应答)\n");
            return;
        }
        for (int k = 0; k < s_n; k++) {
            if (memcmp(p + 21, s_tab[k].nb + 1, 4) == 0) {
                printf("[addr] 应答匹配 %s -> %d.%d.%d.%d\n", s_tab[k].num,
                       (from_ip >> 24) & 0xFF, (from_ip >> 16) & 0xFF,
                       (from_ip >> 8) & 0xFF, from_ip & 0xFF);
                ic_addr_set(s_tab[k].num, from_ip, IC_ADDR_SRC_GROUP);
                s_tab[k].dev_type = dt;
                memcpy(&s_tab[k].groupid, p + 9, 8);
                return;
            }
        }
        printf("[addr] 报文未匹配到表内号码(目标 %02x %02x %02x %02x)\n",
               p[21], p[22], p[23], p[24]);
    }
}

int ic_addr_discover(const char * num, int wait_ms)
{
    unsigned char q[64];
    char self[IC_ADDR_NUM_LEN];
    int qn;

    if (!num || !*num) {
        /* 无号码时用本机号码(工程配置 code;设置屏「本机地址」) */
        const ic_eng_cfg_t * eng = ic_cfg_eng();
        snprintf(self, sizeof(self), "%.*s", (int)sizeof(self) - 1, (eng && eng->code[0]) ? eng->code : "0000-0000");
        num = self;
    }
    qn = ic_addr_build_query(num, q, sizeof(q));
    if (qn < 0) { printf("[addr] 查询报文构造失败(%s 号码非法)\n", num); return -1; }
    {
        char hex[3 * 40] = "";
        for (int i = 0; i < qn; i++) snprintf(hex + i * 3, 4, "%02x ", q[i]);
        snprintf(s_last_tx, sizeof(s_last_tx), "%s", hex);
    }

    int fd = s_sock;
    if (fd < 0) fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) { printf("[addr] socket 失败\n"); return -1; }

    struct sockaddr_in grp, bca, bca2;
    memset(&grp, 0, sizeof(grp));
    grp.sin_family = AF_INET;
    grp.sin_port = htons(IC_ADDR_PORT);
    inet_aton(IC_ADDR_GRP, &grp.sin_addr);
    bca = grp;
    inet_aton("255.255.255.255", &bca.sin_addr);

    struct timeval rt; rt.tv_sec = 0; rt.tv_usec = 300 * 1000;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &rt, sizeof(rt));
    int bc = 1;
    setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &bc, sizeof(bc));
    unsigned char ttl = 4;
    setsockopt(fd, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl));
    if (s_mcast_if) {
        struct in_addr mia; mia.s_addr = htonl(s_mcast_if);
        setsockopt(fd, IPPROTO_IP, IP_MULTICAST_IF, &mia, sizeof(mia));
        printf("[addr] 组播出接口 = %d.%d.%d.%d\n", (s_mcast_if>>24)&0xFF,(s_mcast_if>>16)&0xFF,(s_mcast_if>>8)&0xFF,s_mcast_if&0xFF);
    }
    unsigned char loop = 0;   /* 关回环:否则会把自己的查询当应答收回来(实测踩过) */
    setsockopt(fd, IPPROTO_IP, IP_MULTICAST_LOOP, &loop, sizeof(loop));

    local_ip();
    if (!s_has_gid)
        printf("[addr] 注意:未配置 GroupId(addr.cfg 的 groupid=),对端会按 groupid error 丢弃;"
               "抓到对端报文后 /api/monitor 会显示 peer_gid\n");
    printf("[addr] 查询 %s -> %s:%d + 255.255.255.255:%d  报文(%d): %s\n",
           num, IC_ADDR_GRP, IC_ADDR_PORT, IC_ADDR_PORT, qn, s_last_tx);
    if (s_bcast2) { bca2 = bca; bca2.sin_addr.s_addr = htonl(s_bcast2); }
    for (int k = 0; k < 2; k++) {                      /* 原厂组播与广播都发 */
        sendto(fd, q, (size_t)qn, 0, (struct sockaddr *)&grp, sizeof(grp));
        sendto(fd, q, (size_t)qn, 0, (struct sockaddr *)&bca, sizeof(bca));
        if (s_bcast2) sendto(fd, q, (size_t)qn, 0, (struct sockaddr *)&bca2, sizeof(bca2));
        usleep(150 * 1000);
    }

    int got = 0;
    unsigned int t0 = now_ms();
    while ((int)(now_ms() - t0) < wait_ms) {
        unsigned char rb[1024];
        struct sockaddr_in from; socklen_t fl = sizeof(from);
        int r = (int)recvfrom(fd, rb, sizeof(rb), 0, (struct sockaddr *)&from, &fl);
        if (r <= 0) continue;
        got++;
        printf("[addr] <- %s:%u %d 字节\n", inet_ntoa(from.sin_addr), ntohs(from.sin_port), r);
        parse_reply(rb, r, ntohl(from.sin_addr.s_addr));
    }
    printf("[addr] 查询结束,收到 %d 个应答\n", got);
    return got;
}

/* ---- 6789 明文号码→IP 发现(第二解析路径) --------------------------------
 * 依据(2026-09-21 抓包 6789.pcapng + 真机,见 docs/monitor-feed-status.md §6789):
 *   查询  <本机>:6789 → 224.0.0.1:6789   载荷 = ASCII 号码串("0006-0001",9B)
 *   应答  门口机:6789 → <本机>:6789      载荷 = "10.99.15.3?4*RV1109-M26-T3BT-V3.40_20230627"
 *   IP 取应答源地址即可(载荷里那份用于人工核对)。
 * 纯明文、不需要 GroupId —— 9876 那条要 GroupId,工程没下发(addr.cfg groupid 全 0)
 * 时对端按 groupid error 直接丢弃(见 ic_addr_discover 的告警),所以"添加监控只填
 * 编号 → 自动识别 IP"以这条为主。出接口复用 s_mcast_if(ic_main 从 eth 持久配置填;
 * 多网卡必须指定,否则组播从 wlan0 出去、现场网门禁收不到)。
 * 返回解析到的 IP(主机字节序,0=失败);成功会写进解析表(ic_addr_set)。 */
unsigned int ic_addr_discover_plain(const char * num, int wait_ms)
{
    if (!num || !*num) return 0;
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) { printf("[addr] 6789 socket 失败\n"); return 0; }
    if (s_mcast_if) {
        struct in_addr mia; mia.s_addr = htonl(s_mcast_if);
        setsockopt(fd, IPPROTO_IP, IP_MULTICAST_IF, &mia, sizeof(mia));
    }
    /* 源 IP 必须是现场网段(sdp_client 同款绑 eth0;门口机对非现场源可能不应答) */
    setsockopt(fd, SOL_SOCKET, SO_BINDTODEVICE, "eth0", 5);
    unsigned char loop = 0;   /* 关回环:否则会把自己发的查询当应答收回来 */
    setsockopt(fd, IPPROTO_IP, IP_MULTICAST_LOOP, &loop, sizeof(loop));
    local_ip();               /* 填充 s_self_ip,下面自收过滤要用 */
    struct sockaddr_in me; memset(&me, 0, sizeof(me));
    me.sin_family = AF_INET; me.sin_port = htons(6789); me.sin_addr.s_addr = INADDR_ANY;
    if (bind(fd, (struct sockaddr *)&me, sizeof(me)) != 0) {
        me.sin_port = 0;   /* 6789 被占则退到临时端口(应答回源端口,一样收得到) */
        if (bind(fd, (struct sockaddr *)&me, sizeof(me)) != 0) { close(fd); return 0; }
    }
    struct sockaddr_in dst; memset(&dst, 0, sizeof(dst));
    dst.sin_family = AF_INET; dst.sin_port = htons(6789);
    inet_aton("224.0.0.1", &dst.sin_addr);
    int n = (int)strlen(num);
    for (int k = 0; k < 2; k++) {                 /* 原厂每号发两遍 */
        sendto(fd, num, (size_t)n, 0, (struct sockaddr *)&dst, sizeof(dst));
        usleep(80 * 1000);
    }
    printf("[addr] 6789 查号 %s -> 224.0.0.1:6789  (出接口=%s)\n", num,
           s_mcast_if ? "现场网" : "内核默认(可能从 WiFi 出,门禁收不到)");
    unsigned int ip = 0;
    unsigned int t0 = now_ms();
    while ((int)(now_ms() - t0) < wait_ms) {
        struct timeval rt; rt.tv_sec = 0; rt.tv_usec = 120 * 1000;
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &rt, sizeof(rt));
        unsigned char rb[256];
        struct sockaddr_in from; socklen_t fl = sizeof(from);
        int r = (int)recvfrom(fd, rb, sizeof(rb), 0, (struct sockaddr *)&from, &fl);
        if (r <= 0) continue;
        unsigned int src = ntohl(from.sin_addr.s_addr);
        if (src == s_mcast_if || src == s_self_ip) continue;   /* 自己回环 */
        int cl = r < (int)sizeof(rb) - 1 ? r : (int)sizeof(rb) - 1;
        rb[cl] = 0;
        printf("[addr] 6789 应答 %s: %s\n", inet_ntoa(from.sin_addr), (char *)rb);
        ip = src;
        break;
    }
    close(fd);
    if (ip) {
        ic_addr_set(num, ip, IC_ADDR_SRC_GROUP);
        char a[24]; struct in_addr ia; ia.s_addr = htonl(ip);
        snprintf(a, sizeof(a), "%s", inet_ntoa(ia));
        printf("[addr] 6789 号码→IP: %s -> %s\n", num, a);
    } else {
        printf("[addr] 6789 查号 %s 无应答\n", num);
    }
    return ip;
}

/* 号码 → IP 一站式解析:表 → 6789 明文 → 9876 组播。监控/解锁/呼叫前的统一入口。 */
unsigned int ic_addr_resolve_now(const char * num, int wait_ms)
{
    unsigned int ip = ic_addr_ip(num);
    if (ip) return ip;
    ip = ic_addr_discover_plain(num, wait_ms);
    if (ip) return ip;
    ic_addr_discover(num, wait_ms);
    return ic_addr_ip(num);
}

/* ---------------------------------------------------------------- 生命周期 */

int ic_addr_init(void)
{
    cfg_load();
    cfg_default();
    load_static_file(IC_ADDR_STATIC);
    load_static_file(IC_ADDR_STATIC2);

    s_sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (s_sock >= 0) {
        struct sockaddr_in local;
        int one = 1;
        setsockopt(s_sock, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
        memset(&local, 0, sizeof(local));
        local.sin_family = AF_INET;
        local.sin_port = htons(IC_ADDR_PORT);
        local.sin_addr.s_addr = htonl(INADDR_ANY);
        if (bind(s_sock, (struct sockaddr *)&local, sizeof(local)) != 0) {
            /* 端口被占:退化为临时端口(仍可发,收不到组播应答) */
            local.sin_port = 0;
            bind(s_sock, (struct sockaddr *)&local, sizeof(local));
            printf("[addr] 绑定 %d 失败(%s),用临时端口\n", IC_ADDR_PORT, strerror(errno));
        }
        /* 加入组播组 */
        struct ip_mreq mreq;
        inet_aton(IC_ADDR_GRP, &mreq.imr_multiaddr);
        mreq.imr_interface.s_addr = s_mcast_if ? htonl(s_mcast_if) : htonl(INADDR_ANY);
        if (setsockopt(s_sock, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof(mreq)) != 0)
            printf("[addr] 加入组播 %s 失败(%s)\n", IC_ADDR_GRP, strerror(errno));
        else
            printf("[addr] 已加入组播 %s:%d\n", IC_ADDR_GRP, IC_ADDR_PORT);
    }
    printf("[addr] init done, 表内 %d 条\n", s_n);
    return 0;
}

void ic_addr_stop(void)
{
    if (s_sock >= 0) { close(s_sock); s_sock = -1; }
}

int ic_addr_stat(char * out, int cap)
{
    if (!out || cap <= 0) return 0;
    char gh[24] = "", dh[16] = "";
    hex_enc(s_gid, 8, gh);
    hex_enc(s_dev, 5, dh);
    int n = snprintf(out, (size_t)cap,
                     "addr_tab: %d 条  groupid=%s(%s) devnum=%s dev_type=0x%04x%s%s\n",
                     s_n, gh, s_has_gid ? "已配置" : "未配置,对端会丢弃", dh, s_devtype,
                     s_peer_gid[0] ? "  peer_gid=" : "", s_peer_gid);
    for (int i = 0; i < s_n && n < cap - 80; i++) {
        char a[24] = "-";
        if (s_tab[i].ip) { struct in_addr ia; ia.s_addr = htonl(s_tab[i].ip);
                           snprintf(a, sizeof(a), "%s", inet_ntoa(ia)); }
        n += snprintf(out + n, (size_t)(cap - n), "  %-14s %-16s src=%d nb=%02x%02x%02x%02x%02x\n",
                      s_tab[i].num, a, s_tab[i].src,
                      s_tab[i].nb[0], s_tab[i].nb[1], s_tab[i].nb[2], s_tab[i].nb[3], s_tab[i].nb[4]);
    }
    if (s_last_tx[0])
        n += snprintf(out + n, (size_t)(cap - n), "last tx: %s\n", s_last_tx);
    if (s_last_rx[0])
        n += snprintf(out + n, (size_t)(cap - n), "last rx: %s\n", s_last_rx);
    return n;
}