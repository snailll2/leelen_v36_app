#include "ic_home_layout.h"
#include "ic_config.h"   /* IC_CFG_DIR, ic_cfg_dir_ensure */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

/* =========================================================
 *  极简扁平 JSON 工具(仿 ic_cards.c —— ic_config 的 json_get_*
 *  是 static,这里本地再造一份,保持模块自洽)。
 *  只处理本项目生成的受控 JSON:单层对象、引号字符串、整数数字。
 *  透传:无需全量 JSON 解析,只需找到配平的 { } / [ ] 区间。
 * ========================================================= */
static const char * sk(const char * p){ if(!p) return NULL; while(*p==' '||*p=='\t'||*p=='\r'||*p=='\n')p++; return p; }

/* 在文本里按 key 定位到 ":" 之后(值起点);未命中返回 NULL。
 * 2026-09-13 修复"布局永不生效"根因:必须搜带引号的 "key" 再跳过闭引号找 ':'。
 * 旧版搜裸 key:JSON 里 key 后是闭引号 '"' 而非 ':' → 永远失配 → screens 找不到
 * → screen_count=0 → 永远回落默认布局(且裸搜还会误中 "grid" 里的 "id" 之类子串)。
 * 带引号精确匹配同时解决 "col"/"cols"、"row"/"rows"、"id"/"entity_id" 子串碰撞。 */
static const char * find_key(const char * obj, const char * key)
{
    if (!obj || !key) return NULL;
    size_t kl = strlen(key);
    char pat[64];
    if (kl + 3 > sizeof pat) return NULL;
    pat[0] = '"'; memcpy(pat + 1, key, kl); pat[kl + 1] = '"'; pat[kl + 2] = '\0';
    /* 2026-09-18:查找范围限定在本对象 {} 内 —— 之前不限界,若本对象
     * 没有该键会一路扫到下一组件的同名键(如 weather 组件无 entity_id
     * 误取下一个 light 的 entity_id,天气磁贴被绑到灯)。 */
    int depth = 0, in_str = 0;
    const char * end = obj;
    for (const char * q = obj; *q; q++) {
        char ch = *q;
        if (in_str) {
            if (ch == '\\') { q++; continue; }
            if (ch == '"') in_str = 0;
            continue;
        }
        if (ch == '"') { in_str = 1; continue; }
        if (ch == '{') depth++;
        else if (ch == '}') {
            if (--depth == 0) { end = q; break; }
        }
    }
    const char * p = obj;
    while ((p = strstr(p, pat)) && p < end) {
        const char * c = sk(p + kl + 2);
        if (*c == ':') return c + 1;
        p += kl + 2;
    }
    return NULL;
}

/* \uXXXX 的 4 位十六进制 → 码点;非法返回 -1。 */
static long hex4(const char * s)
{
    long v = 0;
    for (int i = 0; i < 4; i++) {
        char c = s[i];
        if (!c) return -1;
        v <<= 4;
        if (c >= '0' && c <= '9')      v += c - '0';
        else if (c >= 'a' && c <= 'f') v += c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') v += c - 'A' + 10;
        else return -1;
    }
    return v;
}

