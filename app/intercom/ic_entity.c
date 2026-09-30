#include "ic_entity.h"
#include "ic_action.h"
#include "ic_config.h"
#include "ic_home_layout.h"

#include "../ak37e/base.h"   /* anyka 线程/系统 API */
#include <pthread.h>          /* 控制发送队列锁(ic_cards.c 同款) */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netdb.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <unistd.h>
#include <time.h>
#include <sys/time.h>
#include <sys/select.h>
#include <errno.h>

/* =========================================================
 *  ic_entity - 通用 HA 实体引擎(移植 Aqara s1e ha_daemon 核心)。
 *  单进程融合版:注册表 + 状态放内存,后台线程:
 *    - WS(auth/subscribe call_service+state_changed/20s ping/100ms 重连)
 *    - round-robin REST GET /api/states/<id> 拉远端实体状态
 *    - 本机 leelen 实体脏扫描 POST 回 HA
 *    - WS call_service 反向驱动本机实体(ic_action)
 *  远端实体控制由叫我/ Web 经 ic_entity_control 按域发 REST POST(异步)。
 * ========================================================= */

#define IC_RSV_PORT    (1024 + 640)      /* 远端报文缓冲 */
#define IC_RECV_BUF    8192
#define IC_SEND_BUF    2048

#define IC_HA_PING_MS  20000
#define IC_HA_SCAN_MS  100
#define IC_HA_RECONN_MS 100
#define IC_HA_FETCH_MS 250              /* 每实体轮流拉取间隔节流 */
#define IC_HA_DISCOVER_MS 60000         /* 全量发现池刷新周期(1 次/分,批量 /api/states) */

#define IC_WS_MAX_REASON 96

/* ---- 注册表(engine 线程维护,UI/Web 只读) ---- */
static ic_entity_t g_ents[IC_MAX_REGISTRY];
static int g_count = 0;

/* 跨线程注册表重建设脏标记(见 ic_entity_sync_init 注释):web 线程只置位,
 * 实体引擎线程在热循环里消费并真正 rebuild,令 g_ents/s_cards 单一写者。 */
static volatile int s_reg_dirty = 0;
static int g_card_count = 0;   /* 前 g_card_count 个是卡片 */
static int g_ws_connected = 0;
static int g_ws_sub_id = 1;

/* ---- 全量自动发现池:GET /api/states 全部实体(仅引擎线程写,Web 只读) ---- */
static ic_entity_t g_pool[IC_MAX_POOL];
static int g_pool_count = 0;

int ic_entity_pool_count(void) { return g_pool_count; }
const ic_entity_t * ic_entity_pool_get(int i){ return (i >= 0 && i < g_pool_count) ? &g_pool[i] : NULL; }
int ic_entity_pool_lookup(const char * entity_id){
    for (int i = 0; i < g_pool_count; i++) if (strcmp(g_pool[i].entity_id, entity_id)==0) return i;
    return -1;
}

/* 单调毫秒 */
static long ic_ms(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (long)tv.tv_sec * 1000L + tv.tv_usec / 1000L;
}

int ic_entity_count(void)          { return g_count; }
int ic_entity_card_count(void)     { return g_card_count; }
int ic_entity_is_ha_connected(void){ return g_ws_connected; }
const ic_entity_t * ic_entity_get(int i){ return (i >= 0 && i < g_count) ? &g_ents[i] : NULL; }

/* ---- 极简 JSON(本地实现,避免与 ic_config/ic_web 耦合) ---- */
/* UTF-8 前导字节长度;游离续字节/非法前导返回 0(按原样拷,纯 ASCII=1) */
static int utf8_len(unsigned char c)
{
    if (c < 0x80) return 1;
    if (c >= 0xC2 && c < 0xE0) return 2;
    if (c >= 0xE0 && c < 0xF0) return 3;
    if (c >= 0xF0 && c < 0xF8) return 4;
    return 0;
}
static void jget_str(const char * json, const char * key, char * out, int cap)
{
    out[0] = 0;
    const char * p = strstr(json, key);
    if (!p) return;
    p += strlen(key);
    while (*p && (*p == ' ' || *p == ':' || *p == '\t' || *p == '\r' || *p == '\n')) p++;
    if (*p != '"') return;
    p++;
    int n = 0;
    while (*p && *p != '"' && n < cap - 1) {
        if (*p == '\\' && p[1]) { p++; out[n++] = *p++; continue; }
        /* 不切半截 UTF-8(HA 汉语名/状态;原版在 friendly[64] 处切断多字节字 →
         * web JSON 变非法 UTF-8,2026-09-18 控制台解析失败) */
        int need = utf8_len((unsigned char)*p);
        if (need > 1 && need > cap - 1 - n) break;
        out[n++] = *p++;
    }
    out[n] = 0;
}
static int jget_int(const char * json, const char * key, int dflt)
{
    const char * p = strstr(json, key);
    if (!p) return dflt;
    p += strlen(key);
    while (*p && (*p == ' ' || *p == ':' || *p == '\t' || *p == '\r' || *p == '\n')) p++;
    if (*p == '"') p++;
    int sign = 1;
    if (*p == '-') { sign = -1; p++; }
    if (*p < '0' || *p > '9') return dflt;
    int v = 0;
    while (*p >= '0' && *p <= '9') { v = v * 10 + (*p - '0'); p++; }
    return v * sign;
}

int ic_entity_lookup(const char * entity_id)
{
    for (int i = 0; i < g_count; i++)
        if (strcmp(g_ents[i].entity_id, entity_id) == 0) return i;
    return -1;
}

/* ---- 本机 leelen 实体注册(始终在,不依赖 HA 配置) ---- */
static void reg_local(int * idx, const char * id, const char * domain,
                      const char * friendly)
{
    ic_entity_t * e = &g_ents[(*idx)++];
    memset(e, 0, sizeof(*e));
    snprintf(e->entity_id, sizeof(e->entity_id), "%s", id);
    snprintf(e->domain,    sizeof(e->domain),    "%s", domain);
    snprintf(e->friendly,  sizeof(e->friendly),  "%s", friendly);
    e->is_local = 1;
    e->enabled  = 1;
    e->is_on    = 0;
    snprintf(e->state, sizeof(e->state), "off");
}

/* 主页布局里 type=entity 的组件注册进表(web 首页编辑器加的卡未入 ha_cards.json,
 * 不注册则 ic_entity_lookup 恒 -1 → 卡片显示「-- 离线」/无内联控件)。 */
static void reg_layout_entities(void);
/* 新启动尚无 WS 状态时,从发现池给注册表补种初始状态(防卡片空态闪 "--")。 */
static void seed_states_from_pool(void);

