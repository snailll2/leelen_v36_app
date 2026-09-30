#include "ic_theme.h"
#include "ic_common.h"        /* IC_THEME_DIR */
#include "ic_scale.h"         /* 一次性重采样:素材 → 目标盒等大位图 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>             /* access():主题双落点择路 */

#include "../lvgl/src/extra/libs/png/lodepng.h"   /* 与 ic_capture 同源,lvgl 自带已编入 */
#include "../lvgl/src/misc/lv_mem.h"              /* 图源缓冲用 LVGL 池(lv_img 同池管理) */

/* =========================================================
 *  key → 路径解析 + lodepng 解码 + LRU 缓存
 * ========================================================= */

/* key 安全白名单:仅 [a-z0-9_](与 web serialize 的 /^[a-z0-9_]{1,48}$/ 一致) */
static int key_safe(const char * key)
{
    if (!key || !key[0]) return 0;
    for (const char * p = key; *p; p++) {
        char c = *p;
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '_'))
            return 0;
    }
    return (int)strlen(key) <= 64;
}

int ic_theme_resolve(const char * key, char * out, int cap)
{
    if (!key_safe(key)) return 0;
    /* 主落点随 app 发布(/usr/share/theme_default);/data 只作回落。
     * 两处都缺时仍返回回落路径(与旧行为一致,由调用方 fopen 自然失败)。 */
#define IC_THEME_PICK(rel) do {                                              \
        snprintf(out, cap, "%s/%s", IC_THEME_DIR, (rel));                    \
        if (access(out, R_OK) != 0)                                          \
            snprintf(out, cap, "%s/%s", IC_THEME_DIR_FALLBACK, (rel));       \
    } while (0)
    /* lay_<tpl>_<n>:layout 模板 tile 背景 ← homepage/layout/layout_<tpl>/tile_<n>_nor.png
     * 2026-09-18 修正:原来写 "lay_%6s_%d" —— sscanf 的 %s 只以空白为界,会贪婪把
     * "_<n>" 一起吞掉,后面的字面 '_' 与 %d 无从匹配 → 本分支恒为假(死代码):
     * web 编辑器所有"布局模板背景"预览恒 404,设备侧 ic_ent_tile 用 lay_* 的背景也恒为
     * NULL(磁贴静默无底图)。改用 %7[^_] 取模板名,并顺带容忍 web 预览多带的
     * _nor/_abnor 后缀(sscanf 匹配到 %d 即返回 2,尾部剩余字符不参与)。 */
    if (strncmp(key, "lay_", 4) == 0) {
        char tpl[8] = {0};
        int n = -1;
        if (sscanf(key, "lay_%7[^_]_%d", tpl, &n) == 2 && n >= 0 && n <= 32) {
            char rel[64];
            snprintf(rel, sizeof rel, "homepage/layout/layout_%s/tile_%d_nor.png", tpl, n);
            IC_THEME_PICK(rel);
            return 1;
        }
        return 0;
    }
    /* 其余:screen 目录(实体艺术/壁纸),key 可带 _nor/_abnor 后缀(直接落盘名) */
    {
        char rel[128];
        snprintf(rel, sizeof rel, "homepage/screen/%s.png", key);
        IC_THEME_PICK(rel);
    }
    return 1;
}

/* 读整个文件到 malloc 缓冲(<=16MB)。 */
static unsigned char * read_file(const char * path, size_t * outlen)
{
    FILE * f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long sz = ftell(f);
    if (sz <= 8 || sz > (16 << 20)) { fclose(f); return NULL; }
    rewind(f);
    unsigned char * buf = (unsigned char *)malloc((size_t)sz);
    if (!buf) { fclose(f); return NULL; }
    size_t rd = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    if (rd != (size_t)sz) { free(buf); return NULL; }
    *outlen = rd;
    return buf;
}

/* 图源色型:有真透明 → TRUE_COLOR_ALPHA(让 LVGL 按 alpha 混合),全不透明 →
 * TRUE_COLOR(走"无缩放=整块拷贝"最快路径)。
 * 2026-09-19 修"PNG 背景都是黑的"(用户实测):主题 311 张 PNG **全部**带真透明
 * (面积占 88-99%),而解码后一直声明成 TRUE_COLOR —— alpha 通道被丢弃,透明像素
 * 按 RGB 原样画出,而 PNG 透明区 RGB 基本是黑 → 卡片/图标/开关图一律顶着黑底。
 * 判据:扫一遍 alpha 字节(4B/px 的第 4 字节),任一 <255 就按带 alpha 处理。 */
