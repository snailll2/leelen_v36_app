#include "ic_ui.h"
#include "ic_action.h"
#include "ic_layout.h"
#include "ic_entity.h"
#include "ic_wifi.h"
#include "ic_eth.h"       /* 有线(eth0)状态展示 */
#include "ic_config.h"    /* 状态栏编排 ic_stbar */
#include "ic_home_layout.h"
#include "ic_ent_tile.h"
#include "ic_theme.h"     /* 屏壁纸/磁贴主题 PNG;屏删除时 release_all */

#include <stdio.h>
#include <string.h>
#include <time.h>

LV_FONT_DECLARE(lv_font_montserrat_36);   /* 大号时间数字(参照设计:时钟加码) */
LV_FONT_DECLARE(lv_font_cjk_24);          /* 状态项值(参照设计:值>名称,白大字) */
#include "ic_icons.h"                      /* 顶栏 1-bit 图标(bell/wifi/网口/温湿度等) */

/* =========================================================
 *  主页/主屏 (IC_WIN_HOME)
 *  参照 S1E app_ui_dashboard:主页 = 一个可左右滑动的**多屏 dashboard**。
 *  每屏(screen)是一个可编排网格(cols×rows),各自可设默认页;进入主页
 *  停在默认页。不再是单一 home 屏。
 *
 *  对齐 V2(UI_PREVIEW_v2 §home):
 *    顶栏(clock+date 靠左 + 右侧 chips) → 问候 + 环境状态卡
 *    → 中部滑动 darshboard(横滑切页 + 底部页码圆点)。
 *  固定 chrome:顶栏/问候/环境条。宫格内容由 ic_home_layout 驱动:
 *    type=feature → ic_ui_win_from_name(target) 切窗;开锁(unlock)为动作;
 *    type=entity  → 点击进 IC_WIN_HA,副标题渲染 HA 实体实时状态。
 *  坐标固定 1024x600。
 * ========================================================= */

static ic_home_layout_t g_home;           /* 布局(载入配置/默认) */
static int s_top_cron = 0, s_env_cron = 0, s_ent_cron = 0;   /* 周期定时器一次性创建 */

/* ---- 实体磁贴运行时(副标题 + 内联操作控件,ic_ent_tile 管理) ---- */
static ic_ent_tile_t s_tile[IC_HOME_SCREEN_MAX * IC_HOME_COMP_MAX];
static int s_tile_n = 0;

/* ---- 时钟 / 天气磁贴运行时(参照 S1E 样式;请勿移动:ic_home_invalidate
 * 与 ic_build_home 的复位段都引用这些数组,须定义在它们之前) ---- */
#define IC_CW_MAX IC_HOME_COMP_MAX
typedef struct {
    lv_obj_t * time;        /* digital:HH:MM label */
    lv_obj_t * date;        /* digital:日期 label */
    lv_obj_t * hh;          /* analog:时针(lv_line) */
    lv_obj_t * mm;          /* analog:分针 */
    lv_point_t hh_p[2];     /* 指针端点(常驻:lv_line_set_points 不拷贝数组) */
    lv_point_t mm_p[2];
    int cx, cy;             /* 表盘圆心(相对 tile) */
    int hl, ml;             /* 时/分针长 */
} ic_clock_tile_t;
typedef struct {
    lv_obj_t * big;         /* 主值 label */
    lv_obj_t * sub;         /* 副题 label */
    lv_obj_t * sun;         /* 太阳容器(圆 + 8 射线都在里面,便于整体居中时一起移动) */
    int        w, h;        /* 磁贴尺寸(重居中要重算) */
    int        sun_ext;     /* 太阳(含射线)视觉外径 */
    int        is_weather;              /* 0=温度数值型;1=天气条件中文 */
    const ic_home_comp_t * comp;        /* 所属组件(g_home 内,重建前有效;
                                         * s_weatt 随重建清零,不悬垂) */
} ic_weat_tile_t;
static ic_clock_tile_t s_clockt[IC_CW_MAX];
static int s_clockt_n = 0;
static ic_weat_tile_t s_weatt[IC_CW_MAX];
static int s_weatt_n = 0;
/* Q16 单位圆(sin=+x, cos=+y),6° 步进 0..60(360°=第 0 项,表长 61)。
 * 索引即分钟数(0..59):分针 idx=m;时针 idx=(h%12)*5+m/12(12 分钟走 6°)。 */
static const struct { int sx, sy; } s_sincos[61] = {
    { 0, 65536 }, { 6850, 65177 }, { 13626, 64104 }, { 20252, 62328 },
    { 26656, 59870 }, { 32768, 56756 }, { 38521, 53020 }, { 43852, 48703 },
    { 48703, 43852 }, { 53020, 38521 }, { 56756, 32768 }, { 59870, 26656 },
    { 62328, 20252 }, { 64104, 13626 }, { 65177, 6850 }, { 65536, 0 },
    { 65177, -6850 }, { 64104, -13626 }, { 62328, -20252 }, { 59870, -26656 },
    { 56756, -32768 }, { 53020, -38521 }, { 48703, -43852 }, { 43852, -48703 },
    { 38521, -53020 }, { 32768, -56756 }, { 26656, -59870 }, { 20252, -62328 },
    { 13626, -64104 }, { 6850, -65177 }, { 0, -65536 }, { -6850, -65177 },
    { -13626, -64104 }, { -20252, -62328 }, { -26656, -59870 }, { -32768, -56756 },
    { -38521, -53020 }, { -43852, -48703 }, { -48703, -43852 }, { -53020, -38521 },
    { -56756, -32768 }, { -59870, -26656 }, { -62328, -20252 }, { -64104, -13626 },
    { -65177, -6850 }, { -65536, 0 }, { -65177, 6850 }, { -64104, 13626 },
    { -62328, 20252 }, { -59870, 26656 }, { -56756, 32768 }, { -53020, 38521 },
    { -48703, 43852 }, { -43852, 48703 }, { -38521, 53020 }, { -32768, 56756 },
    { -26656, 59870 }, { -20252, 62328 }, { -13626, 64104 }, { -6850, 65177 },
    { 0, 65536 },
};

/* ================= 顶部状态栏(对齐 V2 hbar): clock + date 靠左 + 右侧 chips ================= */
static lv_obj_t * g_clock_lbl;
static lv_obj_t * g_date_lbl;
static lv_obj_t * g_wifi_lbl;      /* "已联网/未联网" chip label */
static lv_obj_t * g_wifi_dot;      /* wifi 状态点(在线绿/离线红) */
static lv_obj_t * g_wifi_ico;      /* wifi 图标(同色反映在线态) */
static lv_obj_t * g_ha_lbl;        /* "已连接/未连接" chip label(HA 服务) */
static lv_obj_t * g_ha_ico;        /* HA 图标(同色反映连接态) */
static lv_obj_t * g_ha_dot;        /* HA 状态点 */
#define IC_HOME_CHIP_XMIN 216      /* 状态区左界:再往左就压到时钟/日期了 → 该 chip 不渲染 */
static lv_obj_t * g_eth_lbl;       /* 有线 "已连接/未连接" chip label */
static lv_obj_t * g_eth_dot;       /* 有线状态点 */
static lv_obj_t * g_eth_ico;       /* 有线图标(同色反映在线态) */
static lv_obj_t * g_bell_chip;
static lv_obj_t * g_bell_lbl;      /* 静音 chip label */
static int g_status_xr = IC_W;     /* 状态区右缘;topbar 先算,envbar 用其左缘对齐(防重叠) */
static void ic_home_clock_refresh_wrap(lv_timer_t * tm);
static void env_refresh(void);                    /* topbar 里即需调用,先声明 */
static void env_timer_cb(lv_timer_t * t);
static int  set_text_changed(lv_obj_t * lbl, const char * txt);
/* 时钟/天气磁贴(参照 S1E 样式)刷新,定义在下方 dashboard 区;
 * 分别挂 1s 顶栏时钟 cron 与 2s 环境 cron(复用,不新开定时器)。 */
static void home_clock_tiles_refresh(void);
static void home_weat_tiles_refresh(void);

static void ic_home_clock_refresh(void)
{
    time_t now = time(NULL);
    struct tm tmv;
    if (now == (time_t)-1) return;
    localtime_r(&now, &tmv);
    char buf[48], dbuf[48];
    strftime(buf, sizeof(buf), "%H:%M", &tmv);
    (void)set_text_changed(g_clock_lbl, buf);
    /* 日期格式参照设计稿:2026.09.16 周三(tm_wday 0=周日) */
    static const char * WN[] = {"日","一","二","三","四","五","六"};
    snprintf(dbuf, sizeof(dbuf), "%d.%02d.%02d 周%s",
             tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday, WN[tmv.tm_wday]);
    (void)set_text_changed(g_date_lbl, dbuf);
    home_clock_tiles_refresh();     /* 时钟磁贴与顶栏同步走 1s cron */
}

/* ============================ 顶栏状态项(等宽两行) ============================
 * 2026-09-19 改版(用户:「图标不好看/看不清,布局不对称,状态值没居中」):
 *   - **等宽**:所有 chip 同一宽度 → 右区一行等距,不再"宽窄不一、间隙看起来忽大忽小";
 *   - **居中**:上行 [图标+名称] 整体在 chip 内居中,下行值也在 chip 内居中
 *     (旧版值是从 x=0 左对齐,挂在图标左边 → 看着不齐);
 *   - **图标**:20x20 抗锯齿 4bit(gen_icons.py),按项配色(温度琥珀/湿度青绿/
 *     PM2.5 天蓝/甲醛翠绿;WiFi/有线随在线态绿/红),不再一律灰、不再锯齿。
 * 内容最宽的是「室内温度」(图标 20 + 4 + 4×cjk_16≈64) → 96 够放。 */
