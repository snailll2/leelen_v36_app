#include "ic_ui.h"
#include "ic_win.h"
#include "ic_preview.h"
#include "ic_audio.h"
#include "ic_action.h"
#include "ic_net_audio.h"
#include "ic_sdp_client.h"
#include "ic_sdp_server.h"
#include "ic_monitor.h"   /* ic_monitor_sdp_poll:对讲屏显示门口机画面 */
#include "ic_talk.h"
#include "ic_vdec.h"      /* talk_hangup_now:挂断后关解码器还 DMA/ION(1.0.96) */

#include <string.h>

/* =========================================================
 *  对讲屏(IC_WIN_TALK)
 *  屏上实时预览(复用 ic_preview ARGB8888 缓冲)+ 呼叫控制。
 *  【现场网 SDP 对讲】
 *    拨号 → ic_sdp_client_start(kind=CALL,主叫 INVITE + 双向 PCMA 7078)
 *    来电 → ic_sdp_server 收到呼入 INVITE → 本屏"来电"振铃
 *    ANSWER → ic_sdp_server_answer(回 ACK + 双向音频);无 SDP 会话则本地广播对讲
 *    HANGUP → ic_sdp_server_hangup / ic_sdp_client_stop
 *  进入/离开本屏开关摄像头预览,省 CPU(与 MONITOR/RECORD 同节奏)。
 * ========================================================= */

static lv_obj_t * g_img = NULL;
static lv_obj_t * g_state_lbl = NULL;
static lv_timer_t * g_timer = NULL;
static int g_active = 1;
static int g_calling = 0;               /* 本地广播对讲通话中 */
static lv_img_dsc_t g_dsc;

/* 后台线程(ic_sdp_server)置标志,UI 定时器消费 */
static volatile int s_incoming_pending = 0;
static volatile int s_calling_pending = 0;
static char s_incoming_num[16];

void ic_talk_notify_incoming(const char * peer_num)
{
    snprintf(s_incoming_num, sizeof s_incoming_num, "%s", peer_num ? peer_num : "");
    s_incoming_pending = 1;
}
void ic_talk_notify_active(void) { /* 状态由轮询刷新,无需标志 */ }
void ic_talk_notify_idle(void)   { /* 状态由轮询刷新,无需标志 */ }
void ic_talk_request_calling(void) { s_calling_pending = 1; }

static void talk_set_state(const char *s)
{
    if (g_state_lbl) lv_label_set_text(g_state_lbl, s);
}

/* 汇总当前通话/呼叫状态(轮询刷新,保持准确) */
static void talk_refresh_state(void)
{
    if (!g_state_lbl) return;
    int sv = ic_sdp_server_state();
    if (sv == IC_SDP_SVC_RINGING)
        lv_label_set_text_fmt(g_state_lbl, "来电: %s",
                              s_incoming_num[0] ? s_incoming_num : "门口机");
    else if (sv == IC_SDP_SVC_ACTIVE)
        talk_set_state("通话中");
    else if (ic_sdp_client_running())
        talk_set_state(ic_sdp_client_call_connected() ? "通话中" : "呼叫中...");
    else if (g_calling)
        talk_set_state("通话中");
    else
        talk_set_state("空闲(待接听)");
}

static void talk_set_calling(int on)
{
    g_calling = on;
    ic_audio_set_call(on);
    ic_net_audio_set_active(on);        /* 本地广播对讲(无 SDP 会话时) */
    ic_action_set_call_state(on ? IC_CALL_ACTIVE : IC_CALL_IDLE);
    talk_refresh_state();
}

static void talk_answer_cb(lv_event_t * e)
{
    (void)e;
    if (ic_sdp_server_state() == IC_SDP_SVC_RINGING)
        ic_sdp_server_answer();          /* SDP 来电:回 ACK + 双向音频 */
    else
        talk_set_calling(1);             /* 无 SDP 会话:本地广播对讲 */
}

static void talk_hangup_now(void)
{
    if (ic_sdp_server_state() != IC_SDP_SVC_IDLE)
        ic_sdp_server_hangup();
    else if (ic_sdp_client_running())
        ic_sdp_client_stop();            /* 主叫:整段结束(停音频+恢复被叫监听) */
    else
        talk_set_calling(0);
    /* ★1.0.96:挂断=对讲会话真结束,把解码器一起关掉还 DMA/ION(否则 vdec 一直开着
     * 吃内存,同"整机失联"根因)。无会话时这是空操作(trylock_reopen 内部判 !s_open)。 */
    ic_vdec_trylock_reopen();
}

static void talk_hangup_cb(lv_event_t * e) { (void)e; talk_hangup_now(); }
static void talk_unlock_cb(lv_event_t * e) { (void)e; ic_action_pulse(IC_SW_UNLOCK, 0); }
static void talk_back_cb(lv_event_t * e)
{
    (void)e;
    talk_hangup_now();
    ic_ui_back();
}

static void talk_timer_cb(lv_timer_t * tm)
{
    (void)tm;
    if (!g_active || !g_img) return;
    /* 对讲中:显示门口机 SDP 画面(硬解/软解缓冲);无视频回落本地预览 */
    unsigned char * vb = ic_monitor_sdp_poll();
    if (vb && g_dsc.data != vb) {
        g_dsc.data = vb;
        lv_img_set_src(g_img, &g_dsc);
    } else if (!vb && g_dsc.data != ic_preview_buf()) {
        g_dsc.data = ic_preview_buf();
        lv_img_set_src(g_img, &g_dsc);
    }
    lv_obj_invalidate(g_img);
}