static lv_img_cf_t ic_theme_cf_of(const uint32_t * px, size_t n)
{
    const unsigned char * b = (const unsigned char *)px;
    for (size_t i = 0; i < n; i++)
        if (b[i * 4 + 3] != 0xFF) return LV_IMG_CF_TRUE_COLOR_ALPHA;
    return LV_IMG_CF_TRUE_COLOR;
}

/* 解码一个 PNG 文件 → BGRA [B,G,R,A] 图源(lv_mem 池)。失败返回 NULL。
 * 2026-09-19 致命坑(libc free 撞 LVGL 池):
 *   lvgl 内嵌 lodepng 把 lodepng_malloc/free 绑定到了 lv_mem_alloc/lv_mem_free
 *   (lvgl/src/extra/libs/png/lodepng.c:74-90),所以 **lodepng_decode32 返回的 rgba
 *   属于 LVGL 池,必须用 lv_mem_free 释放**;用 libc free() 会把一个 BSS 指针插进
 *   libc 空闲链表 → 堆从解第一张图起就坏 → 偶发 SIGSEGV 崩在 free()(free+0xc4,
 *   addr=0xc),爆点还会漂到 LVGL 绘制里(draw_arcs)。只读 raw 是 read_file 的
 *   malloc,仍用 free()。 */
static lv_img_dsc_t * decode_png_file(const char * path)
{
    size_t plen = 0;
    unsigned char * raw = read_file(path, &plen);
    if (!raw) return NULL;

    unsigned w = 0, h = 0;
    unsigned char * rgba = NULL;
    unsigned err = lodepng_decode32(&rgba, &w, &h, raw, plen);
    free(raw);
    if (err) { if (rgba) lv_mem_free(rgba); return NULL; }
    if (!w || !h || (size_t)w * h > (16u << 20)) { lv_mem_free(rgba); return NULL; }

    size_t n = (size_t)w * h;
    uint32_t * px = (uint32_t *)lv_mem_alloc(n * sizeof(uint32_t));
    if (!px) { lv_mem_free(rgba); return NULL; }
    lv_img_dsc_t * dsc = (lv_img_dsc_t *)lv_mem_alloc(sizeof(*dsc));
    if (!dsc) { lv_mem_free(px); lv_mem_free(rgba); return NULL; }

    /* RGBA → 32bit little-endia [b,g,r,a](lv_color_t 内序) */
    for (size_t i = 0; i < n; i++) {
        unsigned char r = rgba[i * 4 + 0], g = rgba[i * 4 + 1];
        unsigned char b = rgba[i * 4 + 2], a = rgba[i * 4 + 3];
        ((unsigned char *)px)[i * 4 + 0] = b;
        ((unsigned char *)px)[i * 4 + 1] = g;
        ((unsigned char *)px)[i * 4 + 2] = r;
        ((unsigned char *)px)[i * 4 + 3] = a;
    }
    lv_mem_free(rgba);

    memset(dsc, 0, sizeof(*dsc));
    dsc->header.always_zero = 0;
    dsc->header.w = (lv_coord_t)w;
    dsc->header.h = (lv_coord_t)h;
    dsc->header.cf = ic_theme_cf_of(px, n);
    dsc->data_size = n * sizeof(uint32_t);
    dsc->data = (const uint8_t *)px;
    return dsc;
}

/* 解 key(主路径 + screen 裸 key 回落 _abnor),不入缓存。 */
static lv_img_dsc_t * decode_key(const char * key)
{
    char path[280];
    if (!ic_theme_resolve(key, path, sizeof path)) return NULL;
    lv_img_dsc_t * dsc = decode_png_file(path);
    if (!dsc && strncmp(key, "lay_", 4) != 0) {
        char alt[72];
        snprintf(alt, sizeof alt, "%s_abnor", key);
        if (ic_theme_resolve(alt, path, sizeof path)) dsc = decode_png_file(path);
    }
    return dsc;
}