/* 重建注册表:cards(ha_cards.json)→ 主页布局实体 → 镜头 → 本机 leelen 实体。
 * 保留已注册实体的状态(按 entity_id 匹配),供重连/重载不闪。 */
static void rebuild_registry(void)
{
    ic_entity_t old[IC_MAX_REGISTRY];
    int old_count = g_count;
    if (old_count > IC_MAX_REGISTRY) old_count = IC_MAX_REGISTRY;
    memcpy(old, g_ents, (size_t)old_count * sizeof(ic_entity_t));

    memset(g_ents, 0, sizeof(g_ents));
    g_count = 0; g_card_count = 0;

    ic_cards_load();
    int nc = ic_cards_count();
    for (int i = 0; i < nc && g_count < IC_MAX_REGISTRY; i++) {
        const ic_card_t * c = ic_cards_get(i);
        if (!c || !c->entity_id[0]) continue;
        ic_entity_t * e = &g_ents[g_count++];
        snprintf(e->entity_id, sizeof(e->entity_id), "%s", c->entity_id);
        snprintf(e->domain,    sizeof(e->domain),    "%s", c->type);
        snprintf(e->friendly,  sizeof(e->friendly),  "%s", c->name);
        snprintf(e->icon,      sizeof(e->icon),      "%s", c->icon);
        snprintf(e->area,      sizeof(e->area),      "%s", c->area);
        e->enabled = 1;
        /* 继承旧状态 */
        for (int o = 0; o < old_count; o++)
            if (strcmp(old[o].entity_id, e->entity_id) == 0) { e->is_on = old[o].is_on; e->dirty = 1; break; }
        g_ents[g_count - 1].is_card = 1;
        g_card_count = g_count;
    }

    /* 主页布局实体(与卡片去重) */
    reg_layout_entities();

    /* 本机实体(固定 4 个) */
    reg_local(&g_count, IC_ENTITY_LOCAL_UNLOCK, "switch", "门锁");
    reg_local(&g_count, IC_ENTITY_LOCAL_DND,    "switch", "免扰");
    reg_local(&g_count, IC_ENTITY_LOCAL_RING,   "switch", "振铃");
    reg_local(&g_count, IC_ENTITY_LOCAL_CALL,   "sensor", "呼叫状态");

    /* 从发现池补种初始状态(重启后 WS 状态洪泛前的空窗) */
    seed_states_from_pool();
}

/* ---- DNS 解析:优先域名(getaddrinfo),回退 inet_pton ---- */
static int resolve_host(const char * host, int port, struct sockaddr_in * out)
{
    memset(out, 0, sizeof(*out));
    out->sin_family = AF_INET;
    out->sin_port = htons((uint16_t)port);

    /* 纯 IPv4 字面量最快 */
    if (inet_pton(AF_INET, host, &out->sin_addr) == 1) return 0;

    struct addrinfo hints, * res = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    char portstr[8]; snprintf(portstr, sizeof(portstr), "%d", port);
    if (getaddrinfo(host, portstr, &hints, &res) == 0 && res) {
        memcpy(out, res->ai_addr, sizeof(*out));
        freeaddrinfo(res);
        return 0;
    }
    return -1;
}

/* ---- TCP/HTTP 底层 ---- */
static int tcp_connect(const ic_ha_cfg_t * cfg)
{
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return -1;
    struct sockaddr_in addr;
    if (resolve_host(cfg->host, cfg->port, &addr) < 0) { close(s); return -1; }
    struct timeval tv = {2, 0};
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    if (connect(s, (struct sockaddr *)&addr, sizeof(addr)) < 0) { close(s); return -1; }
    return s;
}

/* 向 HA 发 REST POST(服务调用/本地状态上报),返回 1=请求已发出 */
static int ha_http_post(const ic_ha_cfg_t * cfg, const char * path, const char * body)
{
    int s = tcp_connect(cfg);
    if (s < 0) return 0;
    char req[3072];
    int bl = (int)strlen(body);
    int rl = snprintf(req, sizeof(req),
        "POST %s HTTP/1.1\r\n"
        "Host: %s:%d\r\n"
        "Authorization: Bearer %s\r\n"
        "Content-Type: application/json\r\n"
        "Content-Length: %d\r\n"
        "Connection: close\r\n\r\n%s",
        path, cfg->host, cfg->port, cfg->token, bl, body);
    int rc = (send(s, req, rl, 0) > 0);
    char rb[256]; while (recv(s, rb, sizeof(rb), 0) > 0) {}
    close(s);
    return rc;
}

/* GET /api/states/<id> 并把 JSON body 拷回 buf;返回 body 长度 */
static int ha_http_get_state(const ic_ha_cfg_t * cfg, const char * entity_id,
                             char * buf, int cap)
{
    int s = tcp_connect(cfg);
    if (s < 0) return 0;
    char path[256];
    snprintf(path, sizeof(path), "/api/states/%s", entity_id);
    char req[1024];
    int rl = snprintf(req, sizeof(req),
        "GET %s HTTP/1.1\r\nHost: %s:%d\r\n"
        "Authorization: Bearer %s\r\nConnection: close\r\n\r\n",
        path, cfg->host, cfg->port, cfg->token);
    if (send(s, req, rl, 0) <= 0) { close(s); return 0; }

    char rb[16384];
    int n = 0;
    while (n < (int)sizeof(rb) - 1) {
        int r = (int)recv(s, rb + n, (int)sizeof(rb) - n - 1, 0);
        if (r <= 0) break;
        n += r;
    }
    close(s);
    if (n <= 0) return 0;
    rb[n] = 0;
    char * body = strstr(rb, "\r\n\r\n");
    if (!body) return 0;
    body += 4;
    int bl = (int)strlen(body);
    if (bl > cap - 1) bl = cap - 1;
    memcpy(buf, body, (size_t)bl); buf[bl] = 0;
    return bl;
}