/* 码点 → UTF-8(1..3 字节,BMP;代理对不做合成,单独按码点编码)。返回写入字节数。 */
static int utf8_put(char * d, size_t room, long cp)
{
    if (cp < 0x80) {
        if (room < 1) return 0;
        d[0] = (char)cp; return 1;
    } else if (cp < 0x800) {
        if (room < 2) return 0;
        d[0] = (char)(0xC0 | (cp >> 6));
        d[1] = (char)(0x80 | (cp & 0x3F)); return 2;
    } else {
        if (room < 3) return 0;
        d[0] = (char)(0xE0 | (cp >> 12));
        d[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        d[2] = (char)(0x80 | (cp & 0x3F)); return 3;
    }
}

/* 读 JSON 字符串 "..." 到 dst。返回 1 命中。
 * 2026-09-13:支持转义解码 —— web 编辑器 JSON.stringify 把中文输出成 \uXXXX,
 * 旧版原样拷贝 → 组件名渲染成 "对讲" 乱码。 */
static int jget_str(const char * obj, const char * key, char * dst, size_t cap)
{
    if (!dst || cap == 0) return 0;
    dst[0] = '\0';
    const char * v = find_key(obj, key);
    if (!v) return 0;
    v = sk(v);
    if (*v != '"') {
        /* 2026-09-18:裸值回落。旧版只认引号串 → "state":123 或 "state":null
         * 一律取空(WS 日志 `->` 后全空,小米路由 upload_total sensor / 离线
         * device_tracker 均如此)。数字/布尔取原样到分隔符;null 语义=无值。 */
        if (v[0] == 'n' && v[1] == 'u' && v[2] == 'l' && v[3] == 'l' && (v[4] == ',' || v[4] == '}' || v[4] == ']' || !v[4]))
            return 0;
        if (*v == '{' || *v == '[') return 0;   /* 嵌套对象/数组不拍平 */
        size_t n = 0;
        while (*v && *v != ',' && *v != '}' && *v != ']' &&
               *v != ' ' && *v != '\t' && *v != '\r' && *v != '\n') {
            if (n + 1 >= cap) break;
            dst[n++] = *v++;
        }
        dst[n] = '\0';
        return (n > 0);
    }
    v++;
    size_t n = 0;
    while (*v && *v != '"') {
        if (*v == '\\' && v[1]) {
            v++;
            char e = *v++;
            if (e == 'u') {
                long cp = hex4(v);
                if (cp >= 0) {
                    int w = utf8_put(dst + n, cap - 1 - n, cp);
                    if (!w) break;
                    n += (size_t)w;
                    v += 4;
                    continue;
                }
                /* 非法 \u:按字面输出 */
                if (n + 2 >= cap) break;
                dst[n++] = '\\'; dst[n++] = 'u';
                continue;
            }
            char oc;
            switch (e) {
            case 'n': oc = '\n'; break;
            case 't': oc = '\t'; break;
            case 'r': oc = '\r'; break;
            case 'b': oc = '\b'; break;
            case 'f': oc = '\f'; break;
            default:  oc = e;    break;   /* \" \\ \/ 等原样 */
            }
            if (n + 1 >= cap) break;
            dst[n++] = oc;
            continue;
        }
        if (n + 1 >= cap) break;
        dst[n++] = *v++;
    }
    dst[n] = '\0';
    return 1;
}

/* 读数字。允许 JSON 数字或 "十进制/0x 十六进制"字符串。 */
static int jget_int(const char * obj, const char * key)
{
    const char * v = find_key(obj, key);
    if (!v) return 0;
    v = sk(v);
    if (*v == '"') v++;
    return (int)strtol(v, NULL, 0);
}

/* 读布尔。S1E 编辑器输出 enabled:true/false(布尔),旧格式为 1/0;
 * 用 strtol 会把 "true" 当 0 → 所有组件被禁用(空白首页)。这里识别 t/f 字面量。 */
static int jget_bool(const char * obj, const char * key, int dflt)
{
    const char * v = find_key(obj, key);
    if (!v) return dflt;
    v = sk(v);
    if (*v == '"') v++;               /* 容错带引号的 "true" */
    if (*v == 't' || *v == 'T') return 1;
    if (*v == 'f' || *v == 'F') return 0;
    return (int)strtol(v, NULL, 0) != 0;
}

/* 从 p('{' 或 '[')起跳到配平的 '}' / ']' 后一位;引号内容忽略括号。 */
static const char * skip_to(const char * p, char open, char close)
{
    if (!p) return NULL;
    int dep = 0, inq = 0; char q = 0;
    for (const char * c = p; *c; c++) {
        if (inq) { if (*c == '\\'){ c++; continue; } if (*c == q){ inq = 0; } continue; }
        if (*c == '"' || *c == '\'') { inq = 1; q = *c; continue; }
        if (*c == open) dep++;
        else if (*c == close) { dep--; if (dep <= 0) return c + 1; }
    }
    return NULL;
}

/* "#38BDF8" / "0x38BDF8" / 十进制 → ARGB;无法解析返回 0(默认)。 */
static uint32_t parse_color(const char * s)
{
    if (!s || !*s) return 0;
    if (*s == '#') return (uint32_t)strtoul(s + 1, NULL, 16);
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
        return (uint32_t)strtoul(s + 2, NULL, 16);
    return (uint32_t)strtoul(s, NULL, 0);
}

/* 取组件对象里 options 子对象的文本区间(配平到 '}')。找不到 → NULL。 */
static const char * comp_opt_obj(const char * comp_obj, char * buf, size_t cap)
{
    const char * o = find_key(comp_obj, "options");
    if (!o) return NULL;
    o = sk(o);
    if (*o != '{') return NULL;
    /* 只读到配平 '}' 范围内,避免跨到下一个键(直接在整个对象里查也行,
       find_key 会在未来组件里误命中同名 key —— 所以限制在 options 区间内)。 */
    const char * end = skip_to(o, '{', '}');
    size_t ln = end ? (size_t)(end - o) : strnlen(o, cap > 64 ? 200 : 64);
    if (ln > cap - 1) ln = cap - 1;
    memcpy(buf, o, ln); buf[ln] = '\0';
    return buf;
}

/* 读 options 里某个 #hex 色字段。 */
static uint32_t comp_opt_color(const char * comp_obj, const char * opt_key)
{
    char buf[256];
    if (!comp_opt_obj(comp_obj, buf, sizeof buf)) return 0;
    char tmp[32];
    if (jget_str(buf, opt_key, tmp, sizeof tmp)) return parse_color(tmp);
    return 0;
}

/* 读 options 里某个整数/布尔字段。 */
static int comp_opt_int(const char * comp_obj, const char * opt_key, int dflt)
{
    char buf[256];
    if (!comp_opt_obj(comp_obj, buf, sizeof buf)) return dflt;
    return jget_bool(buf, opt_key, dflt);
}

/* 读 options 里的字符串字段(如 bg_image 主题 PNG key)。 */
static int comp_opt_str(const char * comp_obj, const char * opt_key, char * dst, size_t cap)
{
    char buf[256];
    if (!comp_opt_obj(comp_obj, buf, sizeof buf)) return 0;
    return jget_str(buf, opt_key, dst, cap);
}

/* 解析一个 "components":[ {...},... ] 数组(文本定位到 '[' 起)。 */
static int parse_comps(const char * arr, ic_home_comp_t * comps, int max)
{
    int cnt = 0;
    if (!arr) return 0;
    arr = sk(arr);
    if (*arr != '[') return 0;
    const char * p = arr + 1;
    while (cnt < max) {
        p = sk(p);
        if (!p || !*p || *p == ']') break;
        if (*p == '{') {
            ic_home_comp_t * c = &comps[cnt];
            jget_str(p, "id",    c->id,    sizeof c->id);
            jget_str(p, "type",  c->type,  sizeof c->type);
            jget_str(p, "style", c->style, sizeof c->style);
            jget_str(p, "name",  c->label, sizeof c->label);   /* S1E 显示名 = name */
            jget_str(p, "icon",  c->icon,  sizeof c->icon);
            jget_str(p, "target",c->target,sizeof c->target);
            jget_str(p, "entity_id", c->entity_id, sizeof c->entity_id);
            c->enabled = jget_bool(p, "enabled", 1);   /* S1E true/false/1/0;缺失视为 true */
            c->color   = comp_opt_color(p, "bg");              /* options.bg → 强调色 */
            /* ---- S1E 内联操作/样式 options ---- */
            c->name_color  = comp_opt_color(p, "name_color");
            c->border      = comp_opt_color(p, "border");
            c->state_border= comp_opt_int(p, "state_border", 0);
            c->show_actions= comp_opt_int(p, "show_actions", 0);
            c->inline_style= comp_opt_int(p, "inline_style", 0);   /* 0详细控制栏|1只保留开关 */
            c->action_mode = comp_opt_int(p, "action_mode", 0);
            c->show_name   = comp_opt_int(p, "show_name", 1);
            comp_opt_str(p, "bg_image", c->bg_image, sizeof c->bg_image);   /* options.bg_image */
            comp_opt_str(p, "city", c->city, sizeof c->city);               /* weather: options.city */
            c->col     = jget_int(p, "col");
            c->row     = jget_int(p, "row");
            c->w       = jget_int(p, "w");  if (c->w < 1) c->w = 1;
            c->h       = jget_int(p, "h");  if (c->h < 1) c->h = 1;
            if (!c->type[0]) snprintf(c->type, sizeof c->type, "entity");
            if (!c->label[0] && c->entity_id[0]) snprintf(c->label, sizeof c->label, "%s", c->entity_id);
            cnt++;
            p = skip_to(p, '{', '}');
        } else p++;
    }
    return cnt;
}

/* ================= 默认布局:单屏 4×2 八功能入口(向后兼容) ================= */
void ic_home_layout_default(ic_home_layout_t * l)
{
    memset(l, 0, sizeof *l);
    l->version = 1;
    l->screen_count = 1;
    l->default_idx  = 0;
    snprintf(l->default_screen_id, sizeof l->default_screen_id, "s1");

    ic_home_screen_t * s = &l->screens[0];
    snprintf(s->id,   sizeof s->id,   "s1");
    snprintf(s->name, sizeof s->name, "主页");
    s->cols = 4; s->rows = 2; s->gap = 12;

    static const char * ids[8]   = { "talk","monitor","elevator","alarm",
                                     "record","settings","ha","unlock" };
    static const char * labs[8]  = { "对讲","监控","梯控","报警",
                                     "记录","设置","智能家居","开锁" };
    static const char * desc[8]  = { "门口机呼叫","实时预览","联动呼叫","防区布防",
                                     "抓拍 · 日志","网络 · 显示","12 设备","一键开门" };
    static const char * icons[8] = { LV_SYMBOL_CALL, LV_SYMBOL_VIDEO, LV_SYMBOL_UP,
                                     LV_SYMBOL_WARNING, LV_SYMBOL_LIST, LV_SYMBOL_SETTINGS,
                                     LV_SYMBOL_HOME, LV_SYMBOL_POWER };
    static const uint32_t clr[8] = { 0x38BDF8,0x2DD4BF,0xA78BFA,0xF87171,
                                     0x34D399,0x38BDF8,0xFBBF24,0xF87171 };
    s->comp_count = 8;
    for (int i = 0; i < 8; i++) {
        ic_home_comp_t * c = &s->comps[i];
        snprintf(c->type, sizeof c->type, "feature");
        c->enabled = 1;
        c->col = i % 4; c->row = i / 4; c->w = 1; c->h = 1;
        c->color = clr[i];
        snprintf(c->id,    sizeof c->id,    "%s", ids[i]);
        snprintf(c->label, sizeof c->label, "%s", labs[i]);
        snprintf(c->des,   sizeof c->des,   "%s", desc[i]);
        snprintf(c->target,sizeof c->target,"%s", ids[i]);
        snprintf(c->icon,  sizeof c->icon,  "%s", icons[i]);
        c->entity_id[0] = '\0';
    }
}

/* ================= 序列化(与磁盘/S1E 同格式,供 save / GET) ================= */
static void comp_write(char * out, size_t cap, const ic_home_comp_t * c, int comma)
{
    int off = 0;
    #define P(...) do { off += snprintf(out + off, (size_t)(cap - (size_t)off), __VA_ARGS__); \
                        if (off >= (int)cap - 2) { off = (int)cap - 2; break; } } while(0)
    int is_entity = !strcmp(c->type, "entity");
    P("\n     {\"id\":\"%s\",\"type\":\"%s\",\"style\":\"%s\",\"enabled\":%d,"
      "\"name\":\"%s\",\"icon\":\"%s\",\"col\":%d,\"row\":%d,\"w\":%d,\"h\":%d",
      c->id, c->type, c->style, c->enabled ? 1 : 0,
      c->label, c->icon, c->col, c->row, c->w, c->h);
    if (is_entity) {
        P(",\"entity_id\":\"%s\"", c->entity_id);
        P(",\"options\":{\"bg\":\"#%06X\"", (unsigned)(c->color & 0xFFFFFF));
        if (c->name_color) P(",\"name_color\":\"#%06X\"", (unsigned)(c->name_color & 0xFFFFFF));
        if (c->border)     P(",\"border\":\"#%06X\"",     (unsigned)(c->border     & 0xFFFFFF));
        if (c->show_actions) P(",\"show_actions\":%d", c->show_actions);
        if (c->inline_style) P(",\"inline_style\":%d", c->inline_style);
        P(",\"action_mode\":%d", c->action_mode);
        P(",\"state_border\":%d,\"show_name\":%d", c->state_border, c->show_name);
        if (c->bg_image[0]) P(",\"bg_image\":\"%s\"", c->bg_image);
        P("}");
    } else {
        P(",\"target\":\"%s\"", c->target[0] ? c->target : "unlock");
        P(",\"options\":{\"bg\":\"#%06X\"", (unsigned)(c->color & 0xFFFFFF));
        if (c->city[0]) P(",\"city\":\"%s\"", c->city);
        P("}");
    }
    P("}%s", comma ? "," : "");
    #undef P
}