/* ---- 原始尺寸解码缓存(ic_theme_get 用;按需调用的场景很少) ----
 * 2026-09-18:窗口放大(12→40 项 / 2M→6M)。首页布局含 8 功能+6 实体磁贴时,
 * 素材总量接近旧上限,cache_evict_one 会把仍在被 lv_img 引用的 dsc evict 掉
 * → 与 ic_home 重建同一类 UAF 崩(free+0xcc)。窗口足大 = 常规布局永不触发 evict。 */
#define IC_THEME_CACHE_N   40
static struct { char key[72]; lv_img_dsc_t * dsc; size_t bytes; unsigned last; } s_cache[IC_THEME_CACHE_N];
static int   s_cache_n = 0;
static unsigned s_stamp = 1;
static size_t s_cache_bytes = 0;
#define IC_THEME_MAX_BYTES  (6144u * 1024)   /* ~6MB 解码缓冲上限(墙纸 480^2≈0.9M × 多屏素材) */

static lv_img_dsc_t * cache_get(const char * key)
{
    for (int i = 0; i < s_cache_n; i++)
        if (strcmp(s_cache[i].key, key) == 0) {
            s_cache[i].last = s_stamp++;
            return s_cache[i].dsc;
        }
    return NULL;
}

static void cache_evict_one(void)
{
    if (s_cache_n <= 0) return;
    int li = 0; unsigned lmin = s_cache[0].last;
    for (int i = 1; i < s_cache_n; i++)
        if (s_cache[i].last < lmin) { lmin = s_cache[i].last; li = i; }
    if (s_cache[li].dsc) {
        lv_mem_free((void *)s_cache[li].dsc->data);
        lv_mem_free(s_cache[li].dsc);
        s_cache_bytes -= s_cache[li].bytes;
    }
    s_cache[li] = s_cache[--s_cache_n];
}

static void cache_insert(const char * key, lv_img_dsc_t * dsc, size_t bytes)
{
    /* 先腾容量(按 LRU 挤出一个) */
    while ((s_cache_n >= IC_THEME_CACHE_N || s_cache_bytes + bytes > IC_THEME_MAX_BYTES)
           && s_cache_n > 0)
        cache_evict_one();
    int i = s_cache_n < IC_THEME_CACHE_N ? s_cache_n : 0;
    snprintf(s_cache[i].key, sizeof s_cache[i].key, "%s", key);
    s_cache[i].dsc = dsc;
    s_cache[i].bytes = bytes;
    s_cache[i].last = s_stamp++;
    if (i == s_cache_n && s_cache_n < IC_THEME_CACHE_N) s_cache_n++;
    s_cache_bytes += bytes;
}

lv_img_dsc_t * ic_theme_get(const char * key)
{
    /* 命中缓存 → 直接回 */
    if (key_safe(key)) {
        lv_img_dsc_t * hit = cache_get(key);
        if (hit) return hit;
    }
    lv_img_dsc_t * dsc = decode_key(key);
    if (!dsc) return NULL;
    size_t bytes = dsc->data_size + sizeof(*dsc);
    cache_insert(key, dsc, bytes);
    return dsc;
}

/* =========================================================
 *  预缩放图源缓存(ly_img_set_src 直接喂的 dsc)
 *
 *  为什么必须在加载时就缩放好(2026-09-19,用户报"卡片背景图横向平铺"):
 *    LVGL8 的 lv_img 在"对象比(缩放后的)图大"时会**在对象内平铺**图片 ——
 *    lv_img.c draw_img 里对 coords_tmp.x/y 的双层循环就是"小于对象就重复贴"。
 *    旧实现"offset 居中 + lv_img_set_zoom 铺满/内接"依赖整数截断恰好铺满,
 *    差一个像素就在边上多贴一条;contain(key 非 lay_*)更是成片重复。
 *    现在:加载时用 ic_scale 把素材重采样到与盒子**逐像素等大**的位图,
 *    lv_img 上 zoom 保持 LV_IMG_ZOOM_NONE(256)、offset 0、尺寸=位图尺寸
 *    → 平铺循环恒走一次,且绘制走 lv_draw_sw_img 的"无缩放=整块拷贝"快路径
 *    (原来每像素都要做 zoom 的乘除/插值 → 滑动时全页重绘极慢)。
 *
 *  引用计数:缓存所有权与 lv_img 生命周期解耦。dsc 交给 lv_img 时 refs++,
 *    对象 DELETE 时 refs--;cache_evict_one 只挤 refs==0 的条目,
 *    release_all 只放 refs==0 的,仍有引用的标记 dead 待最后一个引用消失再放
 *    —— 杜绝"evict/release 掉仍被 lv_img 引用的 dsc"这一类 UAF。
 * ========================================================= */
