#include "ic_ui.h"
#include "ic_win.h"
#include "ic_wifi.h"
#include "ic_eth.h"
#include "ic_screen.h"
#include "ic_action.h"
#include "ic_config.h"
#include "ic_common.h"
#include "ic_entity.h"
#include "ic_cards.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

/* =========================================================
 *  设置屏(IC_WIN_SETTINGS)· 对齐设计稿 UI_PREVIEW_settings_v3.html
 *  顶部 Tab:智能家居 / 系统 / 网络 / Wi-Fi / 监控 / 关于
 *  严格用设计稿真色板(局部 override,不扰动他屏)。
 *  ========================================================= */

#define IC_TAB_N   6
#define IC_NET_MAX 16
#define IC_NET_LEN 48
#define CT 100                  /* 内容区顶(对齐绝对定位设计稿) */

/* ---- 设计稿色板 ---- */
#define SET_BG      0x0B0F14
#define SET_SURF    0x111821
#define SET_RAISED  0x161F29
#define SET_BORDER  0x263241
#define SET_PRIMARY 0x38BDF8
#define SET_OK      0x22C55E
#define SET_WARN    0xF59E0B
#define SET_ERR     0xEF4444
#define SET_TXT     0xF8FAFC
#define SET_TXT2    0x94A3B8
#define SET_VAL     0xCBD5E1
#define SET_DIS     0x64748B
#define SET_TOFF    0x475569

LV_FONT_DECLARE(lv_font_cjk_16);
LV_FONT_DECLARE(lv_font_cjk_24);
LV_FONT_DECLARE(lv_font_montserrat_16);   /* 行图标(设计稿 .ri):含 LV_SYMBOL 字形;CJK 字库无此段 */

static lv_obj_t * g_tab_btns[IC_TAB_N];
static lv_obj_t * g_tab_accent[IC_TAB_N];
static lv_obj_t * g_panel[IC_TAB_N];
static lv_obj_t * g_kb;

static void ta_focus_cb(lv_event_t * e);
static void kb_close_cb(lv_event_t * e);
static void ic_settings_refresh(int tab);

/* ================= 小部件 ================= */
static lv_obj_t * txt(lv_obj_t * p, int x, int y, const char * s, int big, uint32_t hex)
{
    lv_obj_t * l = lv_label_create(p);
    lv_label_set_text(l, s);
    lv_obj_set_style_text_font(l, big ? &lv_font_cjk_24 : &lv_font_cjk_16, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(hex), 0);
    lv_obj_set_pos(l, x, y);
    return l;
}

/* 水平居中文字:宽铺满 + 居中 + 固定 y */
static lv_obj_t * ctxt(lv_obj_t * p, int y, const char * s, int big, uint32_t hex)
{
    lv_obj_t * l = lv_label_create(p);
    lv_label_set_text(l, s);
    lv_obj_set_style_text_font(l, big ? &lv_font_cjk_24 : &lv_font_cjk_16, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(hex), 0);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(l, IC_W);
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    lv_obj_set_pos(l, 0, y);
    return l;
}

