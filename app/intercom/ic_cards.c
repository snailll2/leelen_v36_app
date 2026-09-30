#include "ic_cards.h"
#include "ic_config.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <fcntl.h>
#include <unistd.h>
#include <time.h>
#include <pthread.h>

/* =========================================================
 *  ic_cards 实现:手写 JSON(数组 of 对象),自产自读。
 *  s1e 同款 naive 扫描:strchr('{')..'}' 按括号配平抠块。
 * ========================================================= */

static ic_card_t s_cards[IC_MAX_CARDS];
static int s_count = 0;
/* s_cards 由 web 线程(ic_cards_add/del)与实体引擎线程(rebuild_registry→
 * ic_cards_load/get)并发读写;此互斥锁保证两人不同时改数组,否则撞 g_ents
 * 同频重建会整进程段错误(2026-09-13 实测 POST /api/cards 崩)。 */
static pthread_mutex_t g_cards_lock = PTHREAD_MUTEX_INITIALIZER;

/* ---- JSON 键取值(本地实现,与 ic_config 各自独立) ---- */
static void jget_str(const char * block, const char * key, char * out, int cap)
{
    out[0] = 0;
    char pat[48]; snprintf(pat, sizeof(pat), "\"%s\":\"", key);
    const char * p = strstr(block, pat);
    if (!p) return;
    p += strlen(pat);
    int n = 0;
    while (*p && *p != '"' && n < cap - 1) {
        if (*p == '\\' && p[1]) p++;
        out[n++] = *p++;
    }
    out[n] = 0;
}

/* 跳过平衡的一对 { }(字符串内转义安全),返回结尾 '}' 指针,失败 NULL */
static const char * skip_obj(const char * start)
{
    if (!start || *start != '{') return NULL;
    int depth = 0, in_str = 0, esc = 0;
    const char * p = start;
    for (; *p; p++) {
        char ch = *p;
        if (in_str) {
            if (esc) esc = 0;
            else if (ch == '\\') esc = 1;
            else if (ch == '"') in_str = 0;
        } else {
            if (ch == '"') in_str = 1;
            else if (ch == '{') depth++;
            else if (ch == '}') { depth--; if (depth == 0) return p; }
        }
    }
    return NULL;
}

static void card_parse_into(const char * block, ic_card_t * c)
{
    memset(c, 0, sizeof(*c));
    jget_str(block, "id",       c->id,   sizeof(c->id));
    jget_str(block, "entity_id",c->entity_id, sizeof(c->entity_id));
    jget_str(block, "name",     c->name, sizeof(c->name));
    jget_str(block, "type",     c->type, sizeof(c->type));
    jget_str(block, "icon",     c->icon, sizeof(c->icon));
    jget_str(block, "area",     c->area, sizeof(c->area));
}

static int cards_load_locked(void)
{
    s_count = 0;
    int fd = open(IC_CARDS_PATH_DEV, O_RDONLY);
    if (fd < 0) return 0;
    char buf[12288]; int n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return 0;
    buf[n] = 0;

    const char * pos = buf;
    while (s_count < IC_MAX_CARDS) {
        const char * ob = strchr(pos, '{');
        if (!ob || (ob - buf) < 0 || ob >= buf + n) break;
        const char * cb = skip_obj(ob);
        if (!cb) break;
        /* 提取整块(含 { })给 jget_str */
        int blklen = (int)(cb - ob) + 1;
        char block[512];
        if (blklen < (int)sizeof(block)) {
            memcpy(block, ob, (size_t)blklen); block[blklen] = 0;
            if (block[0] == '{' && strstr(block, "entity_id")) {
                card_parse_into(block, &s_cards[s_count]);
                if (s_cards[s_count].entity_id[0]) {
                    s_count++;
                }
            }
        }
        pos = cb + 1;
        if (cb >= buf + n) break;
    }
    return s_count;
}

/* web 线程与实体线程共用;读盘入内存必须加锁防撞 (见 g_cards_lock 注释) */
int ic_cards_load(void)
{
    pthread_mutex_lock(&g_cards_lock);
    int r = cards_load_locked();
    pthread_mutex_unlock(&g_cards_lock);
    return r;
}

