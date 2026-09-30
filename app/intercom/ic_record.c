#include "ic_ui.h"
#include "ic_win.h"
#include "ic_preview.h"
#include "ic_camera.h"
#include "ic_log.h"
#include "ic_config.h"

#include <stdio.h>
#include <string.h>
#include <time.h>
#include <dirent.h>
#include <sys/stat.h>

/* =========================================================
 *  记录屏(IC_WIN_RECORD)
 *  三个视图(左侧竖排标签切换):
 *    抓拍 —— 屏上实时预览 + 抓拍按钮 + 快照列表(BMP);
 *    呼叫 —— 呼叫/对讲日志(ic_log 写入的 calllog);
 *    报警 —— 报警日志(布防/撤防,alarmlog)。
 *  进入本屏开预览、离开关闭,省 CPU(与 MONITOR 同一套节奏)。
 * ========================================================= */

/* 抓拍 BMP 优先落 DATA 分区(可写大区);RAM 开发启动(/data 未挂载)退回 CONFIG。
 * 目录开机首次解析一次存静态缓冲,写前 record_snap_cb 逐级 mkdir。 */
static char g_rec_dir[64];

static const char * record_dir(void)
{
    if (!g_rec_dir[0]) {
        struct stat st;
        const char * base = (stat("/data", &st) == 0 && S_ISDIR(st.st_mode))
                            ? "/data/intercom/snap" : IC_CFG_DIR "/snap";
        snprintf(g_rec_dir, sizeof(g_rec_dir), "%s", base);
    }
    return g_rec_dir;
}
#define IC_RECORD_DIR record_dir()

/* 供监控屏复用(监视抓拍与录像落在同一相册目录,记录屏 *.bmp 列表直接可见) */
const char * ic_record_dir(void) { return IC_RECORD_DIR; }

/* 预览缓冲 640x360,居中偏上 */
#define RP_PREV_X   ((IC_W - IC_PREV_W) / 2)   /* (1024-640)/2 = 192 */
#define RP_PREV_Y   104
#define RP_PREV_W   IC_PREV_W
#define RP_PREV_H   IC_PREV_H
#define RP_LIST_X   RP_PREV_X
#define RP_LIST_Y   (RP_PREV_Y + IC_PREV_H + 42)

/* 左边标签列 */
#define RP_TAB_X    24
#define RP_TAB_W    130

static lv_obj_t * g_img = NULL;
static lv_obj_t * g_list_lbl = NULL;      /* 快照列表 */
static lv_obj_t * g_status_lbl = NULL;    /* 抓拍结果提示 */
static lv_obj_t * g_log_lbl = NULL;       /* 呼叫/报警日志 */
static lv_obj_t * g_snap_panel = NULL;    /* 抓拍内容容器(预览+控件) */
static lv_obj_t * g_log_panel = NULL;     /* 日志内容容器 */
static lv_timer_t * g_timer = NULL;
static int g_active = 1;
static int g_tab = 0;                     /* 0=抓拍 1=呼叫 2=报警 */
static lv_img_dsc_t g_dsc;

static lv_obj_t * g_tab_btns[3];

static void record_del_cb(lv_event_t * e);
static void record_clear_dir(void);

/* ---- 刷新快照列表:*.bmp 文件名(新->旧) ---- */
static void record_refresh_list(void)
{
    DIR * d = opendir(IC_RECORD_DIR);
    if (!d) { if (g_list_lbl) lv_label_set_text(g_list_lbl, "(无记录)"); return; }

    char buf[1024]; int n = 0;
    char names[128][64]; int cnt = 0;
    struct dirent * de;
    while ((de = readdir(d)) != NULL && cnt < 128) {
        if (strstr(de->d_name, ".bmp"))
            snprintf(names[cnt++], 64, "%s", de->d_name);
    }
    closedir(d);
    for (int k = cnt - 1; k >= 0; k--) {   /* 新(文件枚举序不保证,此处逆序给观感) */
        int l = snprintf(buf + n, sizeof(buf) - (size_t)n, "%s\n", names[k]);
        if (l > 0 && n + l < (int)sizeof(buf)) n += l;
    }
    if (g_list_lbl)
        lv_label_set_text(g_list_lbl, n ? buf : "(无记录)");
}