#define IC_THEME_SCACHE_N   24
#define IC_THEME_SCALE_MAX  (4u * 1024 * 1024)

static struct {
    char key[88];              /* "<key>#<w>x<h>#<cover>" */
    lv_img_dsc_t * dsc;
    size_t bytes;
    int refs;
    unsigned char dead;
    unsigned last;
} s_sc[IC_THEME_SCACHE_N];
static int s_sc_n = 0;
static size_t s_sc_bytes = 0;
static int s_sc_overflow = 0;      /* 超预算(全在用)只提示一次 */

static void sc_remove_at(int i)
{
    if (s_sc[i].dsc) {
        lv_mem_free((void *)s_sc[i].dsc->data);
        lv_mem_free(s_sc[i].dsc);
        s_sc_bytes -= s_sc[i].bytes;
    }
    s_sc[i] = s_sc[--s_sc_n];
}

static void sc_evict_one(void)
{
    int li = -1; unsigned lmin = 0;
    for (int i = 0; i < s_sc_n; i++) {          /* 只挤无人引用的 */
        if (s_sc[i].refs > 0 || s_sc[i].dead) continue;
        if (li < 0 || s_sc[i].last < lmin) { li = i; lmin = s_sc[i].last; }
    }
    if (li < 0) return;
    sc_remove_at(li);
}

/* 释放一个引用;若条目已因 release_all 标记 dead 且引用归零 → 此刻才真正释放。 */
static void sc_unref(lv_img_dsc_t * dsc)
{
    if (!dsc) return;
    for (int i = 0; i < s_sc_n; i++) {
        if (s_sc[i].dsc != dsc) continue;
        if (s_sc[i].refs > 0) s_sc[i].refs--;
        if (s_sc[i].refs == 0 && s_sc[i].dead) sc_remove_at(i);
        return;
    }
    /* 不在表里(理论上不会):保守起见不释放,交由 release_all。 */
}

/* 取(或生成)与 w×h 盒等大的预缩放图源。返回即带一个引用(refs++),
 * 调用方把它挂到 lv_img 后由 DELETE 回调还引用。 */