static lv_obj_t * mk_card(lv_obj_t * p, int x, int y, int w, int h)
{
    lv_obj_t * c = lv_obj_create(p);
    lv_obj_remove_style_all(c);
    lv_obj_clear_flag(c, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(c, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_size(c, w, h);
    lv_obj_set_pos(c, x, y);
    lv_obj_set_style_bg_color(c, lv_color_hex(SET_SURF), 0);
    lv_obj_set_style_bg_opa(c, LV_OPA_COVER, 0);       /* remove_style_all 会清 bg_opa→0,必须显式盖 */
    lv_obj_set_style_radius(c, 16, 0);
    lv_obj_set_style_border_width(c, 1, 0);
    lv_obj_set_style_border_color(c, lv_color_hex(SET_BORDER), 0);
    lv_obj_set_style_pad_all(c, 0, 0);
    return c;
}

#define SB_NORMAL 0
#define SB_PRIMARY 1
#define SB_DANGER 2
static lv_obj_t * mk_sbtn(lv_obj_t * p, int x, int y, int w, int h,
                          const char * s, int kind, lv_event_cb_t cb)
{
    lv_obj_t * b = lv_obj_create(p);
    lv_obj_remove_style_all(b);
    lv_obj_clear_flag(b, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_SCROLL_CHAIN | LV_OBJ_FLAG_SCROLL_MOMENTUM);
    lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(b, w, h);
    lv_obj_set_pos(b, x, y);
    lv_obj_set_style_radius(b, 12, 0);
    lv_obj_set_style_border_width(b, 1, 0);
    if (kind == SB_PRIMARY) {
        lv_obj_set_style_bg_color(b, lv_color_hex(SET_PRIMARY), 0);
        lv_obj_set_style_border_color(b, lv_color_hex(SET_PRIMARY), 0);
    } else if (kind == SB_DANGER) {
        lv_obj_set_style_bg_color(b, lv_color_hex(SET_SURF), 0);
        lv_obj_set_style_border_color(b, lv_color_hex(SET_ERR), 0);
    } else {
        lv_obj_set_style_bg_color(b, lv_color_hex(SET_RAISED), 0);
        lv_obj_set_style_border_color(b, lv_color_hex(SET_BORDER), 0);
    }
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);          /* 缺这行按钮全透明(remove_style_all 清 bg_opa) */
    if (cb) lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t * l = lv_label_create(b);
    lv_label_set_text(l, s);
    lv_obj_set_style_text_font(l, &lv_font_cjk_16, 0);
    if (kind == SB_PRIMARY)
        lv_obj_set_style_text_color(l, lv_color_hex(0x04263A), 0);
    else if (kind == SB_DANGER) {
        lv_obj_set_style_text_color(l, lv_color_hex(SET_ERR), 0);      /* 危险钮=红描边+红字 */
        lv_obj_set_style_bg_color(b, lv_color_mix(lv_color_hex(SET_ERR), lv_color_hex(SET_SURF), 120), 0); /* 淡红底 */
    } else
        lv_obj_set_style_text_color(l, lv_color_hex(SET_TXT), 0);
    lv_obj_center(l);
    return b;
}

static void toggle_set(lv_obj_t * t, int on)
{
    lv_obj_t * k = lv_obj_get_user_data(t);
    if (on) lv_obj_add_state(t, LV_STATE_CHECKED); else lv_obj_clear_state(t, LV_STATE_CHECKED);
    lv_obj_set_style_bg_color(t, on ? lv_color_hex(SET_PRIMARY) : lv_color_hex(SET_TOFF), 0);
    lv_obj_set_pos(k, on ? 22 : 2, 2);
}
static lv_obj_t * mk_toggle(lv_obj_t * p, int x, int y, int on, lv_event_cb_t cb)
{
    lv_obj_t * t = lv_obj_create(p);
    lv_obj_remove_style_all(t);
    lv_obj_clear_flag(t, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_SCROLL_CHAIN | LV_OBJ_FLAG_SCROLL_MOMENTUM);
    lv_obj_add_flag(t, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(t, 48, 28);
    lv_obj_set_pos(t, x, y);
    lv_obj_set_style_radius(t, 14, 0);
    lv_obj_set_style_bg_opa(t, LV_OPA_COVER, 0);     /* 开关轨道透明, toggle_set 只改 bg_color */
    lv_obj_add_event_cb(t, cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t * k = lv_obj_create(t);
    lv_obj_remove_style_all(k);
    lv_obj_clear_flag(k, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(k, 24, 24);
    lv_obj_set_pos(k, on ? 22 : 2, 2);
    lv_obj_set_style_radius(k, 12, 0);
    lv_obj_set_style_bg_color(k, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_user_data(t, k);
    toggle_set(t, on);
    return t;
}

static void seg_set(lv_obj_t * b, int on)
{
    lv_obj_set_style_bg_color(b, on ? lv_color_hex(SET_PRIMARY) : lv_color_hex(SET_RAISED), 0);
    lv_obj_set_style_border_color(b, on ? lv_color_hex(SET_PRIMARY) : lv_color_hex(SET_BORDER), 0);
    /* 2026-09-14 崩溃修复:user_data 被 sys_build 覆写成段下标(i)供 off_cb 用,
     * 不能再拿它当 label 指针(否则 i==sel 时把 (lv_obj_t*)i 交给 set_style →
     * get_local_style 解于 corr 对象,addr=0x23)。label 是按钮唯一子对象,
     * 直接取子对象 child0 着色,user_data 专属段下标。 */
    lv_obj_t * l = lv_obj_get_child_cnt(b) ? lv_obj_get_child(b, 0) : b;
    lv_obj_set_style_text_color(l, on ? lv_color_hex(0x04263A) : lv_color_hex(SET_TXT2), 0);
}
static lv_obj_t * mk_seg(lv_obj_t * p, int x, int y, int w, const char * s, lv_event_cb_t cb)
{
    lv_obj_t * b = lv_obj_create(p);
    lv_obj_remove_style_all(b);
    lv_obj_clear_flag(b, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_SCROLL_CHAIN | LV_OBJ_FLAG_SCROLL_MOMENTUM);
    lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(b, w, 40);
    lv_obj_set_pos(b, x, y);
    lv_obj_set_style_border_width(b, 1, 0);
    lv_obj_set_style_border_color(b, lv_color_hex(SET_BORDER), 0);
    lv_obj_set_style_radius(b, 10, 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(SET_RAISED), 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);     /* 缺这行选中高亮不显示 */
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t * l = lv_label_create(b);
    lv_label_set_text(l, s);
    lv_obj_set_style_text_font(l, &lv_font_cjk_16, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(SET_TXT2), 0);
    lv_obj_center(l);
    lv_obj_set_user_data(b, l);
    seg_set(b, 0);
    return b;
}

static lv_obj_t * mk_pass(lv_obj_t * p, int x, int y, int w, int h)
{
    lv_obj_t * ta = lv_textarea_create(p);
    lv_obj_set_size(ta, w, h);
    lv_obj_set_pos(ta, x, y);
    lv_obj_set_style_bg_color(ta, lv_color_hex(SET_RAISED), 0);
    lv_obj_set_style_bg_opa(ta, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(ta, 1, 0);
    lv_obj_set_style_border_color(ta, lv_color_hex(SET_BORDER), 0);
    lv_obj_set_style_radius(ta, 12, 0);
    lv_obj_set_style_text_color(ta, lv_color_hex(SET_TXT), 0);
    lv_obj_set_style_text_font(ta, &lv_font_cjk_16, 0);
    lv_obj_add_event_cb(ta, ta_focus_cb, LV_EVENT_CLICKED, NULL);
    /* 输入框文本垂直居中(设计稿输入值在框内居中,LVGL默认贴顶):
     * pad_bottom 去掉默认,pad_top 下推单行文本到 44px 框垂直中点。 */
    lv_obj_set_style_pad_all(ta, 0, 0);
    lv_obj_set_style_pad_top(ta, (h - 18) / 2, 0);
    lv_obj_set_style_text_align(ta, LV_TEXT_ALIGN_CENTER, 0);
    return ta;
}

/* 行分隔线:1px,设计稿 rgba(38,50,65,.6) */
static void mk_div(lv_obj_t * p, int x, int y, int w)
{
    lv_obj_t * d = lv_obj_create(p);
    lv_obj_remove_style_all(d);
    lv_obj_clear_flag(d, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_SCROLL_CHAIN |
                        LV_OBJ_FLAG_SCROLL_MOMENTUM | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(d, w, 1);
    lv_obj_set_pos(d, x, y);
    lv_obj_set_style_bg_color(d, lv_color_hex(SET_BORDER), 0);
    lv_obj_set_style_bg_opa(d, LV_OPA_60, 0);
}

/* 行前图标(设计稿 .ri):montserrat 符号字形,须单独设字体(CJK 字库无 LV_SYMBOL 段) */
static lv_obj_t * row_icon(lv_obj_t * p, int x, int y, const char * sym, uint32_t hex)
{
    lv_obj_t * l = lv_label_create(p);
    lv_label_set_text(l, sym);
    lv_obj_set_style_text_font(l, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(hex), 0);
    lv_obj_set_pos(l, x, y);
    return l;
}

/* 懒创建软键盘(2026-09-14):键盘带滚动结构,不能在切屏时急切创建。
 * 首次有输入框被点按时才在「当前激活屏」上建一次,之后复用。 */
static void settings_kb_ensure(void)
{
    if (g_kb) return;
    g_kb = lv_keyboard_create(lv_scr_act());
    lv_obj_add_flag(g_kb, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(g_kb, kb_close_cb, LV_EVENT_READY, NULL);
    lv_obj_add_event_cb(g_kb, kb_close_cb, LV_EVENT_CANCEL, NULL);
}
static void ta_focus_cb(lv_event_t * e)
{
    lv_obj_t * ta = lv_event_get_target(e);
    settings_kb_ensure();
    if (g_kb) { lv_keyboard_set_textarea(g_kb, ta); lv_obj_clear_flag(g_kb, LV_OBJ_FLAG_HIDDEN); }
}
static void kb_close_cb(lv_event_t * e) { (void)e; if (g_kb) lv_obj_add_flag(g_kb, LV_OBJ_FLAG_HIDDEN); }

static void settings_back_cb(lv_event_t * e) { (void)e; ic_ui_back(); }

/* ================= 标签页 ================= */
static void tab_show(int i)
{
    for (int k = 0; k < IC_TAB_N; k++) {
        lv_obj_add_flag(g_panel[k], LV_OBJ_FLAG_HIDDEN);
        int sel = (k == i);
        lv_obj_set_style_bg_opa(g_tab_btns[k], sel ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        lv_obj_set_style_bg_color(g_tab_btns[k], lv_color_hex(SET_RAISED), 0);
        lv_obj_t * tl = lv_obj_get_child(g_tab_btns[k], 0);
        if (tl) lv_obj_set_style_text_color(tl, sel ? lv_color_hex(SET_TXT) : lv_color_hex(SET_TXT2), 0);
        if (sel) lv_obj_clear_flag(g_tab_accent[k], LV_OBJ_FLAG_HIDDEN);
        else     lv_obj_add_flag(g_tab_accent[k], LV_OBJ_FLAG_HIDDEN);
    }
    lv_obj_clear_flag(g_panel[i], LV_OBJ_FLAG_HIDDEN);
    /* 进入 tab 刷新实时数据 */
    ic_settings_refresh(i);
}
static void tab_cb(lv_event_t * e)
{
    tab_show((int)(intptr_t)lv_obj_get_user_data(lv_event_get_target(e)));
}

/* ================= 智能家居 ================= */
static lv_obj_t * g_ha_conn, * g_ha_connL, * g_ha_srv, * g_ha_ent, * g_ha_onl, * g_ha_web, * g_ha_dot;
static void ha_refresh(void)
{
    if (!g_ha_conn) return;
    int con = ic_entity_is_ha_connected();
    /* ● 是 Unicode,内嵌 CJK 字库没有该字形 → 用真实色块圆点做连接状态色标 */
    if (g_ha_dot) lv_obj_set_style_bg_color(g_ha_dot, con ? lv_color_hex(SET_OK) : lv_color_hex(SET_ERR), 0);
    lv_label_set_text(g_ha_connL, con ? "已连接" : "未连接");
    lv_label_set_text(g_ha_conn, con ? "在线" : "离线");
    if (g_ha_conn) lv_obj_set_style_text_color(g_ha_conn, con ? lv_color_hex(SET_OK) : lv_color_hex(SET_ERR), 0);
    char b[96]; const ic_ha_cfg_t * h = ic_cfg_ha();
    snprintf(b, sizeof(b), "%s:%d", h->host, h->port);
    lv_label_set_text(g_ha_srv, b);
    int total = ic_entity_count(), onl = 0;
    for (int i = 0; i < total; i++) {
        const ic_entity_t * e = ic_entity_get(i);
        if (e && e->enabled && e->is_on) onl++;
    }
    lv_label_set_text_fmt(g_ha_ent, "%d", total);
    lv_label_set_text_fmt(g_ha_onl, "%d", onl);
    char ip[32] = "-";
    char st[256]; if (ic_eth_status(st, sizeof(st)) >= 0) {
        char * x = strstr(st, "ip="); if (x) sscanf(x, "ip=%31s", ip);
    }
    snprintf(b, sizeof(b), "%s:8080", ip);   /* Web 管理地址 */
    lv_label_set_text(g_ha_web, b);
}
static void ha_sync_cb(lv_event_t * e) { (void)e; ic_entity_sync_init(); ha_refresh(); }
static void ha_build(lv_obj_t * p)
{
    /* 左卡:Home Assistant 388 高(对齐绝对定位设计稿) */
    lv_obj_t * c = mk_card(p, 24, CT, 340, 488);
    txt(c, 20, 16, "Home Assistant", 1, SET_TXT);
    /* 三行条目在 54px 行带内垂直居中(icon+title 下移 ~18px) */
    row_icon(c, 20, 70, LV_SYMBOL_HOME, SET_PRIMARY);
    txt(c, 56, 69, "智能家居", 0, SET_TXT);
    g_ha_connL = txt(c, 180, 69, "", 0, SET_TXT);
    mk_div(c, 20, 102, 300);                                /* 行分隔 */
    row_icon(c, 20, 128, LV_SYMBOL_WIFI, SET_PRIMARY);
    txt(c, 56, 127, "服务器地址", 0, SET_TXT);
    g_ha_srv = txt(c, 180, 127, "", 0, SET_VAL);
    mk_div(c, 20, 160, 300);
    row_icon(c, 20, 186, LV_SYMBOL_OK, SET_OK);
    txt(c, 56, 185, "连接状态", 0, SET_TXT);
    g_ha_dot = lv_obj_create(c);                            /* 连接状态色标圆点 */
    lv_obj_remove_style_all(g_ha_dot);
    lv_obj_clear_flag(g_ha_dot, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(g_ha_dot, 10, 10);
    lv_obj_set_pos(g_ha_dot, 170, 183);
    lv_obj_set_style_radius(g_ha_dot, 5, 0);
    lv_obj_set_style_bg_color(g_ha_dot, lv_color_hex(SET_OK), 0);
    lv_obj_set_style_bg_opa(g_ha_dot, LV_OPA_COVER, 0);
    g_ha_conn = txt(c, 186, 185, "", 0, SET_VAL);

    /* 两格统计(y236) */
    int cx = 20, cw = 146;
    for (int i = 0; i < 2; i++) {
        lv_obj_t * cell = lv_obj_create(c);
        lv_obj_remove_style_all(cell);
        lv_obj_clear_flag(cell, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_size(cell, cw, 96);
        lv_obj_set_pos(cell, cx, 236);
        lv_obj_set_style_bg_color(cell, lv_color_hex(SET_RAISED), 0);
        lv_obj_set_style_bg_opa(cell, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(cell, 1, 0);
        lv_obj_set_style_border_color(cell, lv_color_hex(SET_BORDER), 0);
        lv_obj_set_style_radius(cell, 12, 0);
        lv_obj_set_style_pad_all(cell, 0, 0);
        if (i == 0) {
            g_ha_ent = txt(cell, 0, 26, "0", 1, SET_TXT);   lv_obj_set_x(g_ha_ent, (cw - 48) / 2);
            lv_obj_t * lb = txt(cell, 0, 66, "实体数量", 0, SET_TXT2); lv_obj_set_x(lb, (cw - 64) / 2);
        } else {
            g_ha_onl = txt(cell, 0, 26, "0", 1, SET_OK);     lv_obj_set_x(g_ha_onl, (cw - 48) / 2);
            lv_obj_t * lb = txt(cell, 0, 66, "在线设备", 0, SET_TXT2); lv_obj_set_x(lb, (cw - 64) / 2);
        }
        cx += cw + 12;
    }

    /* 右:同步(上) + 说明(下) */
    lv_obj_t * cs = mk_card(p, 378, CT, 622, 180);
    txt(cs, 20, 16, "同步", 1, SET_TXT);
    mk_sbtn(cs, 20, 54, 582, 48, "同步设备", SB_NORMAL, ha_sync_cb);
    mk_sbtn(cs, 20, 110, 582, 48, "重新连接", SB_NORMAL, ha_sync_cb);

    lv_obj_t * ci = mk_card(p, 378, CT + 194, 622, 294);
    txt(ci, 20, 16, "说明", 1, SET_TXT);
    lv_obj_t * note = txt(ci, 20, 48,
        "通过 Home Assistant API 同步实体并生成首页卡片,\n"
        "实体全量自动发现、在线/离线实时区分。\n"
        "更多实体管理请从 Web 管理平台控制:", 0, SET_TXT2);
    lv_obj_set_width(note, 582);
    lv_label_set_long_mode(note, LV_LABEL_LONG_WRAP);
    /* 本机管理地址框 */
    lv_obj_t * wb = lv_obj_create(ci);
    lv_obj_remove_style_all(wb);
    lv_obj_clear_flag(wb, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(wb, 582, 88);
    lv_obj_set_pos(wb, 20, 172);
    lv_obj_set_style_bg_color(wb, lv_color_hex(SET_RAISED), 0);
    lv_obj_set_style_bg_opa(wb, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(wb, 12, 0);
    lv_obj_set_style_border_width(wb, 1, 0);
    lv_obj_set_style_border_color(wb, lv_color_hex(SET_BORDER), 0);
    txt(wb, 16, 16, "本机管理地址", 0, SET_TXT);
    txt(wb, 16, 44, "请在局域网浏览器访问", 0, SET_TXT2);
    g_ha_web = txt(wb, 340, 30, "", 1, 0);           /* 往左靠,不贴右边缘 */
    lv_obj_set_style_text_color(g_ha_web, lv_color_hex(SET_PRIMARY), 0);
    ha_refresh();
}

/* ================= 系统 ================= */
static lv_obj_t * g_lang_so, * g_lang_tw;
static lv_obj_t * g_dnd_tg;
static lv_obj_t * g_br_slider, * g_br_val;
static lv_obj_t * g_off_seg[4];
static lv_obj_t * g_eng_ta[4];

static void lang_ui(void)
{
    int zh = ic_cfg_app()->lang ? 1 : 0;   /* lv: 0 简 / 1 繁 */
    lv_obj_set_style_bg_color(g_lang_so, zh ? lv_color_hex(SET_RAISED) : lv_color_hex(SET_PRIMARY), 0);
    lv_obj_set_style_bg_color(g_lang_tw, zh ? lv_color_hex(SET_PRIMARY) : lv_color_hex(SET_RAISED), 0);
}
static void lang_so_cb(lv_event_t * e){ (void)e; ic_app_cfg_t c=*ic_cfg_app(); c.lang=0; ic_cfg_app_set(&c); lang_ui(); }
static void lang_tw_cb(lv_event_t * e){ (void)e; ic_app_cfg_t c=*ic_cfg_app(); c.lang=1; ic_cfg_app_set(&c); lang_ui(); }

static void dnd_cb(lv_event_t * e)
{
    lv_obj_t * t = lv_event_get_target(e);
    int on = !lv_obj_has_state(t, LV_STATE_CHECKED);
    toggle_set(t, on);
    ic_action_set(IC_SW_DND, on, 0);
    ic_app_cfg_t c = *ic_cfg_app(); c.dnd = on; ic_cfg_app_set(&c);
}

static void br_cb(lv_event_t * e)
{
    lv_event_code_t code = lv_event_get_code(e);
    int v = (int)lv_slider_get_value(g_br_slider);
    if (code == LV_EVENT_VALUE_CHANGED) {
        ic_screen_set_backlight_duty(v);
        lv_label_set_text_fmt(g_br_val, "%d%%", v);
    } else if (code == LV_EVENT_RELEASED) {
        ic_app_cfg_t c = *ic_cfg_app(); c.brightness = v; ic_cfg_app_set(&c);
    }
}

static int g_auto_min_sel = 0;
static void off_cb(lv_event_t * e)
{
    lv_obj_t * b = lv_event_get_target(e);
    int idx = (int)(intptr_t)lv_obj_get_user_data(b);
    for (int i = 0; i < 4; i++) seg_set(g_off_seg[i], i == idx);
    static const int mins[4] = { 0, 1, 3, 5 };
    g_auto_min_sel = idx;
    ic_app_cfg_t c = *ic_cfg_app(); c.auto_off_min = mins[idx]; ic_cfg_app_set(&c);
}

static void reboot_do_cb(lv_event_t * e) { (void)e; system("sync; sleep 1; reboot &"); }

/* 重启/恢复出厂 二次确认(2026-09-29 用户要求)。设置页无视频,弹窗居中即可。 */
static void reboot_cb(lv_event_t * e)
{
    (void)e;
    ic_win_confirm(272, 180, 480, 220, "确认重启设备?\n未保存的设置可能丢失",
                   "确认重启", CLR_DANGER, reboot_do_cb);
}

/* 恢复出厂:清掉本机持久配置(HA/工程/应用/黑名单/相机/卡片)→ 重启。
 * 只删 /etc/config/intercom,不碰系统配置,避免误清网络等。 */
static void factory_do_cb(lv_event_t * e)
{
    (void)e;
    system("rm -f " IC_CFG_DIR "/ha_config.json " IC_CFG_DIR "/eng.json "
           IC_CFG_DIR "/app.json " IC_CFG_DIR "/blacklist "
           IC_CFG_DIR "/cameras.json " IC_CFG_DIR "/ha_cards.json "
           IC_CFG_DIR "/eth.conf; sync; sleep 1; reboot &");
}

static void factory_cb(lv_event_t * e)
{
    (void)e;
    ic_win_confirm(272, 160, 480, 240,
                   "确认恢复出厂设置?\n将清空 HA/工程/门禁等全部配置并重启",
                   "确认恢复", CLR_DANGER, factory_do_cb);
}

static void eng_save_cb(lv_event_t * e)
{
    (void)e;
    ic_eng_cfg_t g = *ic_cfg_eng();
    const char * t = lv_textarea_get_text(g_eng_ta[0]);
    snprintf(g.code, sizeof(g.code), "%s", t ? t : "");
    t = lv_textarea_get_text(g_eng_ta[1]);
    snprintf(g.estate, sizeof(g.estate), "%s", t ? t : "");
    t = lv_textarea_get_text(g_eng_ta[2]);
    snprintf(g.platform, sizeof(g.platform), "%s", t ? t : "");
    t = lv_textarea_get_text(g_eng_ta[3]);
    snprintf(g.mgmt, sizeof(g.mgmt), "%s", t ? t : "");
    ic_cfg_eng_set(&g);
}

static void sys_build(lv_obj_t * p)
{
    /* 左:偏好设置(lang top48 / 免扰 top106 / 亮度 top164 / 自动息屏 top228 / 按钮 top420)*/
    lv_obj_t * c = mk_card(p, 24, CT, 340, 488);
    txt(c, 20, 16, "偏好设置", 1, SET_TXT);

    row_icon(c, 20, 68, LV_SYMBOL_KEYBOARD, SET_PRIMARY);
    txt(c, 52, 67, "语言", 0, SET_TXT);                  /* 54px 行带居中 */
    g_lang_so = mk_sbtn(c, 160, 55, 76, 44, "简体", SB_NORMAL, lang_so_cb);
    g_lang_tw = mk_sbtn(c, 244, 55, 76, 44, "繁体", SB_NORMAL, lang_tw_cb);
    mk_div(c, 20, 104, 300);                             /* 行分隔 */

    row_icon(c, 20, 122, LV_SYMBOL_BELL, SET_PRIMARY);
    txt(c, 52, 121, "免扰", 0, SET_TXT);                 /* 行带居中 */
    g_dnd_tg = mk_toggle(c, 272, 121, ic_cfg_app()->dnd, dnd_cb);
    mk_div(c, 20, 162, 300);

    row_icon(c, 20, 186, LV_SYMBOL_TINT, SET_PRIMARY);
    txt(c, 52, 185, "屏幕亮度", 0, SET_TXT);             /* 行带居中 */
    g_br_val = txt(c, 272, 194, "", 0, SET_VAL);
    lv_label_set_text_fmt(g_br_val, "%d%%", ic_cfg_app()->brightness);
    g_br_slider = lv_slider_create(c);
    lv_obj_set_size(g_br_slider, 118, 24);               /* HTML sld(148,200,118,6) */
    lv_obj_set_pos(g_br_slider, 148, 198);
    lv_slider_set_range(g_br_slider, 0, 100);
    lv_slider_set_value(g_br_slider, ic_cfg_app()->brightness, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(g_br_slider, lv_color_hex(SET_RAISED), LV_PART_MAIN);
    lv_obj_set_style_bg_color(g_br_slider, lv_color_hex(SET_PRIMARY), LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(g_br_slider, lv_color_hex(0xFFFFFF), LV_PART_KNOB);
    lv_obj_set_style_border_width(g_br_slider, 0, LV_PART_MAIN);
    lv_obj_add_event_cb(g_br_slider, br_cb, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(g_br_slider, br_cb, LV_EVENT_RELEASED, NULL);

    /* 自动息屏 block(20,228,300,120),seg 置 y272 */
    mk_div(c, 20, 226, 300);
    row_icon(c, 20, 229, LV_SYMBOL_POWER, SET_PRIMARY);
    txt(c, 52, 228, "自动息屏", 0, SET_TXT);
    txt(c, 52, 250, "无操作进入锁屏;选「常亮」不自动熄屏", 0, SET_TXT2);
    const char * segs[4] = { "常亮", "1 分钟", "3 分钟", "5 分钟" };
    int sx = 20;                              /* HTML 段:20/95/170/245 w67 */
    static const int mins[4] = { 0, 1, 3, 5 };
    int cur = ic_cfg_app()->auto_off_min; int sel = 0;
    for (int i = 0; i < 4; i++) { if (mins[i] == cur) sel = i; }
    for (int i = 0; i < 4; i++) {
        g_off_seg[i] = mk_seg(c, sx, 272, 67, segs[i], off_cb);
        lv_obj_set_user_data(g_off_seg[i], (void *)(intptr_t)i);
        sx += 75;
        if (i == sel) { seg_set(g_off_seg[i], 1); g_auto_min_sel = i; }
    }

    /* 底部操作(top420) */
    mk_sbtn(c, 20, 420, 148, 48, "重启设备", SB_NORMAL, reboot_cb);
    mk_sbtn(c, 176, 420, 144, 48, "恢复出厂", SB_DANGER, factory_cb);

    /* 右:平台配置(rows top52/116/180/244,保存(402,316,200,44)) */
    lv_obj_t * r = mk_card(p, 378, CT, 622, 488);
    txt(r, 20, 16, "平台配置", 1, SET_TXT);
    const ic_eng_cfg_t * g = ic_cfg_eng();
    const char * names[4] = { "本机地址", "物业中心地址", "平台服务器", "管理机地址" };
    const char * descs[4] = { "本设备系统编码", "物业后台管理中心", "对讲平台接入地址", "楼栋 / 管理机" };
    const char * vals[4] = { g->code, g->estate, g->platform, g->mgmt };
    const char * icons[4] = { LV_SYMBOL_USB, LV_SYMBOL_HOME, LV_SYMBOL_DOWNLOAD, LV_SYMBOL_SETTINGS };
    int yy = 52;
    for (int i = 0; i < 4; i++) {
        /* 图标+标题+副标题垂直居中于 64px 行带,与右侧 44px passbox 底对齐:
         * 行带中心=yy+32 → 图标(20px)顶=yy+22,标题=yy+12,副标题=yy+32。 */
        row_icon(r, 20, yy + 22, icons[i], SET_PRIMARY);
        txt(r, 52, yy + 12, names[i], 0, SET_TXT);
        txt(r, 52, yy + 32, descs[i], 0, SET_TXT2);
        g_eng_ta[i] = mk_pass(r, 402, yy + 10, 200, 44);
        lv_textarea_set_text(g_eng_ta[i], vals[i]);
        mk_div(r, 20, yy + 58, 582);                       /* 行分隔 */
        yy += 64;
    }
    mk_sbtn(r, 402, yy + 8, 200, 44, "保存", SB_PRIMARY, eng_save_cb);
    lang_ui();
}

/* ================= 网络 ================= */
static lv_obj_t * g_net_dhcp, * g_net_static;
static lv_obj_t * g_e_ip, * g_e_mask, * g_e_gw, * g_e_dns;
static lv_obj_t * g_net_st_lbl, * g_mode_note;
static int g_mode_dhcp = 1;

/* 从 "link=.. ip=.. mask=.. gw=.. mac=.." 状态串取某键的值 */
static const char * net_kv(const char * st, const char * key, char * out, int n)
{
    const char * p = strstr(st, key);
    if (!p) { out[0] = 0; return out; }
    const char * v = p + strlen(key);
    if (*v != '=') { out[0] = 0; return out; }
    v++;
    int i = 0;
    while (i < n - 1 && *v && *v != ' ') out[i++] = *v++;
    out[i] = 0;
    return out;
}
static void net_st_refresh(void)
{
    char st[256];
    if (ic_eth_status(st, sizeof(st)) < 0) snprintf(st, sizeof(st), "link=down");
    /* 只显示「连接 / 未连接」,不暴露 link=up ip=.. 内部串 */
    { char link[8]; net_kv(st, "link", link, sizeof link);
      lv_label_set_text(g_net_st_lbl, (link[0]=='u' && link[1]=='p') ? "连接" : "未连接"); }
    /* DHCP 联机时,把路由器实际分配的地址实时回填地址配置(只读展示,不覆盖 STATIC) */
    if (g_mode_dhcp && g_e_ip) {
        char ip[32], mk[32], gw[32];
        net_kv(st, "ip", ip, sizeof ip);
        net_kv(st, "mask", mk, sizeof mk);
        net_kv(st, "gw", gw, sizeof gw);
        if (ip[0]) lv_textarea_set_text(g_e_ip, ip);
        if (mk[0]) lv_textarea_set_text(g_e_mask, mk);
        if (gw[0]) lv_textarea_set_text(g_e_gw, gw);
    }
}
static void net_mode_ui(int dhcp)
{
    g_mode_dhcp = dhcp;
    lv_obj_set_style_bg_color(g_net_dhcp, dhcp ? lv_color_hex(SET_PRIMARY) : lv_color_hex(SET_RAISED), 0);
    lv_obj_set_style_bg_color(g_net_static, dhcp ? lv_color_hex(SET_RAISED) : lv_color_hex(SET_PRIMARY), 0);
    lv_obj_set_style_text_color(g_net_dhcp, dhcp ? lv_color_hex(0x04263A) : lv_color_hex(SET_TXT), 0);
    lv_obj_set_style_text_color(g_net_static, dhcp ? lv_color_hex(SET_TXT) : lv_color_hex(0x04263A), 0);
    /* dhcp=1 只读(地址由路由器分配);disabled 态置灰 + 不可编辑 */
    if (dhcp) {
        lv_obj_add_state(g_e_ip, LV_STATE_DISABLED);
        lv_obj_add_state(g_e_mask, LV_STATE_DISABLED);
        lv_obj_add_state(g_e_gw, LV_STATE_DISABLED);
        lv_obj_add_state(g_e_dns, LV_STATE_DISABLED);
    } else {
        lv_obj_clear_state(g_e_ip, LV_STATE_DISABLED);
        lv_obj_clear_state(g_e_mask, LV_STATE_DISABLED);
        lv_obj_clear_state(g_e_gw, LV_STATE_DISABLED);
        lv_obj_clear_state(g_e_dns, LV_STATE_DISABLED);
    }
    lv_label_set_text(g_mode_note, dhcp ? "DHCP 模式:地址由路由器自动分配"
                                        : "STATIC 手动设置静态地址,不自动获取");
}
static void net_dhcp_cb(lv_event_t * e){ (void)e; net_mode_ui(1); }
static void net_static_cb(lv_event_t * e){ (void)e; net_mode_ui(0); }
static void net_apply_cb(lv_event_t * e)
{
    (void)e;
    const char * ip = lv_textarea_get_text(g_e_ip), * mk = lv_textarea_get_text(g_e_mask);
    const char * gw = lv_textarea_get_text(g_e_gw), * dns = lv_textarea_get_text(g_e_dns);
    ic_eth_apply(g_mode_dhcp, ip[0] ? ip : NULL, mk[0] ? mk : NULL, gw[0] ? gw : NULL, dns[0] ? dns : NULL);
    net_st_refresh();
}
static void net_relink_cb(lv_event_t * e)
{
    (void)e;
    ic_eth_start();
    net_st_refresh();
}
static void net_build(lv_obj_t * p)
{
    lv_obj_t * c = mk_card(p, 24, CT, 340, 300);
    txt(c, 20, 16, "网络接口", 1, SET_TXT);
    row_icon(c, 20, 73, LV_SYMBOL_DRIVE, SET_PRIMARY);
    txt(c, 52, 72, "连接方式", 0, SET_TXT);              /* 58 带垂直居中(+18) */
    txt(c, 220, 72, "Ethernet", 0, SET_VAL);
    mk_div(c, 20, 106, 300);                             /* 行分隔 */
    row_icon(c, 20, 129, LV_SYMBOL_WIFI, SET_PRIMARY);
    txt(c, 52, 128, "网络状态", 0, SET_TXT);             /* 58 带垂直居中 */
    g_net_st_lbl = txt(c, 220, 128, "", 0, SET_VAL);
    mk_div(c, 20, 164, 300);
    row_icon(c, 20, 169, LV_SYMBOL_SETTINGS, SET_PRIMARY);
    txt(c, 52, 168, "配置模式", 0, SET_TXT);             /* row top168 */
    txt(c, 20, 194, "DHCP 自动 / Static 手动", 0, SET_TXT2);
    g_net_dhcp    = mk_sbtn(c, 24, 226, 142, 44, "DHCP",   SB_NORMAL, net_dhcp_cb);
    g_net_static  = mk_sbtn(c, 174, 226, 142, 44, "STATIC", SB_NORMAL, net_static_cb);
    g_mode_note   = txt(c, 24, 282, "", 0, SET_TXT2);

    lv_obj_t * r = mk_card(p, 378, CT, 622, 300);
    txt(r, 20, 16, "地址配置", 1, SET_TXT);
    const char * names[4] = { "IP 地址", "子网掩码", "网关", "DNS" };
    const char * nicons[4] = { LV_SYMBOL_GPS, LV_SYMBOL_SHUFFLE, LV_SYMBOL_RIGHT, LV_SYMBOL_BARS };
    lv_obj_t * tas[4] = { 0 };
    int yy = 60;                       /* HTML rows 60/116/172/228 */
    for (int i = 0; i < 4; i++) {
        /* 图标+标题垂直居中于 56px 行带:行带中心=yy+28 → 图标(20px)顶=yy+18 */
        row_icon(r, 20, yy + 18, nicons[i], SET_PRIMARY);
        txt(r, 52, yy + 20, names[i], 0, SET_TXT);   /* 标题在 56px 行带内垂直居中 */
        lv_obj_t * ta = mk_pass(r, 352, yy + 4, 250, 44);
        tas[i] = ta;
        mk_div(r, 20, yy + 50, 582);                   /* 行分隔 */
        yy += 56;
    }
    g_e_ip = tas[0]; g_e_mask = tas[1]; g_e_gw = tas[2]; g_e_dns = tas[3];
    int dhcp = 1; char ip[32]="",mk[32]="",gw[32]="",dns[32]="";
    if (ic_eth_cfg_get(&dhcp, ip,sizeof ip, mk,sizeof mk, gw,sizeof gw, dns,sizeof dns) == 0) {
        lv_textarea_set_text(g_e_ip, ip); lv_textarea_set_text(g_e_mask, mk);
        lv_textarea_set_text(g_e_gw, gw); lv_textarea_set_text(g_e_dns, dns);
    }
    net_mode_ui(dhcp);
    net_st_refresh();

    /* 底部操作行(top412,HTML band) */
    lv_obj_t * b = mk_card(p, 24, CT + 312, 976, 120);
    mk_sbtn(b, 20, 36, 160, 48, "重新连接", SB_NORMAL, net_relink_cb);
    txt(b, 200, 58, "修改后点击「应用」写入系统并即时生效", 0, SET_TXT2);
    mk_sbtn(b, 796, 36, 160, 48, "应用", SB_PRIMARY, net_apply_cb);
}

/* ================= Wi-Fi ================= */
/* 对照设计稿(settings_v3 sc-wifi):
 * 左卡: 名称 + "2.4GHz · 已连接" 副行,信息盒(信号强度/IP 地址/安全类型),断开按钮
 * 右卡: 可用 Wi-Fi 列表,每项 = 图标 + 名称 + 加密方式 + 信号强度 chip
 */
static lv_obj_t * g_wifi_name, * g_wifi_sub, * g_wifi_sig, * g_wifi_ip, * g_wifi_sec;
static lv_obj_t * g_wifi_list;
static lv_obj_t * g_psk_ta, * g_eyelbl;
static lv_obj_t * g_modal, * g_modal_ssid;
static char g_net[IC_NET_MAX][IC_NET_LEN];      /* ssid */
static char g_net_sec[IC_NET_MAX][IC_NET_LEN];  /* 加密方式 */
static int  g_net_sig[IC_NET_MAX];              /* 信号 dBm */
static int g_net_n = 0;
static char s_sel_ssid[IC_NET_LEN];
static int s_wifi_scanned = 0;   /* 首次进入 Wi-Fi tab 自动触发一次扫描 */
static char s_cur_ssid[IC_NET_LEN] = "";   /* 当前连接 ssid,列表内高亮"已连接" */

/* dBm -> 设计稿强度文案(≥-50 优秀,≥-65 良好,≥-75 一般,其余 较弱) */
static const char * wifi_sig_txt(int dbm)
{
    if (dbm >= -50) return "优秀";
    if (dbm >= -65) return "良好";
    if (dbm >= -75) return "一般";
    return "较弱";
}

static void wifi_cur_refresh(void)
{
    char st[192] = "";
    ic_wifi_status(st, sizeof(st));
    char ssid[64] = "", ip[32] = "", band[16] = "", sec[32] = "", rssi[16] = "";
    /* status 串 "SSID=.. IP=.. state=.. band=.. sec=.. rssi=.." 逐字段扫 */
    char * t = st;
    while (t && *t) {
        char * sp = strchr(t, ' ');
        int len = sp ? (int)(sp - t) : (int)strlen(t);
        if (strncmp(t, "SSID=", 5) == 0)  { int n = len - 5; if (n > 63) n = 63; memcpy(ssid, t + 5, n); ssid[n] = 0; }
        else if (strncmp(t, "IP=", 3) == 0)  { int n = len - 3; if (n > 31) n = 31; memcpy(ip, t + 3, n); ip[n] = 0; }
        else if (strncmp(t, "band=", 5) == 0){ int n = len - 5; if (n > 15) n = 15; memcpy(band, t + 5, n); band[n] = 0; }
        else if (strncmp(t, "sec=", 4) == 0) { int n = len - 4; if (n > 31) n = 31; memcpy(sec, t + 4, n); sec[n] = 0; }
        else if (strncmp(t, "rssi=", 5) == 0){ int n = len - 5; if (n > 15) n = 15; memcpy(rssi, t + 5, n); rssi[n] = 0; }
        t = sp ? sp + 1 : NULL;
    }
    int on = strstr(st, "state=COMPLETED") != NULL;
    char nbuf[IC_NET_LEN];
    if (on && ssid[0]) {
        snprintf(nbuf, sizeof(nbuf), "%s", ssid);
        snprintf(s_cur_ssid, sizeof(s_cur_ssid), "%s", ssid);
        lv_obj_set_style_text_color(g_wifi_name, lv_color_hex(SET_TXT), 0);
    } else {
        snprintf(nbuf, sizeof(nbuf), "未连接 Wi-Fi");
        s_cur_ssid[0] = 0;
        lv_obj_set_style_text_color(g_wifi_name, lv_color_hex(SET_TXT2), 0);
    }
    lv_label_set_text(g_wifi_name, nbuf);
    if (on) {
        char sub[64];
        snprintf(sub, sizeof(sub), "%s · 已连接", band[0] ? band : "--");
        lv_label_set_text(g_wifi_sub, sub);
        lv_obj_set_style_text_color(g_wifi_sub, lv_color_hex(SET_OK), 0);
        lv_label_set_text(g_wifi_sig, wifi_sig_txt(atoi(rssi)));
        lv_label_set_text(g_wifi_ip,  ip[0] ? ip : "--");
        lv_label_set_text(g_wifi_sec, sec[0] ? sec : "--");
    } else {
        lv_label_set_text(g_wifi_sub, "未连接");
        lv_obj_set_style_text_color(g_wifi_sub, lv_color_hex(SET_TXT2), 0);
        lv_label_set_text(g_wifi_sig, "--");
        lv_label_set_text(g_wifi_ip,  "--");
        lv_label_set_text(g_wifi_sec, "--");
    }
}
static void wifi_eye_cb(lv_event_t * e)
{
    (void)e;
    static int pw = 1; pw = !pw;               /* 1=打码(默认) 0=明文 */
    lv_textarea_set_password_mode(g_psk_ta, pw);
    if (g_eyelbl) lv_label_set_text(g_eyelbl, pw ? "明文" : "打码");
}
static void wifi_item_cb(lv_event_t * e)
{
    int idx = (int)(intptr_t)lv_obj_get_user_data(lv_event_get_target(e));
    if (idx < 0 || idx >= g_net_n) return;
    snprintf(s_sel_ssid, sizeof(s_sel_ssid), "%s", g_net[idx]);
    lv_label_set_text(g_modal_ssid, s_sel_ssid);
    lv_textarea_set_text(g_psk_ta, "");
    lv_obj_clear_flag(g_modal, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(g_modal);
}
static void wifi_scan_cb(lv_event_t * e)
{
    (void)e;
    lv_obj_clean(g_wifi_list);
    g_net_n = 0;
    char body[4096];
    if (ic_wifi_scan(body, sizeof(body)) >= 0) {
        char * line = strtok(body, "\n");
        while (line && g_net_n < IC_NET_MAX) {
            /* 每行: ssid|signal|freq|sec */
            char * f1 = strchr(line, '|');
            if (!f1) { line = strtok(NULL, "\n"); continue; }
            char * f2 = strchr(f1 + 1, '|');
            char * f3 = f2 ? strchr(f2 + 1, '|') : NULL;
            if (!f3) break;
            *f1 = 0;
            char ssid[IC_NET_LEN]; snprintf(ssid, sizeof(ssid), "%s", line);
            int sig = atoi(f1 + 1), freq = atoi(f2 + 1);
            char sec[IC_NET_LEN]; snprintf(sec, sizeof(sec), "%s", f3 + 1);
            if (!ssid[0] || strcmp(ssid, "<hidden>") == 0)
                snprintf(ssid, sizeof(ssid), "(隐藏网络)");
            snprintf(g_net[g_net_n], IC_NET_LEN, "%s", ssid);
            snprintf(g_net_sec[g_net_n], IC_NET_LEN, "%s", sec);
            g_net_sig[g_net_n] = sig;

            /* 行: 图标 + 名称 + 加密 + 信号 chip */
            lv_obj_t * row = lv_obj_create(g_wifi_list);
            lv_obj_remove_style_all(row);
            lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_SCROLL_CHAIN | LV_OBJ_FLAG_SCROLL_MOMENTUM);
            lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_set_size(row, 582, 54);
            lv_obj_set_pos(row, 0, g_net_n * 60);
            lv_obj_set_style_bg_color(row, lv_color_hex(SET_RAISED), 0);
            lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
            lv_obj_set_style_border_width(row, 1, 0);
            lv_obj_set_style_border_color(row, s_cur_ssid && strcmp(ssid, s_cur_ssid) == 0
                                          ? lv_color_hex(SET_PRIMARY) : lv_color_hex(SET_BORDER), 0);
            lv_obj_set_style_radius(row, 12, 0);
            lv_obj_set_user_data(row, (void *)(intptr_t)g_net_n);
            lv_obj_add_event_cb(row, wifi_item_cb, LV_EVENT_CLICKED, NULL);
            lv_obj_t * ic = lv_label_create(row);       /* 设计稿 .wif ◉ 图标 */
            lv_label_set_text(ic, LV_SYMBOL_WIFI);
            lv_obj_set_style_text_font(ic, &lv_font_montserrat_16, 0);
            lv_obj_set_style_text_color(ic, lv_color_hex(SET_TXT2), 0);
            lv_obj_set_align(ic, LV_ALIGN_LEFT_MID);
            lv_obj_set_x(ic, 16);
            lv_obj_t * nm = lv_label_create(row);
            lv_label_set_text(nm, ssid);
            lv_obj_set_style_text_font(nm, &lv_font_cjk_16, 0);
            lv_obj_set_style_text_color(nm, lv_color_hex(SET_TXT), 0);
            lv_obj_align(nm, LV_ALIGN_LEFT_MID, 46, -10);
            lv_obj_t * se = lv_label_create(row);
            lv_label_set_text(se, g_net_sec[g_net_n]);
            lv_obj_set_style_text_font(se, &lv_font_cjk_16, 0);
            lv_obj_set_style_text_color(se, lv_color_hex(SET_TXT2), 0);
            lv_obj_align(se, LV_ALIGN_LEFT_MID, 46, 10);
            int is_cur = s_cur_ssid && strcmp(ssid, s_cur_ssid) == 0;
            const char * chip_txt = is_cur ? "已连接" : wifi_sig_txt(sig);
            lv_obj_t * chip = lv_obj_create(row);
            lv_obj_remove_style_all(chip);
            lv_obj_clear_flag(chip, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
            lv_obj_set_size(chip, 70, 24);
            lv_obj_align(chip, LV_ALIGN_RIGHT_MID, 0, 0);
            lv_obj_set_style_radius(chip, 12, 0);
            lv_obj_set_style_bg_color(chip, lv_color_hex(is_cur ? SET_OK : SET_RAISED), 0);
            lv_obj_set_style_bg_opa(chip, LV_OPA_COVER, 0);
            lv_obj_t * cl = lv_label_create(chip);
            lv_label_set_text(cl, chip_txt);
            lv_obj_set_style_text_font(cl, &lv_font_cjk_16, 0);
            lv_obj_set_style_text_color(cl, lv_color_hex(is_cur ? 0x04263A : SET_TXT2), 0);
            lv_obj_center(cl);
            g_net_n++;
            line = strtok(NULL, "\n");
        }
    }
    if (g_net_n == 0) {
        lv_obj_t * l = lv_label_create(g_wifi_list);
        lv_label_set_text(l, "未发现 Wi-Fi 网络");
        lv_obj_set_style_text_font(l, &lv_font_cjk_16, 0);
        lv_obj_set_style_text_color(l, lv_color_hex(SET_VAL), 0);
        lv_obj_set_pos(l, 0, 0);
    }
}
static void wifi_conn_cb(lv_event_t * e)
{
    (void)e;
    const char * psk = lv_textarea_get_text(g_psk_ta);
    ic_wifi_connect(s_sel_ssid, psk ? psk : "");
    lv_obj_add_flag(g_modal, LV_OBJ_FLAG_HIDDEN);
    wifi_cur_refresh();
}
static void wifi_modal_hide_cb(lv_event_t * e) { (void)e; lv_obj_add_flag(g_modal, LV_OBJ_FLAG_HIDDEN); }
static void wifi_disconn_cb(lv_event_t * e) { (void)e; ic_wifi_disconnect(); wifi_cur_refresh(); }
static void wifi_forget_cb(lv_event_t * e)  { (void)e; ic_wifi_forget(); wifi_cur_refresh(); }
static void wifi_autoconn_cb(lv_event_t * e)
{
    lv_obj_t * t = lv_event_get_target(e);
    int on = !lv_obj_has_state(t, LV_STATE_CHECKED);
    toggle_set(t, on);
    ic_app_cfg_t c = *ic_cfg_app(); c.wifi_auto = on; ic_cfg_app_set(&c);
}
static void wifi_build(lv_obj_t * p)
{
    s_wifi_scanned = 0;   /* 本屏内首次进入 Wi-Fi tab 自动扫一次 */
    /* 左卡: Wi-Fi 当前连接(设计稿 sc-wifi 左卡) */
    lv_obj_t * c = mk_card(p, 24, CT, 340, 300);
    txt(c, 20, 16, "Wi-Fi 当前连接", 1, SET_TXT);
    /* 名称(18px 大字) */
    g_wifi_name = txt(c, 20, 56, "", 1, SET_TXT);
    /* 副行: 2.4GHz · 已连接 */
    g_wifi_sub = txt(c, 20, 84, "", 0, SET_TXT2);
    /* 信息盒: 信号强度 / IP 地址 / 安全类型(设计稿 top108 raised box) */
    lv_obj_t * box = lv_obj_create(c);
    lv_obj_remove_style_all(box);
    lv_obj_clear_flag(box, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(box, 300, 92);
    lv_obj_set_pos(box, 20, 124);
    lv_obj_set_style_bg_color(box, lv_color_hex(SET_RAISED), 0);
    lv_obj_set_style_bg_opa(box, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(box, 1, 0);
    lv_obj_set_style_border_color(box, lv_color_hex(SET_BORDER), 0);
    lv_obj_set_style_radius(box, 12, 0);
    txt(box, 12, 10, "信号强度", 0, SET_TXT2);
    txt(box, 12, 38, "IP 地址", 0, SET_TXT2);
    txt(box, 12, 66, "安全类型", 0, SET_TXT2);
    g_wifi_sig = txt(box, 150, 10, "--", 0, SET_VAL);
    lv_obj_align(g_wifi_sig, LV_ALIGN_TOP_RIGHT, -12, 10);
    g_wifi_ip  = txt(box, 150, 38, "--", 0, SET_VAL);
    lv_obj_align(g_wifi_ip, LV_ALIGN_TOP_RIGHT, -12, 38);
    g_wifi_sec = txt(box, 150, 66, "--", 0, SET_VAL);
    lv_obj_align(g_wifi_sec, LV_ALIGN_TOP_RIGHT, -12, 66);
    mk_sbtn(c, 20, 236, 300, 48, "断开连接", SB_DANGER, wifi_disconn_cb);

    /* 右卡: 可用 Wi-Fi(设计稿右卡,列表项 54 高 × 60 间距) */
    lv_obj_t * r = mk_card(p, 378, CT, 622, 300);
    txt(r, 20, 16, "可用 Wi-Fi", 1, SET_TXT);
    mk_sbtn(r, 502, 8, 100, 40, "刷新", SB_NORMAL, wifi_scan_cb);
    g_wifi_list = lv_obj_create(r);
    lv_obj_remove_style_all(g_wifi_list);
    lv_obj_add_flag(g_wifi_list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(g_wifi_list, 582, 222);
    lv_obj_set_pos(g_wifi_list, 20, 58);
    lv_obj_set_scrollbar_mode(g_wifi_list, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_style_bg_color(g_wifi_list, lv_color_hex(SET_SURF), 0);
    lv_obj_set_style_bg_opa(g_wifi_list, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(g_wifi_list, 0, 0);

    /* 底部:高级行 */
    lv_obj_t * b = mk_card(p, 24, CT + 312, 976, 176);
    row_icon(b, 20, 41, LV_SYMBOL_WIFI, SET_PRIMARY);
    txt(b, 52, 40, "自动连接", 0, SET_TXT);              /* 58px 行带居中(右toggle 已居中) */
    txt(b, 52, 62, "启动后自动连接已存网络", 0, SET_TXT2);
    mk_toggle(b, 908, 45, ic_cfg_app()->wifi_auto, wifi_autoconn_cb);
    mk_div(b, 20, 88, 936);                              /* 行分隔 */
    mk_sbtn(b, 20, 90, 936, 48, "忘记当前网络", SB_NORMAL, wifi_forget_cb);  /* row top88 */
    txt(b, 20, 150, "清除 Home-WiFi 的已存密码", 0, SET_TXT2);

    /* 连接弹层(覆盖) */
    g_modal = lv_obj_create(p);
    lv_obj_remove_style_all(g_modal);
    lv_obj_clear_flag(g_modal, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_SCROLL_CHAIN | LV_OBJ_FLAG_SCROLL_MOMENTUM);
    lv_obj_add_flag(g_modal, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_size(g_modal, IC_W, IC_H);
    lv_obj_set_pos(g_modal, 0, 0);
    lv_obj_set_style_bg_color(g_modal, lv_color_hex(0x05070B), 0);
    lv_obj_set_style_bg_opa(g_modal, LV_OPA_60, 0);
    /* 连接弹层卡片:屏幕居中(430×260),2026-09-18 由右下角 (IC_W-24-430,IC_H-24-260) 改为居中 */
    lv_obj_t * mcard = mk_card(g_modal, (IC_W - 430) / 2, (IC_H - 260) / 2, 430, 260);
    lv_obj_set_style_border_color(mcard, lv_color_hex(SET_PRIMARY), 0);
    txt(mcard, 20, 16, "连接到 Wi-Fi", 1, SET_TXT);
    txt(mcard, 390, 20, "✕", 0, SET_TXT2);
    g_modal_ssid = txt(mcard, 20, 50, "", 1, SET_PRIMARY);
    txt(mcard, 20, 92, "密码", 0, SET_TXT);
    g_psk_ta = mk_pass(mcard, 20, 118, 390, 42);
    lv_textarea_set_password_mode(g_psk_ta, true);
    g_eyelbl = txt(mcard, 20, 162, "", 0, SET_TXT2);
    mk_sbtn(mcard, 20, 170, 150, 36, "显示 / 隐藏", SB_NORMAL, wifi_eye_cb);
    mk_sbtn(mcard, 20, 216, 190, 42, "取消", SB_NORMAL, wifi_modal_hide_cb);
    mk_sbtn(mcard, 220, 216, 190, 42, "连接", SB_PRIMARY, wifi_conn_cb);

    wifi_cur_refresh();
}

/* ================= 监控(门口机门禁) ================= */
static lv_obj_t * g_cam_name, * g_cam_addr, * g_cam_list;
static void cam_refresh(void);   /* cam_del_cb 先于定义调用 */
static void cam_del_cb(lv_event_t * e)
{
    int idx = (int)(intptr_t)lv_obj_get_user_data(lv_event_get_target(e));
    char num[IC_CAM_NUM_LEN];
    if (idx >= 0 && ic_cfg_cam_get(idx, num, sizeof(num), NULL, 0, NULL, 0) == 0)
        ic_cfg_cam_del(num);
    cam_refresh();
}
static void cam_refresh(void)
{
    if (!g_cam_list) return;
    lv_obj_clean(g_cam_list);
    int n = ic_cfg_cam_count();
    for (int i = 0; i < n; i++) {
        char num[IC_CAM_NUM_LEN], name[IC_CAM_NAME_LEN];
        ic_cfg_cam_get(i, num, sizeof(num), name, sizeof(name), NULL, 0);
        lv_obj_t * row = lv_obj_create(g_cam_list);
        lv_obj_remove_style_all(row);
        lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_SCROLL_CHAIN | LV_OBJ_FLAG_SCROLL_MOMENTUM);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_size(row, 582, 78);
        lv_obj_set_pos(row, 0, i * 86);               /* HTML 行间距 86 */
        lv_obj_set_style_bg_color(row, lv_color_hex(SET_RAISED), 0);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(row, 1, 0);
        lv_obj_set_style_border_color(row, lv_color_hex(SET_BORDER), 0);
        lv_obj_set_style_radius(row, 12, 0);
        char line[64];
        if (name[0] && strcmp(name, num)) snprintf(line, sizeof(line), "%s  (%s)", name, num);
        else                              snprintf(line, sizeof(line), "%s", num);
        txt(row, 16, 12, line, 0, SET_TXT);           /* 门禁名+号码 */
        txt(row, 16, 42, "门口机监控(现场网 SDP)", 0, SET_TXT2);
        lv_obj_t * delb = mk_sbtn(row, 582 - 16 - 76, 19, 76, 40, "删除", SB_DANGER, cam_del_cb);
        lv_obj_set_user_data(delb, (void *)(intptr_t)i);
    }
    if (n == 0) {
        lv_obj_t * l = lv_label_create(g_cam_list);
        lv_label_set_text(l, "(未配置门口机)");
        lv_obj_set_style_text_font(l, &lv_font_cjk_16, 0);
        lv_obj_set_style_text_color(l, lv_color_hex(SET_VAL), 0);
        lv_obj_set_pos(l, 0, 0);
    }
}
static void cam_add_cb(lv_event_t * e)
{
    (void)e;
    const char * name = lv_textarea_get_text(g_cam_name);
    const char * addr = lv_textarea_get_text(g_cam_addr);
    /* 地址 = 门口机号码(0006-0001);名称 = 显示名(可空) */
    if (addr && *addr) {
        ic_cfg_cam_add(addr, name, NULL, NULL);
        lv_textarea_set_text(g_cam_addr, "");
    }
    if (name && *name) lv_textarea_set_text(g_cam_name, "");
    cam_refresh();
}
static void cam_build(lv_obj_t * p)
{
    lv_obj_t * c = mk_card(p, 24, CT, 340, 320);
    txt(c, 20, 16, "添加监控", 1, SET_TXT);
    txt(c, 20, 52, "监控名称", 0, SET_TXT);          /* HTML label top52 */
    txt(c, 20, 74, "如:正门 / 大堂 / 车库", 0, SET_TXT2);
    g_cam_name = mk_pass(c, 20, 96, 292, 44);          /* HTML passbox top96 w292 */
    txt(c, 20, 152, "监控地址", 0, SET_TXT);          /* HTML label top152 */
    txt(c, 20, 174, "RTSP / Onvif 拉流地址", 0, SET_TXT2);
    g_cam_addr = mk_pass(c, 20, 196, 292, 44);         /* HTML passbox top196 */
    lv_textarea_set_placeholder_text(g_cam_addr, "rtsp://192.168.1.10/ 或 camera.porch");
    mk_sbtn(c, 20, 258, 292, 48, "添加监控", SB_PRIMARY, cam_add_cb);

    lv_obj_t * r = mk_card(p, 378, CT, 622, 320);
    txt(r, 20, 16, "已配置监控", 1, SET_TXT);
    g_cam_list = lv_obj_create(r);
    lv_obj_remove_style_all(g_cam_list);
    lv_obj_set_size(g_cam_list, 582, 248);
    lv_obj_set_pos(g_cam_list, 20, 56);
    lv_obj_set_style_bg_color(g_cam_list, lv_color_hex(SET_RAISED), 0);
    lv_obj_set_style_bg_opa(g_cam_list, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(g_cam_list, 12, 0);
    lv_obj_set_style_pad_all(g_cam_list, 0, 0);
    cam_refresh();
}

/* ================= 关于 ================= */
static void about_build(lv_obj_t * p)
{
    /* 品牌图标:标题上方的 72×72 主色圆角块内嵌 HOME 符号(设计稿 logomark) */
    lv_obj_t * logo = lv_obj_create(p);
    lv_obj_remove_style_all(logo);
    lv_obj_clear_flag(logo, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(logo, 72, 72);
    lv_obj_set_align(logo, LV_ALIGN_TOP_MID);
    lv_obj_set_y(logo, 108);
    lv_obj_set_style_bg_color(logo, lv_color_hex(SET_PRIMARY), 0);
    lv_obj_set_style_bg_opa(logo, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(logo, 20, 0);
    lv_obj_t * gl = lv_label_create(logo);
    lv_label_set_text(gl, LV_SYMBOL_HOME);
    lv_obj_set_style_text_font(gl, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(gl, lv_color_hex(0x04263A), 0);
    lv_obj_center(gl);

    ctxt(p, 184, "家庭中控", 1, SET_TXT);          /* HTML top184 */
    ctxt(p, 234, "Smart Home Panel", 0, SET_TXT2); /* HTML top234 */

    lv_obj_t * c = mk_card(p, 302, 264, 420, 212); /* HTML card(302,264,420,212) */
    const ic_eng_cfg_t * g = ic_cfg_eng();
    const char * names[4] = { "固件", "硬件", "设备ID", "制造商" };
    const char * vals[4] = { "V1.0.0", "Model XXXX", g->code, "LEELEN" };
    int yy = 8;                                     /* HTML rows 8/56/104/152 */
    for (int i = 0; i < 4; i++) {
        txt(c, 20, yy + 12, names[i], 0, SET_TXT2);
        txt(c, 290, yy + 12, vals[i], 0, SET_TXT);
        yy += 48;
    }
    ctxt(p, 504, "© 2026 LEELEN · 立林", 0, SET_DIS); /* HTML footer top504 */
}

/* 部件顶对齐修正:内容面板是绝对坐标,卡片内子对象用相对坐标——
 * 故卡内小部件的 x/y 即相对卡本身的偏移。此处无需额外处理。 */

/* ================= 刷新入口 ================= */
static void ic_settings_refresh(int tab)
{
    switch (tab) {
    case 0: ha_refresh(); break;
    case 1: lang_ui(); break;
    case 2: net_st_refresh(); break;
    case 3:
        wifi_cur_refresh();
        if (!s_wifi_scanned) { s_wifi_scanned = 1; wifi_scan_cb(NULL); }   /* 首次进 tab 自动扫 */
        break;
    case 4: cam_refresh(); break;
    default: break;
    }
}

/* ================= 主构建 ================= */
lv_obj_t * ic_build_settings(void)
{
    lv_obj_t * scr = ic_win_scr();

    /* 设置屏整底 = 设计稿 bg #0B0F14;ic_win_scr() 共享全局 ic_style_bg(CLR_BG)会穿出,
     * 故在设置屏对象上局部 override(不扰动他屏)。 */
    lv_obj_remove_style(scr, &ic_style_bg, 0);   /* 摘掉共享 CLR_BG,防穿出 */
    lv_obj_set_style_bg_color(scr, lv_color_hex(SET_BG), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);

    /* ---- 顶区带(0..80,底部 1px 分隔线) ---- */
    lv_obj_t * hb = lv_obj_create(scr);
    lv_obj_remove_style_all(hb);
    lv_obj_clear_flag(hb, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(hb, IC_W, 80);
    lv_obj_set_pos(hb, 0, 0);
    lv_obj_set_style_border_width(hb, 1, 0);
    lv_obj_set_style_border_side(hb, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_color(hb, lv_color_hex(SET_BORDER), 0);

    /* ---- 顶区:‹返回 + 设置标题(垂直居中块)+ 右侧 6 Tab ---- */
    lv_obj_t * back = mk_sbtn(scr, 24, 16, 48, 48, LV_SYMBOL_LEFT, SB_NORMAL, settings_back_cb);
    lv_obj_t * backl = lv_obj_get_child_cnt(back) ? lv_obj_get_child(back, 0) : NULL;
    if (backl) lv_obj_set_style_text_font(backl, &lv_font_montserrat_16, 0);  /* 返回箭头用符号字体 */
    txt(scr, 86, 14, "设置", 1, SET_TXT);                       /* 标题块顶对齐居中 */
    txt(scr, 88, 50, "SYSTEM SETTINGS", 0, SET_TXT2);           /* 设计稿小副标题 */

    const int tw = 100, gap = 4, ty = 16, th = 48;
    int tbx = IC_W - 24 - (tw * IC_TAB_N + gap * (IC_TAB_N - 1));
    const char * tabnames[IC_TAB_N] = { "智能家居", "系统", "网络", "Wi-Fi", "监控", "关于" };
    for (int i = 0; i < IC_TAB_N; i++) {
        lv_obj_t * b = lv_obj_create(scr);
        lv_obj_remove_style_all(b);
        lv_obj_clear_flag(b, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_SCROLL_CHAIN | LV_OBJ_FLAG_SCROLL_MOMENTUM);
        lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_size(b, tw, th);
        lv_obj_set_pos(b, tbx, ty);
        lv_obj_set_style_radius(b, 12, 0);
        lv_obj_set_style_bg_opa(b, LV_OPA_TRANSP, 0);
        lv_obj_set_user_data(b, (void *)(intptr_t)i);
        lv_obj_add_event_cb(b, tab_cb, LV_EVENT_CLICKED, NULL);
        lv_obj_t * l = lv_label_create(b);
        lv_label_set_text(l, tabnames[i]);
        lv_obj_set_style_text_font(l, &lv_font_cjk_16, 0);
        lv_obj_center(l);
        lv_obj_t * ac = lv_obj_create(b);
        lv_obj_remove_style_all(ac);
        lv_obj_clear_flag(ac, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_size(ac, tw - 28, 3);
        lv_obj_align(ac, LV_ALIGN_BOTTOM_MID, 0, -2);
        lv_obj_set_style_bg_color(ac, lv_color_hex(SET_PRIMARY), 0);
        lv_obj_add_flag(ac, LV_OBJ_FLAG_HIDDEN);
        g_tab_btns[i] = b; g_tab_accent[i] = ac;
        tbx += tw + gap;
    }

    /* ---- 内容面板 ---- */
    for (int i = 0; i < IC_TAB_N; i++) {
        lv_obj_t * p = lv_obj_create(scr);
        lv_obj_remove_style_all(p);
        lv_obj_set_size(p, IC_W, IC_H);
        lv_obj_set_pos(p, 0, 0);
        lv_obj_clear_flag(p, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_scrollbar_mode(p, LV_SCROLLBAR_MODE_OFF);
        g_panel[i] = p;
    }

    /* 内容构建(全开) */
    #if 1
    ha_build(g_panel[0]);
    sys_build(g_panel[1]);
    net_build(g_panel[2]);
    wifi_build(g_panel[3]);
    cam_build(g_panel[4]);
    about_build(g_panel[5]);
#endif

    /* ---- 键盘:关闭急切创建(2026-09-14) ----
     * 崩溃根因:键盘带滚动结构,在 ic_build_settings 里急切创建会在「点设置磁贴→
     * 切屏」那一下(RELEASE/CLICKED 帧,indeV 滚动处理进行中)污染对象树,随后
     * elastic_diff 读坏 scroll_obj coords 段错误(排除法已锁定 = lv_keyboard_create)。
     * 改为首次点输入框(ta_focus_cb)才懒创建,切屏时键盘根本不存在。 */

    tab_show(0);
    return scr;
}