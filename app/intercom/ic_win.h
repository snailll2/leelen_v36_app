#ifndef IC_WIN_H
#define IC_WIN_H

#include "ic_types.h"

/* =========================================================
 *  ic_win - 共享 V2 子屏框架(对齐 UI_PREVIEW_v2)
 * 所有从主页进入的功能屏统一:顶部 60px 玻璃顶栏(‹ 返回 pill
 * + 标题 + 右侧状态 chip)+ V2 渐变动作按钮 + 玻璃卡片。
 * 让 各个子屏观感与 V2 一致,而不是各写各的左上角标题+返回。
 * ========================================================= */

#define IC_WIN_HBAR_H   60        /* 顶栏高 */

/* 建立标准屏根(1024x600 深色背景)。 */
lv_obj_t * ic_win_scr(void);

/* 顶栏:‹ 返回 pill + 标题 + 右侧状态 chip。
 *   back_cb   可 NULL → 默认 ic_ui_back;
 *   right_text 可 NULL → 无右侧 chip(right_chip/right_lbl 置 NULL)。
 * 返回句柄供动态改右侧指针文案用。 */
typedef struct {
    lv_obj_t * back;         /* 返回 pill */
    lv_obj_t * right_chip;   /* 右侧状态 chip(可为 NULL) */
    lv_obj_t * right_lbl;    /* chip 内文字(可为 NULL) */
} ic_win_hdr_t;
ic_win_hdr_t ic_win_header(lv_obj_t * scr, const char * title,
                           const char * right_text, lv_event_cb_t back_cb);

/* V2 渐变动作按钮(hi 顶 → lo 底),文字居中。返回按钮对象。 */
lv_obj_t * ic_win_colbtn(lv_obj_t * parent, int x, int y, int w, int h,
                         const char * txt, uint32_t hi, uint32_t lo,
                         lv_event_cb_t cb);

/* 左上 页标题(对齐 V2 alab:24,12,标题字)。 */
lv_obj_t * ic_win_title(lv_obj_t * scr, const char * title);

/* 右下角 primary 返回按钮(对齐 V2 alarm 的 gbtn.sky return)。
 * 功能子屏的「返回」在右侧 hbar;仅报警屏额外保留一个右下角返回。 */
lv_obj_t * ic_win_backbr(lv_obj_t * scr, const char * txt, lv_event_cb_t cb);

/* V2 玻璃卡片容器(圆角+描边+抬升)。返回卡片对象。 */
lv_obj_t * ic_win_card(lv_obj_t * parent, int x, int y, int w, int h);

/* 确认弹窗(2026-09-29 用户要求:解锁/挂断/重启等破坏性操作须二次确认)。
 * 挂 lv_layer_top:永远盖在所有屏之上,调用方不用传屏句柄。
 * 卡片位置显式给 —— 监控页视频窗被硬件视频层占着,LVGL 画上去可能被盖住,须放
 *   空带(视频窗下方 196,532,640,64);设置页无视频可居中(272,180,480,220)。
 * h < 120 用横条式(文案左、按钮右),否则卡片式(文案上、按钮下)。
 * 点「确认」先调 ok_cb 再关;「取消」/点遮罩只关。 */
void ic_win_confirm(int x, int y, int w, int h, const char * msg,
                    const char * ok_txt, lv_color_t ok_col, lv_event_cb_t ok_cb);

#endif /* IC_WIN_H */