int ic_home_layout_serialize(const ic_home_layout_t * l, char * out, size_t cap)
{
    if (!out || cap == 0) return 0;
    int off = 0;
    #define P(...) do { off += snprintf(out + off, (size_t)(cap - (size_t)off), __VA_ARGS__); \
                        if (off >= (int)cap - 2) { off = (int)cap - 2; break; } } while(0)
    char tmp[512];
    P("{\n \"version\":%d,\n \"theme\":\"dark_modern\",\n \"default_screen\":\"%s\",\n \"screens\":[",
      l->version ? l->version : 2,
      l->default_screen_id[0] ? l->default_screen_id : "s1");
    for (int i = 0; i < l->screen_count; i++) {
        const ic_home_screen_t * s = &l->screens[i];
        int dzero = s->gap ? 0 : 1;
        P("\n  {\"id\":\"%s\",\"name\":\"%s\",\"grid\":{\"cols\":%d,\"rows\":%d},\"gap\":%d,"
          "\"background\":\"%s\",\n   \"components\":[",
          s->id, s->name, s->cols, s->rows, dzero ? 12 : s->gap, s->background);
        for (int j = 0; j < s->comp_count; j++) {
            comp_write(tmp, sizeof tmp, &s->comps[j], j + 1 < s->comp_count);
            off += snprintf(out + off, (size_t)(cap - (size_t)off), "%s", tmp);
            if (off >= (int)cap - 2) { off = (int)cap - 2; break; }
        }
        P("%s\n   ]}%s", s->comp_count ? "" : "\n    ", (i + 1 < l->screen_count) ? "," : "");
    }
    P("\n ]\n}\n");
    #undef P
    out[off] = '\0';
    return 1;
}