/* ---- WebSocket RFC6455 工具(移植 s1e ws_*) ---- */
static void ws_rand_key(char * out, int outsz)
{
    unsigned char raw[16]; long got = -1;
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd >= 0) { got = read(fd, raw, sizeof(raw)); close(fd); }
    if (got <= 0) { long t = time(NULL) ^ (long)g_ws_sub_id; for (int i = 0; i < 16; i++) raw[i] = (unsigned char)((t >> (i & 7)) + i * 131); }
    static const char * b64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    int j = 0;
    for (int i = 0; i < 16 && j + 4 < outsz - 1; i += 3) {
        unsigned v = ((unsigned)raw[i] << 16) | ((i + 1 < 16 ? (unsigned)raw[i + 1] : 0) << 8)
                   | (i + 2 < 16 ? (unsigned)raw[i + 2] : 0);
        out[j++] = b64[(v >> 18) & 63];
        out[j++] = b64[(v >> 12) & 63];
        out[j++] = (i + 1 < 16) ? b64[(v >> 6) & 63] : '=';
        out[j++] = (i + 2 < 16) ? b64[v & 63] : '=';
    }
    out[j] = 0;
}
static void ws_rand_mask(unsigned char * mask)
{
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd >= 0) { long got = read(fd, mask, 4); close(fd); if (got == 4) return; }
    long t = time(NULL);
    mask[0] = (unsigned char)t; mask[1] = (unsigned char)(t >> 8);
    mask[2] = (unsigned char)(t >> 16); mask[3] = (unsigned char)(t >> 24);
}
static int ws_send_text(int sock, const char * text)
{
    int len = (int)strlen(text);
    unsigned char header[14]; int hlen = 0;
    header[0] = 0x81;
    if (len <= 125) { header[1] = 0x80 | len; hlen = 2; }
    else if (len <= 65535) { header[1] = 0x80 | 126; header[2] = (len >> 8) & 0xff; header[3] = len & 0xff; hlen = 4; }
    else return -1;
    unsigned char mask[4]; ws_rand_mask(mask);
    memcpy(header + hlen, mask, 4); hlen += 4;
    unsigned char stack[1024];
    unsigned char * payload = (len <= (int)sizeof(stack)) ? stack : (unsigned char *)malloc((size_t)len);
    if (!payload) return -1;
    for (int i = 0; i < len; i++) payload[i] = (unsigned char)text[i] ^ mask[i & 3];
    send(sock, header, hlen, 0);
    send(sock, payload, len, 0);
    if (payload != stack) free(payload);
    return 0;
}
static long ws_fill(int sock, unsigned char * o, unsigned long want, char * reason, int reason_max)
{
    unsigned long got = 0; int idle = 0;
    while (got < want) {
        long n = recv(sock, o + got, want - got, 0);
        if (n > 0) { got += (unsigned long)n; idle = 0; continue; }
        if (n == 0) { snprintf(reason, reason_max, "EOF(server-FIN)"); return 0; }
        idle++;
        if (got == 0 && idle >= 8) return -1;
        if (got > 0 && idle >= 150) { snprintf(reason, reason_max, "stalled-frame"); return 0; }
    }
    return (long)got;
}
static int ws_recv_text(int sock, char * out, int max_len, char * reason, int reason_max)
{
    unsigned char hdr[2];
    long r = ws_fill(sock, hdr, 2, reason, reason_max);
    if (r == 0) return -2;
    if (r == -1) return -1;
    unsigned char opcode = hdr[0] & 0x0f;
    if (opcode == 0x08) { snprintf(reason, reason_max, "close-frame"); return -2; }
    if (opcode == 0x09) { unsigned char pong[6] = {0x8a, 0x80, 0x12, 0x34, 0x56, 0x78}; send(sock, pong, 6, 0); return 0; }
    unsigned long len = hdr[1] & 0x7f;
    if (len == 126) { unsigned char ext[2]; if (ws_fill(sock, ext, 2, reason, reason_max) != 2) return -2; len = ((unsigned long)ext[0] << 8) | ext[1]; }
    else if (len == 127) { unsigned char ext[8]; if (ws_fill(sock, ext, 8, reason, reason_max) != 8) return -2; len = 0; for (int i = 0; i < 8; i++) len = (len << 8) | ext[i]; }
    unsigned long take = len; unsigned long cap = (unsigned long)(max_len - 1);
    if (take > cap) take = cap;
    long n = ws_fill(sock, (unsigned char *)out, take, reason, reason_max);
    if (n < 0) return -1;
    unsigned long rem = len - take;
    unsigned char scratch[192];
    while (rem > 0) { unsigned long chunk = rem > sizeof(scratch) ? sizeof(scratch) : rem; long d = ws_fill(sock, scratch, chunk, reason, reason_max); if (d <= 0) break; rem -= (unsigned long)d; }
    out[n] = 0;
    return (int)n;
}

/* ---- 实体状态精简:把 HA 单实体 JSON(state + attributes)写进 ic_entity_t。
 *      与 REST GET 和 WS new_state 同源,一个函数共用。 ---- */
static void entity_reduce(ic_entity_t * e, const char * body)
{
    char ent_id[160] = "";
    jget_str(body, "\"entity_id\"", ent_id, sizeof(ent_id));
    if (ent_id[0] && strcmp(ent_id, e->entity_id) != 0) return;   /* stale guard */

    char st[100] = "";
    jget_str(body, "\"state\"", st, sizeof(st));
    snprintf(e->state, sizeof(e->state), "%s", st);
    e->is_on = !(strcmp(st,"off")==0 || strcmp(st,"unavailable")==0 ||
                 strcmp(st,"unknown")==0 || strcmp(st,"none")==0);

    const char * attr = strstr(body, "\"attributes\":");
    if (attr) {
        int t = jget_int(attr, "\"temperature\":", -999);
        if (t == -999) t = jget_int(attr, "\"target_temperature\":", -999);
        if (t != -999) e->temp = t;
        int ct = jget_int(attr, "\"current_temperature\":", -999);
        if (ct == -999) ct = jget_int(attr, "\"indoor_temperature\":", -999);
        if (ct != -999) e->cur_temp = ct;

        char hm[24] = "";
        jget_str(attr, "\"hvac_mode\"", hm, sizeof(hm));
        if (hm[0]==0) jget_str(body, "\"state\"", hm, sizeof(hm));
        e->mode = 0;
        if (strcmp(hm,"cool")==0) e->mode=0;
        else if (strcmp(hm,"heat")==0) e->mode=1;
        else if (strcmp(hm,"fan_only")==0) e->mode=2;
        else if (strcmp(hm,"dry")==0) e->mode=3;

        int br = jget_int(attr, "\"brightness\":", -1);
        if (br >= 0) e->bri = (br * 100) / 255;
        int kv = jget_int(attr, "\"color_temp_kelvin\":", -1);
        if (kv >= 2000 && kv <= 7000) {
            e->cct = ((kv - 3000) * 100) / (6500 - 3000);
            if (e->cct < 0) e->cct = 0;
            if (e->cct > 100) e->cct = 100;
        } else {
            int mr = jget_int(attr, "\"color_temp_mireds\":", -1);
            if (mr < 0) mr = jget_int(attr, "\"color_temp\":", -1);
            if (mr >= 0) {
                if (mr < 153) mr = 153; if (mr > 500) mr = 500;
                e->cct = ((500 - mr) * 100) / (500 - 153);
            }
        }

        int pv = jget_int(attr, "\"current_position\":", -1);
        if (pv >= 0) e->pos = pv;
        int spv = jget_int(attr, "\"percentage\":", -1);
        if (spv < 0) { int fs = jget_int(attr, "\"fan_speed\":", -1); if (fs >= 1 && fs <= 100) spv = fs; else if (fs == 101) spv = 50; }
        if (spv < 0) {
            char fm[24]="";
            jget_str(attr, "\"fan_mode\"", fm, sizeof(fm));
            if (fm[0]) { if (strstr(fm,"silent")||strstr(fm,"quiet")) spv=20; else if (strstr(fm,"low")) spv=35; else if (strstr(fm,"medium")||strstr(fm,"mid")) spv=60; else if (strstr(fm,"high")) spv=85; else if (strstr(fm,"full")||strstr(fm,"turbo")) spv=100; else if (strstr(fm,"auto")) spv=50; }
        }
        if (spv >= 0) e->speed = spv;
        jget_str(attr, "\"unit_of_measurement\"", e->unit, sizeof(e->unit));
    }
    e->dirty++;
}