#define IC_STBAR_CHIP_W   96
#define IC_STBAR_CHIP_H   42
#define IC_STBAR_ICON_W   20
#define IC_STBAR_ICON_GAP 4
#define IC_STBAR_ROW2_Y   23          /* 值行 y(上行 20 高 + 3px 间距) */
#define IC_STBAR_DOT_X    74          /* wifi/eth 恒 3 字值(居中后右缘≈72)→ 点贴右侧 */
#define IC_STBAR_DOT_Y    29

/* 子对象顺序固定:icon?(可选)→ title → value(值永远是最后一个子对象)。
 *   title    — 名称(小灰字,不可变)
 *   icon_clr — 图标着色(0 = 用 CLR_TEXT_OFF)
 *   valout   — 返回值 label(供 status_refresh / env_refresh 改),可 NULL */
static lv_obj_t * ic_home_entry(lv_obj_t * parent, const lv_img_dsc_t * icon,
                                const char * title, lv_obj_t ** valout, uint32_t icon_clr,
                                lv_obj_t ** icoout)
{
    lv_obj_t * e = lv_obj_create(parent);
    lv_obj_remove_style_all(e);
    lv_obj_set_size(e, IC_STBAR_CHIP_W, IC_STBAR_CHIP_H);

    /* 上行:[图标 + 名称] 作为一个整体在 chip 内居中 */
    lv_obj_t * t = lv_label_create(e);
    lv_label_set_text(t, title);
    lv_obj_add_style(t, &ic_style_label, 0);
    lv_obj_set_style_text_color(t, CLR_TEXT_OFF, 0);
    lv_obj_update_layout(t);
    int tw = (int)lv_obj_get_width(t);
    int iw = icon ? IC_STBAR_ICON_W : 0;
    int gap = icon ? IC_STBAR_ICON_GAP : 0;
    int gw = iw + gap + tw;
    int gx = (IC_STBAR_CHIP_W - gw) / 2;
    if (gx < 0) gx = 0;
    if (icon) {
        lv_obj_t * im = lv_img_create(e);
        lv_img_set_src(im, icon);
        lv_obj_set_style_img_recolor(im, lv_color_hex(icon_clr ? icon_clr : 0x94A3B8), 0);
        lv_obj_set_style_img_recolor_opa(im, LV_OPA_COVER, 0);
        lv_obj_set_pos(im, gx, 1);                       /* 20px 图标与 16px 名称对齐中线 */
        if (icoout) *icoout = im;
    }
    lv_obj_set_pos(t, gx + iw + gap, 3);

    /* 下行:值(白字 cjk_16)在 chip 内居中 */
    lv_obj_t * v = lv_label_create(e);
    lv_label_set_text(v, "--");
    lv_obj_add_style(v, &ic_style_label, 0);
    lv_obj_set_style_text_color(v, CLR_TEXT_ON, 0);
    lv_obj_align(v, LV_ALIGN_TOP_MID, 0, IC_STBAR_ROW2_Y);
    if (valout) *valout = v;
    return e;
}

/* 追加一个状态点(dot,7x7 圆)。位置固定(chip 内 x=74,y=29):值已居中,
 * 用"值宽 + 偏移"定位会在值变长时跟着漂;wifi/eth 的值恒 3 字,固定位正好贴其右缘。 */
static lv_obj_t * ic_home_entry_dot(lv_obj_t * e, lv_color_t col)
{
    lv_obj_t * dot = lv_obj_create(e);
    lv_obj_remove_style_all(dot);
    lv_obj_set_size(dot, 7, 7);
    lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(dot, col, 0);
    lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
    lv_obj_set_pos(dot, IC_STBAR_DOT_X, IC_STBAR_DOT_Y);
    return dot;
}

static void bell_cb(lv_event_t * e)
{
    (void)e;
    ic_action_set(IC_SW_RING, !ic_switch_val[IC_SW_RING], 0);
    if (g_bell_lbl)
        lv_label_set_text(g_bell_lbl, ic_switch_val[IC_SW_RING] ? "静音" : "已静音");
}

/* 诊断:整屏对象树 dump(绝对坐标 + 每层 bg_opa/bg_color/圆角/文本/HIDDEN)。
 * 用途:定位"某块区域被谁画成了绿色" —— 找到覆盖该坐标、bg_opa>0 的对象。
 * 入口:GET /api/uidump(见 ic_web.c)。 */
static void uidump_obj(lv_obj_t * o, int depth, char ** pp, int * left)
{
    if (!o || *left <= 0) return;
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    lv_color_t bc = lv_obj_get_style_bg_color(o, LV_PART_MAIN);
    int bo  = lv_obj_get_style_bg_opa(o, LV_PART_MAIN);
    int bw  = lv_obj_get_style_border_width(o, LV_PART_MAIN);
    int rad = lv_obj_get_style_radius(o, LV_PART_MAIN);
    const char * kk = lv_obj_check_type(o, &lv_label_class)  ? "label"  :
                      lv_obj_check_type(o, &lv_img_class)    ? "img"    :
                      lv_obj_check_type(o, &lv_btn_class)    ? "btn"    :
                      lv_obj_check_type(o, &lv_slider_class) ? "slider" : "obj";
    char txt[44] = "";
    if (lv_obj_check_type(o, &lv_label_class)) {
        const char * t = lv_label_get_text(o);
        if (t) snprintf(txt, sizeof txt, " \"%s\"", t);
    }
    int n = snprintf(*pp, (size_t)(*left),
                     "%*s%-6s (%d,%d)-(%d,%d) bg_opa=%d bg=(%d,%d,%d) bw=%d r=%d%s%s\n",
                     depth * 2, "", kk, (int)a.x1, (int)a.y1, (int)a.x2, (int)a.y2,
                     bo, bc.ch.red, bc.ch.green, bc.ch.blue, bw, rad, txt,
                     lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN) ? " HIDDEN" : "");
    if (n > 0 && n < *left) { *pp += n; *left -= n; }
    uint32_t cnt = lv_obj_get_child_cnt(o);
    for (uint32_t i = 0; i < cnt && *left > 0; i++)
        uidump_obj(lv_obj_get_child(o, i), depth + 1, pp, left);
}

int ic_home_uidump(char * out, int cap)
{
    if (!out || cap < 64) return 0;
    lv_obj_t * s = lv_scr_act();
    if (!s) { out[0] = 0; return 0; }
    char * p = out; int left = cap - 1;
    uidump_obj(s, 0, &p, &left);
    *p = 0;
    return (int)(p - out);
}

/* 2026-09-19 绿底结案:曾用"值变→整屏重绘"绕过,真因是 lv_port_disp.c 的
 * 4 像素/轮拷贝把"还差几个字节"当像素数用 → x1*3%4∈{1,3} 的行首补错 2 字节 →
 * 后续 32bit 存落到非对齐地址,ARMv5 静默做字内字节旋转(4 像素周期的假色,
 * 看着就是文字背后的橄榄绿块)。对齐公式修好后局部重绘即正确,故此处不再整屏
 * 重绘。保留元数据变化的边界:每行首补对齐(见 disp_flush 注释)。 */

/* 只在文本真的变了才调 lv_label_set_text(省掉无谓的 invalidate)。 */
static int set_text_changed(lv_obj_t * lbl, const char * txt)
{
    if (!lbl) return 0;
    const char * cur = lv_label_get_text(lbl);
    if (cur && !strcmp(cur, txt)) return 0;
    lv_label_set_text(lbl, txt);
    return 1;
}

static void status_refresh_cb(lv_timer_t * t)
{
    (void)t;
    char ip[64] = "";
    if (g_wifi_lbl) {
        /* 用 ic_wifi_status 返回值判联网(wpa_state==COMPLETED),不看输出串
         * —— 输出串是 "SSID=… IP=… state=…" 诊断文本,恒非空 → 误报已联网。 */
        int on = ic_wifi_status(ip, sizeof ip);
        lv_label_set_text(g_wifi_lbl, (on == 0) ? "已联网" : "未联网");
        if (g_wifi_dot)
            lv_obj_set_style_bg_color(g_wifi_dot, on == 0 ? CLR_OK : CLR_DANGER, 0);
        if (g_wifi_ico)      /* 图标同色:一眼看清在线/离线 */
            lv_obj_set_style_img_recolor(g_wifi_ico, on == 0 ? CLR_OK : CLR_DANGER, 0);
    }
    if (g_ha_lbl) {
        /* HA 连接态:WS 会话是否在线(g_ws_connected);重连/断线由 2s 定时器反映 */
        int up = ic_entity_is_ha_connected();
        lv_label_set_text(g_ha_lbl, up ? "已连接" : "未连接");
        if (g_ha_dot)
            lv_obj_set_style_bg_color(g_ha_dot, up ? CLR_OK : CLR_DANGER, 0);
        if (g_ha_ico)
            lv_obj_set_style_img_recolor(g_ha_ico, up ? CLR_OK : CLR_DANGER, 0);
    }
    if (g_eth_lbl) {
        char eb[256] = "";
        /* ic_eth_status:0=link up 且取到有效地址;否则未连接。 */
        int en = ic_eth_status(eb, sizeof eb);
        lv_label_set_text(g_eth_lbl, (en == 0) ? "已连接" : "未连接");
        if (g_eth_dot)
            lv_obj_set_style_bg_color(g_eth_dot, en == 0 ? CLR_OK : CLR_DANGER, 0);
        if (g_eth_ico)
            lv_obj_set_style_img_recolor(g_eth_ico, en == 0 ? CLR_OK : CLR_DANGER, 0);
    }
}

/* 把 chip 的右缘对齐到 *cur_right(x),并左移 gap 更新。返回 chip。 */
static lv_obj_t * ic_place_chip_right(lv_obj_t * chip, int y, int gap, int * cur_right)
{
    lv_obj_update_layout(chip);
    int x = *cur_right - lv_obj_get_width(chip);
    /* 顶栏右侧空间有限:全开时(含 HA)会顶到时钟/日期区,放不下就隐藏这一项,
     * 宁可少一项也不与时间重叠(隐藏项不渲染也不命中点击)。 */
    if (x < IC_HOME_CHIP_XMIN) { lv_obj_add_flag(chip, LV_OBJ_FLAG_HIDDEN); return chip; }
    lv_obj_set_pos(chip, x, y);
    *cur_right = x - gap;
    return chip;
}

