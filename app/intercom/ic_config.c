#include "ic_config.h"
#include "ic_screen.h"
#include "ic_addr.h"           /* ic_addr_set:门禁 IP 同步进静态解析表 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <arpa/inet.h>         /* inet_aton 校验点分 IP */

static ic_ha_cfg_t s_cfg = {
    .host = "", .port = 8123, .token = "", .enabled = 0,
};

const ic_ha_cfg_t * ic_cfg_ha(void) { return &s_cfg; }

/* 确保持久目录 /etc/config/intercom 存在(幂等)。所有写路径在 fopen 前调用。 */
void ic_cfg_dir_ensure(void)
{
    mkdir(IC_CFG_DIR, 0755);
}

void ic_cfg_ha_set(const ic_ha_cfg_t * c)
{
    memcpy(&s_cfg, c, sizeof(s_cfg));
    s_cfg.host[sizeof(s_cfg.host) - 1] = 0;
    s_cfg.token[sizeof(s_cfg.token) - 1] = 0;
    ic_cfg_save();
    /* ic_ha 在循环里以 100ms 重连,读到新 cfg->enabled/host/token 自动生效 */
}

/* 保存为 JSON(与参照项目 ha_config.json 同构) */
void ic_cfg_save(void)
{
    ic_cfg_dir_ensure();
    char path[160];
    const char * p = IC_HA_CFG_PATH_DEV;
    snprintf(path, sizeof(path), "%s", p);
    FILE * f = fopen(path, "w");
    if (!f) return;
    fprintf(f, "{\"host\":\"%s\",\"port\":%d,\"token\":\"%s\",\"enabled\":%d}\n",
            s_cfg.host, s_cfg.port, s_cfg.token, s_cfg.enabled ? 1 : 0);
    fclose(f);
}

/* 极简 JSON 键取值(够读我们这个自产文件) */
/* 极简 JSON 取值:**容忍冒号后的空白**。
 * 2026-09-19 用户报「温度湿度的关联没有生效」:控制台保存走 JSON.stringify,写出的是
 * `"temp_entity": "sensor.xxx"`(冒号后有空格),而老实现只认 `"temp_entity":"` ——
 * 绑定串被静默丢弃(值回落子串搜索,于是"室内温度"显示成主板温度 46°)。
 * 现在 key 精确匹配后跳空白再吃 ':',两种写法都能读(设备自身写出的紧凑格式不受影响)。 */
static void json_get_str(const char * buf, const char * key, char * out, int cap)
{
    out[0] = 0;
    char pat[64]; snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char * p = strstr(buf, pat);
    if (!p) return;
    p += strlen(pat);
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p != ':') return;
    p++;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p != '"') return;
    p++;
    int n = 0;
    while (*p && *p != '"' && n < cap - 1) out[n++] = *p++;
    out[n] = 0;
}
static int json_get_int(const char * buf, const char * key, int dflt)
{
    char pat[64]; snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char * p = strstr(buf, pat);
    if (!p) return dflt;
    p += strlen(pat);
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p != ':') return dflt;
    return atoi(p + 1);                  /* atoi 自己跳过空白 */
}

/* ---------- 工程配置(本机编码 + 平台/管理机/物业中心,工程屏 999999) ---------- */
static ic_eng_cfg_t s_eng;

const ic_eng_cfg_t * ic_cfg_eng(void) { return &s_eng; }

void ic_cfg_eng_set(const ic_eng_cfg_t * c)
{
    memcpy(&s_eng, c, sizeof(s_eng));
    s_eng.code[sizeof(s_eng.code) - 1]     = 0;
    s_eng.platform[sizeof(s_eng.platform) - 1] = 0;
    s_eng.mgmt[sizeof(s_eng.mgmt) - 1]     = 0;
    s_eng.estate[sizeof(s_eng.estate) - 1] = 0;

    ic_cfg_dir_ensure();
    FILE * f = fopen(IC_ENG_CFG_PATH_DEV, "w");
    if (!f) return;
    fprintf(f, "{\"code\":\"%s\",\"platform\":\"%s\",\"mgmt\":\"%s\",\"estate\":\"%s\"}\n",
            s_eng.code, s_eng.platform, s_eng.mgmt, s_eng.estate);
    fclose(f);
}