/* ---- 抓拍一次 ---- */
static void record_snap_cb(lv_event_t * e)
{
    (void)e;
    ic_cfg_dir_ensure();               /* CONFIG 父目录(退回分支用) */
    const char * dir = IC_RECORD_DIR;
    char parent[96];
    snprintf(parent, sizeof(parent), "%s", dir);
    char * sl = strrchr(parent, '/');
    if (sl) { *sl = 0; mkdir(parent, 0755); }   /* 父目录:/data/intercom 或 /etc/config/intercom */
    struct stat st;
    if (stat(dir, &st) != 0)
        mkdir(dir, 0755);                        /* 再建 snap 子目录 */

    char path[256], ts[64];
    time_t now = time(NULL);
    struct tm tmv;
    localtime_r(&now, &tmv);
    strftime(ts, sizeof(ts), "snap_%Y%m%d_%H%M%S", &tmv);
    snprintf(path, sizeof(path), "%s/%s.bmp", IC_RECORD_DIR, ts);

    if (ic_camera_snap(path) == 0) {
        if (g_status_lbl) {
            char m[96]; snprintf(m, sizeof(m), "已保存 %s", ts);
            lv_label_set_text(g_status_lbl, m);
        }
    } else {
        if (g_status_lbl) lv_label_set_text(g_status_lbl, "抓拍失败(无实时预览)");
    }
    record_refresh_list();
}

/* ---- 日志视图刷新 ---- */
static void record_refresh_log(int which)
{
    if (!g_log_lbl) return;
    const char * path = (which == 1) ? IC_LOGPATH_CALL : IC_LOGPATH_ALARM;
    const char * title = (which == 1) ? "呼叫记录" : "报警记录";
    char body[1400];
    char * p = body;
    int left = sizeof(body);
    int l = snprintf(p, (size_t)left, "--- %s ---\n", title);
    p += l; left -= l;
    l = ic_log_read(path, p, left, 40);
    if (l <= 0) snprintf(p, sizeof(body) - (size_t)(p - body), "暂无记录");
    lv_label_set_text(g_log_lbl, body);
}

static void record_back_cb(lv_event_t * e) { (void)e; ic_ui_back(); }