/* ============================ 环境状态项 ============================
 * 温度/湿度/PM2.5/甲醛 — 定义在 make_topbar 之前(topbar 直接内联渲染)。 */
typedef struct {
    const char *              name;     /* 展示名 */
    const char *              needle;   /* entity_id 匹配子串(回落用) */
    uint32_t                  clr;      /* 值/图标色 ARGB hex(已弃用,恒灰) */
    const lv_img_dsc_t      * icon;     /* 1-bit 图标(16x16,恒灰着色) */
    const ic_stbar_env_t    * cfg;      /* → 配置(temp/hum/pm25/hcho)绑定实体 */
    lv_obj_t                * val;      /* 值 label(两行式状态项下行) */
} ic_env_item_t;

#define IC_HOME_ENV_N 4
static ic_env_item_t s_env[IC_HOME_ENV_N] = {
    { "室内温度", "temperature", 0xFBBF24, &ic_icon_temp, NULL, NULL },   /* 温度 */
    { "室内湿度", "humidity",    0x2DD4BF, &ic_icon_hum,  NULL, NULL },   /* 湿度 */
    { "PM2.5",    "pm25",        0x38BDF8, &ic_icon_pm25, NULL, NULL },  /* PM2.5(霾:三条波线) */
    { "甲醛",     "hcho",        0x34D399, &ic_icon_hcho,  NULL, NULL },   /* 甲醛 */
};

/* topbar 里预填环境值文本要调用,定义在下方(env section);此处前向声明 */
static void ic_home_env_text(const ic_env_item_t * it, char * buf, int n);

static void ic_home_make_topbar(lv_obj_t * parent)
{
    /* ---- 左区(参照设计):时间 36px 大字在上 + 日期(cjk_24,含星期)在下 ---- */
    g_clock_lbl = lv_label_create(parent);
    lv_obj_set_style_text_font(g_clock_lbl, &lv_font_montserrat_36, 0);
    lv_obj_set_style_text_color(g_clock_lbl, CLR_TEXT_ON, 0);
    lv_obj_align(g_clock_lbl, LV_ALIGN_TOP_LEFT, 26, 4);

    g_date_lbl = lv_label_create(parent);
    lv_obj_set_style_text_font(g_date_lbl, &lv_font_cjk_24, 0);
    lv_obj_set_style_text_color(g_date_lbl, CLR_TEXT_OFF, 0);
    lv_obj_align(g_date_lbl, LV_ALIGN_TOP_LEFT, 26, 52);

    /* 两个 label 都建好后才写内容(先刷新会在 g_date_lbl==NULL 时崩溃) */
    ic_home_clock_refresh();

    if (!s_top_cron) { s_top_cron = 1;   /* 周期定时器只建一次,rebuild 复用(见 g_* 全局) */
        lv_timer_create(ic_home_clock_refresh_wrap, 1000, NULL);  /* 需求:时间每秒自动更新 */
        lv_timer_create(status_refresh_cb, 2000, NULL);
    }

    /* ---- 右区:两行式状态项(设计稿风格:上行小灰字名称+图标,下行白大字值)。
     * 从右往左:甲醛 → PM2.5 → 湿度 → 温度 → WiFi → 有线 → 静音(可点)。
     * 环境项只在配置 enabled 时渲染;左缘 cur_right 逐项左移防重叠。
     * 文本须在测量前填好(ic_place_chip_right 用并集定宽),故:先填值→再挂点→再定位。 ---- */
    const ic_stbar_cfg_t * sb = ic_cfg_stbar();
    s_env[0].cfg = &sb->temp;  s_env[1].cfg = &sb->hum;
    s_env[2].cfg = &sb->pm25;  s_env[3].cfg = &sb->hcho;

    int cr = IC_W - 26;                    /* 最右项右缘:贴边 26,与下方内容区 gr_x=26 一致 */
    int y  = 20;                           /* 42 高 chip 在顶栏(84)里上下留白 20/22 */
    const int gap = 16;

    for (int i = IC_HOME_ENV_N - 1; i >= 0; i--) {   /* 先排最右的甲醛 */
        if (!s_env[i].cfg->en) { s_env[i].val = NULL; continue; }
        lv_obj_t * e = ic_home_entry(parent, s_env[i].icon, s_env[i].name, &s_env[i].val,
                                      s_env[i].clr, NULL);
        if (s_env[i].val) {                 /* 内置 env_text 预填真实值,定宽按它来 */
            char buf[48]; ic_home_env_text(&s_env[i], buf, sizeof buf);
            lv_label_set_text(s_env[i].val, buf);
        }
        ic_place_chip_right(e, y, gap, &cr);
    }
    if (sb->show_ha) {
        /* HA 服务连接状态(2026-09-19 用户要求):与 WiFi/有线 同排,落在 WiFi 右侧;
         * 值是 WS 连接态(ic_entity_is_ha_connected),2s 定时器刷新。 */
        lv_obj_t * c = ic_home_entry(parent, &ic_icon_ha, "HA", &g_ha_lbl, 0x94A3B8,
                                     &g_ha_ico);
        if (g_ha_lbl) lv_label_set_text(g_ha_lbl, "未连接");
        g_ha_dot = ic_home_entry_dot(c, CLR_DANGER);
        ic_place_chip_right(c, y, gap, &cr);
    }
    if (sb->show_wifi) {
        lv_obj_t * c = ic_home_entry(parent, &ic_icon_wifi, "WiFi", &g_wifi_lbl, 0x94A3B8,
                                     &g_wifi_ico);
        if (g_wifi_lbl) lv_label_set_text(g_wifi_lbl, "未联网");   /* 2s 定时器会立刻刷正 */
        g_wifi_dot = ic_home_entry_dot(c, CLR_DANGER);
        ic_place_chip_right(c, y, gap, &cr);
    }
    if (sb->show_eth) {
        lv_obj_t * c = ic_home_entry(parent, &ic_icon_plug, "有线", &g_eth_lbl, 0x94A3B8,
                                     &g_eth_ico);
        if (g_eth_lbl) lv_label_set_text(g_eth_lbl, "未连接");
        g_eth_dot = ic_home_entry_dot(c, CLR_DANGER);
        ic_place_chip_right(c, y, gap, &cr);
    }
    if (sb->show_bell) {
        g_bell_chip = ic_home_entry(parent, &ic_icon_bell, "铃声", &g_bell_lbl, 0x94A3B8,
                                    NULL);
        if (g_bell_lbl)
            lv_label_set_text(g_bell_lbl, ic_switch_val[IC_SW_RING] ? "静音" : "已静音");
        lv_obj_add_event_cb(g_bell_chip, bell_cb, LV_EVENT_CLICKED, NULL);
        ic_place_chip_right(g_bell_chip, y, gap, &cr);
    }
    g_status_xr = cr - 18;              /* 状态区左缘(内容区不再使用,仅校验) */

    if (!s_env_cron) { s_env_cron = 1;
        lv_timer_create(env_timer_cb, 2000, NULL);
    }
    env_refresh();                      /* 立即刷一次环境值(实体 state/单位) */
    status_refresh_cb(NULL);            /* 顶栏联网/有线也立刻取真值:否则先显示建项时的
                                         * 占位"未联网/未连接"(红),2s 后才被定时器纠正 */
}

/* 包装:避免把 lv_timer_t* 转 time refresh —— 直接复用 clock_refresh */
static void ic_home_clock_refresh_wrap(lv_timer_t * tm) { (void)tm; ic_home_clock_refresh(); }

/* 首页对象树被删(ic_ui_rebuild,如 POST /api/home_layout 热更)时,置空所有
 * 被周期定时器持有的 label 指针 + 清空实体索引。否则 2s/30s 定时器在锁屏下
 * 继续跑,会往"已释放但非 NULL"的 g_wifi_lbl/g_clock_lbl/s_env[].val/
 * s_entval[].lbl 上写 → LVGL 布局重算里 UAF 崩溃(2026-09-13 实测:主页被删
 * 后 status_refresh_cb 写已释放 g_wifi_lbl,崩在 init_scroll_limits 0x33698)。
 * 重建后这些全局会被 ic_build_home 重新赋值,定时器即指向新对象,无需重开。 */
void ic_home_invalidate(void)
{
    g_clock_lbl = NULL;
    g_date_lbl  = NULL;
    g_wifi_lbl  = NULL;
    g_wifi_dot  = NULL;
    g_wifi_ico  = NULL;
    g_ha_lbl    = NULL;
    g_ha_ico    = NULL;
    g_ha_dot    = NULL;
    g_eth_lbl   = NULL;
    g_eth_dot   = NULL;
    g_eth_ico   = NULL;
    g_bell_chip = NULL;
    g_bell_lbl  = NULL;
    g_status_xr = IC_W;
    for (int i = 0; i < IC_HOME_ENV_N; i++) s_env[i].val = NULL;
    memset(s_tile, 0, sizeof s_tile);   /* 清 0 → home_ent_refresh 空转,塌悬垂控件指针 */
    s_tile_n = 0;
    memset(s_clockt, 0, sizeof s_clockt);   /* 时钟/天气磁贴同理(1s/2s cron 落空防 UAF) */
    s_clockt_n = 0;
    memset(s_weatt, 0, sizeof s_weatt);
    s_weatt_n = 0;
}

/* 自动关联(未显式绑定)时,排除"设备自身/内置"的温度类 sensor:
 * 主板/CPU/电池/摄像头/插排/洗衣机…名字里带 temperature 但显然不是室内温度 ——
 * 2026-09-19 用户报「温度关联没有生效」时,顶栏显示的正是 46°(S1E 主板温度)。 */