/* ---- 全量实体自动发现(将 HA /api/states 全部实体灌进 g_pool) ---- */
static int hexv(char c){ return (c>='0'&&c<='9')?c-'0':(c>='a'&&c<='f')?c-'a'+10:(c>='A'&&c<='F')?c-'A'+10:-1; }
static int utf8_put(unsigned cp, char * out, int idx, int cap)
{
    if (cp < 0x80)      { if (idx < cap-1) out[idx++] = (char)cp; }
    else if (cp < 0x800){ if (idx < cap-2){ out[idx++]=(char)(0xC0|(cp>>6)); out[idx++]=(char)(0x80|(cp&0x3F)); } }
    else                { if (idx < cap-3){ out[idx++]=(char)(0xE0|(cp>>12)); out[idx++]=(char)(0x80|((cp>>6)&0x3F)); out[idx++]=(char)(0x80|(cp&0x3F)); } }
    return idx;
}
/* 取字符串值并解码 \uXXXX→UTF-8(HA 的 friendly_name 中文是 \u 转义) */
static void jget_name(const char * json, const char * key, char * out, int cap)
{
    out[0] = 0;
    const char * p = strstr(json, key); if (!p) return;
    p += strlen(key);
    /* 同 jget_str:JSON "key": 后跳 空格/冒号/TAB/换行,再取引号串。
     * 原版漏跳 ':' → friendly_name 等永远拷出首个 ':'(2026-09-18 设置屏/控制台全部实体名显示 ":" 根因)。 */
    while (*p && (*p == ' ' || *p == ':' || *p == '\t' || *p == '\r' || *p == '\n')) p++;
    if (*p != '"') return;
    p++;
    int n = 0;
    while (*p && *p != '"' && n < cap - 1) {
        if (*p == '\\' && p[1]) {
            if (p[1]=='u' && hexv(p[2])>=0 && hexv(p[3])>=0 && hexv(p[4])>=0 && hexv(p[5])>=0) {
                unsigned cp = (unsigned)hexv(p[2])<<12 | (unsigned)hexv(p[3])<<8 | (unsigned)hexv(p[4])<<4 | (unsigned)hexv(p[5]);
                n = utf8_put(cp, out, n, cap); p += 6; continue;
            }
            if (p[1]=='"'||p[1]=='\\'||p[1]=='/'){ out[n++]=p[1]; p+=2; continue; }
            out[n++]=*p++; if (n < cap-1 && *p) { out[n++]=*p++; } continue;
        }
        /* 不切半截 UTF-8(同 jget_str):定长缓冲 near cap 前停 */
        int need = utf8_len((unsigned char)*p);
        if (need > 1 && need > cap - 1 - n) break;
        out[n++]=*p++;
    }
    out[n]=0;
}
/* 从 entity_id 取域(switch./light./cover./... '.' 前主段) */
static void domain_of(const char * eid, char * out, int cap)
{
    const char * d = strchr(eid, '.');
    int n = d ? (int)(d - eid) : (int)strlen(eid);
    if (n > cap - 1) n = cap - 1;
    memcpy(out, eid, (size_t)n); out[n] = 0;
}

/* 见上方声明:注册主页布局的实体组件。 */
/* 布局结构 ~104KB(8 屏×24 组件)超过实体线程最小栈 100KB(ANYKA_THREAD_MIN_STACK_SIZE),
   必须文件级缓存放 heap,否则 rebuild_registry 直接压栈崩 (log 止于 session loop)。 */
static ic_home_layout_t s_layout_buf;
static void reg_layout_entities(void)
{
    ic_home_layout_t * lay = &s_layout_buf;
    if (ic_home_layout_load(lay) <= 0 || lay->screen_count <= 0) return;
    for (int si = 0; si < lay->screen_count; si++) {
        const ic_home_screen_t * s = &lay->screens[si];
        for (int i = 0; i < s->comp_count && g_count < IC_MAX_REGISTRY; i++) {
            const ic_home_comp_t * c = &s->comps[i];
            if (!c->enabled || strcmp(c->type, "entity") || !c->entity_id[0]) continue;
            if (ic_entity_lookup(c->entity_id) >= 0) continue;   /* 卡片/其它屏已注册 */
            ic_entity_t * e = &g_ents[g_count++];
            memset(e, 0, sizeof(*e));
            snprintf(e->entity_id, sizeof(e->entity_id), "%s", c->entity_id);
            domain_of(c->entity_id, e->domain, sizeof(e->domain));
            snprintf(e->friendly, sizeof(e->friendly), "%s",
                     c->label[0] ? c->label : c->entity_id);
            e->enabled = 1;
        }
    }
}

/* 见上方声明:给注册表空状态实体从发现池补种(域/状态/量程)。 */
static void seed_states_from_pool(void)
{
    if (g_pool_count <= 0) return;
    for (int i = 0; i < g_count; i++) {
        ic_entity_t * e = &g_ents[i];
        if (e->is_local || e->state[0]) continue;
        int pi = ic_entity_pool_lookup(e->entity_id);
        if (pi < 0) continue;
        const ic_entity_t * p = &g_pool[pi];
        if (!p->state[0]) continue;
        snprintf(e->state, sizeof(e->state), "%s", p->state);
        e->is_on = p->is_on;
        e->temp = p->temp; e->cur_temp = p->cur_temp;
        e->bri = p->bri; e->cct = p->cct; e->mode = p->mode; e->speed = p->speed;
        if (!e->friendly[0]) snprintf(e->friendly, sizeof(e->friendly), "%s", p->friendly);
    }
}