/* ================= 载入 ================= */
int ic_home_layout_load(ic_home_layout_t * out)
{
    memset(out, 0, sizeof *out);
    out->default_idx = -1;

    FILE * f = fopen(IC_HOME_LAYOUT_PATH_DEV, "r");
    if (!f) { ic_home_layout_default(out); return out->screen_count; }

    fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
    if (sz <= 0 || sz > 65536) { fclose(f); ic_home_layout_default(out); return out->screen_count; }
    char * buf = malloc((size_t)sz + 2);
    if (!buf) { fclose(f); ic_home_layout_default(out); return out->screen_count; }
    size_t rd = fread(buf, 1, (size_t)sz, f);
    buf[rd] = '\0'; fclose(f);

    out->version = jget_int(buf, "version");
    jget_str(buf, "default_screen", out->default_screen_id, sizeof out->default_screen_id);

    const char * arr = find_key(buf, "screens");
    if (arr) {
        arr = sk(arr);
        if (*arr == '[') {
            const char * p = arr + 1;
            while (out->screen_count < IC_HOME_SCREEN_MAX) {
                p = sk(p);
                if (!p || !*p || *p == ']') break;
                if (*p == '{') {
                    ic_home_screen_t * s = &out->screens[out->screen_count];
                    jget_str(p, "id",   s->id,   sizeof s->id);
                    jget_str(p, "name", s->name, sizeof s->name);
                    jget_str(p, "background", s->background, sizeof s->background);
                    /* grid.{cols,rows}:在屏幕对象文本里找 "grid" 子对象 */
                    const char * g = find_key(p, "grid");
                    if (g && *sk(g) == '{') {
                        const char * ge = skip_to(sk(g), '{', '}');
                        char gb[96];
                        size_t gl = ge ? (size_t)(ge - sk(g)) : 80;
                        if (gl > sizeof(gb) - 1) gl = sizeof(gb) - 1;
                        memcpy(gb, sk(g), gl); gb[gl] = '\0';
                        s->cols = jget_int(gb, "cols"); if (s->cols < 1) s->cols = 4;
                        s->rows = jget_int(gb, "rows"); if (s->rows < 1) s->rows = 2;
                    } else { s->cols = 4; s->rows = 2; }
                    /* S1E v2 schema 无 gap 键 → 缺失/非正一律回落 12(旧版缺失得 0 → 瓷贴紧贴) */
                    int gp = find_key(p, "gap") ? jget_int(p, "gap") : 12;
                    s->gap = (gp > 0) ? gp : 12;
                    const char * ca = find_key(p, "components");
                    s->comp_count = parse_comps(ca, s->comps, IC_HOME_COMP_MAX);
                    if (!s->id[0]) snprintf(s->id, sizeof s->id, "s%d", out->screen_count + 1);
                    if (!s->name[0]) snprintf(s->name, sizeof s->name, "屏幕%d", out->screen_count + 1);
                    out->screen_count++;
                    p = skip_to(p, '{', '}');
                } else p++;
            }
        }
    }
    free(buf);

    if (out->screen_count <= 0) { ic_home_layout_default(out); return out->screen_count; }

    /* 默认屏:优先匹配 default_screen id;否则第一个 */
    out->default_idx = 0;
    if (out->default_screen_id[0]) {
        for (int i = 0; i < out->screen_count; i++)
            if (!strcmp(out->screens[i].id, out->default_screen_id)) { out->default_idx = i; break; }
    }
    return out->screen_count;
}

/* ================= 保存 ================= */
int ic_home_layout_save(const ic_home_layout_t * l)
{
    char buf[16384];
    if (!ic_home_layout_serialize(l, buf, sizeof buf)) return 0;
    ic_cfg_dir_ensure();
    FILE * f = fopen(IC_HOME_LAYOUT_PATH_DEV, "w");
    if (!f) return 0;
    size_t n = strlen(buf);
    int ok = fwrite(buf, 1, n, f) == n;
    fclose(f);
    return ok;
}

/* ================= 变更通知(跨线程安全) ================= */
static volatile int s_rebuild_dirty = 0;
void ic_home_layout_set_dirty(void){ s_rebuild_dirty = 1; }
int ic_home_layout_consume_dirty(void){
    int d = s_rebuild_dirty; s_rebuild_dirty = 0; return d;
}