static int env_skip_auto(const ic_entity_t * e)
{
    static const char * bad[] = { "board_temperature", "s1e_", "cpu", "battery",
                                  "device_temperature", "set_temperature", NULL };
    for (int i = 0; bad[i]; i++)
        if (strstr(e->entity_id, bad[i])) return 1;
    return 0;
}

static const ic_entity_t * env_find(const char * needle)
{
    int n = ic_entity_count();
    for (int i = 0; i < n; i++) {
        const ic_entity_t * e = ic_entity_get(i);
        if (!e || !e->enabled || !e->domain) continue;
        if (strcmp(e->domain, "sensor")) continue;
        if (env_skip_auto(e)) continue;
        if (strstr(e->entity_id, needle) || strstr(e->friendly, needle)) return e;
    }
    /* 发现池补充:未入注册表的 sensor 也能命中(顶栏/天气共用) */
    int pn = ic_entity_pool_count();
    for (int i = 0; i < pn; i++) {
        const ic_entity_t * e = ic_entity_pool_get(i);
        if (!e || strcmp(e->domain, "sensor")) continue;
        if (!e->state[0]) continue;
        if (env_skip_auto(e)) continue;
        if (strstr(e->entity_id, needle) || strstr(e->friendly, needle)) return e;
    }
    return NULL;
}

/* 环境项实体解析:配置绑定的 entity_id 优先(精确 ic_entity_lookup);
 * 未绑定(""/自动)回落到旧按 needless 子串搜索。 */
static const ic_entity_t * env_resolve(const ic_env_item_t * it)
{
    if (it->cfg && it->cfg->entity_id[0]) {
        int ei = ic_entity_lookup(it->cfg->entity_id);
        if (ei >= 0) return ic_entity_get(ei);
        /* 注册表(g_ents)只装"上了卡片/首页磁贴"的实体,控制台里绑的温湿度 sensor
         * 通常只存在于**全量发现池** —— 原先这里直接回落到子串搜索,绑定被静默忽略
         * (用户 2026-09-19 报「温度湿度的关联没有生效」)。补一次池查找。 */
        int pi = ic_entity_pool_lookup(it->cfg->entity_id);
        if (pi >= 0) {
            const ic_entity_t * pe = ic_entity_pool_get(pi);
            if (pe) return pe;
        }
    }
    const ic_entity_t * e = env_find(it->needle);
    if (!e && !strcmp(it->needle, "hcho")) e = env_find("formaldehyde");
    return e;
}

/* 环境值展示文本:数字 + 极简单位(对齐设计稿:PM2.5→18、甲醛→0.03 不带单位,
 * 温度→26°、湿度→58% 才带)。cjk_24 下单位会显著撑宽并盖到左邻 → 一律精简。 */
static void ic_home_env_text(const ic_env_item_t * it, char * buf, int n)
{
    const ic_entity_t * e = env_resolve(it);
    if (e && strcmp(e->state, "unavailable") && strcmp(e->state, "unknown") &&
        strcmp(e->state, "off") && strcmp(e->state, "none") && e->state[0]) {
        const char * u = e->unit;
        const char * suf = "";                       /* 默认不带单位 */
        if (u[0]) {
            if      (strstr(u, "%"))  suf = "%";
            else if (strstr(u, "°"))  suf = "°";    /* °C / ℃ 都收敛成 ° */
        }
        snprintf(buf, n, "%s%s", e->state, suf);
    } else {
        snprintf(buf, n, "--");
    }
}

static void env_refresh(void)
{
    for (int i = 0; i < IC_HOME_ENV_N; i++) {
        if (!s_env[i].val) continue;             /* 未渲染(该配置项关闭) */
        char buf[48];
        ic_home_env_text(&s_env[i], buf, sizeof buf);
        (void)set_text_changed(s_env[i].val, buf);   /* 顶栏环境值(温度/湿度/PM2.5) */
    }
    home_weat_tiles_refresh();      /* 天气磁贴与顶栏环境共用 2s cron */
}
static void env_timer_cb(lv_timer_t * t) { (void)t; env_refresh(); }

/* ================= 滑动 dashboard:多屏网格(数据驱动) ================= */

/* 本轮滑动容器(翻页/点跳页/整页失效共用;定义位置提前到状态刷新之前) */
static lv_obj_t * g_swipe;

/* 实体磁贴状态刷新(副标题 + 内联控件值 + state_border),由 2s 定时器驱动。 */
static void home_ent_refresh(void)
{
    for (int i = 0; i < s_tile_n; i++) (void)ic_ent_tile_refresh(&s_tile[i]);
}

/* 立即刷新指定实体卡(点按乐观切换后调用,不等 2s tick)。
 * s_tile[] 里 comp 指针在重建前稳定,(scr_idx, comp_idx) 唯一定位一张卡。 */
static void home_ent_refresh_one(uint32_t scr_idx, uint32_t comp_idx)
{
    for (int i = 0; i < s_tile_n; i++)
        if ((uint32_t)s_tile[i].scr_idx == scr_idx &&
            (uint32_t)s_tile[i].comp_idx == comp_idx) {
            (void)ic_ent_tile_refresh(&s_tile[i]);
            return;
        }
}

/* ================= 时钟 / 天气磁贴(参照 S1E 原厂样式) =================
 * S1E app_gfx_engine:时钟 = 粗白大号 HH:MM + 石板灰日期;天气 = 青蓝(Cyan)
 * 条件+温度(图标/晴/雨…)。本机 LVGL 移植:
 *   clock.digital_* → montserrat_36 白 HH:MM + cjk_24 石板灰日期(两行居中)
 *   clock.analog    → 深色圆盘 + 12 刻度 + 时/分指针(lv_line,Q16 步进表免 FPU)
 *   weather         → 手绘太阳(黄圆+射线) + 主值 cjk_24/montserrat_36 青:
 *                     weather 域实体 = HA state 转中文条件;其它(温度类 sensor)
 *                     = state+单位(°C→°);副题=实体名/温度。
 *   (数组/表 s_clockt/s_weatt/s_sincos 定义在文件顶部,供 invalidate 复位) */