/* 常驻轮询(后台线程通知 → UI 线程动作):来电切屏 + 状态刷新 */
static void talk_poll_cb(lv_timer_t * tm)
{
    (void)tm;
    if (s_incoming_pending) {
        s_incoming_pending = 0;
        if (ic_ui_active() != IC_WIN_TALK)
            ic_ui_push(IC_WIN_TALK);     /* 进对讲屏(可返回) */
        talk_refresh_state();
    } else if (s_calling_pending) {
        s_calling_pending = 0;
        if (ic_ui_active() != IC_WIN_TALK)
            ic_ui_push(IC_WIN_TALK);     /* 拨号后进对讲屏显示"呼叫中..." */
        talk_refresh_state();
    } else if (ic_ui_active() == IC_WIN_TALK) {
        talk_refresh_state();            /* 轮询:呼叫中→通话中 等状态流转 */
    }
}

/* 进出本屏即停/开预览(通话不因离开本屏而挂断) */
static void talk_pause(void)
{
    g_active = 0;
    if (g_timer) lv_timer_pause(g_timer);
    ic_preview_set_enable(0);
}
static void talk_resume(void)
{
    ic_preview_set_enable(1);
    g_active = 1;
    if (g_timer) lv_timer_resume(g_timer);
    talk_refresh_state();
}

/* ---- V2 布局坐标(对齐 UI_PREVIEW §talk) ---- */
#define TALK_PREV_X ((IC_W - IC_PREV_W) / 2)     /* 192 */
#define TALK_PREV_Y 56                            /* V2:预览 y56 */
#define TALK_BTN_W  190
#define TALK_BTN_H  48
#define TALK_BTN_G  24

lv_obj_t * ic_build_talk(void)
{
    lv_obj_t * scr = ic_win_scr();

    /* V2 hbar:‹ 返回 + 对讲 + 右侧状态(返回另在第 4 个控制钮) */
    ic_win_header(scr, "对讲", "已联网", talk_back_cb);

    /* "门口机 01" 标签 chip(紧挨标题,对齐 V2 talk) */
    lv_obj_t * pchip = lv_obj_create(scr);
    lv_obj_remove_style_all(pchip);
    lv_obj_set_size(pchip, LV_SIZE_CONTENT, 30);
    lv_obj_set_style_pad_left(pchip, 12, 0);
    lv_obj_set_style_pad_right(pchip, 12, 0);
    lv_obj_set_style_radius(pchip, 999, 0);
    lv_obj_set_style_bg_color(pchip, CLR_SURFACE, 0);
    lv_obj_set_style_bg_opa(pchip, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(pchip, CLR_BORDER, 0);
    lv_obj_set_style_border_width(pchip, 1, 0);
    lv_obj_align(pchip, LV_ALIGN_TOP_LEFT, 26 + 96 + 16 + 34 + 12, (IC_WIN_HBAR_H - 30) / 2);
    lv_obj_t * pl = lv_label_create(pchip);
    lv_label_set_text(pl, LV_SYMBOL_CALL " 门口机 01");
    lv_obj_add_style(pl, &ic_style_label, 0);
    lv_obj_set_style_text_color(pl, CLR_TEXT_OFF, 0);
    lv_obj_center(pl);

    /* 实时预览(对端画面) */
    g_img = lv_img_create(scr);
    lv_img_set_src(g_img, &g_dsc);
    lv_obj_set_pos(g_img, TALK_PREV_X, TALK_PREV_Y);

    /* 状态文本(预览下,灰字 dim) */
    g_state_lbl = lv_label_create(scr);
    talk_set_state("空闲(待接听)");
    lv_obj_add_style(g_state_lbl, &ic_style_label, 0);
    lv_obj_set_style_text_color(g_state_lbl, CLR_TEXT_OFF, 0);
    lv_obj_set_pos(g_state_lbl, TALK_PREV_X, TALK_PREV_Y + IC_PREV_H + 10);

    /* 控制条 190x48 gap24 起点96, y474(对齐 V2):
     * 接听(prime 蓝) / 挂断 / 开锁 / 返回(灰) */
    int y = 474;
    ic_win_colbtn(scr,  96, y, TALK_BTN_W, TALK_BTN_H, "接听", 0x38BDF8, 0x0C4A6E, talk_answer_cb);
    ic_win_colbtn(scr, 310, y, TALK_BTN_W, TALK_BTN_H, "挂断", 0x334155, 0x1E293B, talk_hangup_cb);
    ic_win_colbtn(scr, 524, y, TALK_BTN_W, TALK_BTN_H, "开锁", 0x334155, 0x1E293B, talk_unlock_cb);
    ic_win_colbtn(scr, 738, y, TALK_BTN_W, TALK_BTN_H, "返回", 0x334155, 0x1E293B, talk_back_cb);

    return scr;
}

/* 切屏钩子:进入开预览 / 离开关闭并复位。由 ic_ui 调用。 */
void ic_talk_on_enter(void) { talk_resume(); }
void ic_talk_on_leave(void) { talk_pause(); }

void ic_talk_init(void)
{
    lv_img_header_t hdr;
    memset(&hdr, 0, sizeof(hdr));
    hdr.w  = IC_PREV_W;
    hdr.h  = IC_PREV_H;
    hdr.cf = LV_IMG_CF_TRUE_COLOR;

    g_dsc.header    = hdr;
    g_dsc.data_size = IC_PREV_W * IC_PREV_H * 4;
    g_dsc.data      = ic_preview_buf();

    g_timer = lv_timer_create(talk_timer_cb, 40, NULL);
    lv_timer_pause(g_timer);

    lv_timer_create(talk_poll_cb, 200, NULL);   /* 常驻:消费呼入通知 + 状态轮询 */
}