static void ic_cfg_eng_load(void)
{
    int fd = open(IC_ENG_CFG_PATH_DEV, O_RDONLY);
    if (fd < 0) return;
    char buf[300]; int n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return;
    buf[n] = 0;
    json_get_str(buf, "code",     s_eng.code,     sizeof(s_eng.code));
    json_get_str(buf, "platform", s_eng.platform, sizeof(s_eng.platform));
    json_get_str(buf, "mgmt",     s_eng.mgmt,     sizeof(s_eng.mgmt));
    json_get_str(buf, "estate",   s_eng.estate,   sizeof(s_eng.estate));
}

/* ---------- 应用配置(显示/声音/语言/自动息屏) ---------- */
static ic_app_cfg_t s_app = { .lang = 0, .brightness = 80, .ring_vol = 80, .dnd = 0, .auto_off_min = 1, .wifi_auto = 1 };

const ic_app_cfg_t * ic_cfg_app(void) { return &s_app; }

void ic_cfg_app_set(const ic_app_cfg_t * c)
{
    memcpy(&s_app, c, sizeof(s_app));
    if (s_app.brightness < 0)   s_app.brightness = 0;
    if (s_app.brightness > 100) s_app.brightness = 100;
    if (s_app.ring_vol < 0)     s_app.ring_vol = 0;
    if (s_app.ring_vol > 100)   s_app.ring_vol = 100;
    if (s_app.auto_off_min < 0) s_app.auto_off_min = 0;
    if (s_app.auto_off_min > 240) s_app.auto_off_min = 240;
    s_app.lang = c->lang ? 1 : 0;
    s_app.dnd  = c->dnd  ? 1 : 0;
    s_app.wifi_auto = c->wifi_auto ? 1 : 0;

    ic_cfg_dir_ensure();
    FILE * f = fopen(IC_APP_CFG_PATH_DEV, "w");
    if (f) {
        fprintf(f, "{\"lang\":%d,\"brightness\":%d,\"ring_vol\":%d,\"dnd\":%d,\"auto_off_min\":%d,\"wifi_auto\":%d}\n",
                s_app.lang, s_app.brightness, s_app.ring_vol, s_app.dnd, s_app.auto_off_min, s_app.wifi_auto);
        fclose(f);
    }
}

/* ---------- 首页状态栏配置(web 编排:展示项 + 环境项绑 HA 实体) ---------- */
static ic_stbar_cfg_t s_stbar = {
    .show_wifi = 1, .show_eth = 1, .show_bell = 1, .show_ha = 1,
    .temp = {1, ""}, .hum = {1, ""}, .pm25 = {1, ""}, .hcho = {1, ""},
};
static void stbar_env_to_json(char * out, size_t cap, const char * tag, const ic_stbar_env_t * e)
{
    snprintf(out, cap, "\"%s_en\":%d,\"%s_entity\":\"%s\"", tag, e->en ? 1 : 0, tag, e->entity_id);
}
static void stbar_json_to_env(const char * buf, const char * tag, ic_stbar_env_t * e)
{
    char key[2][24];
    snprintf(key[0], sizeof key[0], "%s_en", tag);
    e->en = json_get_int(buf, key[0], 1) ? 1 : 0;
    snprintf(key[1], sizeof key[1], "%s_entity", tag);
    json_get_str(buf, key[1], e->entity_id, sizeof(e->entity_id));
    if (e->entity_id[0]) e->en = 1;            /* 绑定了实体 → 项必展示 */
}

const ic_stbar_cfg_t * ic_cfg_stbar(void) { return &s_stbar; }