static lv_img_dsc_t * sc_get(const char * key, int w, int h, int cover)
{
    char ck[88];
    snprintf(ck, sizeof ck, "%s#%dx%d#%d", key, w, h, cover ? 1 : 0);

    for (int i = 0; i < s_sc_n; i++)
        if (strcmp(s_sc[i].key, ck) == 0) {
            s_sc[i].last = s_stamp++;
            s_sc[i].refs++;
            return s_sc[i].dsc;
        }

    lv_img_dsc_t * src = decode_key(key);
    if (!src) return NULL;
    if (src->header.w <= 0 || src->header.h <= 0) {
        lv_mem_free((void *)src->data); lv_mem_free(src);
        return NULL;
    }

    size_t n = (size_t)w * h;
    uint8_t * px = (uint8_t *)lv_mem_alloc(n * 4);
    lv_img_dsc_t * dsc = px ? (lv_img_dsc_t *)lv_mem_alloc(sizeof(*dsc)) : NULL;
    int rc = dsc ? ic_scale_rgba((const unsigned char *)src->data,
                                 src->header.w, src->header.h, px, w, h, cover) : -1;
    /* 原图(全尺寸 RGBA)只在缩放时需要:立刻还回池子,别占着 ~230KB/张 */
    lv_mem_free((void *)src->data);
    lv_mem_free(src);
    if (rc != 0) {
        if (px) lv_mem_free(px);
        if (dsc) lv_mem_free(dsc);
        return NULL;
    }

    memset(dsc, 0, sizeof(*dsc));
    dsc->header.always_zero = 0;
    dsc->header.w = (lv_coord_t)w;
    dsc->header.h = (lv_coord_t)h;
    /* 按缩放后的 alpha 选色型(ic_scale 是 alpha 预乘重采样,透明区不脏色) */
    dsc->header.cf = ic_theme_cf_of((const uint32_t *)px, n);
    dsc->data_size = n * 4;
    dsc->data = px;

    size_t bytes = dsc->data_size + sizeof(*dsc);
    while ((s_sc_n >= IC_THEME_SCACHE_N || s_sc_bytes + bytes > IC_THEME_SCALE_MAX)
           && s_sc_n > 0) {
        size_t before = s_sc_bytes;
        sc_evict_one();
        if (s_sc_bytes == before) {             /* 全部在用:宁可超预算也不制造悬垂指针 */
            if (!s_sc_overflow++)
                printf("[theme] scale cache over budget (%u KB, all in use) — keep\n",
                       (unsigned)(s_sc_bytes / 1024));
            break;
        }
    }
    if (s_sc_n < IC_THEME_SCACHE_N) {
        snprintf(s_sc[s_sc_n].key, sizeof s_sc[s_sc_n].key, "%s", ck);
        s_sc[s_sc_n].dsc = dsc;
        s_sc[s_sc_n].bytes = bytes;
        s_sc[s_sc_n].refs = 1;               /* 交给调用方的那一个引用 */
        s_sc[s_sc_n].dead = 0;
        s_sc[s_sc_n].last = s_stamp++;
        s_sc_n++;
        s_sc_bytes += bytes;
        return dsc;
    }
    /* 表满(不该发生):直接给出去,没人管释放 —— 至少不会崩/不会平铺。 */
    printf("[theme] scale cache full, uncached dsc %dx%d key=%s\n", w, h, key);
    return dsc;
}

static void img_delete_cb(lv_event_t * e)
{
    sc_unref((lv_img_dsc_t *)lv_event_get_user_data(e));
}

void ic_theme_release_all(void)
{
    for (int i = 0; i < s_cache_n; i++) {
        if (s_cache[i].dsc) {
            lv_mem_free((void *)s_cache[i].dsc->data);
            lv_mem_free(s_cache[i].dsc);
        }
        s_cache[i].dsc = NULL;
        s_cache[i].key[0] = '\0';
    }
    s_cache_n = 0;
    s_cache_bytes = 0;
    s_stamp = 1;

    /* 预缩放缓存:仍被 lv_img 引用的(理论上 rebuild 先删对象,不会出现)标 dead,
     * 最后一个引用消失时由 sc_unref 释放 —— 绝不在此处强放。 */
    for (int i = 0; i < s_sc_n;) {
        if (s_sc[i].refs > 0) { s_sc[i].dead = 1; i++; }
        else sc_remove_at(i);
    }
    s_sc_overflow = 0;
}

/* ---- 便捷:在 parent 上建一个铺图 lv_img(素材已预缩放成 w×h) ---- */
lv_obj_t * ic_theme_img_add(lv_obj_t * parent, const char * key,
                            lv_coord_t x, lv_coord_t y,
                            lv_coord_t w, lv_coord_t h, int cover)
{
    if (w <= 0 || h <= 0) return NULL;
    lv_img_dsc_t * dsc = sc_get(key, w, h, cover);
    if (!dsc) return NULL;

    lv_obj_t * img = lv_img_create(parent);
    lv_img_set_src(img, dsc);            /* dsc 尺寸 == 盒尺寸 */
    lv_obj_set_pos(img, x, y);
    lv_obj_set_size(img, w, h);
    lv_obj_clear_flag(img, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(img, LV_OBJ_FLAG_IGNORE_LAYOUT);
    /* 对象 DELETE 时还引用(同池的 dsc 由缓存按 LRU 管,不能在对象消失前被挤掉) */
    lv_obj_add_event_cb(img, img_delete_cb, LV_EVENT_DELETE, (void *)dsc);
    lv_obj_move_to_index(img, 0);        /* 沉到最底(在图标/文案之下) */
    return img;
}