/* 时钟磁贴构建。digital/analog 二选一填 ct;1s cron 里 home_clock_tiles_refresh 刷新。 */
static void clock_tile_build(lv_obj_t * tile, const ic_home_comp_t * c,
                             ic_clock_tile_t * ct, int w, int h)
{
    memset(ct, 0, sizeof *ct);
    if (!strcmp(c->style, "analog_clock")) {
        /* ---- 机械指针表盘(S1E analog):深色圆盘 + 12 刻度 + 时/分针 ---- */
        int R = (w < h ? w : h) / 2 - 10;
        if (R < 30) R = 30;
        ct->cx = w / 2; ct->cy = h / 2;
        ct->hl = R * 5 / 10;  ct->ml = R * 8 / 10;

        lv_obj_t * face = lv_obj_create(tile);
        lv_obj_remove_style_all(face);
        lv_obj_set_size(face, R * 2, R * 2);
        lv_obj_set_pos(face, ct->cx - R, ct->cy - R);
        lv_obj_set_style_radius(face, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(face, CLR_SURFACE2, 0);
        lv_obj_set_style_bg_opa(face, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(face, 2, 0);
        lv_obj_set_style_border_color(face, CLR_BORDER, 0);

        /* 12 整点刻度:小白色圆角条(自持 pos/size,免 points 数组生命周期问题) */
        for (int t = 0; t < 12; t++) {
            long ux = s_sincos[t * 5].sx, uy = s_sincos[t * 5].sy;
            lv_obj_t * mk = lv_obj_create(tile);
            lv_obj_remove_style_all(mk);
            lv_obj_set_size(mk, 2, 7);
            lv_obj_set_pos(mk, (lv_coord_t)(ct->cx + ((long)(R - 4) * ux >> 16) - 1),
                               (lv_coord_t)(ct->cy - ((long)(R - 4) * uy >> 16) - 3));
            lv_obj_set_style_radius(mk, 1, 0);
            lv_obj_set_style_bg_color(mk, CLR_TEXT_ON, 0);
            lv_obj_set_style_bg_opa(mk, LV_OPA_COVER, 0);
        }

        ct->hh = lv_line_create(tile);
        lv_obj_set_style_line_color(ct->hh, CLR_TEXT_ON, 0);
        lv_obj_set_style_line_width(ct->hh, 6, 0);
        lv_obj_set_style_line_rounded(ct->hh, 1, 0);
        ct->mm = lv_line_create(tile);
        lv_obj_set_style_line_color(ct->mm, CLR_PRIMARY, 0);
        lv_obj_set_style_line_width(ct->mm, 3, 0);
        lv_obj_set_style_line_rounded(ct->mm, 1, 0);
        ct->hh_p[0].x = ct->cx; ct->hh_p[0].y = ct->cy;
        ct->mm_p[0].x = ct->cx; ct->mm_p[0].y = ct->cy;
        ct->hh_p[1] = ct->hh_p[0];
        ct->mm_p[1] = ct->mm_p[0];
        lv_line_set_points(ct->hh, ct->hh_p, 2);
        lv_line_set_points(ct->mm, ct->mm_p, 2);

        /* 中心轴帽 */
        lv_obj_t * cap = lv_obj_create(tile);
        lv_obj_remove_style_all(cap);
        lv_obj_set_size(cap, 8, 8);
        lv_obj_set_pos(cap, ct->cx - 4, ct->cy - 4);
        lv_obj_set_style_radius(cap, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(cap, CLR_TEXT_ON, 0);
        lv_obj_set_style_bg_opa(cap, LV_OPA_COVER, 0);
    } else {
        /* ---- 数字式(digital_minimal / digital_card_2_4 / digital_card):
         * 大号白 HH:MM + 石板灰日期(日期格式同顶栏),两行居中 ---- */
        ct->time = lv_label_create(tile);
        lv_obj_set_style_text_font(ct->time, &lv_font_montserrat_36, 0);
        lv_obj_set_style_text_color(ct->time, CLR_TEXT_ON, 0);
        lv_obj_align(ct->time, LV_ALIGN_CENTER, 0, -32);

        ct->date = lv_label_create(tile);
        lv_obj_set_style_text_font(ct->date, &lv_font_cjk_24, 0);
        lv_obj_set_style_text_color(ct->date, CLR_TEXT_OFF, 0);
        lv_obj_align(ct->date, LV_ALIGN_CENTER, 0, 34);
    }
}

/* 1s 顶栏时钟 cron 联动:digital 刷文本;analog 重算指针端点。 */
static void home_clock_tiles_refresh(void)
{
    time_t now = time(NULL);
    if (now == (time_t)-1) return;
    struct tm tmv;
    localtime_r(&now, &tmv);
    char buf[48], buf2[48];
    for (int i = 0; i < s_clockt_n; i++) {
        ic_clock_tile_t * ct = &s_clockt[i];
        if (ct->hh) {                       /* analog */
            int hx = (tmv.tm_hour % 12) * 5 + tmv.tm_min / 12;
            int mx = tmv.tm_min;
            long ux = s_sincos[hx].sx, uy = s_sincos[hx].sy;
            lv_coord_t hx1 = (lv_coord_t)(ct->cx + ((long)ct->hl * ux >> 16));
            lv_coord_t hy1 = (lv_coord_t)(ct->cy - ((long)ct->hl * uy >> 16));
            ux = s_sincos[mx].sx; uy = s_sincos[mx].sy;
            lv_coord_t mx1 = (lv_coord_t)(ct->cx + ((long)ct->ml * ux >> 16));
            lv_coord_t my1 = (lv_coord_t)(ct->cy - ((long)ct->ml * uy >> 16));
            if (hx1 != ct->hh_p[1].x || hy1 != ct->hh_p[1].y ||
                mx1 != ct->mm_p[1].x || my1 != ct->mm_p[1].y) {
                /* 指针每秒都在动 → 只重画表盘(tile) */
                lv_obj_t * tl = lv_obj_get_parent(ct->hh);
                if (tl) lv_obj_invalidate(tl);
            }
            ct->hh_p[1].x = hx1; ct->hh_p[1].y = hy1;
            ct->mm_p[1].x = mx1; ct->mm_p[1].y = my1;
            lv_line_set_points(ct->hh, ct->hh_p, 2);
            lv_line_set_points(ct->mm, ct->mm_p, 2);
        } else if (ct->time) {              /* digital */
            strftime(buf, sizeof buf, "%H:%M", &tmv);
            static const char * WN[] = {"日","一","二","三","四","五","六"};
            snprintf(buf2, sizeof buf2, "%d.%02d.%02d 周%s",
                     tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday, WN[tmv.tm_wday]);
            (void)set_text_changed(ct->time, buf);
            if (ct->date) (void)set_text_changed(ct->date, buf2);
        }
    }
}

/* HA weather 域 state → 中文条件(对齐 S1E 晴/多云/阴/雨/雪/雾分类)。 */
static const char * wcond_zh(const char * st)
{
    if (!st || !st[0]) return "晴";
    if (strstr(st, "晴") || strstr(st, "clear") || strstr(st, "sunny")) return "晴";
    if (strstr(st, "雷") || strstr(st, "thunder") || strstr(st, "storm")) return "雷暴";
    if (strstr(st, "雨") || strstr(st, "rain") || strstr(st, "shower")) return "雨";
    if (strstr(st, "雪") || strstr(st, "snow")) return "雪";
    if (strstr(st, "雾") || strstr(st, "fog") || strstr(st, "mist")) return "雾";
    if (strstr(st, "阴") || strstr(st, "overcast") || strstr(st, "cloudy")) return "阴";
    if (strstr(st, "云") || strstr(st, "partly") || strstr(st, "mostly")) return "多云";
    return st;                              /* 自定义长状态原样显示 */
}

/* 天气磁贴数据源(对照 S1E:云侧天气详情 → 设备只渲染;我们取 HA 发现池):
 * 1) comp 绑定
 *      entity(weather 域 → 条件+温度;sensor → 温度);
 * 2) weather 域标准实体(HA 天气集成,state=条件、attributes.temperature);
 * 3) 「××天气」传感器包(如南京天气 温度,友好名前缀=城市,状态=温度值);
 * 4) 顶栏温度绑定(items[0] 所绑实体);
 * 5) 子串搜 temperature(排除主板温度等噪声)。 */
static int is_weather_sensor(const ic_entity_t * e)
{
    return e && e->domain[0] && !strcmp(e->domain, "sensor") &&
           e->friendly[0] && strstr(e->friendly, "天气");
}
static int is_weather_provider(const ic_entity_t * e)
{
    if (!is_weather_sensor(e)) return 0;
    /* 同包里可能有 温度/湿度/降水量/PM2.5…只认温度那句 */
    if (strstr(e->entity_id, "temperature") || strstr(e->entity_id, "度")) return 2;
    if (strstr(e->friendly, "温度")) return 2;
    return 1;
}

static const ic_entity_t * weat_entity(const ic_home_comp_t * c)
{
    if (c->entity_id[0]) {
        int ei = ic_entity_lookup(c->entity_id);
        if (ei >= 0) return ic_entity_get(ei);
    }
    int pn = ic_entity_pool_count();
    for (int i = 0; i < pn; i++) {                /* 标准 weather 域 */
        const ic_entity_t * e = ic_entity_pool_get(i);
        if (!e || !e->state[0] || !strcmp(e->state, "unavailable")) continue;
        if (!strcmp(e->domain, "weather")) return e;
    }
    const ic_entity_t * any = NULL;               /* 「××天气」包:先温度,再任意 */
    for (int i = 0; i < pn; i++) {
        const ic_entity_t * e = ic_entity_pool_get(i);
        if (!e || !e->state[0] || !strcmp(e->state, "unavailable") ||
            !strcmp(e->state, "unknown")) continue;
        int rank = is_weather_provider(e);
        if (rank >= 2) return e;
        if (rank == 1 && !any) any = e;
    }
    if (any) return any;
    const ic_stbar_cfg_t * sb = ic_cfg_stbar();
    if (sb->temp.entity_id[0]) {
        int ei = ic_entity_lookup(sb->temp.entity_id);
        if (ei >= 0) return ic_entity_get(ei);
    }
    const ic_entity_t * e = env_find("temperature");
    if (e && (strstr(e->entity_id, "board") || strstr(e->friendly, "主板"))) e = NULL;
    return e;
}

/* 天气地址(城市):comp 的 options.city 优先;否则从「××天气」友好名自动取前缀。 */
static void weat_city(const ic_home_comp_t * c, const ic_entity_t * e, char * buf, int cap)
{
    buf[0] = 0;
    if (c->city[0]) { snprintf(buf, cap, "%s", c->city); return; }
    if (!e || !e->friendly[0]) return;
    const char * w = strstr(e->friendly, "天气");
    if (!w || w == e->friendly) return;
    int n = (int)(w - e->friendly);
    while (n > 0 && (e->friendly[n-1] == ' ' || e->friendly[n-1] == '\t')) n--;
    if (n <= 0 || n >= cap) return;
    memcpy(buf, e->friendly, (size_t)n); buf[n] = 0;
}

static void weather_tile_relayout(ic_weat_tile_t * wt);   /* 文本变化后重新整体居中 */

/* 天气磁贴内容渲染(build 与 2s cron 共用;每次重解析数据源,防注册表重建悬垂)。 */
static int weat_tile_render(ic_weat_tile_t * wt)   /* 返回 1 = 文本有变化 */
{
    if (!wt || !wt->big || !wt->comp) return 0;
    const ic_home_comp_t * c = wt->comp;
    const ic_entity_t * e = weat_entity(c);
    const char * dom = e ? e->domain : "";
    int wdom  = (e && !strcmp(dom, "weather"));
    int wsens = (e && is_weather_sensor(e));
    int chg = 0;

    if (wdom) {
        /* weather 域:主值=温度(attributes.temperature),副行=城市+条件 */
        char big[32];
        if (e->temp > -900) snprintf(big, sizeof big, "%d°", e->temp);
        else                snprintf(big, sizeof big, "%s", wcond_zh(e->state));
        chg |= set_text_changed(wt->big, big);
        lv_obj_set_style_text_font(wt->big, &lv_font_montserrat_36, 0);
        char city[48]; weat_city(c, e, city, sizeof city);
        char sub[96];
        if (city[0]) snprintf(sub, sizeof sub, "%s %s", city, wcond_zh(e->state));
        else         snprintf(sub, sizeof sub, "%s", wcond_zh(e->state));
        chg |= set_text_changed(wt->sub, sub);
    } else if (e && !strcmp(dom, "sensor")) {
        /* 温度传感器(含「××天气 温度」):主值=取整温度,副行=城市/实体名 */
        const char * st = "--", * u = "";
        if (e->state[0] && strcmp(e->state, "unavailable") &&
            strcmp(e->state, "unknown") && strcmp(e->state, "none") &&
            strcmp(e->state, "off")) { st = e->state; u = e->unit; }
        const char * suf = "";
        if (strstr(u, "%"))      suf = "%";
        else if (strstr(u, "°")) suf = "°";
        char sti[24];
        const char * dot = strchr(st, '.');
        if (dot && dot > st) { int n = (int)(dot - st); if (n > 0 && n < 24) { memcpy(sti, st, (size_t)n); sti[n] = 0; st = sti; } }
        char big[48]; snprintf(big, sizeof big, "%s%s", st, suf);
        chg |= set_text_changed(wt->big, big);
        lv_obj_set_style_text_font(wt->big, &lv_font_montserrat_36, 0);
        char city[48]; weat_city(c, e, city, sizeof city);
        if (city[0])      chg |= set_text_changed(wt->sub, city);
        else if (e->friendly[0]) chg |= set_text_changed(wt->sub, e->friendly);
        else              chg |= set_text_changed(wt->sub, "天气");
    } else {
        chg |= set_text_changed(wt->big, "--");
        lv_obj_set_style_text_font(wt->big, &lv_font_montserrat_36, 0);
        chg |= set_text_changed(wt->sub, "天气");
    }
    if (chg) weather_tile_relayout(wt);   /* 文本宽度变了 → 重新整体居中 */
    (void)wsens;
    return chg;
}

/* ================= 天气磁贴:内容(太阳 + 主/副值)整体居中 =================
 * 2026-09-19(用户:「天气居中显示,水平垂直都居中」):旧实现把太阳钉在距左边
 * 14px、文本从 tx=2r+30 左对齐,整块内容偏左(晴天太阳在最左,右侧留一大片空);
 * 纵向只让太阳圆心落在 h/2,两行文本块自己再偏上一点。现在改成:
 *   ① 先建 label 并喂内容 → 量出两行文本的真实宽高;
 *   ② 太阳画进一个容器(圆 + 8 射线在容器内相对定位),整块可作为一个对象移动;
 *   ③ 以"太阳含射线外径 + 间隙 + 文本块"为整体,水平/垂直都在磁贴内居中,
 *      两行文本再在文本块内互相对齐居中;
 *   ④ 文本变化(如 25°→100°、城市名变长)后调 weather_tile_relayout() 重算,
 *      不需要重建对象。 */
static void weather_tile_relayout(ic_weat_tile_t * wt)
{
    if (!wt || !wt->big) return;
    if (wt->sun) lv_obj_update_layout(wt->sun);
    if (wt->sub) lv_obj_update_layout(wt->sub);
    int bw = (int)lv_obj_get_width(wt->big);
    int bh = (int)lv_obj_get_height(wt->big);
    int sw = wt->sub ? (int)lv_obj_get_width(wt->sub) : 0;
    int sh = wt->sub ? (int)lv_obj_get_height(wt->sub) : 0;
    if (bw <= 0 || bh <= 0) return;                  /* 还没量出来,下次再排 */

    int text_w = bw > sw ? bw : sw;
    const int gap = 6;
    int text_h = bh + (sh ? gap + sh : 0);
    int cont_w = wt->sun_ext + 14 + text_w;
    int cont_h = wt->sun_ext > text_h ? wt->sun_ext : text_h;
    int x0 = (wt->w - cont_w) / 2;  if (x0 < 0) x0 = 0;
    int y0 = (wt->h - cont_h) / 2;  if (y0 < 0) y0 = 0;

    if (wt->sun)
        lv_obj_set_pos(wt->sun, x0, y0 + (cont_h - wt->sun_ext) / 2);
    int tx = x0 + wt->sun_ext + 14;
    int ty = y0 + (cont_h - text_h) / 2;
    lv_obj_set_pos(wt->big, tx + (text_w - bw) / 2, ty);
    if (wt->sub) lv_obj_set_pos(wt->sub, tx + (text_w - sw) / 2, ty + bh + gap);
}

static void weather_tile_build(lv_obj_t * tile, const ic_home_comp_t * c,
                               ic_weat_tile_t * wt, int w, int h)
{
    memset(wt, 0, sizeof *wt);
    wt->comp = c;
    wt->w = w; wt->h = h;

    int sun_r = (w < h ? w : h) / 5;
    if (sun_r < 10) sun_r = 10;
    if (sun_r > 30) sun_r = 30;
    wt->sun_ext = 2 * sun_r + 16;      /* 圆 + 射线探出的部分 */

    /* ① label 先建好并喂内容:居中要按真实文本宽高算 */
    wt->sub = lv_label_create(tile);
    lv_obj_set_style_text_font(wt->sub, &lv_font_cjk_24, 0);
    lv_obj_set_style_text_color(wt->sub, CLR_TEXT_OFF, 0);
    wt->big = lv_label_create(tile);
    lv_obj_set_style_text_color(wt->big, CLR_PRIMARY, 0);
    (void)weat_tile_render(wt);        /* 内容统一由渲染函数喂(条件/温度/城市) */
    lv_obj_update_layout(tile);

    /* ② 太阳容器:圆 + 8 条射线,容器内相对定位,整体居中时只动这一个对象 */
    lv_obj_t * sun = lv_obj_create(tile);
    lv_obj_remove_style_all(sun);
    lv_obj_set_size(sun, wt->sun_ext, wt->sun_ext);
    int sc = wt->sun_ext / 2;          /* 容器内圆心 */
    lv_obj_t * disc = lv_obj_create(sun);
    lv_obj_remove_style_all(disc);
    lv_obj_set_size(disc, sun_r * 2, sun_r * 2);
    lv_obj_set_pos(disc, sc - sun_r, sc - sun_r);
    lv_obj_set_style_radius(disc, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(disc, CLR_ACCENT, 0);
    lv_obj_set_style_bg_opa(disc, LV_OPA_COVER, 0);
    for (int t = 0; t < 8; t++) {      /* 射线(45° 步进 = 表内 7 格 ≈ 42°,视觉足够) */
        int idx = (t * 7 + 2) % 60;
        long ux = s_sincos[idx].sx, uy = s_sincos[idx].sy;
        lv_obj_t * ry = lv_obj_create(sun);
        lv_obj_remove_style_all(ry);
        lv_obj_set_size(ry, 3, 7);
        lv_obj_set_pos(ry, (lv_coord_t)(sc + ((long)(sun_r + 6) * ux >> 16) - 1),
                           (lv_coord_t)(sc - ((long)(sun_r + 6) * uy >> 16) - 3));
        lv_obj_set_style_radius(ry, 1, 0);
        lv_obj_set_style_bg_color(ry, CLR_ACCENT, 0);
        lv_obj_set_style_bg_opa(ry, LV_OPA_COVER, 0);
    }
    wt->sun = sun;

    /* ③ 整体居中 */
    weather_tile_relayout(wt);
}


/* 2s 环境 cron 联动:重解析实体当前 state(注册表可重建,不缓存指针)。 */
static void home_weat_tiles_refresh(void)
{
    for (int i = 0; i < s_weatt_n; i++) {
        ic_weat_tile_t * wt = &s_weatt[i];
        if (!wt->big || !wt->comp) continue;
        (void)weat_tile_render(wt);
    }
}
static void home_ent_timer_cb(lv_timer_t * t) { (void)t; home_ent_refresh(); }

/* ---- 宫格点击:按组件类型分发。tile 的父=屏(page),page.user_data=屏下标 ---- */
static void ic_home_tile_cb(lv_event_t * e)
{
    lv_obj_t * tile = lv_event_get_target(e);
    uint32_t ci = (uint32_t)(uintptr_t)lv_obj_get_user_data(tile);
    lv_obj_t * page = lv_obj_get_parent(tile);
    uint32_t si = (uint32_t)(uintptr_t)lv_obj_get_user_data(page);
    if (si >= (uint32_t)g_home.screen_count) return;
    const ic_home_screen_t * s = &g_home.screens[si];
    if (ci >= (uint32_t)s->comp_count) return;
    const ic_home_comp_t * c = &s->comps[ci];

    if (!strcmp(c->type, "entity")) {
        /* action_mode 下发语义:1=点主体进详情;0/2=可开关实体(switch/light)点主体即开关。
         * unlock(本机开锁)总是脉冲解锁;cover/climate/fan 等靠内联控件,点主体仍进详情(恒).
         * action_mode==1 → 恒详情。 */
        if (c->action_mode != 1) {
            int ei = ic_entity_lookup(c->entity_id);
            const char * d = (ei >= 0) ? ic_entity_get(ei)->domain : "";
            if (strstr(c->entity_id, "unlock")) { ic_action_pulse(IC_SW_UNLOCK, 0); return; }
            if (ei >= 0 && (!strcmp(d, "switch") || !strcmp(d, "light"))) {
                const ic_entity_t * e = ic_entity_get(ei);
                if (e && e->is_on) ic_entity_control(c->entity_id, "turn_off", NULL);
                else               ic_entity_control(c->entity_id, "turn_on",  NULL);
                /* 乐观切换后立即重绘本卡(ic_entity_control 已本地翻状态),不等 HA/2s tick */
                home_ent_refresh_one(si, ci);
                return;
            }
        }
        /* 详情 = 弹控制面板(与仪表盘卡片同一套),不再整屏跳到"智能家居"页
         * (2026-09-19 用户:「点击应该是打开详细操作的弹窗,而不是跳转到智能家居页」)。
         * 弹窗 vs 直接操作完全按 web 下发的 action_mode 决定:1 → 详情(这里);
         * 0/2 且 switch/light → 上面已直接开关。实体不在注册表时兜底回仪表盘页。 */
        if (!ic_dashboard_entity_panel(c->entity_id)) ic_ui_push(IC_WIN_HA);
        return;
    }
    /* feature(或未知类型):开锁/空 target 是动作;其余按窗口名切窗 */
    if (strcmp(c->type, "feature")) return;      /* clock/weather/... 本设备不渲染 */
    if (!c->target[0] || !strcmp(c->target, "unlock")) {
        ic_action_pulse(IC_SW_UNLOCK, 0);
        return;
    }
    ic_win_id_t win = ic_ui_win_from_name(c->target);
    if (win == IC_WIN_HOME) return;              /* 未知窗口名 → 忽略 */
    ic_ui_push(win);
}

/* ---- 底部页码圆点(点跳页) ---- */
static lv_obj_t * s_dots[IC_HOME_SCREEN_MAX];
static int s_dots_last = -1;         /* 当前已提交页(翻页判定基准,跨 rebuild 复位) */
static int s_npages;                 /* 页数(rebuild 时更新,用于夹取页号) */


/* 自吸附动画(2026-09-19):LVGL 内建 scroll 动画时长被写死在 200-400ms
 * (lv_obj_scroll.c:SCROLL_ANIM_TIME_MIN/MAX),本机一帧要 ~60-80ms(渲染+flush),
 * 400ms 的滑动要硬渲染 6+ 帧才停 —— 观感就是"切换很卡"。改成自己插值的 160ms
 * ease-out:LZ 动画帧数减到 2-3 帧,页面"啪"地贴到位,不再拖泥带水。
 * exec 用 LV_ANIM_OFF 直接置位(不再触发 LVGL 的 scroll 动画 → 也不会在动画
 * 结束回调里递归吸附)。 */
static void snap_anim_cb(void * var, int32_t v)
{
    lv_obj_scroll_to_x((lv_obj_t *)var, (lv_coord_t)v, LV_ANIM_OFF);
}

static void home_snap_to(lv_obj_t * sw, lv_coord_t x)
{
    if (!sw) return;
    lv_coord_t cur = lv_obj_get_scroll_x(sw);
    if (cur == x) return;
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, sw);
    lv_anim_set_exec_cb(&a, snap_anim_cb);
    lv_anim_set_values(&a, cur, x);
    lv_anim_set_time(&a, 160);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_start(&a);
}

static void home_dots_active(int active);     /* 定义在后(圆点高亮刷新) */

static void dot_cb(lv_event_t * e)
{
    lv_obj_t * dot = lv_event_get_target(e);
    uint32_t si = (uint32_t)(uintptr_t)lv_obj_get_user_data(dot);
    if (!g_swipe || si >= IC_HOME_SCREEN_MAX) return;
    /* 提交当前页:圆点高亮 + s_dots_last 同步(否则随后一次滑动会按旧页号判方向) */
    if ((int)si != s_dots_last) { home_dots_active((int)si); s_dots_last = (int)si; }
    home_snap_to(g_swipe, (lv_coord_t)(si * lv_obj_get_width(g_swipe)));
}

static void ic_home_make_dots(lv_obj_t * parent, int n, int active)
{
    memset(s_dots, 0, sizeof s_dots);
    if (n <= 1) return;                        /* 单屏不显示页码 */
    const int gap = 14;
    int startx = -(n - 1) * gap / 2;           /* 居中 */
    for (int i = 0; i < n && i < IC_HOME_SCREEN_MAX; i++) {
        lv_obj_t * dot = lv_obj_create(parent);
        lv_obj_remove_style_all(dot);
        lv_obj_set_size(dot, 8, 8);
        lv_obj_align(dot, LV_ALIGN_BOTTOM_MID, startx + i * gap, -16);  /* 40px 指示器条中心(y≈580) */
        lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(dot, i == active ? CLR_PRIMARY : CLR_BORDER, 0);
        lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
        lv_obj_set_user_data(dot, (void *)(uintptr_t)i);
        lv_obj_add_event_cb(dot, dot_cb, LV_EVENT_CLICKED, NULL);
        s_dots[i] = dot;
    }
}

/* ---- 翻页后刷新当前页的圆点高亮 ---- */
static void home_dots_active(int active)
{
    for (int i = 0; i < IC_HOME_SCREEN_MAX; i++) {
        if (!s_dots[i]) continue;
        lv_obj_set_style_bg_color(s_dots[i],
                                  i == active ? CLR_PRIMARY : CLR_BORDER, 0);
    }
}

/* 滑动诊断(IC_PERF=1 时打印;量化"滑动卡顿/吸附":滚动位置随时间的推进)。 */
static int s_sw_dbg = -1;
static uint32_t s_sw_dbg_ms;
static void swipe_dbg(const char * tag, lv_obj_t * sw)
{
    if (s_sw_dbg < 0) {
        const char * p = getenv("IC_PERF");
        s_sw_dbg = (p && p[0] == '1') ? 1 : 0;
    }
    if (!s_sw_dbg || !sw) return;
    printf("[swipe] %s x=%d\n", tag, (int)lv_obj_get_scroll_x(sw));
}

/* 拖拽中:限速打印滚动位置(每 200ms 一条),看"手指跟手"程度 */
static void swipe_scroll_cb(lv_event_t * e)
{
    if (s_sw_dbg < 0) {
        const char * p = getenv("IC_PERF");
        s_sw_dbg = (p && p[0] == '1') ? 1 : 0;
    }
    if (!s_sw_dbg) return;
    if (lv_tick_elaps(s_sw_dbg_ms) < 200) return;
    s_sw_dbg_ms = lv_tick_get();
    swipe_dbg("scroll", lv_event_get_target(e));
}

/* 翻页判定(2026-09-19,用户要求"只要有滑动动作就直接切页"):
 * 旧逻辑是"四舍五入最近页"—— 必须滑过半页宽(972/2≈486px)才换页,短滑一律弹回,
 * 手上感觉就是"要滑很长距离"。新逻辑以**当前已提交页** s_dots_last 为基准,
 * 位移超过 IC_SWIPE_MIN 就按方向翻一页:短滑也立刻切,不再弹回。
 * 阈值只用于区分"真的滑了"与"点按时的手指抖动"(LVGL 自身滚动阈值 10px 之外再留余量),
 * 40px ≈ 4% 页宽 —— 正常一划轻松超过,抖动达不到。 */
#define IC_SWIPE_MIN 40
static void swipe_scroll_end_cb(lv_event_t * e)
{
    lv_obj_t * sw = lv_event_get_target(e);
    lv_coord_t w = lv_obj_get_width(sw);
    if (w <= 0) return;

    int pg = s_dots_last < 0 ? 0 : s_dots_last;
    if (s_npages > 0 && pg > s_npages - 1) pg = s_npages - 1;
    lv_coord_t x    = lv_obj_get_scroll_x(sw);
    lv_coord_t base = (lv_coord_t)pg * w;
    if      (x - base >  IC_SWIPE_MIN) pg++;
    else if (base - x >  IC_SWIPE_MIN) pg--;
    if (pg < 0) pg = 0;
    if (s_npages > 0 && pg > s_npages - 1) pg = s_npages - 1;

    if (pg != s_dots_last) { home_dots_active(pg); s_dots_last = pg; }
    swipe_dbg("end", sw);
    home_snap_to(sw, pg * w);                     /* 160ms 自吸附(见 home_snap_to) */
}

/* 远程翻一页(ic_ui_page_request → 主线程消费;web /api/act prev|next)。
 * 以当前已提交页 s_dots_last 为基准步进,与滑动判定同一套语义:
 * 不吸附到"最近页"而是"基准页±1",夹取到 [0, s_npages-1]。
 * 单屏/未建首页时 no-op。须在 LVGL 主线程调用。 */
void ic_home_page_step(int dir)
{
    if (dir == 0) return;
    if (!g_swipe || s_npages <= 1) return;
    lv_coord_t w = lv_obj_get_width(g_swipe);
    if (w <= 0) return;

    int pg = s_dots_last < 0 ? 0 : s_dots_last;
    if (pg > s_npages - 1) pg = s_npages - 1;
    pg += (dir > 0) ? 1 : -1;
    if (pg < 0) pg = 0;
    if (pg > s_npages - 1) pg = s_npages - 1;

    if (pg != s_dots_last) { home_dots_active(pg); s_dots_last = pg; }
    printf("[ui] home_page_step dir=%d -> pg=%d/%d\n", dir, pg, s_npages);
    home_snap_to(g_swipe, (lv_coord_t)(pg * w));
}

/* ---- 主构建函数 ---- */
lv_obj_t * ic_build_home(void)
{
    /* 配置热更(rebuild)时,先把本屏模块静态全局指向旧已删对象:
     * 复位为 NULL/0,避免残留定时器在下一 tick 解引用悬垂指针。 */
    g_clock_lbl = g_date_lbl = g_wifi_lbl = g_eth_lbl = g_bell_lbl = NULL;
    g_wifi_dot = NULL;
    g_eth_dot  = NULL;
    g_status_xr = IC_W;
    g_swipe = NULL;
    for (int i = 0; i < IC_HOME_ENV_N; i++) s_env[i].val = NULL;
    for (int i = 0; i < IC_HOME_SCREEN_MAX; i++) s_dots[i] = NULL;
    s_dots_last = -1;
    s_npages = 0;
    memset(s_tile, 0, sizeof s_tile);
    s_tile_n = 0;
    memset(s_clockt, 0, sizeof s_clockt);   /* 时钟/天气磁贴注册表同样随重建复位 */
    s_clockt_n = 0;
    memset(s_weatt, 0, sizeof s_weatt);
    s_weatt_n = 0;

    lv_obj_t * root = ic_ui_root_get();
    lv_obj_t * scr = lv_obj_create(root);
    lv_obj_remove_style_all(scr);
    lv_obj_set_size(scr, IC_W, IC_H);
    lv_obj_set_pos(scr, 0, 0);
    lv_obj_add_style(scr, &ic_style_bg, 0);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(scr, LV_SCROLLBAR_MODE_OFF);

    ic_home_make_topbar(scr);      /* 顶栏:clock+date 靠左 + 右侧两行式状态项(含环境) */

    /* 滑动 dashboard:读配置(无 → 默认单屏 4x2 八功能)。
     * 一屏一页,横滑切页 + 底部圆点;进入主页停到默认页。 */
    ic_home_layout_load(&g_home);
    /* DIAG: 确认运行时 load() 实际解析结果(定位"布局不生效") */
    printf("[home] DIAG load scr=%d def_idx=%d def_id=%s\n",
           g_home.screen_count, g_home.default_idx,
           g_home.default_screen_id[0] ? g_home.default_screen_id : "-");
    for (int di = 0; di < g_home.screen_count && di < IC_HOME_SCREEN_MAX; di++) {
        ic_home_screen_t * ds = &g_home.screens[di];
        printf("[home] DIAG   scr%d id=%s cols=%d rows=%d gap=%d comp=%d\n",
               di, ds->id, ds->cols, ds->rows, ds->gap, ds->comp_count);
        for (int dj = 0; dj < ds->comp_count; dj++)
            printf("[home] DIAG     c%d id=%s type=%s col=%d row=%d en=%d\n",
                   dj, ds->comps[dj].id, ds->comps[dj].type,
                   ds->comps[dj].col, ds->comps[dj].row, ds->comps[dj].enabled);
    }
    int nscr = g_home.screen_count;
    int gr_x = 26, gr_y = 84;                   /* 无问候区,顶栏(72)下直接进卡片区 */
    int av_w = IC_W - 2 * gr_x;                 /* 左右各留 26 */
    int av_h = (IC_H - 40) - gr_y;              /* 卡片区下沿到指示器上沿 560:560-84=476 */

    lv_obj_t * swipe = lv_obj_create(scr);
    lv_obj_remove_style_all(swipe);
    lv_obj_set_pos(swipe, gr_x, gr_y);
    lv_obj_set_size(swipe, av_w, av_h);
    lv_obj_set_scroll_dir(swipe, LV_DIR_HOR);               /* 仅横滑 */
    /* 2026-09-14 修复首页点击崩溃(LVGL 8.2.0 scroll throw 内存损坏):
     * 弃用 LVGL 的 SCROLL_SNAP_CENTER + SCROLL_MOMENTUM —— 滑动结束的 throw
     * 路径里 elastic_diff 会解引用一个被腐蚀的 scroll_obj(实测 addr=0x23),
     * 任何 tap 必段错误崩溃。改为清掉 snap/momentum,由 swipe_scroll_end_cb
     * 在 SCROLL_END 里显式 lv_obj_scroll_to_x 自吸附最近页,避开该缺陷路径。 */
    lv_obj_clear_flag(swipe, LV_OBJ_FLAG_SCROLL_MOMENTUM);
    lv_obj_clear_flag(swipe, LV_OBJ_FLAG_SCROLL_ELASTIC);
    lv_obj_set_scrollbar_mode(swipe, LV_SCROLLBAR_MODE_OFF);
    /* 翻页结束:显式自吸附最近页 + 刷新底部圆点高亮。 */
    lv_obj_add_event_cb(swipe, swipe_scroll_end_cb, LV_EVENT_SCROLL_END, NULL);
    lv_obj_add_event_cb(swipe, swipe_scroll_cb, LV_EVENT_SCROLL, NULL);   /* IC_PERF 诊断 */
    g_swipe = swipe;

    for (int si = 0; si < nscr && si < IC_HOME_SCREEN_MAX; si++) {
        const ic_home_screen_t * s = &g_home.screens[si];
        int cols = s->cols, rows = s->rows, gap = s->gap;
        int n = s->comp_count;

        lv_obj_t * page = lv_obj_create(swipe);
        lv_obj_remove_style_all(page);
        lv_obj_set_size(page, av_w, av_h);
        lv_obj_set_pos(page, si * av_w, 0);
        lv_obj_set_user_data(page, (void *)(uintptr_t)si);
        /* 2026-09-14 修复首页点击崩溃根因:page 用 lv_obj_create 默认是
         * scrollable 且带 SCROLL_ELASTIC,拖拽时 find_scroll_obj 选中的是
         * page 而非 swipe → elastic_diff 的弹性/snap 块解引用被腐蚀的
         * scroll_obj 段错误。让 page 非 scrollable,scroll_obj 恒归 swipe
         * (elastic 已清),LVGL 拖拽路径永不进弹性块,彻底避开崩溃。
         * 2026-09-19 修复"无法滑动切屏":上面原本连 LV_OBJ_FLAG_SCROLL_CHAIN 一起清了,
         * 而 LVGL 选"这次拖动滚谁"是从手指按到的对象沿父链上走、且每上一级都要求该对象
         * 带 SCROLL_CHAIN —— 链在 page 处断掉,外层 swipe 容器永远选不中,于是拖动完全
         * 无效(点按仍正常,表现为"只能点、不能滑")。SCROLL_CHAIN 必须保留。
         * 保留链不会招回 09-14 那个崩溃:它源于"page 自身可滚动 + 带 ELASTIC"时被选为
         * scroll_obj;page 依然非 scrollable,永不入选,elastic 路径依旧走不到。 */
        lv_obj_clear_flag(page, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_SCROLL_MOMENTUM
                          | LV_OBJ_FLAG_SCROLL_ELASTIC);

        /* 主题壁纸(screen.background key=DEFAULT/空跳过):整页铺底,宫格浮其上 */
        if (s->background[0] && strcmp(s->background, "DEFAULT") != 0)
            ic_theme_img_add(page, s->background, 0, 0, av_w, av_h, 1);

        ic_layout_cell_t cells[IC_HOME_COMP_MAX];
        memset(cells, 0, sizeof cells);
        int is_supported[IC_HOME_COMP_MAX];
        for (int i = 0; i < n && i < IC_HOME_COMP_MAX; i++) {
            const ic_home_comp_t * c = &s->comps[i];
            /* 支持 feature/entity/clock/weather 且 enabled 的组件;
             * 其余未知类型或禁用 → 占位后隐藏(索引保持对齐)。 */
            int sup = c->enabled &&
                      (!strcmp(c->type, "feature") || !strcmp(c->type, "entity") ||
                       !strcmp(c->type, "clock")   || !strcmp(c->type, "weather"));
            is_supported[i] = sup;
            int is_entity = sup && !strcmp(c->type, "entity");
            int is_cw     = sup && (!strcmp(c->type, "clock") || !strcmp(c->type, "weather"));
            if (is_cw) {
                /* 时钟/天气:自绘内容(下方 cw 装饰),不填通用 icon/label */
                cells[i].icon = NULL; cells[i].label = NULL; cells[i].des = NULL;
            } else {
                cells[i].icon    = c->icon[0] ? c->icon : (is_entity ? LV_SYMBOL_HOME : NULL);
                cells[i].label   = is_entity ? (c->label[0] ? c->label : c->entity_id) : c->label;
                cells[i].des     = is_entity ? "…" : c->des;
                cells[i].ico_clr = c->color ? c->color : (is_entity ? 0x2DD4BF : 0);
            }
            cells[i].col = c->col; cells[i].row = c->row;
            cells[i].w   = c->w;   cells[i].h   = c->h;
        }
        ic_layout_cells_t lg = {
            .cols = cols, .rows = rows, .gap = gap,
            .x0 = 0, .y0 = 0, .av_w = av_w, .av_h = av_h,
            .cells = cells, .n = n, .on_tap = ic_home_tile_cb,
        };
        ic_layout_render_cells(page, &lg);

        /* 不支持的组件类型/禁用:tile 占位并隐藏(HIDDEN 不渲染也不命中点击,索引保持对齐) */
        for (int i = 0; i < n && i < IC_HOME_COMP_MAX; i++)
            if (!is_supported[i]) {
                lv_obj_t * t2 = lv_obj_get_child(page, i);
                if (t2) lv_obj_add_flag(t2, LV_OBJ_FLAG_HIDDEN);
            }

        /* 实体磁贴:叠加自定义样式 + 内联操作控件(对齐 S1E options);
         * 登记入运行时刷新表(副标题 + 控件值 + state_border 每 2s 刷)。 */
        for (int i = 0; i < n && i < IC_HOME_COMP_MAX; i++) {
            if (!is_supported[i] || strcmp(s->comps[i].type, "entity")) continue;
            lv_obj_t * tile = lv_obj_get_child(page, i);
            if (!tile) continue;
            if (s_tile_n < (int)(sizeof s_tile / sizeof s_tile[0])) {
                if (ic_ent_tile_decor(&s_tile[s_tile_n], tile, &s->comps[i], si, i))
                    s_tile_n++;
            }
        }

        /* 时钟/天气磁贴:在空 tile 上叠自绘内容(参照 S1E 样式)。
         * 数据自另一路径注入,不占用实体刷新表。 */
        for (int i = 0; i < n && i < IC_HOME_COMP_MAX; i++) {
            if (!is_supported[i]) continue;
            const ic_home_comp_t * c = &s->comps[i];
            const char * ct = c->type;
            if (strcmp(ct, "clock") && strcmp(ct, "weather")) continue;
            lv_obj_t * tile = lv_obj_get_child(page, i);
            if (!tile) continue;
            int tw = lv_obj_get_width(tile), th = lv_obj_get_height(tile);
            if (!strcmp(ct, "clock")) {
                if (s_clockt_n < IC_CW_MAX)
                    clock_tile_build(tile, c, &s_clockt[s_clockt_n++], tw, th);
            } else {
                if (s_weatt_n < IC_CW_MAX)
                    weather_tile_build(tile, c, &s_weatt[s_weatt_n++], tw, th);
            }
        }
    }

    /* 底部页码圆点(仅多屏时显示;单屏不画) */
    ic_home_make_dots(scr, nscr, g_home.default_idx < 0 ? 0 : g_home.default_idx);

    if (s_tile_n) {
        home_ent_refresh();
        if (!s_ent_cron) { s_ent_cron = 1;
            lv_timer_create(home_ent_timer_cb, 2000, NULL);
        }
    }

    /* 停在默认页;把页数/当前页记进静态量 —— 翻页判定(swipe_scroll_end_cb)以
     * s_dots_last 为基准,这里不写就会以为"当前在第 0 页"而判错方向。 */
    int ddef = g_home.default_idx < 0 ? 0 : g_home.default_idx;
    if (ddef >= nscr) ddef = 0;
    s_npages = nscr;
    s_dots_last = ddef;
    if (ddef > 0) lv_obj_scroll_to_x(swipe, (lv_coord_t)(ddef * av_w), LV_ANIM_OFF);

    return scr;
}