void ic_cfg_stbar_set(const ic_stbar_cfg_t * c)
{
    memcpy(&s_stbar, c, sizeof(s_stbar));
    /* 钳位布尔 */
    s_stbar.show_wifi = s_stbar.show_wifi ? 1 : 0;
    s_stbar.show_eth  = s_stbar.show_eth  ? 1 : 0;
    s_stbar.show_bell = s_stbar.show_bell ? 1 : 0;
    s_stbar.show_ha   = s_stbar.show_ha   ? 1 : 0;
    /* 四路环境项:抵 NULL 终结符;entity_id 越限截断 */
    ic_stbar_env_t * es[4] = { &s_stbar.temp, &s_stbar.hum, &s_stbar.pm25, &s_stbar.hcho };
    for (int i = 0; i < 4; i++) {
        es[i]->entity_id[sizeof(es[i]->entity_id) - 1] = 0;
        es[i]->en = es[i]->en ? 1 : 0;
        if (es[i]->entity_id[0]) es[i]->en = 1;
    }

    ic_cfg_dir_ensure();
    FILE * f = fopen(IC_STBAR_CFG_PATH_DEV, "w");
    if (!f) return;
    char j[4][256];
    stbar_env_to_json(j[0], sizeof j[0], "temp", &s_stbar.temp);
    stbar_env_to_json(j[1], sizeof j[1], "hum",  &s_stbar.hum);
    stbar_env_to_json(j[2], sizeof j[2], "pm25", &s_stbar.pm25);
    stbar_env_to_json(j[3], sizeof j[3], "hcho", &s_stbar.hcho);
    fprintf(f, "{\"show_wifi\":%d,\"show_eth\":%d,\"show_bell\":%d,\"show_ha\":%d,%s,%s,%s,%s}\n",
            s_stbar.show_wifi, s_stbar.show_eth, s_stbar.show_bell, s_stbar.show_ha,
            j[0], j[1], j[2], j[3]);
    fclose(f);
}

/* 序列化当前状态栏配置为 JSON(供 web GET /api/statusbar / 前端回填)。
 * 无文件或文件为空时,web 用本函数补默认;与 ic_cfg_stbar_set 落盘格式一致。 */
void ic_cfg_stbar_serialize(char * out, size_t cap)
{
    char j[4][256];
    stbar_env_to_json(j[0], sizeof j[0], "temp", &s_stbar.temp);
    stbar_env_to_json(j[1], sizeof j[1], "hum",  &s_stbar.hum);
    stbar_env_to_json(j[2], sizeof j[2], "pm25", &s_stbar.pm25);
    stbar_env_to_json(j[3], sizeof j[3], "hcho", &s_stbar.hcho);
    snprintf(out, cap, "{\"show_wifi\":%d,\"show_eth\":%d,\"show_bell\":%d,\"show_ha\":%d,%s,%s,%s,%s}",
            s_stbar.show_wifi, s_stbar.show_eth, s_stbar.show_bell, s_stbar.show_ha,
            j[0], j[1], j[2], j[3]);
}

/* ---------- 黑名单(逗号分隔号码) ---------- */
/* /etc/config/intercom/blacklist,空文件或行分隔均可。读取时按逗号/换行切分。 */
#define IC_BL_PATH IC_CFG_DIR "/blacklist"

static int bl_file_read(char * out, int cap)
{
    int fd = open(IC_BL_PATH, O_RDONLY);
    if (fd < 0) { out[0] = 0; return 0; }
    int n = read(fd, out, cap - 1);
    close(fd);
    if (n <= 0) { out[0] = 0; return 0; }
    out[n] = 0;
    return n;
}
static void bl_file_write(const char * joined)
{
    ic_cfg_dir_ensure();
    FILE * f = fopen(IC_BL_PATH, "w");
    if (f) { fprintf(f, "%s", joined); fclose(f); }
}

static int num_in(const char * bl, const char * num)
{
    if (!num || !*num || !bl) return 0;
    int nl = (int)strlen(num);
    /* 按逗号/换行切分词条精确匹配 */
    const char * p = bl;
    while (*p) {
        while (*p == ',' || *p == '\n' || *p == ' ' || *p == '\r') p++;
        if (!*p) break;
        const char * s = p;
        while (*p && *p != ',' && *p != '\n' && *p != '\r' && *p != ' ') p++;
        int len = (int)(p - s);
        if (len == nl && strncmp(s, num, nl) == 0) return 1;
    }
    return 0;
}

static int bl_count_work(const char * bl)
{
    int c = 0; const char * p = bl;
    while (*p) {
        while (*p == ',' || *p == '\n' || *p == '\r' || *p == ' ') p++;
        if (!*p) break;
        c++;
        while (*p && *p != ',' && *p != '\n' && *p != '\r' && *p != ' ') p++;
    }
    return c;
}

int ic_bl_is_blocked(const char * num) { char b[600]; bl_file_read(b, sizeof(b)); return num_in(b, num); }

