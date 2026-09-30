#ifndef _IC_THEME_H_
#define _IC_THEME_H_

/* =========================================================
 *  ic_theme - Aqara 主题 PNG 解码(设备屏端 LVGL 显示)
 *
 *  主题资源主落 APP 分区 /usr/share/theme_default,回落 /data/theme/theme_default
 *  (2026-09-28:随版本发布,防 /data 丢数据;web 静态路由 /bg/* 同源)。
 *  本模块把 web 控制台写入 layout JSON 的 bg_image key 解码成 LVGL 显示。
 *
 *  key → 路径映射(与 ic_web 静态路由一致):
 *    lay_<tpl>_<n>        → homepage/layout/layout_<tpl>/tile_<n>_nor.png
 *    <screen key>         → homepage/screen/<key>.png(缺失时回落 key_nor/abnor)
 *
 *  解码:
 *    LV_COLOR_DEPTH=32,lv_color_t 内存序 [B,G,R,A];lodepng_decode32 给 RGBA,
 *    需 R↔B 交换成 BGRA 再作为 LV_IMG_CF_TRUE_COLOR 图源。
 *  缩放(2026-09-19,ic_scale.c):
 *    lv_img 在"对象比图大"时会**平铺**图片(lv_img.c draw_img 的双层循环),
 *    且每像素缩放(zoom)在慢速 ARM 上每帧都要做乘除/插值。故 ic_theme_img_add
 *    现在把素材一次性重采样成与目标盒逐像素等大的位图再喂给 lv_img(zoom=256),
 *    既无平铺也无每帧缩放开销。cover=1 铺满裁边 / cover=0 整体可见+边缘补边。
 *  生命周期:
 *    ic_theme_get 解码并缓存(宽 LRU,40 项/6MB 常规布局不触发 evict);dsc 归缓存。
 *    预缩放图源按 (key,w,h,cover) 缓存 + **引用计数**:交给 lv_img 时 refs++,
 *    对象 DELETE 时 refs--;evict/release 只动 refs==0 的条目,故释放绝不会
 *    早于 lv_img 销毁(free 早于引用 → UAF,首页"保存并应用"崩溃根因)。
 *    ic_theme_release_all 由 ic_ui_rebuild 在 lv_obj_del(旧屏)之后调用。
 * ========================================================= */

#include "../lvgl/lvgl.h"

/* 解析 key → 磁盘路径(成功填 out 返回 1;路径有安全白名单校验)。 */
int ic_theme_resolve(const char * key, char * out, int cap);

/* 取(解码并缓存)一个 key 的图源;失败(资源缺失/解码失败)返回 NULL。
 * 返回的 dsc 归 ic_theme 缓存所有,调用方不得释放;ic_theme_release_all 统一清。 */
lv_img_dsc_t * ic_theme_get(const char * key);

/* 在 parent 上创建一个装下该 key 的 lv_img(置于最底),素材先按
 * contain(cover=0,整体可见)或 cover(cover=1,铺满裁边)等比缩放到 w×h,
 * 再以 1:1(zoom=256)铺满对象 —— 不会出现 LVGL 的图片平铺。
 * 返回 lv_img 对象(供需要时调整),失败返回 NULL。dsc 由缓存引用计数管理。 */
lv_obj_t * ic_theme_img_add(lv_obj_t * parent, const char * key,
                            lv_coord_t x, lv_coord_t y,
                            lv_coord_t w, lv_coord_t h, int cover);

/* 释放整个主题缓存(屏被删除/重建时调用;ic_home_invalidate 内已接入)。 */
void ic_theme_release_all(void);

#endif /* _IC_THEME_H_ */