/* 批量 GET(全量 /api/states),返回 malloc 的 body(NUL 结尾),调用者 free */
static char * ha_http_get_batch(const ic_ha_cfg_t * cfg, const char * path)
{
    int s = tcp_connect(cfg);
    if (s < 0) return NULL;
    char req[1024];
    int rl = snprintf(req, sizeof(req),
        "GET %s HTTP/1.1\r\nHost: %s:%d\r\nAuthorization: Bearer %s\r\nConnection: close\r\n\r\n",
        path, cfg->host, cfg->port, cfg->token);
    if (send(s, req, rl, 0) <= 0) { close(s); return NULL; }
    int cap = 32768, n = 0, idle = 0; char * rb = (char *)malloc((size_t)cap);
    if (!rb) { close(s); return NULL; }
    for (;;) {
        if (n + 1024 >= cap) { cap *= 2; char * nb = (char *)realloc(rb, (size_t)cap); if (!nb) break; rb = nb; }
        int r = (int)recv(s, rb + n, cap - n - 1, 0);
        if (r > 0) { n += r; idle = 0; continue; }
        if (r < 0) {
            /* EAGAIN(tcp_connect 的 SO_RCVTIMEO 2s):1MB /api/states 经网关慢传,
             * recv 一旦 2s 无数据就 break 会把发现池截成 ~31 条(2026-09-18 根因)。
             * 改:超时仅计一次 stall,最多容忍 40 次(≈80s)还在转发就放弃。 */
            if (errno == EAGAIN && idle++ < 40) continue;
            break;
        }
        break;   /* r == 0:EOF(Connection: close 正常收尾) */
    }
    close(s);
    if (n <= 0) { free(rb); return NULL; }
    rb[n] = 0;
    char * body = strstr(rb, "\r\n\r\n");
    if (!body) { free(rb); return NULL; }
    body += 4; int bl = (int)strlen(body);
    char * out = (char *)malloc((size_t)bl + 1);
    if (!out) { free(rb); return NULL; }
    memcpy(out, body, (size_t)bl); out[bl] = 0;
    free(rb);
    return out;
}

/* 重建发现池:GET /api/states 全部实体(仅引擎线程调用,占 1 次/周期)。 */
static void discover_all(const ic_ha_cfg_t * cfg)
{
    char * body = ha_http_get_batch(cfg, "/api/states");
    if (!body) return;
    g_pool_count = 0;
    const char * pos = body;
    while (g_pool_count < IC_MAX_POOL) {
        char blk[16384];
        const char * ob = strchr(pos, '{');
        if (!ob) break;
        /* 括回 } */
        int depth = 0, in_str = 0, esc = 0; const char * end = ob;
        for (; *end; end++) {
            char ch = *end;
            if (in_str) { if (esc) esc = 0; else if (ch=='\\') esc = 1; else if (ch=='"') in_str = 0; }
            else { if (ch=='"') in_str = 1; else if (ch=='{') depth++; else if (ch=='}') { depth--; if (depth==0) break; } }
        }
        if (depth != 0) break;
        long bl = end - ob + 1;
        if (bl <= 1) break;
        if (bl > (long)sizeof(blk)) { pos = end + 1; continue; }  /* 超大块(HA 个别实体属性巨大)跳过,不中断后续发现 */
        memcpy(blk, ob, (size_t)bl); blk[bl] = 0;

        char eid[160] = "";
        jget_str(blk, "\"entity_id\"", eid, sizeof(eid));
        if (eid[0] && ic_entity_pool_lookup(eid) < 0) {
            /* 跳过本机 leelen 实体 */
            if (strncmp(eid, "switch.leelen_", 14) != 0 && strncmp(eid, "sensor.leelen_", 14) != 0 && strncmp(eid, "update.", 7) != 0) {
                ic_entity_t * e = &g_pool[g_pool_count++];
                memset(e, 0, sizeof(*e));
                snprintf(e->entity_id, sizeof(e->entity_id), "%s", eid);
                domain_of(eid, e->domain, sizeof(e->domain));
                jget_name(blk, "\"friendly_name\"", e->friendly, sizeof(e->friendly));
                if (!e->friendly[0]) snprintf(e->friendly, sizeof(e->friendly), "%s", eid);
                jget_name(blk, "\"icon\"", e->icon, sizeof(e->icon));
                jget_name(blk, "\"area\"", e->area, sizeof(e->area));
                e->enabled = 1;
                entity_reduce(e, blk);           /* 灌 state/温度/亮度/位置… */
            }
        }
        pos = end + 1;
    }
    free(body);
    printf("[entity] discover pool %d entities\n", g_pool_count);
}

/* 刷新本机实体(从 ic_action 派生) */
static void refresh_local(void)
{
    for (int i = 0; i < g_count; i++) {
        ic_entity_t * e = &g_ents[i];
        if (!e->is_local) continue;
        if (strcmp(e->entity_id, IC_ENTITY_LOCAL_CALL) == 0) {
            snprintf(e->state, sizeof(e->state), "%s", ic_action_call_state_str());
            e->is_on = (ic_action_call_state() != IC_CALL_IDLE);
        } else {
            int id = -1;
            if (strcmp(e->entity_id, IC_ENTITY_LOCAL_UNLOCK)==0) id = IC_SW_UNLOCK;
            else if (strcmp(e->entity_id, IC_ENTITY_LOCAL_DND)==0) id = IC_SW_DND;
            else if (strcmp(e->entity_id, IC_ENTITY_LOCAL_RING)==0) id = IC_SW_RING;
            if (id >= 0) {
                e->is_on = ic_switch_val[id];
                snprintf(e->state, sizeof(e->state), "%s", e->is_on ? "on" : "off");
            }
        }
    }
}

/* 上报本机实体状态到 HA(REST POST /api/states/<id>) */
static void report_local(const ic_ha_cfg_t * cfg)
{
    for (int i = 0; i < g_count; i++) {
        ic_entity_t * e = &g_ents[i];
        if (!e->is_local) continue;
        char path[256], body[256];
        snprintf(path, sizeof(path), "/api/states/%s", e->entity_id);
        snprintf(body, sizeof(body),
                 "{\"state\":\"%s\",\"attributes\":{\"friendly_name\":\"Leelen Intercom\"}}",
                 e->state);
        ha_http_post(cfg, path, body);
    }
}