int ic_bl_count(void) { char b[600]; bl_file_read(b, sizeof(b)); return bl_count_work(b); }

int ic_bl_add(const char * num)
{
    if (!num || !*num) return 0;
    char b[600]; bl_file_read(b, sizeof(b));
    if (num_in(b, num)) return 1;   /* 已存在 */
    char out[600];
    if (b[0]) snprintf(out, sizeof(out), "%s,%s", b, num);
    else      snprintf(out, sizeof(out), "%s", num);
    bl_file_write(out);
    return 1;
}

int ic_bl_del(const char * num)
{
    if (!num || !*num) return 0;
    char b[600]; bl_file_read(b, sizeof(b));
    char out[600]; out[0] = 0; int n = 0;
    const char * p = b; int first = 1;
    while (*p) {
        while (*p == ',' || *p == '\n' || *p == '\r' || *p == ' ') p++;
        if (!*p) break;
        const char * s = p;
        while (*p && *p != ',' && *p != '\n' && *p != '\r' && *p != ' ') p++;
        int len = (int)(p - s);
        if (len == (int)strlen(num) && strncmp(s, num, len) == 0) continue; /* 跳过 */
        if (!first) { if (n < (int)sizeof(out) - 1) out[n++] = ','; }
        first = 0;
        if (n + len < (int)sizeof(out) - 1) { memcpy(out + n, s, len); n += len; }
    }
    out[n] = 0;
    bl_file_write(out);
    return 1;
}

int ic_bl_get_all(char * out, int cap)
{
    char b[600]; bl_file_read(b, sizeof(b));
    snprintf(out, cap, "%s", b);
    return 0;
}

/* ---------- 监控门禁列表(门口机号码,持久化 cameras.json) ---------- */
static ic_cam_cfg_t s_cam;

const ic_cam_cfg_t * ic_cfg_cam(void) { return &s_cam; }
int ic_cfg_cam_count(void) { return s_cam.count; }

/* 号码规范化:去掉 "num:" 前缀,只留数字+连字符。写入 out。 */
static void cam_num_norm(const char * in, char * out, int cap)
{
    const char * p = in;
    if (!strncmp(p, "num:", 4)) p += 4;
    int k = 0;
    while (*p && k < cap - 1) {
        char c = *p;
        if ((c >= '0' && c <= '9') || c == '-') out[k++] = c;
        p++;
    }
    out[k] = 0;
}

static void cam_file_write(void)
{
    ic_cfg_dir_ensure();
    FILE * f = fopen(IC_CAM_CFG_PATH_DEV, "w");
    if (!f) return;
    fprintf(f, "{\"doors\":[");
    for (int i = 0; i < s_cam.count; i++)
        fprintf(f, "%s{\"num\":\"%s\",\"name\":\"%s\",\"ip\":\"%s\",\"from\":\"%s\"}",
                i ? "," : "", s_cam.door[i].num, s_cam.door[i].name, s_cam.door[i].ip,
                s_cam.door[i].from);
    fprintf(f, "]}\n");
    fclose(f);
}

/* 从 JSON 对象片段里取 "key":"value"(strstr 宽松解析,同旧实现风格)。
 * end 之前才算(限定在同一对象内,不串到下一个条目)。返回 1=取到,0=没有。 */
static int cam_json_str(const char * obj, const char * end, const char * key,
                        char * out, int cap)
{
    out[0] = 0;
    char pat[24];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char * k = strstr(obj, pat);
    if (!k || (end && k >= end)) return 0;
    const char * colon = strchr(k, ':');
    if (!colon || (end && colon >= end)) return 0;
    const char * q1 = strchr(colon, '"');
    if (!q1 || (end && q1 >= end)) return 0;
    q1++;
    const char * q2 = strchr(q1, '"');
    if (!q2 || (end && q2 >= end)) return 0;
    int len = (int)(q2 - q1);
    if (len >= cap) len = cap - 1;
    memcpy(out, q1, (size_t)len);
    out[len] = 0;
    return 1;
}

