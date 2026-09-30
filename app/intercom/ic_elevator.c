#include "ic_ui.h"
#include "ic_win.h"

#include <stdio.h>
#include <string.h>

/* =========================================================
 *  梯控屏(IC_WIN_ELEVATOR)
 *  楼层宫格 + 联动提示。点选楼层 → 通知该层(本地状态 + 占位动作)。
 *  纯 UI 功能屏(不涉相机/音频),切屏无需专门钩子。
 * ========================================================= */

#define IC_ELEV_FLOORS   16          /* 楼层 1..16 */
#define IC_ELEV_GAP      12

static lv_obj_t * g_selected_lbl = NULL;
static int g_sel_floor = 0;

static void elev_back_cb(lv_event_t * e) { (void)e; ic_ui_back(); }

static void elev_floor_cb(lv_event_t * e)
{
    lv_obj_t * b = lv_event_get_target(e);
    int f = (int)(intptr_t)lv_obj_get_user_data(b);
    g_sel_floor = f;
    if (g_selected_lbl) {
        char m[64]; snprintf(m, sizeof(m), "已通知 %d 层 · 联动呼叫", f);
        lv_label_set_text(g_selected_lbl, m);
    }
}

/* 一排楼层按钮(V2 floorpanel:82x60 数字键盘式) */
#define IC_ELEV_COL_W  82
#define IC_ELEV_ROW_H  60
static void elev_make_row(lv_obj_t * parent, int y, int base, int count)
{
    for (int i = 0; i < count; i++) {
        int floor = base + i;
        lv_obj_t * b = lv_obj_create(parent);
        lv_obj_clear_flag(b, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_SCROLL_CHAIN | LV_OBJ_FLAG_SCROLL_MOMENTUM);
        lv_obj_add_style(b, &ic_style_btn, 0);
        lv_obj_set_size(b, IC_ELEV_COL_W, IC_ELEV_ROW_H);
        lv_obj_set_pos(b, i * (IC_ELEV_COL_W + IC_ELEV_GAP), y);
        lv_obj_set_user_data(b, (void *)(intptr_t)floor);
        lv_obj_add_event_cb(b, elev_floor_cb, LV_EVENT_CLICKED, NULL);

        lv_obj_t * lab = lv_label_create(b);
        char t[16]; snprintf(t, sizeof(t), "%d", floor);
        lv_label_set_text(lab, t);
        lv_obj_add_style(lab, &ic_style_label, 0);
        lv_obj_center(lab);
    }
}

/* ---- V2 布局坐标(对齐 UI_PREVIEW §elevator) ----
 *   地板宫格:8列 x80 gap12,总724,起点150;两行 y104/172;84x56/钮。
 *   返回在右下角(840,532,160x48)。 */
#define ELEV_GRID_X    150
#define ELEV_GRID_TOP  104
#define ELEV_ROW_GAP   12

lv_obj_t * ic_build_elevator(void)
{
    lv_obj_t * scr = ic_win_scr();

    /* V2 hbar:‹ 返回 + 梯控 + 右侧状态 chip(选层提示放这里) */
    ic_win_hdr_t hdr = ic_win_header(scr, "梯控", "选择楼层以联动呼叫", elev_back_cb);
    g_selected_lbl = hdr.right_lbl;   /* 点选后刷新此文案 */

    /* 楼层宫格:每行 8 个,共 16 层(对齐 V2 floorpanel) */
    g_sel_floor = 0;
    const int total = 8 * IC_ELEV_COL_W + 7 * IC_ELEV_GAP;
    lv_obj_t * grid = lv_obj_create(scr);
    lv_obj_remove_style_all(grid);
    lv_obj_set_pos(grid, ELEV_GRID_X, ELEV_GRID_TOP);
    lv_obj_set_size(grid, total, IC_ELEV_ROW_H * 2 + ELEV_ROW_GAP);
    lv_obj_clear_flag(grid, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(grid, LV_SCROLLBAR_MODE_OFF);
    elev_make_row(grid, 0, 1, 8);
    elev_make_row(grid, IC_ELEV_ROW_H + ELEV_ROW_GAP, 9, 8);

    /* 底部提示(对齐 V2 elevator) */
    lv_obj_t * hint = lv_label_create(scr);
    lv_label_set_text(hint, "点击楼层,室内机将通知该层联动呼叫");
    lv_obj_add_style(hint, &ic_style_label, 0);
    lv_obj_set_style_text_color(hint, CLR_TEXT_OFF, 0);
    lv_obj_align(hint, LV_ALIGN_TOP_MID, 0, 480);

    return scr;
}