/* ---- WS call_service 反向驱动本机实体(HA 控制 leelen 开关) ---- */
static void handle_call_service(const char * payload)
{
    char service[32] = "";
    jget_str(payload, "\"service\"", service, sizeof(service));
    if (service[0]==0) {
        if (strstr(payload, "\"turn_on\"")) snprintf(service,sizeof(service),"turn_on");
        else if (strstr(payload, "\"turn_off\"")) snprintf(service,sizeof(service),"turn_off");
        else if (strstr(payload, "\"toggle\"")) snprintf(service,sizeof(service),"toggle");
    }
    for (int i = 0; i < g_count; i++) {
        ic_entity_t * e = &g_ents[i];
        if (!e->is_local) continue;
        if (strstr(payload, e->entity_id)) {
            int id = -1;
            if (strcmp(e->entity_id, IC_ENTITY_LOCAL_UNLOCK)==0) id = IC_SW_UNLOCK;
            else if (strcmp(e->entity_id, IC_ENTITY_LOCAL_DND)==0) id = IC_SW_DND;
            else if (strcmp(e->entity_id, IC_ENTITY_LOCAL_RING)==0) id = IC_SW_RING;
            if (id >= 0) {
                int on = 1;
                if (strcmp(service,"turn_off")==0) on = 0;
                else if (strcmp(service,"toggle")==0) on = !ic_switch_val[id];
                ic_action_set((ic_switch_id_t)id, on, 1);
                printf("[entity] WS call_service %s -> %s\n", e->entity_id, on?"on":"off");
            }
        }
    }
}

/* WS state_changed → 更新内存实体 */
static void apply_state_changed(const char * buf)
{
    char eid[160] = "";
    jget_str(buf, "\"entity_id\"", eid, sizeof(eid));
    if (!eid[0]) return;
    int idx = ic_entity_lookup(eid);
    int pi = ic_entity_pool_lookup(eid);
    if (idx >= 0 && g_ents[idx].is_local) return;
    if (idx < 0 && pi < 0) return;         /* 既非卡也非池实体,忽略 */
    const char * ns = strstr(buf, "\"new_state\":");
    if (!ns) return;
    const char * start = strchr(ns, '{');
    if (!start) return;
    /* 括回 } */
    int depth = 0, in_str = 0, esc = 0; const char * end = start;
    for (; *end; end++) {
        char ch = *end;
        if (in_str) { if (esc) esc = 0; else if (ch=='\\') esc = 1; else if (ch=='"') in_str = 0; }
        else { if (ch=='"') in_str = 1; else if (ch=='{') depth++; else if (ch=='}') { depth--; if (depth==0) break; } }
    }
    if (depth != 0) return;
    long nsl = end - start + 1;
    if (nsl <= 0 || nsl > 8192) return;
    char body[8192];
    memcpy(body, start, (size_t)nsl); body[nsl] = 0;
    if (idx >= 0) entity_reduce(&g_ents[idx], body);
    if (pi >= 0) entity_reduce(&g_pool[pi], body);   /* 全量发现池同步刷新 */
    printf("[entity] WS state_changed %s -> %s\n", eid, g_ents[idx >= 0 ? idx : pi].state);
}

/* ---- 单次 WS 会话:连接+鉴权+订阅后常驻收/转/轮询 ---- */
static void session_drive(const ic_ha_cfg_t * cfg)
{
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) { printf("[entity] FAULT socket: %d %s\n", errno, strerror(errno)); return; }
    struct sockaddr_in addr;
    if (resolve_host(cfg->host, cfg->port, &addr) < 0) { printf("[entity] FAULT resolve %s\n", cfg->host); close(s); return; }
    struct timeval tv = {2, 0};
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    printf("[entity] TRY connect %s:%d\n", cfg->host, cfg->port);
    if (connect(s, (struct sockaddr *)&addr, sizeof(addr)) < 0) { printf("[entity] FAULT connect: %s\n", strerror(errno)); close(s); return; }
    printf("[entity] connected tcp\n");

    /* HTTP Upgrade 握手 */
    char key[32]; ws_rand_key(key, sizeof(key));
    char req[512];
    snprintf(req, sizeof(req),
        "GET /api/websocket HTTP/1.1\r\n"
        "Host: %s:%d\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
        "Sec-WebSocket-Key: %s\r\nSec-WebSocket-Version: 13\r\n\r\n",
        cfg->host, cfg->port, key);
    char buf[2048]; int hn = 0;
    if (send(s, req, (int)strlen(req), 0) <= 0) { printf("[entity] FAULT ws handshake send\n"); close(s); return; }
    while (hn < (int)sizeof(buf) - 1) {
        long r = recv(s, buf + hn, 1, 0);
        if (r <= 0) break; hn += (int)r; buf[hn] = 0;
        if (strstr(buf, "\r\n\r\n")) break;
    }
    if (!strstr(buf, "101")) { printf("[entity] FAULT ws handshake no-101: %.120s\n", buf); close(s); return; }
    printf("[entity] ws handshake 101 ok\n");

    char reason[IC_WS_MAX_REASON] = "";
    char recv_msg[4096];
    if (ws_recv_text(s, recv_msg, sizeof(recv_msg), reason, sizeof(reason)) <= 0) { printf("[entity] FAULT hello recv\n"); close(s); return; }

    char msg[1024];
    snprintf(msg, sizeof(msg), "{\"type\":\"auth\",\"access_token\":\"%s\"}", cfg->token);
    if (ws_send_text(s, msg) < 0) { printf("[entity] FAULT auth send\n"); close(s); return; }
    if (ws_recv_text(s, recv_msg, sizeof(recv_msg), reason, sizeof(reason)) <= 0) { printf("[entity] FAULT auth recv\n"); close(s); return; }
    if (!strstr(recv_msg, "auth_ok")) { printf("[entity] FAULT auth not-ok: %.160s\n", recv_msg); close(s); return; }
    printf("[entity] WS auth_ok\n");

    snprintf(msg, sizeof(msg), "{\"id\":%d,\"type\":\"subscribe_events\",\"event_type\":\"call_service\"}", ++g_ws_sub_id);
    if (ws_send_text(s, msg) < 0) { close(s); return; }
    ws_recv_text(s, recv_msg, sizeof(recv_msg), reason, sizeof(reason));
    snprintf(msg, sizeof(msg), "{\"id\":%d,\"type\":\"subscribe_events\",\"event_type\":\"state_changed\"}", ++g_ws_sub_id);
    if (ws_send_text(s, msg) < 0) { close(s); return; }
    ws_recv_text(s, recv_msg, sizeof(recv_msg), reason, sizeof(reason));

    tv.tv_sec = 0; tv.tv_usec = 20000;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    g_ws_connected = 1;
    printf("[entity] WS connected to HA\n");

    long last_ping = ic_ms(), last_scan = last_ping, last_fetch = last_ping, last_discover = last_ping;
    int fetch_idx = 0;

    for (;;) {
        fd_set fds; FD_ZERO(&fds); FD_SET(s, &fds);
        struct timeval to = {0, 100000};
        int r = select(s + 1, &fds, NULL, NULL, &to);
        if (r < 0) break;

        if (FD_ISSET(s, &fds)) {
            int n = ws_recv_text(s, buf, sizeof(buf), reason, sizeof(reason));
            if (n == -2) break;                      /* 关闭/对端关闭 → 重连 */
            if (n > 0) {
                if (strstr(buf, "\"state_changed\""))      apply_state_changed(buf);
                else if (strstr(buf, "\"call_service\""))  handle_call_service(buf);
            }
        }

        /* web 侧 POST 后置位 → 这里热重建注册表(本线程唯一写方,安全) */
        if (s_reg_dirty) { s_reg_dirty = 0; rebuild_registry(); }

        long now = ic_ms();
        if (now - last_ping >= IC_HA_PING_MS) {
            ws_send_text(s, "{\"type\":\"ping\"}"); last_ping = now;
        }
        /* 本机实体脏扫描 → 上报 */
        if (now - last_scan >= IC_HA_SCAN_MS) {
            last_scan = now;
            refresh_local();
            if (ic_action_dirty_take()) report_local(cfg);
        }
        /* 周期刷新全量发现池(重新 GET 全部状态,保持新实体/状态新鲜) */
        if (now - last_discover >= IC_HA_DISCOVER_MS) {
            last_discover = now;
            discover_all(cfg);
        }
        /* round-robin 拉远端卡片实体状态 */
        if (now - last_fetch >= IC_HA_FETCH_MS) {
            last_fetch = now;
            int tries = 0;
            while (tries < g_count && g_count > 0) {
                if (tries >= IC_MAX_REGISTRY) break;
                int idx = fetch_idx % g_count; fetch_idx++;
                tries++;
                ic_entity_t * e = &g_ents[idx];
                if (e->is_local || !e->enabled) continue;
                char body[8192];
                if (ha_http_get_state(cfg, e->entity_id, body, sizeof(body)) > 0)
                    entity_reduce(e, body);
                break;   /* 每节拍只拉 1 个,轮流 */
            }
        }
    }

    if (g_ws_connected) ic_flight_event("HA WebSocket 断开(重连循环继续)");
    g_ws_connected = 0;
    close(s);
    printf("[entity] WS disconnected (%s)\n", reason);
}