static void cam_file_read(void)
{
    int fd = open(IC_CAM_CFG_PATH_DEV, O_RDONLY);
    if (fd < 0) { s_cam.count = 0; return; }
    char buf[8192]; int n = read(fd, buf, sizeof(buf) - 1);  /* 34 门禁 ≈2KB+,2048 会截断 */
    close(fd);
    s_cam.count = 0;
    if (n <= 0) return;
    buf[n] = 0;

    /* 新格式 {"doors":[{"num":"..","name":"..","ip":".."},...]} */
    const char * p = strstr(buf, "\"doors\"");
    if (p) {
        p = strchr(p, '[');
        if (!p) return;
        p++;
        while (s_cam.count < IC_CAM_MAX) {
            /* 找 "num":"..." */
            const char * kn = strstr(p, "\"num\"");
            if (!kn) break;
            /* 本对象范围:到下一个条目的 "num" 之前(name/ip 解析不串行) */
            const char * nx = strstr(kn + 5, "\"num\"");
            const char * end = nx ? nx : kn + 300;
            char num[IC_CAM_NUM_LEN], name[IC_CAM_NAME_LEN], ip[IC_CAM_IP_LEN];
            char from[IC_CAM_FROM_LEN];
            if (!cam_json_str(kn, end, "num", num, sizeof(num))) break;
            cam_json_str(kn, end, "name", name, sizeof(name));
            cam_json_str(kn, end, "ip", ip, sizeof(ip));
            cam_json_str(kn, end, "from", from, sizeof(from));
            snprintf(s_cam.door[s_cam.count].num, IC_CAM_NUM_LEN, "%s", num);
            snprintf(s_cam.door[s_cam.count].name, IC_CAM_NAME_LEN, "%s", name);
            snprintf(s_cam.door[s_cam.count].ip, IC_CAM_IP_LEN, "%s", ip);
            snprintf(s_cam.door[s_cam.count].from, IC_CAM_FROM_LEN, "%s", from);
            s_cam.count++;
            if (!nx) break;
            p = nx;
        }
        return;
    }

    /* 旧格式 {"cameras":["num:0006-0001","0006-0002",...]} → 迁移(去 num: 前缀) */
    p = strstr(buf, "\"cameras\"");
    if (!p) return;
    p = strchr(p, '[');
    if (!p) return;
    p++;
    while (s_cam.count < IC_CAM_MAX) {
        while (*p && *p != '"') p++;
        if (*p != '"') break;
        p++;
        int k = 0;
        char raw[IC_CAM_NAME_LEN];
        while (*p && *p != '"' && k < (int)sizeof(raw) - 1)
            raw[k++] = *p++;
        raw[k] = 0;
        if (k == 0) break;
        /* 只迁门口机(num: 或纯号码);rtsp/http/camera 旧条目丢弃(本设备无摄像头) */
        if (!strncmp(raw, "num:", 4) ||
            (raw[0] >= '0' && raw[0] <= '9')) {
            cam_num_norm(raw, s_cam.door[s_cam.count].num, IC_CAM_NUM_LEN);
            s_cam.door[s_cam.count].name[0] = 0;
            s_cam.door[s_cam.count].ip[0] = 0;
            if (s_cam.door[s_cam.count].num[0]) s_cam.count++;
        }
        p++;
        while (*p && *p != ',' && *p != ']') p++;
        if (*p == ']') break;
        if (*p == ',') p++;
    }
    if (s_cam.count > 0) cam_file_write();   /* 迁移后落盘为新格式 */
}

/* 门禁 IP → ic_addr 静态解析表:监控/解锁里所有 ic_addr_ip(num) 直接命中,
 * 不用等发现。ip 为空的条目不动(留给发现)。 */
static void cam_addr_set(const char * num, const char * ip)
{
    if (!ip || !ip[0]) return;
    struct in_addr ia;
    if (inet_aton(ip, &ia))
        ic_addr_set(num, ntohl(ia.s_addr), IC_ADDR_SRC_STATIC);
}

void ic_cfg_cam_addr_apply(void)
{
    for (int i = 0; i < s_cam.count; i++)
        cam_addr_set(s_cam.door[i].num, s_cam.door[i].ip);
}

