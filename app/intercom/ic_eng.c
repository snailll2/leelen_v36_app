#include "ic_ui.h"
#include "ic_config.h"
#include "ic_types.h"

#include <stdio.h>
#include <string.h>

/* =========================================================
 *  工程屏(IC_WIN_ENG)
 *  两道结构:
 *   1) 密码门 —— 输入 "999999"(口令常量)放行,错误提示重输;
 *   2) 配置页 —— 平台服务器 / 管理机地址 / 物业中心地址,持久化到 eng.json。
 *  入口:设置屏「工程」项;返回回主页。
 * ========================================================= */

#define IC_ENG_PASS   "999999"   /* 工程口令(UI_DESIGN.md §2) */

static lv_obj_t * g_gate;         /* 密码门面板 */
static lv_obj_t * g_cfg;          /* 配置面板 */
static lv_obj_t * g_pass_ta;
static lv_obj_t * g_st_lbl;       /* 密码门提示 */
static lv_obj_t * g_save_lbl;     /* 配置页保存提示 */
static lv_obj_t * g_kb;

/* 工程地址输入框 */
static lv_obj_t * g_e_platform;
static lv_obj_t * g_e_mgmt;
static lv_obj_t * g_e_estate;

/* ---- 基础小部件快捷建法(与 ic_settings 一致) ---- */
static lv_obj_t * mk_label(lv_obj_t * p, int x, int y, const char * s)
{
    lv_obj_t * l = lv_label_create(p);
    lv_label_set_text(l, s);
    lv_obj_add_style(l, &ic_style_label, 0);
    lv_obj_set_pos(l, x, y);
    return l;
}

static lv_obj_t * mk_btn(lv_obj_t * p, int x, int y, int w, int h,
                         const char * s, lv_event_cb_t cb)
{
    lv_obj_t * b = lv_obj_create(p);
    lv_obj_clear_flag(b, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_SCROLL_CHAIN | LV_OBJ_FLAG_SCROLL_MOMENTUM);
    lv_obj_add_style(b, &ic_style_btn, 0);
    lv_obj_set_size(b, w, h);
    lv_obj_set_pos(b, x, y);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t * l = lv_label_create(b);
    lv_label_set_text(l, s);
    lv_obj_add_style(l, &ic_style_label, 0);
    lv_obj_center(l);
    return b;
}

static lv_obj_t * mk_ta(lv_obj_t * p, int x, int y, int w, int h)
{
    lv_obj_t * ta = lv_textarea_create(p);
    lv_obj_set_size(ta, w, h);
    lv_obj_set_pos(ta, x, y);
    return ta;
}

static void eng_back_home(void)      { ic_ui_back(); }

static void ta_focus_cb(lv_event_t * e)
{
    lv_obj_t * ta = lv_event_get_target(e);
    if (g_kb) { lv_keyboard_set_textarea(g_kb, ta); lv_obj_clear_flag(g_kb, LV_OBJ_FLAG_HIDDEN); }
}
static void kb_close_cb(lv_event_t * e)
{
    (void)e;
    lv_obj_add_flag(g_kb, LV_OBJ_FLAG_HIDDEN);
}