/* ---- 标签切换 ---- */
static void record_tab(int which)
{
    g_tab = which;
    for (int i = 0; i < 3; i++) {
        lv_obj_set_style_border_color(g_tab_btns[i],
                                      (i == which) ? CLR_PRIMARY : CLR_BORDER, 0);
    }
    int snap = (which == 0);
    lv_obj_add_flag(g_snap_panel, snap ? 0 : LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(g_log_panel, snap ? LV_OBJ_FLAG_HIDDEN : 0);
    if (!snap) record_refresh_log(which);
}

static void record_tab_cb(lv_event_t * e)
{
    lv_obj_t * b = lv_event_get_target(e);
    int which = (int)(intptr_t)lv_obj_get_user_data(b);
    record_tab(which);
}

static void record_timer_cb(lv_timer_t * tm)
{
    (void)tm;
    if (g_active && g_img) lv_obj_invalidate(g_img);
}

static void record_pause(void)
{
    g_active = 0;
    if (g_timer) lv_timer_pause(g_timer);
    ic_preview_set_enable(0);
}

static void record_resume(void)
{
    ic_preview_set_enable(1);
    g_active = 1;
    if (g_timer) lv_timer_resume(g_timer);
    record_refresh_log(g_tab == 1 ? 1 : 2);   /* 回屏时刷新日志 */
}

/* ---- 构建 ---- */
lv_obj_t * ic_build_record(void)
{
    lv_obj_t * scr = ic_win_scr();

    /* V2 hbar:‹ 返回 + 记录 + 右侧状态 chip(抓拍结果放这里) */
    ic_win_hdr_t hdr = ic_win_header(scr, "记录", "就绪", record_back_cb);
    g_status_lbl = hdr.right_lbl;

    /* 左侧竖排标签:抓拍 / 呼叫 / 报警 */
    const char * tab_names[3] = { "抓拍", "呼叫", "报警" };
    for (int i = 0; i < 3; i++) {
        lv_obj_t * b = lv_obj_create(scr);
        lv_obj_clear_flag(b, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_SCROLL_CHAIN | LV_OBJ_FLAG_SCROLL_MOMENTUM);
        lv_obj_add_style(b, &ic_style_btn, 0);
        lv_obj_set_size(b, RP_TAB_W, 52);
        lv_obj_set_pos(b, RP_TAB_X, 120 + i * 62);
        lv_obj_set_user_data(b, (void *)(intptr_t)i);
        lv_obj_add_event_cb(b, record_tab_cb, LV_EVENT_CLICKED, NULL);
        lv_obj_t * l = lv_label_create(b);
        lv_label_set_text(l, tab_names[i]);
        lv_obj_add_style(l, &ic_style_label, 0);
        lv_obj_center(l);
        g_tab_btns[i] = b;
    }

    /* ===== 抓拍内容面板 ===== */
    g_snap_panel = lv_obj_create(scr);
    lv_obj_remove_style_all(g_snap_panel);
    lv_obj_set_pos(g_snap_panel, 0, 0);
    lv_obj_set_size(g_snap_panel, IC_W, IC_H);
    /* 透明全屏内容层不可点不可滚,否则盖住返回/竖排 tab */
    lv_obj_clear_flag(g_snap_panel, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

    g_img = lv_img_create(g_snap_panel);
    lv_img_set_src(g_img, &g_dsc);
    lv_obj_set_pos(g_img, RP_PREV_X, RP_PREV_Y);

    g_list_lbl = lv_label_create(g_snap_panel);
    lv_obj_add_style(g_list_lbl, &ic_style_label, 0);
    lv_obj_set_pos(g_list_lbl, RP_PREV_X, RP_LIST_Y);
    lv_label_set_long_mode(g_list_lbl, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(g_list_lbl, RP_PREV_W);
    lv_obj_set_height(g_list_lbl, 42);

    lv_obj_t * snap = lv_obj_create(g_snap_panel);
    lv_obj_add_style(snap, &ic_style_btn, 0);
    lv_obj_set_size(snap, 200, 48);
    lv_obj_set_pos(snap, RP_PREV_X, RP_LIST_Y + 54);
    lv_obj_add_event_cb(snap, record_snap_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t * sl = lv_label_create(snap); lv_label_set_text(sl, "抓拍");
    lv_obj_add_style(sl, &ic_style_label, 0); lv_obj_center(sl);

    lv_obj_t * del = lv_obj_create(g_snap_panel);
    lv_obj_add_style(del, &ic_style_btn, 0);
    lv_obj_set_size(del, 200, 48);
    lv_obj_set_pos(del, RP_PREV_X + 220, RP_LIST_Y + 54);
    lv_obj_add_event_cb(del, record_del_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t * dl = lv_label_create(del); lv_label_set_text(dl, "清空");
    lv_obj_add_style(dl, &ic_style_label, 0); lv_obj_center(dl);

    /* ===== 日志内容面板 ===== */
    g_log_panel = lv_obj_create(scr);
    lv_obj_remove_style_all(g_log_panel);
    lv_obj_set_size(g_log_panel, RP_TAB_W + 30, 0);
    lv_obj_set_pos(g_log_panel, RP_TAB_X + RP_TAB_W + 28, 110);
    lv_obj_set_size(g_log_panel, IC_W - (RP_TAB_X + RP_TAB_W + 28) - 30, IC_H - 110 - 70);
    lv_obj_clear_flag(g_log_panel, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_scrollbar_mode(g_log_panel, LV_SCROLLBAR_MODE_OFF);

    g_log_lbl = lv_label_create(g_log_panel);
    lv_obj_add_style(g_log_lbl, &ic_style_label, 0);
    lv_obj_set_pos(g_log_lbl, 0, 0);
    lv_label_set_long_mode(g_log_lbl, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(g_log_lbl, lv_obj_get_width(g_log_panel));
    lv_obj_set_height(g_log_lbl, lv_obj_get_height(g_log_panel));

    lv_obj_add_flag(g_log_panel, LV_OBJ_FLAG_HIDDEN);   /* 默认抓拍视图 */

    record_tab(0);
    record_refresh_list();
    return scr;
}

/* 清空抓拍目录 */
static void record_clear_dir(void)
{
    DIR * d = opendir(IC_RECORD_DIR);
    if (!d) return;
    struct dirent * de;
    char p[320];
    while ((de = readdir(d)) != NULL) {
        if (strstr(de->d_name, ".bmp")) {
            snprintf(p, sizeof(p), "%s/%s", IC_RECORD_DIR, de->d_name);
            remove(p);
        }
    }
    closedir(d);
    record_refresh_list();
    if (g_status_lbl) lv_label_set_text(g_status_lbl, "已清空");
}

static void record_del_cb(lv_event_t * e)
{
    (void)e;
    record_clear_dir();
}

/* 切屏钩子:进入开预览,离开关闭。由 ic_ui 调用。 */
void ic_record_on_enter(void) { record_resume(); }
void ic_record_on_leave(void) { record_pause(); }

void ic_record_init(void)
{
    lv_img_header_t hdr;
    memset(&hdr, 0, sizeof(hdr));
    hdr.w  = IC_PREV_W;
    hdr.h  = IC_PREV_H;
    hdr.cf = LV_IMG_CF_TRUE_COLOR;

    g_dsc.header    = hdr;
    g_dsc.data_size = IC_PREV_W * IC_PREV_H * 4;
    g_dsc.data      = ic_preview_buf();

    g_timer = lv_timer_create(record_timer_cb, 40, NULL);
    lv_timer_pause(g_timer);
}