int ic_cfg_cam_add(const char * num, const char * name, const char * ip, const char * from)
{
    if (!num || !*num) return 0;
    char nn[IC_CAM_NUM_LEN];
    cam_num_norm(num, nn, sizeof(nn));
    if (!nn[0]) return 0;

    /* ip 参数:NULL=不动/留空;""=清空;其余须是合法点分 IP(非法整体拒绝) */
    char ipn[IC_CAM_IP_LEN] = "";
    int ip_touch = (ip != NULL);
    if (ip_touch && ip[0]) {
        struct in_addr ia;
        if (!inet_aton(ip, &ia)) return 0;
        snprintf(ipn, sizeof(ipn), "%s", inet_ntoa(ia));
    }
    /* from 参数:NULL=不动/留空;""=清空;其余须形如 NNNN-NNNN(非法整体拒绝) */
    char frn[IC_CAM_FROM_LEN] = "";
    int from_touch = (from != NULL);
    if (from_touch && from[0]) {
        if (!(strlen(from) >= 9 && from[4] == '-' &&
              from[0] >= '0' && from[0] <= '9' && from[1] >= '0' && from[1] <= '9' &&
              from[2] >= '0' && from[2] <= '9' && from[3] >= '0' && from[3] <= '9'))
            return 0;
        snprintf(frn, sizeof(frn), "%s", from);
    }

    for (int i = 0; i < s_cam.count; i++) {
        if (strcmp(s_cam.door[i].num, nn) != 0) continue;
        /* 已存在 → 更新(name 空/NULL 不动;ip/from 按上面规则) */
        if (name && *name)
            snprintf(s_cam.door[i].name, IC_CAM_NAME_LEN, "%s", name);
        if (ip_touch) {
            snprintf(s_cam.door[i].ip, IC_CAM_IP_LEN, "%s", ipn);
            cam_addr_set(nn, ipn);
        }
        if (from_touch)
            snprintf(s_cam.door[i].from, IC_CAM_FROM_LEN, "%s", frn);
        cam_file_write();
        return 1;
    }
    if (s_cam.count >= IC_CAM_MAX) return 0;
    /* 新增且没填 IP → 按编号自动识别(6789 明文发现,无需 GroupId;
     * 失败留空,监控/解锁时会再试 ic_addr_resolve_now) */
    if (!ipn[0]) {
        unsigned int dip = ic_addr_discover_plain(nn, 900);
        if (dip) {
            struct in_addr ia; ia.s_addr = htonl(dip);
            snprintf(ipn, sizeof(ipn), "%s", inet_ntoa(ia));
            printf("[cfg] 门禁 %s 按编号自动识别 IP=%s\n", nn, ipn);
        }
    }
    snprintf(s_cam.door[s_cam.count].num, IC_CAM_NUM_LEN, "%s", nn);
    if (name && *name)
        snprintf(s_cam.door[s_cam.count].name, IC_CAM_NAME_LEN, "%s", name);
    else
        s_cam.door[s_cam.count].name[0] = 0;
    snprintf(s_cam.door[s_cam.count].ip, IC_CAM_IP_LEN, "%s", ipn);
    snprintf(s_cam.door[s_cam.count].from, IC_CAM_FROM_LEN, "%s", frn);
    cam_addr_set(nn, ipn);
    s_cam.count++;
    cam_file_write();
    return 1;
}

/* 取某门禁当前保存的 IP(未配置回 "");供添加后回读"自动识别"结果。返回 0 找到/-1 无。 */
int ic_cfg_cam_ip_of(const char * num, char * out, int cap)
{
    if (!num || !*num || !out || cap <= 0) return -1;
    char nn[IC_CAM_NUM_LEN];
    cam_num_norm(num, nn, sizeof(nn));
    for (int i = 0; i < s_cam.count; i++)
        if (strcmp(s_cam.door[i].num, nn) == 0) {
            snprintf(out, cap, "%s", s_cam.door[i].ip);
            return 0;
        }
    return -1;
}

/* 取某门禁配置的发起者(From)号码(未配置回 "");SDP 起会话按它选 From。返回 0 找到/-1 无。 */
int ic_cfg_cam_from_of(const char * num, char * out, int cap)
{
    if (!num || !*num || !out || cap <= 0) return -1;
    char nn[IC_CAM_NUM_LEN];
    cam_num_norm(num, nn, sizeof(nn));
    for (int i = 0; i < s_cam.count; i++)
        if (strcmp(s_cam.door[i].num, nn) == 0) {
            snprintf(out, cap, "%s", s_cam.door[i].from);
            return 0;
        }
    return -1;
}