/* ---- 引擎线程 ---- */
extern void ic_fault_thread_setup(void);
static void * ic_entity_thread(void * arg)
{
    ic_fault_thread_setup();
    (void)arg;
    printf("[entity] thread up\n");
    for (;;) {
        const ic_ha_cfg_t * cfg = ic_cfg_ha();
        if (cfg->enabled && cfg->host[0] && cfg->token[0]) {
            printf("[entity] session loop en=%d host=%s\n", cfg->enabled, cfg->host);
            rebuild_registry();
            printf("[entity] registry built cnt=%d\n", g_count);
            discover_all(cfg);               /* 全量 /api/states → g_pool */
            session_drive(cfg);
            g_ws_connected = 0;
        }
        ak_sleep_ms(IC_HA_RECONN_MS);
    }
    return NULL;
}

void ic_entity_start(void)
{
    static ak_pthread_t tid;
    ic_flight_start();      /* 黑匣子飞行记录器:独立线程,UI/引擎卡死也照记 */
    printf("[entity] create thread...\n");
    int rc = ak_thread_create(&tid, ic_entity_thread, NULL,
                              ANYKA_THREAD_MIN_STACK_SIZE, ANYKA_THREAD_PRIO_NORMAL);
    printf("[entity] create rc=%d\n", rc);
    if (0 == rc)
        ak_thread_detach(tid);
}

void ic_entity_sync_init(void)
{
    /* 不再在线程内直接 rebuild —— 只置标记,实体线程 ≤1 tick 内消费。
     * (2026-09-13 实测:恢复前这里在线程内 rebuild,与实体线程并发写
     *  g_ents/s_cards,POST /api/cards 把整进程带崩、web 端口全断。) */
    s_reg_dirty = 1;
}

/* ---- 控制:远端按域发 REST POST(异步),本机走 ic_action ---- */
static int control_remote(const char * eid, const char * domain, const char * service, const char * data)
{
    const ic_ha_cfg_t * cfg = ic_cfg_ha();
    if (!cfg->enabled || !cfg->host[0] || !cfg->token[0] || !domain[0]) return 0;
    char path[256];
    snprintf(path, sizeof(path), "/api/services/%s/%s", domain, service);
    /* data 约定 = **键值片段**(不含外层花括号),如 "temperature":27 —— 与
     * /api/ha/control 的 data 字段一致(web 侧剥掉大括号才传进来)。
     * 2026-09-19 修复:磁贴内联控件早先传的是完整对象 {"temperature":27},
     * 拼进 body 变成 {"entity_id":"…",{"temperature":27}} → HA 400:亮度/色温/
     * 风速/温度/模式/风速档全部静默失效(只有不带 data 的开关、窗帘三键好用)。
     * 这里容错剥一层括号,新旧两种写法都能用。 */
    char inner[256];
    const char * d = data;
    if (data && data[0] == '{') {
        size_t n = strlen(data);
        if (n >= 2 && data[n - 1] == '}') {
            size_t m = n - 2;
            if (m >= sizeof inner) m = sizeof inner - 1;
            memcpy(inner, data + 1, m);
            inner[m] = 0;
            d = inner;
        }
    }
    char body[512];
    if (d && d[0])
        snprintf(body, sizeof(body), "{\"entity_id\":\"%s\",%s}", eid, d);
    else
        snprintf(body, sizeof(body), "{\"entity_id\":\"%s\"}", eid);
    return ha_http_post(cfg, path, body);
}

/* ---- 控制发送队列 + 发送线程(2026-09-19)----------------------------------
 * 原实现是"乐观写 + 同步 POST":磁贴点按跑在 LVGL 线程上,ha_http_post 会一直
 * recv 到连接关闭(实测 ~0.6s),期间整个 GUI 卡住 —— 乐观切换"看着还是慢"
 * (重绘排在 POST 之后),掉帧也是它。改成入队 + 专用线程发送:
 * 调用方立即返回 → 调用方(UI)紧接着重绘 → 状态真正"点完就变"。 */