static void mode_norm(ic_card_t * c)
{
    /* 若 type 空,按 entity_id 前缀推断域(默认 switch) */
    if (c->type[0] == 0) {
        if (strncmp(c->entity_id, "light.", 6) == 0)       snprintf(c->type, sizeof(c->type), "light");
        else if (strncmp(c->entity_id, "cover.", 6) == 0)  snprintf(c->type, sizeof(c->type), "cover");
        else if (strncmp(c->entity_id, "climate.", 8) == 0) snprintf(c->type, sizeof(c->type), "climate");
        else if (strncmp(c->entity_id, "sensor.", 7) == 0) snprintf(c->type, sizeof(c->type), "sensor");
        else if (strncmp(c->entity_id, "fan.", 4) == 0)    snprintf(c->type, sizeof(c->type), "fan");
        else snprintf(c->type, sizeof(c->type), "switch");
    }
    if (c->name[0] == 0) snprintf(c->name, sizeof(c->name), "%s", c->entity_id);
}

static int card_block(char * out, int cap, const ic_card_t * c)
{
    return snprintf(out, cap, "{\"id\":\"%s\",\"entity_id\":\"%s\",\"name\":\"%s\","
                    "\"type\":\"%s\",\"icon\":\"%s\",\"area\":\"%s\"}",
                    c->id, c->entity_id, c->name, c->type, c->icon, c->area);
}

static int cards_save_locked(void)
{
    ic_cfg_dir_ensure();
    FILE * f = fopen(IC_CARDS_PATH_DEV, "w");
    if (!f) return 0;
    fputc('[', f);
    for (int i = 0; i < s_count; i++) {
        char b[512];
        card_block(b, sizeof(b), &s_cards[i]);
        if (i) fputc(',', f);
        fputs(b, f);
    }
    fputs("]\n", f);
    fclose(f);
    return 1;
}

int ic_cards_save(void)
{
    pthread_mutex_lock(&g_cards_lock);
    int r = cards_save_locked();
    pthread_mutex_unlock(&g_cards_lock);
    return r;
}

int ic_cards_count(void) { int r; pthread_mutex_lock(&g_cards_lock); r = s_count; pthread_mutex_unlock(&g_cards_lock); return r; }
const ic_card_t * ic_cards_get(int i) { const ic_card_t * r; pthread_mutex_lock(&g_cards_lock); r = (i >= 0 && i < s_count) ? &s_cards[i] : NULL; pthread_mutex_unlock(&g_cards_lock); return r; }

static ic_card_t * find_slot(const char * entity_id)
{
    for (int i = 0; i < s_count; i++)
        if (strcmp(s_cards[i].entity_id, entity_id) == 0) return &s_cards[i];
    return NULL;
}
const ic_card_t * ic_cards_find(const char * entity_id) { pthread_mutex_lock(&g_cards_lock); const ic_card_t * r = find_slot(entity_id); pthread_mutex_unlock(&g_cards_lock); return r; }

int ic_cards_add(const char * entity_id, const char * name,
                 const char * type, const char * icon, const char * area)
{
    if (!entity_id || !*entity_id) return 0;
    int ret = 0;
    pthread_mutex_lock(&g_cards_lock);
    if (find_slot(entity_id)) { ret = 1; goto out; }   /* 已存在 */
    if (s_count >= IC_MAX_CARDS) goto out;             /* 满 */

    ic_card_t c; memset(&c, 0, sizeof(c));
    snprintf(c.id, sizeof(c.id), "c_%ld", (long)time(NULL) ^ (long)s_count * 7919);
    snprintf(c.entity_id, sizeof(c.entity_id), "%s", entity_id);
    snprintf(c.name, sizeof(c.name), "%s", name ? name : entity_id);
    snprintf(c.type, sizeof(c.type), "%s", type ? type : "");
    snprintf(c.icon, sizeof(c.icon), "%s", icon ? icon : "");
    snprintf(c.area, sizeof(c.area), "%s", area ? area : "");
    mode_norm(&c);

    s_cards[s_count++] = c;
    ret = cards_save_locked();
out:
    pthread_mutex_unlock(&g_cards_lock);
    return ret;
}

int ic_cards_del(const char * entity_id)
{
    int ret = 0;
    pthread_mutex_lock(&g_cards_lock);
    for (int i = 0; i < s_count; i++) {
        if (strcmp(s_cards[i].entity_id, entity_id) == 0) {
            memmove(&s_cards[i], &s_cards[i + 1],
                    (size_t)(s_count - i - 1) * sizeof(ic_card_t));
            s_count--;
            cards_save_locked();
            ret = 1;
            break;
        }
    }
    pthread_mutex_unlock(&g_cards_lock);
    return ret;
}