int ic_cfg_cam_del(const char * num)
{
    if (!num || !*num) return 0;
    char nn[IC_CAM_NUM_LEN];
    cam_num_norm(num, nn, sizeof(nn));
    for (int i = 0; i < s_cam.count; i++) {
        if (strcmp(s_cam.door[i].num, nn) == 0) {
            for (int j = i; j < s_cam.count - 1; j++)
                s_cam.door[j] = s_cam.door[j + 1];
            s_cam.count--;
            cam_file_write();
            return 1;
        }
    }
    return 0;
}

int ic_cfg_cam_get(int i, char * num_out, int num_cap,
                   char * name_out, int name_cap, char * ip_out, int ip_cap)
{
    if (i < 0 || i >= s_cam.count) return -1;
    if (num_out && num_cap > 0)  snprintf(num_out, (size_t)num_cap, "%s", s_cam.door[i].num);
    if (name_out && name_cap > 0) snprintf(name_out, (size_t)name_cap, "%s", s_cam.door[i].name);
    if (ip_out && ip_cap > 0)    snprintf(ip_out, (size_t)ip_cap, "%s", s_cam.door[i].ip);
    return 0;
}

void ic_cfg_load(void)
{
    ic_cfg_dir_ensure();   /* 首次上电建目录,后续各模块写配置即用 */
    cam_file_read();   /* 监控镜头列表(必须在 ic_main 装配前) */

    char path[160];
    snprintf(path, sizeof(path), "%s", IC_HA_CFG_PATH_DEV);
    int fd = open(path, O_RDONLY);
    if (fd < 0) return;
    char buf[600]; int n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return;
    buf[n] = 0;
    json_get_str(buf, "host", s_cfg.host, sizeof(s_cfg.host));
    json_get_str(buf, "token", s_cfg.token, sizeof(s_cfg.token));
    s_cfg.port   = json_get_int(buf, "port", 8123);
    s_cfg.enabled= json_get_int(buf, "enabled", 0) ? 1 : 0;

    ic_cfg_eng_load();   /* 工程地址(平台/管理机/物业中心) */

    /* 首页状态栏配置 statusbar.json */
    int fds = open(IC_STBAR_CFG_PATH_DEV, O_RDONLY);
    if (fds >= 0) {
        char bs[900]; int ms = read(fds, bs, sizeof(bs) - 1);
        close(fds);
        if (ms > 0) {
            bs[ms] = 0;
            s_stbar.show_wifi = json_get_int(bs, "show_wifi", 1) ? 1 : 0;
            s_stbar.show_eth  = json_get_int(bs, "show_eth",  1) ? 1 : 0;
            s_stbar.show_bell = json_get_int(bs, "show_bell", 1) ? 1 : 0;
            s_stbar.show_ha   = json_get_int(bs, "show_ha",   1) ? 1 : 0;
            stbar_json_to_env(bs, "temp", &s_stbar.temp);
            stbar_json_to_env(bs, "hum",  &s_stbar.hum);
            stbar_json_to_env(bs, "pm25", &s_stbar.pm25);
            stbar_json_to_env(bs, "hcho", &s_stbar.hcho);
        }
    }

    /* 应用配置 app.json */
    int fd2 = open(IC_APP_CFG_PATH_DEV, O_RDONLY);
    if (fd2 >= 0) {
        char b2[300]; int m = read(fd2, b2, sizeof(b2) - 1);
        close(fd2);
        if (m > 0) {
            b2[m] = 0;
            s_app.lang       = json_get_int(b2, "lang", 0) ? 1 : 0;
            s_app.brightness = json_get_int(b2, "brightness", 80);
            s_app.ring_vol   = json_get_int(b2, "ring_vol", 80);
            s_app.dnd        = json_get_int(b2, "dnd", 0) ? 1 : 0;
            s_app.auto_off_min = json_get_int(b2, "auto_off_min", 0);
            s_app.wifi_auto  = json_get_int(b2, "wifi_auto", 1) ? 1 : 0;
            if (s_app.brightness > 100)   s_app.brightness = 100;
            if (s_app.ring_vol > 100)     s_app.ring_vol = 100;
            if (s_app.auto_off_min < 0)   s_app.auto_off_min = 0;
            if (s_app.auto_off_min > 240) s_app.auto_off_min = 240;
            ic_screen_set_backlight_duty(s_app.brightness);
        }
    }
}