#define IC_CTL_QN 8
typedef struct {
    char eid[160], dom[24], svc[24], data[192];
} ic_ctl_req_t;
static ic_ctl_req_t s_ctlq[IC_CTL_QN];
static int s_ctl_head, s_ctl_tail, s_ctl_thr_up;
static pthread_mutex_t s_ctl_lock = PTHREAD_MUTEX_INITIALIZER;

static void * ic_ctl_thread(void * arg)
{
    (void)arg;
    for (;;) {
        ic_ctl_req_t r;
        int have = 0;
        pthread_mutex_lock(&s_ctl_lock);
        if (s_ctl_head != s_ctl_tail) {
            r = s_ctlq[s_ctl_head];
            s_ctl_head = (s_ctl_head + 1) % IC_CTL_QN;
            have = 1;
        }
        pthread_mutex_unlock(&s_ctl_lock);
        if (have) {
            const ic_ha_cfg_t * cfg = ic_cfg_ha();
            if (cfg->enabled && cfg->host[0] && cfg->token[0])
                control_remote(r.eid, r.dom, r.svc, r.data[0] ? r.data : NULL);
        } else {
            ak_sleep_ms(15);
        }
    }
    return NULL;
}

/* 入队(队列满就丢这一次 —— 只可能发生在连点刷屏时,丢掉比卡住 UI 好) */
static void ctl_enqueue(const char * eid, const char * dom, const char * svc, const char * data)
{
    if (!s_ctl_thr_up) {
        static ak_pthread_t tid;
        if (0 == ak_thread_create(&tid, ic_ctl_thread, NULL,
                                  ANYKA_THREAD_MIN_STACK_SIZE, ANYKA_THREAD_PRIO_NORMAL)) {
            ak_thread_detach(tid);
            s_ctl_thr_up = 1;
        }
    }
    pthread_mutex_lock(&s_ctl_lock);
    int nt = (s_ctl_tail + 1) % IC_CTL_QN;
    if (nt != s_ctl_head) {
        ic_ctl_req_t * r = &s_ctlq[s_ctl_tail];
        snprintf(r->eid, sizeof r->eid, "%s", eid);
        snprintf(r->dom, sizeof r->dom, "%s", dom ? dom : "");
        snprintf(r->svc, sizeof r->svc, "%s", svc);
        snprintf(r->data, sizeof r->data, "%s", data ? data : "");
        s_ctl_tail = nt;
    }
    pthread_mutex_unlock(&s_ctl_lock);
}

/* ---- 乐观本地写(2026-09-19 用户:「点击完先立即乐观切换状态,不要等 HA 同步」)----
 * 用户点按后立刻按意图改本地状态,UI 立即反映;HA 回包/WS state_changed 到达后按真实值
 * 覆盖 —— 万一命令没生效也会自动纠正回来。只写"用户一眼能看到"的字段。 */
static void optimistic_apply(ic_entity_t * e, const char * svc, const char * data)
{
    if (!e || !svc) return;
    const char * d = data ? data : "";
    if (!strcmp(svc, "turn_on"))            e->is_on = 1;
    else if (!strcmp(svc, "turn_off"))      e->is_on = 0;
    else if (!strcmp(svc, "toggle"))        e->is_on = !e->is_on;
    else if (!strcmp(svc, "open_cover"))    e->is_on = 1;
    else if (!strcmp(svc, "close_cover"))   e->is_on = 0;

    int v = jget_int(d, "\"temperature\":", -1);
    if (v >= 0) { e->temp = v; e->is_on = 1; }
    v = jget_int(d, "\"brightness\":", -1);
    if (v >= 0) { e->bri = (v * 100) / 255; e->is_on = 1; }
    v = jget_int(d, "\"color_temp_kelvin\":", -1);
    if (v >= 0) {
        e->cct = ((v - 3000) * 100) / 3500;          /* 逆映射见磁贴色温滑条 */
        if (e->cct < 0) e->cct = 0;
        if (e->cct > 100) e->cct = 100;
        e->is_on = 1;
    }
    v = jget_int(d, "\"percentage\":", -1);
    if (v >= 0) e->speed = v;                        /* fan / cover 百分比 */
    v = jget_int(d, "\"position\":", -1);
    if (v >= 0) e->pos = v;

    char fm[16] = "";
    jget_str(d, "\"fan_mode\"", fm, sizeof fm);
    if (fm[0]) {                                     /* 与解析侧同档位映射 */
        if (strstr(fm, "low"))         e->speed = 35;
        else if (strstr(fm, "medium")) e->speed = 60;
        else if (strstr(fm, "high"))   e->speed = 85;
    }
    char hm[16] = "";
    jget_str(d, "\"hvac_mode\"", hm, sizeof hm);
    if (!strcmp(hm, "cool"))          e->mode = 0;
    else if (!strcmp(hm, "heat"))     e->mode = 1;
    else if (!strcmp(hm, "fan_only")) e->mode = 2;
    else if (!strcmp(hm, "dry"))      e->mode = 3;
    e->dirty++;
}

int ic_entity_control(const char * entity_id, const char * service, const char * data_json)
{
    int idx = ic_entity_lookup(entity_id);
    if (idx < 0) {
        /* 未上卡的实体:从全量发现池按域控制(Web 全览直接控任意 HA 实体) */
        int pi = ic_entity_pool_lookup(entity_id);
        if (pi < 0) return 0;
        const ic_entity_t * pe = ic_entity_pool_get(pi);
        ctl_enqueue(pe->entity_id, pe->domain, service, data_json);
        return 1;
    }
    ic_entity_t * e = &g_ents[idx];
    if (e->is_local) {
        int id = -1;
        if (strcmp(e->entity_id, IC_ENTITY_LOCAL_UNLOCK)==0) id = IC_SW_UNLOCK;
        else if (strcmp(e->entity_id, IC_ENTITY_LOCAL_DND)==0) id = IC_SW_DND;
        else if (strcmp(e->entity_id, IC_ENTITY_LOCAL_RING)==0) id = IC_SW_RING;
        if (id >= 0) {
            if (strcmp(service,"toggle")==0) ic_action_set((ic_switch_id_t)id, !ic_switch_val[id], 0);
            else if (strcmp(service,"turn_on")==0) ic_action_set((ic_switch_id_t)id, 1, 0);
            else if (strcmp(service,"turn_off")==0) ic_action_set((ic_switch_id_t)id, 0, 0);
            else if (strcmp(service,"pulse")==0) ic_action_pulse((ic_switch_id_t)id, 0);
        }
        return 1;
    }
    optimistic_apply(e, service, data_json);   /* 先本地乐观切换(UI 立即反映) */
    ctl_enqueue(e->entity_id, e->domain, service, data_json);   /* 异步发送:不阻塞调用线程 */
    return 1;
}