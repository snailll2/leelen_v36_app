#include "ic_ui.h"
#include "ic_screen.h"

#include <stdio.h>
#include <time.h>

/* =========================================================
 *  待机锁屏(IC_WIN_LOCK)
 *  微光时钟 + 快捷对讲,点任意处解锁回主页。
 *  由 ic_screen/ic_main 空闲逻辑切到本屏(见 ic_main 空闲定时器),
 *  离开时统一恢复屏幕。当前先保底:锁屏本身点亮屏幕。
 * ========================================================= */

static lv_obj_t * g_clock = NULL;

static void lock_unlock_cb(lv_event_t * e)
{
    (void)e;
    ic_screen_set_power(1);          /* 确保亮屏 */
    ic_ui_exit_lock();               /* 回原所在屏(见 ic_ui 导航) */
}

static void lock_clock_cb(lv_timer_t * tm)
{
    (void)tm;
    if (!g_clock) return;
    time_t now = time(NULL);
    struct tm tmv;
    localtime_r(&now, &tmv);
    char buf[32];
    strftime(buf, sizeof(buf), "%H:%M", &tmv);
    lv_label_set_text(g_clock, buf);
}

lv_obj_t * ic_build_lock(void)
{
    lv_obj_t * root = ic_ui_root_get();
    lv_obj_t * scr = lv_obj_create(root);
    lv_obj_remove_style_all(scr);
    lv_obj_set_size(scr, IC_W, IC_H);
    lv_obj_set_pos(scr, 0, 0);
    lv_obj_add_style(scr, &ic_style_bg, 0);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(scr, LV_SCROLLBAR_MODE_OFF);

    /* 微光大钟 */
    g_clock = lv_label_create(scr);
    lv_label_set_text(g_clock, "--:--");
    lv_obj_add_style(g_clock, &ic_style_title, 0);
    lv_obj_align(g_clock, LV_ALIGN_CENTER, 0, -80);

    lv_obj_t * hint = lv_label_create(scr);
    lv_label_set_text(hint, "触摸屏幕解锁");
    lv_obj_add_style(hint, &ic_style_label, 0);
    lv_obj_align(hint, LV_ALIGN_CENTER, 0, 20);

    /* 整屏可点解锁(用透明按钮覆盖) */
    lv_obj_t * tap = lv_obj_create(scr);
    lv_obj_remove_style_all(tap);
    lv_obj_set_size(tap, IC_W, IC_H);
    lv_obj_set_pos(tap, 0, 0);
    lv_obj_add_flag(tap, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(tap, lock_unlock_cb, LV_EVENT_CLICKED, NULL);

    /* 心跳刷新时钟 */
    lv_timer_create(lock_clock_cb, 30000, NULL);

    return scr;
}