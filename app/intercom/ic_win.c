#include "ic_win.h"
#include "ic_ui.h"   /* ic_ui_root_get / ic_ui_back */

/* =========================================================
 *  ic_win - 共享 V2 子屏框架实现(见 ic_win.h 头注释)。
 *  顶栏固定高 60,内容区从 y≈82 开始;动作按钮统一用 V2 渐变。
 * ========================================================= */

/* 建立标准屏根:1024x600 深色背景。 */
lv_obj_t * ic_win_scr(void)
{
    lv_obj_t * root = ic_ui_root_get();
    lv_obj_t * scr = lv_obj_create(root);
    lv_obj_remove_style_all(scr);
    lv_obj_set_size(scr, IC_W, IC_H);
    lv_obj_set_pos(scr, 0, 0);
    lv_obj_add_style(scr, &ic_style_bg, 0);
    /* 固定 1024x600 无滚动:屏容器默认 SCROLLABLE,关闭以免拖动手势带着整页滚 */
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(scr, LV_SCROLLBAR_MODE_OFF);
    return scr;
}

static void hdr_default_back_cb(lv_event_t * e) { (void)e; ic_ui_back(); }

/* 一个返回 pill:玻璃圆角按钮,LV_SYMBOL_LEFT + 文本。 */
lv_obj_t * ic_win_back_pill(lv_obj_t * parent, int x, int y, int w, int h,
                            const char * txt, lv_event_cb_t cb)
{
    lv_obj_t * b = lv_obj_create(parent);
    lv_obj_clear_flag(b, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_SCROLL_CHAIN | LV_OBJ_FLAG_SCROLL_MOMENTUM);
    lv_obj_add_style(b, &ic_style_btn, 0);
    lv_obj_set_size(b, w, h);
    lv_obj_set_pos(b, x, y);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t * l = lv_label_create(b);
    lv_label_set_text(l, txt);
    lv_obj_add_style(l, &ic_style_label, 0);
    lv_obj_center(l);
    return b;
}