/* 密码门「确定」:核对口令 */
static void gate_ok_cb(lv_event_t * e)
{
    (void)e;
    const char * s = g_pass_ta ? lv_textarea_get_text(g_pass_ta) : "";
    if (strcmp(s, IC_ENG_PASS) == 0) {
        /* 放行:装入现有配置到输入框,切到配置页 */
        const ic_eng_cfg_t * c = ic_cfg_eng();
        if (g_e_platform) lv_textarea_set_text(g_e_platform, c->platform);
        if (g_e_mgmt)     lv_textarea_set_text(g_e_mgmt,     c->mgmt);
        if (g_e_estate)   lv_textarea_set_text(g_e_estate,   c->estate);
        if (g_save_lbl)   lv_label_set_text(g_save_lbl, "");
        lv_obj_add_flag(g_gate, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(g_cfg, LV_OBJ_FLAG_HIDDEN);
        if (g_kb) lv_obj_add_flag(g_kb, LV_OBJ_FLAG_HIDDEN);
    } else {
        if (g_st_lbl) lv_label_set_text(g_st_lbl, "密码错误,请重新输入");
        if (g_pass_ta) lv_textarea_set_text(g_pass_ta, "");
    }
}

/* 配置页「保存」 */
static void cfg_save_cb(lv_event_t * e)
{
    (void)e;
    ic_eng_cfg_t c = { "", "", "" };
    const char * p = lv_textarea_get_text(g_e_platform);
    const char * m = lv_textarea_get_text(g_e_mgmt);
    const char * a = lv_textarea_get_text(g_e_estate);
    snprintf(c.platform, sizeof(c.platform), "%s", p ? p : "");
    snprintf(c.mgmt,     sizeof(c.mgmt),     "%s", m ? m : "");
    snprintf(c.estate,   sizeof(c.estate),   "%s", a ? a : "");
    ic_cfg_eng_set(&c);
    if (g_save_lbl) lv_label_set_text(g_save_lbl, "已保存");
}

/* 配置页「锁定」:回密码门 */
static void cfg_lock_cb(lv_event_t * e)
{
    (void)e;
    lv_obj_add_flag(g_cfg, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(g_gate, LV_OBJ_FLAG_HIDDEN);
    if (g_st_lbl) lv_label_set_text(g_st_lbl, "请输入工程密码");
    if (g_pass_ta) lv_textarea_set_text(g_pass_ta, "");
}

/* ---- 国定字号:密码门面板 ---- */
static void build_gate(lv_obj_t * scr)
{
    lv_obj_t * t = lv_label_create(scr);
    lv_label_set_text(t, "工程");
    lv_obj_add_style(t, &ic_style_title, 0);
    lv_obj_align(t, LV_ALIGN_TOP_LEFT, 24, 12);

    mk_label(scr, 300, 150, "请输入工程密码:");

    g_pass_ta = mk_ta(scr, 300, 186, 420, 48);
    lv_textarea_set_placeholder_text(g_pass_ta, "******");
    lv_textarea_set_password_mode(g_pass_ta, true);
    lv_textarea_set_one_line(g_pass_ta, true);
    lv_obj_add_event_cb(g_pass_ta, ta_focus_cb, LV_EVENT_CLICKED, NULL);

    g_st_lbl = lv_label_create(scr);
    lv_label_set_text(g_st_lbl, "请输入工程密码");
    lv_obj_add_style(g_st_lbl, &ic_style_label, 0);
    lv_obj_set_pos(g_st_lbl, 300, 248);

    mk_btn(scr, 300, 290, 200, 52, "确定", gate_ok_cb);
    lv_obj_t * back = mk_btn(scr, 520, 290, 200, 52, "返回", NULL);
    /* 返回回主页 */
    lv_obj_add_event_cb(back, eng_back_home, LV_EVENT_CLICKED, NULL);
}

/* 配置页面板 */
static void build_cfg(lv_obj_t * scr)
{
    lv_obj_t * t = lv_label_create(scr);
    lv_label_set_text(t, "工程");
    lv_obj_add_style(t, &ic_style_title, 0);
    lv_obj_align(t, LV_ALIGN_TOP_LEFT, 24, 12);

    mk_label(scr, 220, 120, "平台服务器:");
    g_e_platform = mk_ta(scr, 220, 148, 560, 44);
    lv_textarea_set_placeholder_text(g_e_platform, "IP 或 域名:端口");
    lv_obj_add_event_cb(g_e_platform, ta_focus_cb, LV_EVENT_CLICKED, NULL);

    mk_label(scr, 220, 210, "管理机地址:");
    g_e_mgmt = mk_ta(scr, 220, 238, 560, 44);
    lv_textarea_set_placeholder_text(g_e_mgmt, "IP 或 域名");
    lv_obj_add_event_cb(g_e_mgmt, ta_focus_cb, LV_EVENT_CLICKED, NULL);

    mk_label(scr, 220, 300, "物业中心地址:");
    g_e_estate = mk_ta(scr, 220, 328, 560, 44);
    lv_textarea_set_placeholder_text(g_e_estate, "IP 或 域名");
    lv_obj_add_event_cb(g_e_estate, ta_focus_cb, LV_EVENT_CLICKED, NULL);

    mk_btn(scr, 220, 420, 180, 52, "保存", cfg_save_cb);
    mk_btn(scr, 420, 420, 180, 52, "锁定", cfg_lock_cb);
    lv_obj_t * done = mk_btn(scr, 620, 420, 180, 52, "完成", NULL);
    lv_obj_add_event_cb(done, eng_back_home, LV_EVENT_CLICKED, NULL);

    g_save_lbl = lv_label_create(scr);
    lv_label_set_text(g_save_lbl, "");
    lv_obj_add_style(g_save_lbl, &ic_style_label, 0);
    lv_obj_set_pos(g_save_lbl, 220, 486);
}

/* ---- 主构建 ---- */
lv_obj_t * ic_build_eng(void)
{
    lv_obj_t * root = ic_ui_root_get();
    lv_obj_t * scr = lv_obj_create(root);
    lv_obj_remove_style_all(scr);
    lv_obj_set_size(scr, IC_W, IC_H);
    lv_obj_set_pos(scr, 0, 0);
    lv_obj_add_style(scr, &ic_style_bg, 0);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(scr, LV_SCROLLBAR_MODE_OFF);

    g_gate = lv_obj_create(scr);
    lv_obj_remove_style_all(g_gate);
    lv_obj_set_size(g_gate, IC_W, IC_H);
    lv_obj_set_pos(g_gate, 0, 0);
    lv_obj_clear_flag(g_gate, LV_OBJ_FLAG_SCROLLABLE);
    build_gate(g_gate);

    g_cfg = lv_obj_create(scr);
    lv_obj_remove_style_all(g_cfg);
    lv_obj_set_size(g_cfg, IC_W, IC_H);
    lv_obj_set_pos(g_cfg, 0, 0);
    lv_obj_clear_flag(g_cfg, LV_OBJ_FLAG_SCROLLABLE);
    build_cfg(g_cfg);
    lv_obj_add_flag(g_cfg, LV_OBJ_FLAG_HIDDEN);   /* 默认停在密码门 */

    /* 键盘(初始隐藏,数字为主) */
    g_kb = lv_keyboard_create(scr);
    lv_keyboard_set_mode(g_kb, LV_KEYBOARD_MODE_NUMBER);
    lv_obj_add_event_cb(g_kb, kb_close_cb, LV_EVENT_READY, NULL);
    lv_obj_add_event_cb(g_kb, kb_close_cb, LV_EVENT_CANCEL, NULL);
    lv_obj_add_flag(g_kb, LV_OBJ_FLAG_HIDDEN);

    return scr;
}