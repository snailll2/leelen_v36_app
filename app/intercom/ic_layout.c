#include "ic_layout.h"
#include "ic_theme.h"          /* icon 为 ASCII 时按主题图 key 渲染 */

/* =========================================================
 *  ic_layout - 数据驱动布局 resolver(见 ic_layout.h)
 *  通用实现:输入描述表 → 在地图 parent 下铺规则网格箭头。
 *  自动流式 render_grid 与显式跨格 render_cells 共用同一套
 *  tile 可视化(彩色圆角图标块 + 主/副标题),仅坐标算法不同。
 * ========================================================= */

/* icon 是否为主题图 key(纯 ASCII 且可解析)→ 画 lv_img 而非文字字形。
 * LV_SYMBOL_* 是多字节 UTF-8(首字节 >= 0x80),主题 key 是纯 ASCII。 */
static int icon_is_theme(const char * icon)
{
    if (!icon || !icon[0]) return 0;
    for (const unsigned char * p = (const unsigned char *)icon; *p; p++)
        if (*p >= 0x80) return 0;                 /* 含高位字节 = LV_SYMBOL 字形 */
    return 1;
}

/* 在图标块 blk 上渲染主题图(cover 铺满块,失败回落字形)。 */
static void blk_theme_img(lv_obj_t * blk, const char * key)
{
    lv_obj_t * img = ic_theme_img_add(blk, key, 0, 0, 58, 58, 1);
    if (img) return;                              /* 主题图成功 */
    lv_obj_t * ico = lv_label_create(blk);        /* 缺失回落 SVG 字形 */
    lv_label_set_text(ico, LV_SYMBOL_HOME);
    lv_obj_add_style(ico, &ic_style_title, 0);
    lv_obj_center(ico);
}

/* 建一个可点击 tile 基座(背景样式 + user_data=idx + 点击回调)。 */
static lv_obj_t * tile_make(lv_obj_t * parent, int x, int y, int w, int h,
                            int idx, lv_event_cb_t cb)
{
    lv_obj_t * tile = lv_obj_create(parent);
    /* 2026-09-13 修"左右滑动不生效":不能清 SCROLL_CHAIN!
     * find_scroll_obj() 对"不可滚动且无 SCROLL_CHAIN_HOR"的对象直接 break,
     * 滚动搜索停在 tile,永远到不了 swipe 容器;而 tile 铺满整页 → 横滑全失效。
     * 正确姿势:tile 自身不滚动(清 SCROLLABLE/MOMENTUM),但保留滚动链,
     * 让手势沿 tile→page→swipe 传导(LVGL 默认行为)。 */
    lv_obj_clear_flag(tile, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_SCROLL_MOMENTUM);
    lv_obj_add_style(tile, &ic_style_btn, 0);
    /* 2026-09-13 消除滑动卡顿:ic_style_btn 带 8px 阴影,整片网格区每帧滚动
     * 重绘时每块 tile 都要按像素混合阴影,是最贵的开销。tile 是平面色块,
     * 关掉阴影(elevation 观感由颜色/圆角承担)——其它屏按钮样式不受影响。
     * 2026-09-14 样式精修:radius 14→22 更圆润;阴影仍关(防滑动卡顿不回归)。 */
    lv_obj_set_style_shadow_width(tile, 0, 0);
    lv_obj_set_style_radius(tile, 22, 0);
    /* 2026-09-19 磁贴内容必须按"卡片整框"定位,不能被主题 padding 内缩:
     * lv_obj_create 建的 tile 吃默认主题的 card 样式,实测 pad=20(+1px 边框)。
     * 子对象坐标与 align 都以**内容区**为原点,于是
     *   - tile_decor 的图标块 (20,22)、主/副标题(底 -42/-14)整体内缩 21px,
     *     而注释里的设计坐标本是贴着卡边的;
     *   - ic_ent_tile 按"整卡高 rh"算的控制元素(滑条/温度行/窗帘三键)整体下移
     *     一个 pad → 被卡框裁掉 —— 即用户报的"控制元素从卡片底部溢出来"。
     * 置 0 后各处的设计坐标(20/22、-42/-14、ch=rh-FB)即所见即所得。 */
    lv_obj_set_style_pad_all(tile, 0, 0);
    lv_obj_set_size(tile, w, h);
    lv_obj_set_pos(tile, x, y);
    lv_obj_set_user_data(tile, (void *)(uintptr_t)idx);
    if (cb)
        lv_obj_add_event_cb(tile, cb, LV_EVENT_CLICKED, NULL);
    return tile;
}