ic_win_hdr_t ic_win_header(lv_obj_t * scr, const char * title,
                           const char * right_text, lv_event_cb_t back_cb)
{
    ic_win_hdr_t h = {0};
    lv_event_cb_t cb = back_cb ? back_cb : hdr_default_back_cb;

    /* ‹ 返回 pill:96x38,左 26,垂直居中(对齐 V2 hbar gbtn 渐变) */
    lv_obj_t * back = lv_obj_create(scr);
    lv_obj_clear_flag(back, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_SCROLL_CHAIN | LV_OBJ_FLAG_SCROLL_MOMENTUM);
    lv_obj_add_style(back, &ic_style_btn, 0);
    lv_obj_set_size(back, 96, 38);
    lv_obj_align(back, LV_ALIGN_TOP_LEFT, 26, (IC_WIN_HBAR_H - 38) / 2);
    lv_obj_set_style_radius(back, 14, 0);
    lv_obj_set_style_bg_color(back, lv_color_hex(0x1C2430), 0);
    lv_obj_set_style_bg_grad_color(back, lv_color_hex(0x141A24), 0);
    lv_obj_set_style_bg_grad_dir(back, LV_GRAD_DIR_VER, 0);
    lv_obj_add_event_cb(back, cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t * bl = lv_label_create(back);
    lv_label_set_text(bl, LV_SYMBOL_LEFT " 返回");
    lv_obj_add_style(bl, &ic_style_label, 0);
    lv_obj_set_style_text_color(bl, CLR_TEXT_ON, 0);
    lv_obj_center(bl);
    h.back = back;

    /* 标题:紧挨返回右边,17px 级紧凑标题(对齐 V2 hbar) */
    if (title) {
        lv_obj_t * t = lv_label_create(scr);
        lv_label_set_text(t, title);
        lv_obj_add_style(t, &ic_style_label, 0);
        lv_obj_set_style_text_color(t, CLR_TEXT_ON, 0);
        lv_obj_align_to(t, back, LV_ALIGN_OUT_RIGHT_MID, 16, 0);
    }

    /* 右侧状态 chip(对齐 V2 hbar .right) */
    if (right_text) {
        lv_obj_t * chip = lv_obj_create(scr);
        lv_obj_remove_style_all(chip);
        lv_obj_set_size(chip, LV_SIZE_CONTENT, 34);
        lv_obj_set_style_pad_left(chip, 14, 0);
        lv_obj_set_style_pad_right(chip, 14, 0);
        lv_obj_set_style_radius(chip, 999, 0);
        lv_obj_set_style_bg_color(chip, CLR_SURFACE, 0);
        lv_obj_set_style_bg_opa(chip, LV_OPA_COVER, 0);
        lv_obj_set_style_border_color(chip, CLR_BORDER, 0);
        lv_obj_set_style_border_width(chip, 1, 0);
        lv_obj_set_style_border_opa(chip, LV_OPA_50, 0);
        lv_obj_align(chip, LV_ALIGN_TOP_RIGHT, -26, (IC_WIN_HBAR_H - 34) / 2);
        lv_obj_t * ll = lv_label_create(chip);
        lv_label_set_text(ll, right_text);
        lv_obj_add_style(ll, &ic_style_label, 0);
        lv_obj_set_style_text_color(ll, CLR_TEXT_OFF, 0);
        lv_obj_center(ll);
        h.right_chip = chip;
        h.right_lbl  = ll;
    }
    return h;
}

lv_obj_t * ic_win_colbtn(lv_obj_t * parent, int x, int y, int w, int h,
                         const char * txt, uint32_t hi, uint32_t lo,
                         lv_event_cb_t cb)
{
    lv_obj_t * b = lv_obj_create(parent);
    lv_obj_clear_flag(b, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_SCROLL_CHAIN | LV_OBJ_FLAG_SCROLL_MOMENTUM);
    lv_obj_add_style(b, &ic_style_btn, 0);
    lv_obj_set_size(b, w, h);
    lv_obj_set_pos(b, x, y);

    /* V2 渐变背景:hi 顶 → lo 底 */
    lv_obj_set_style_bg_color(b, lv_color_hex(hi), 0);
    lv_obj_set_style_bg_grad_color(b, lv_color_hex(lo), 0);
    lv_obj_set_style_bg_grad_dir(b, LV_GRAD_DIR_VER, 0);

    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t * l = lv_label_create(b);
    lv_label_set_text(l, txt);
    lv_obj_add_style(l, &ic_style_label, 0);
    lv_obj_set_style_text_color(l, CLR_TEXT_ON, 0);
    lv_obj_center(l);
    return b;
}

lv_obj_t * ic_win_title(lv_obj_t * scr, const char * title)
{
    lv_obj_t * t = lv_label_create(scr);
    lv_label_set_text(t, title);
    lv_obj_add_style(t, &ic_style_title, 0);
    lv_obj_align(t, LV_ALIGN_TOP_LEFT, 24, 12);
    return t;
}

lv_obj_t * ic_win_backbr(lv_obj_t * scr, const char * txt, lv_event_cb_t cb)
{
    return ic_win_colbtn(scr, 840, 532, 160, 48, txt, 0x38BDF8, 0x0C4A6E, cb);
}

lv_obj_t * ic_win_card(lv_obj_t * parent, int x, int y, int w, int h)
{
    lv_obj_t * c = lv_obj_create(parent);
    lv_obj_add_style(c, &ic_style_card, 0);
    lv_obj_set_pos(c, x, y);
    lv_obj_set_size(c, w, h);
    lv_obj_clear_flag(c, LV_OBJ_FLAG_SCROLLABLE);
    return c;
}

/* ---- 确认弹窗(见 ic_win.h 头注释) ---- */
static void confirm_btn_cb(lv_event_t * e)
{
    lv_obj_t * btn   = lv_event_get_target(e);
    int is_ok = (int)(intptr_t)lv_obj_get_user_data(btn);
    lv_obj_t * card  = lv_obj_get_parent(btn);
    lv_obj_t * shade = lv_obj_get_parent(card);
    lv_event_cb_t ok_cb = (lv_event_cb_t)lv_obj_get_user_data(card);
    if (is_ok && ok_cb) ok_cb(e);        /* 先执行(可能重启/发 SDP),再关弹窗 */
    lv_obj_del_async(shade);
}

static void confirm_shade_cb(lv_event_t * e)
{
    lv_obj_del_async(lv_event_get_target(e));   /* 点遮罩 = 取消 */
}

void ic_win_confirm(int x, int y, int w, int h, const char * msg,
                    const char * ok_txt, lv_color_t ok_col, lv_event_cb_t ok_cb)
{
    lv_obj_t * shade = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(shade);
    lv_obj_set_size(shade, IC_W, IC_H);
    lv_obj_set_pos(shade, 0, 0);
    lv_obj_set_style_bg_color(shade, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(shade, LV_OPA_60, 0);
    lv_obj_clear_flag(shade, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(shade, confirm_shade_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t * card = lv_obj_create(shade);
    lv_obj_remove_style_all(card);
    lv_obj_set_size(card, w, h);
    lv_obj_set_pos(card, x, y);
    lv_obj_set_style_bg_color(card, CLR_SURFACE, 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(card, 16, 0);
    lv_obj_set_style_border_width(card, 1, 0);
    lv_obj_set_style_border_color(card, CLR_BORDER, 0);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_user_data(card, (void *)ok_cb);

    int bar = (h < 120);
    int bw = bar ? 110 : 140, bh = bar ? 44 : 48;

    lv_obj_t * m = lv_label_create(card);
    lv_label_set_text(m, msg ? msg : "确认?");
    lv_obj_add_style(m, &ic_style_label, 0);
    lv_obj_set_style_text_color(m, CLR_TEXT_ON, 0);

    lv_obj_t * ok = lv_obj_create(card);
    lv_obj_clear_flag(ok, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_SCROLL_CHAIN);
    lv_obj_add_style(ok, &ic_style_btn, 0);
    lv_obj_set_size(ok, bw, bh);
    lv_obj_set_style_bg_color(ok, ok_col, 0);
    lv_obj_set_style_radius(ok, 12, 0);
    lv_obj_set_user_data(ok, (void *)(intptr_t)1);
    lv_obj_add_event_cb(ok, confirm_btn_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t * okl = lv_label_create(ok);
    lv_label_set_text(okl, ok_txt ? ok_txt : "确认");
    lv_obj_add_style(okl, &ic_style_label, 0);
    lv_obj_set_style_text_color(okl, CLR_TEXT_ON, 0);
    lv_obj_center(okl);

    lv_obj_t * cc = lv_obj_create(card);
    lv_obj_clear_flag(cc, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_SCROLL_CHAIN);
    lv_obj_add_style(cc, &ic_style_btn, 0);
    lv_obj_set_size(cc, bw, bh);
    lv_obj_set_style_bg_color(cc, CLR_SURFACE2, 0);
    lv_obj_set_style_radius(cc, 12, 0);
    lv_obj_set_user_data(cc, (void *)(intptr_t)0);
    lv_obj_add_event_cb(cc, confirm_btn_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t * ccl = lv_label_create(cc);
    lv_label_set_text(ccl, "取消");
    lv_obj_add_style(ccl, &ic_style_label, 0);
    lv_obj_set_style_text_color(ccl, CLR_TEXT_ON, 0);
    lv_obj_center(ccl);

    if (bar) {
        lv_label_set_long_mode(m, LV_LABEL_LONG_DOT);
        lv_obj_set_width(m, w - 2 * bw - 60);
        lv_obj_align(m, LV_ALIGN_LEFT_MID, 20, 0);
        lv_obj_set_pos(ok, w - 2 * bw - 36, (h - bh) / 2);
        lv_obj_set_pos(cc, w - bw - 16, (h - bh) / 2);
    } else {
        lv_label_set_long_mode(m, LV_LABEL_LONG_WRAP);
        lv_obj_set_width(m, w - 48);
        lv_obj_set_style_text_align(m, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_align(m, LV_ALIGN_TOP_MID, 0, 32);
        lv_obj_set_pos(ok, w / 2 - bw - 12, h - bh - 28);
        lv_obj_set_pos(cc, w / 2 + 12, h - bh - 28);
    }
}