#include "ic_ui.h"
#include "ic_win.h"
#include "ic_log.h"

#include <stdio.h>
#include <string.h>

/* =========================================================
 *  报警屏(IC_WIN_ALARM)
 *  布防/居家/撤防三态 + 有线防区 01-16 状态示意。
 *  纯 UI 功能屏(不涉相机/音频),无需切屏钩子。
 * ========================================================= */

static lv_obj_t * g_state_lbl = NULL;
static int g_armed = 1;              /* 默认居家布防 */

static void alarm_back_cb(lv_event_t * e) { (void)e; ic_ui_back(); }

static void alarm_set_mode(const char * mode, int armed)
{
    g_armed = armed;
    ic_log_alarm(mode);   /* 写入报警日志(供记录屏「报警记录」视图) */
    if (g_state_lbl) {
        char m[64]; snprintf(m, sizeof(m), "报警状态: %s", mode);
        lv_label_set_text(g_state_lbl, m);
    }
}

static void alarm_mode_cb(lv_event_t * e)
{
    lv_obj_t * b = lv_event_get_target(e);
    int mode = (int)(intptr_t)lv_obj_get_user_data(b);
    if (mode == 0)      alarm_set_mode("撤防", 0);
    else if (mode == 1) alarm_set_mode("居家警戒", 1);
    else                alarm_set_mode("外出布防", 0);
}

/* 三态大卡片(对齐 V2 .mode 280x130,x60/372/684,y150) */
#define AL_MODE_W   280
#define AL_MODE_H   130
#define AL_MODE_G   32
#define AL_MODE_TOP 150
#define AL_MODE_X   60
#define AL_ZONE_W   99
#define AL_ZONE_G   10

static lv_obj_t * alarm_mode_card(lv_obj_t * scr, int x, const char * ic,
                                  const char * name, const char * des,
                                  uint32_t col, int sel, int mode)
{
    lv_obj_t * b = lv_obj_create(scr);
    lv_obj_add_style(b, &ic_style_btn, 0);
    lv_obj_set_size(b, AL_MODE_W, AL_MODE_H);
    lv_obj_set_pos(b, x, AL_MODE_TOP);
    if (sel) {   /* 选中态:sky 渐变 */
        lv_obj_set_style_bg_color(b, lv_color_hex(0x38BDF8), 0);
        lv_obj_set_style_bg_grad_color(b, lv_color_hex(0x2A7BE0), 0);
        lv_obj_set_style_bg_grad_dir(b, LV_GRAD_DIR_VER, 0);
    }
    lv_obj_add_event_cb(b, alarm_mode_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_set_user_data(b, (void *)(intptr_t)mode);

    /* 图标块 44x44 */
    lv_obj_t * blk = lv_obj_create(b);
    lv_obj_remove_style_all(blk);
    lv_obj_set_size(blk, 48, 48);
    lv_obj_set_pos(blk, 20, 20);
    lv_obj_set_style_radius(blk, 12, 0);
    lv_obj_set_style_bg_color(blk, lv_color_hex(col), 0);
    lv_obj_set_style_bg_opa(blk, LV_OPA_20, 0);
    lv_obj_t * il = lv_label_create(blk);
    lv_label_set_text(il, ic);
    lv_obj_add_style(il, &ic_style_label, 0);
    lv_obj_set_style_text_color(il, lv_color_hex(col), 0);
    lv_obj_center(il);

    lv_obj_t * n = lv_label_create(b);
    lv_label_set_text(n, name);
    lv_obj_add_style(n, &ic_style_label, 0);
    lv_obj_set_style_text_color(n, CLR_TEXT_ON, 0);
    lv_obj_set_pos(n, 82, 20);
    lv_obj_t * d = lv_label_create(b);
    lv_label_set_text(d, des);
    lv_obj_add_style(d, &ic_style_label, 0);
    lv_obj_set_style_text_color(d, CLR_TEXT_OFF, 0);
    lv_obj_set_pos(d, 82, 52);

    return b;
}

lv_obj_t * ic_build_alarm(void)
{
    lv_obj_t * scr = ic_win_scr();

    /* V2 hbar:‹ 返回 + 报警 + 右侧状态 chip(报警状态动态) */
    ic_win_hdr_t hdr = ic_win_header(scr, "报警", "报警状态: 居家警戒", alarm_back_cb);
    g_state_lbl = hdr.right_lbl;    /* alarm_set_mode 刷新此文案 */

    /* 三态大卡片:撤防 / 居家(选中) / 布防 */
    alarm_mode_card(scr, AL_MODE_X, LV_SYMBOL_DOWN, "撤防", "关闭所有防区", 0x94A3B8, 0, 0);
    alarm_mode_card(scr, AL_MODE_X + (AL_MODE_W + AL_MODE_G), LV_SYMBOL_HOME, "居家警戒", "门窗/阳台防区开启", 0x38BDF8, 1, 1);
    alarm_mode_card(scr, AL_MODE_X + 2 * (AL_MODE_W + AL_MODE_G), LV_SYMBOL_WARNING, "外出布防", "全屋防区开启", 0xA78BFA, 0, 2);

    /* 有线防区 gcard(对齐 V2 .gcard 904x190) */
    lv_obj_t * zcard = ic_win_card(scr, AL_MODE_X, AL_MODE_TOP + AL_MODE_H + 30, 904, 190);
    lv_obj_t * zt = lv_label_create(zcard);
    lv_label_set_text(zt, "有线防区 01-16  ·  全部正常");
    lv_obj_add_style(zt, &ic_style_label, 0);
    lv_obj_set_style_text_color(zt, CLR_TEXT_ON, 0);
    lv_obj_set_pos(zt, 20, 14);
    for (int i = 0; i < 16; i++) {
        int r = i / 8, c = i % 8;
        lv_obj_t * zb = lv_obj_create(zcard);
        lv_obj_remove_style_all(zb);
        lv_obj_set_size(zb, AL_ZONE_W, 44);
        lv_obj_set_pos(zb, 20 + c * (AL_ZONE_W + AL_ZONE_G), 56 + r * (44 + AL_ZONE_G));
        lv_obj_set_style_bg_color(zb, CLR_SURFACE2, 0);
        lv_obj_set_style_bg_opa(zb, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(zb, 11, 0);
        lv_obj_t * zl = lv_label_create(zb);
        char zt2[8]; snprintf(zt2, sizeof(zt2), "%02d", i + 1);
        lv_label_set_text(zl, zt2);
        lv_obj_add_style(zl, &ic_style_label, 0);
        lv_obj_center(zl);
    }

    /* 右下返回(gbtn.sky,对齐 V2 alarm) */
    ic_win_colbtn(scr, IC_W - 26 - 120, IC_H - 26 - 46, 120, 46, "返回", 0x38BDF8, 0x2A7BE0, alarm_back_cb);

    return scr;
}