/* 填充 tile 内容(icon/色块/主标/副标);返回副标题 label(供调用方刷新,无则 NULL)。 */
static lv_obj_t * tile_decor(lv_obj_t * tile, const char * icon, uint32_t ico_clr,
                             const char * label, const char * des)
{
    if (icon) {
        if (ico_clr) {
            /* V2 式彩色圆角图标块(对齐 UI_PREVIEW_v2 §tile)
             * 2026-09-14 样式精修:52→58、半径15→20、色度20→26、上移2px,更显眼柔润。 */
            lv_obj_t * blk = lv_obj_create(tile);
            lv_obj_remove_style_all(blk);
            lv_obj_set_size(blk, 58, 58);
            lv_obj_align(blk, LV_ALIGN_TOP_LEFT, 20, 22);   /* V2:图标左上对齐 */
            lv_obj_set_style_bg_color(blk, lv_color_hex(ico_clr), 0);
            lv_obj_set_style_bg_grad_color(blk, lv_color_hex(ico_clr), 0);
            lv_obj_set_style_bg_grad_dir(blk, LV_GRAD_DIR_VER, 0);   /* V2 无框渐变色泼(135°近似竖) */
            lv_obj_set_style_bg_opa(blk, 66, 0);   /* ≈26% 提升色度(原 LV_OPA_20)*/
            lv_obj_set_style_radius(blk, 20, 0);

            if (icon_is_theme(icon)) {
                blk_theme_img(blk, icon);          /* ASCII → 主题图 key */
            } else {
                lv_obj_t * ico = lv_label_create(blk);
                lv_label_set_text(ico, icon);
                lv_obj_add_style(ico, &ic_style_title, 0);
                lv_obj_set_style_text_color(ico, lv_color_hex(ico_clr), 0);
                lv_obj_center(ico);
            }
        } else {
            /* 旧布局:顶部 title 符号(主题图 key 则以图顶置) */
            if (icon_is_theme(icon)) {
                lv_obj_t * timg = ic_theme_img_add(tile, icon, 0, 0, 58, 58, 1);
                if (timg) lv_obj_align(timg, LV_ALIGN_TOP_MID, 0, 16);
                else {
                    lv_obj_t * ico = lv_label_create(tile);
                    lv_label_set_text(ico, icon);
                    lv_obj_add_style(ico, &ic_style_title, 0);
                    lv_obj_align(ico, LV_ALIGN_TOP_MID, 0, 16);
                }
            } else {
                lv_obj_t * ico = lv_label_create(tile);
                lv_label_set_text(ico, icon);
                lv_obj_add_style(ico, &ic_style_title, 0);
                lv_obj_align(ico, LV_ALIGN_TOP_MID, 0, 16);
            }
        }
    }
    lv_obj_t * des_lbl = NULL;
    if (label) {
        lv_obj_t * lab = lv_label_create(tile);
        lv_label_set_text(lab, label);
        lv_obj_add_style(lab, &ic_style_label, 0);
        /* 2026-09-14 样式精修:无副标 -14→-18,有副标 -40→-42,底部留白更从容 */
        lv_obj_align(lab, LV_ALIGN_BOTTOM_LEFT, 20, des ? -42 : -18);   /* V2:文字左下 */
    }
    if (des) {
        des_lbl = lv_label_create(tile);
        lv_label_set_text(des_lbl, des);
        lv_obj_add_style(des_lbl, &ic_style_label, 0);
        lv_obj_set_style_text_color(des_lbl, CLR_TEXT_OFF, 0);
        lv_obj_align(des_lbl, LV_ALIGN_BOTTOM_LEFT, 20, -14);
    }
    return des_lbl;
}

/* ================= 自动流式网格(行主序) ================= */
int ic_layout_render_grid(lv_obj_t * parent, const ic_layout_grid_t * g)
{
    if (!parent || !g || !g->tiles || g->n <= 0) return 0;
    int cols = (g->cols > 0) ? g->cols : 1;
    int created = 0;

    for (int i = 0; i < g->n; i++) {
        const ic_layout_tile_t * d = &g->tiles[i];

        int col = i % cols;
        int row = i / cols;
        int x = g->x0 + col * (g->w + g->gap);
        int y = g->y0 + row * (g->h + g->gap);

        lv_obj_t * tile = tile_make(parent, x, y, g->w, g->h, i, g->on_tile);
        tile_decor(tile, d->icon, d->ico_clr, d->label, d->des);
        created++;
    }
    return created;
}

/* ================= 显式放置网格(跨格,首页可配置) ================= */
int ic_layout_render_cells(lv_obj_t * parent, const ic_layout_cells_t * g)
{
    if (!parent || !g || !g->cells || g->n <= 0) return 0;
    int cols = (g->cols > 0) ? g->cols : 1;
    int rows = (g->rows > 0) ? g->rows : 1;
    int gap  = (g->gap  >= 0) ? g->gap  : 12;

    /* 单元格尺寸由可用宽高 + gap 推(对齐 ic_dashboard 的 colW 算法) */
    int cw = (g->av_w - (cols - 1) * gap) / cols;
    int ch = (g->av_h - (rows - 1) * gap) / rows;
    if (cw < 20) cw = 20;
    if (ch < 20) ch = 20;

    int created = 0;
    for (int i = 0; i < g->n; i++) {
        const ic_layout_cell_t * c = &g->cells[i];
        int cl = c->col, rw = c->row;
        if (cl < 0) cl = 0;
        if (rw < 0) rw = 0;
        int w = (c->w > 0) ? c->w : 1;
        int h = (c->h > 0) ? c->h : 1;
        int x = g->x0 + cl * (cw + gap);
        int y = g->y0 + rw * (ch + gap);
        int px = cw * w + (w - 1) * gap;
        int py = ch * h + (h - 1) * gap;

        lv_obj_t * tile = tile_make(parent, x, y, px, py, i, g->on_tap);
        tile_decor(tile, c->icon, c->ico_clr, c->label, c->des);
        created++;
    }
    return created;
}