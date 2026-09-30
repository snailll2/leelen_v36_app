#include "ic_ui.h"
#include "ic_monitor.h"
#include "ic_action.h"
#include "ic_screen.h"
#include "ic_config.h"         /* ic_cfg_app()->auto_off_min: 自动息屏超时 */
#include "ic_home_layout.h"   /* 布局变更 → 空闲时重建主页(热更) */
#include "ic_theme.h"         /* ic_theme_release_all: 重建会话的主题缓存释放 */

#include <stdio.h>
#include <time.h>

/* ================= CJK 字库(外部生成,见 lvgl/src/font/lv_font_cjk_16/24.c) ================= */
LV_FONT_DECLARE(lv_font_cjk_16);
LV_FONT_DECLARE(lv_font_cjk_24);

/* ================= 顶层容器与窗口实例 ================= */
static lv_obj_t * ic_ui_root = NULL;                 /* 全屏根容器 */
static lv_obj_t * ic_screens[IC_WIN_COUNT];          /* 各窗口实例(懒构建) */
static ic_win_id_t ic_active = IC_WIN_HOME;

/* ================= 导航栈 ================= */
#define IC_NAV_MAX 16
static ic_win_id_t s_nav[IC_NAV_MAX];
static int s_nav_top = -1;

/* ================= 锁屏(闲置超时) ================= */
#define IC_LOCK_IDLE_S 30            /* 无操作 N 秒进锁屏 */
static ic_win_id_t s_lock_ret = IC_WIN_HOME;   /* 锁屏返回屏 */
static int s_locked = 0;
static time_t s_last_activity = 0;   /* 最近一次触摸(s) */

/* 每个窗口的构建函数表(build_* 在各自 .c 实现,见 ic_ui.h) */
typedef lv_obj_t * (*ic_builder_fn)(void);
static const ic_builder_fn ic_builders[IC_WIN_COUNT] = {
    [IC_WIN_HOME]     = ic_build_home,
    [IC_WIN_TALK]     = ic_build_talk,
    [IC_WIN_MONITOR]  = ic_build_monitor,
    [IC_WIN_ELEVATOR] = ic_build_elevator,
    [IC_WIN_ALARM]    = ic_build_alarm,
    [IC_WIN_RECORD]   = ic_build_record,
    [IC_WIN_SETTINGS] = ic_build_settings,
    [IC_WIN_LOCK]     = ic_build_lock,
    [IC_WIN_ENG]      = ic_build_eng,
    [IC_WIN_HA]       = ic_build_ha_dashboard,
};

/* ================= 主题初始化(公共样式,ic_types.h 声明的全局) ================= */
void ic_theme_init(void)
{
    lv_style_init(&ic_style_bg);
    lv_style_set_bg_color(&ic_style_bg, CLR_BG);
    lv_style_set_bg_opa(&ic_style_bg, LV_OPA_COVER);
    lv_style_set_pad_all(&ic_style_bg, 0);

    lv_style_init(&ic_style_card);
    lv_style_set_bg_color(&ic_style_card, CLR_SURFACE);
    lv_style_set_bg_opa(&ic_style_card, LV_OPA_COVER);
    lv_style_set_border_color(&ic_style_card, CLR_BORDER);
    lv_style_set_border_width(&ic_style_card, 1);
    lv_style_set_radius(&ic_style_card, 20);                 /* 玻璃大圆角 */
    lv_style_set_shadow_width(&ic_style_card, 14);           /* 柔和抬升阴影 */
    lv_style_set_shadow_color(&ic_style_card, CLR_SHADE);
    lv_style_set_shadow_opa(&ic_style_card, LV_OPA_30);

    lv_style_init(&ic_style_btn);
    lv_style_set_bg_color(&ic_style_btn, CLR_SURFACE);
    lv_style_set_bg_grad_color(&ic_style_btn, CLR_SURFACE2); /* 渐变玻片(pill) */
    lv_style_set_bg_grad_dir(&ic_style_btn, LV_GRAD_DIR_VER);
    lv_style_set_bg_opa(&ic_style_btn, LV_OPA_COVER);
    lv_style_set_border_color(&ic_style_btn, CLR_BORDER);
    lv_style_set_border_width(&ic_style_btn, 1);
    lv_style_set_radius(&ic_style_btn, 14);
    lv_style_set_text_color(&ic_style_btn, CLR_TEXT_ON);
    lv_style_set_text_font(&ic_style_btn, &lv_font_cjk_16);
    lv_style_set_shadow_width(&ic_style_btn, 8);             /* 按钮轻微拾起 */
    lv_style_set_shadow_color(&ic_style_btn, CLR_SHADE);
    lv_style_set_shadow_opa(&ic_style_btn, LV_OPA_20);

    lv_style_init(&ic_style_label);
    lv_style_set_text_color(&ic_style_label, CLR_TEXT_ON);
    lv_style_set_text_font(&ic_style_label, &lv_font_cjk_16);

    lv_style_init(&ic_style_title);
    lv_style_set_text_color(&ic_style_title, CLR_TEXT_ON);
    lv_style_set_text_font(&ic_style_title, &lv_font_cjk_24);
}

void ic_theme_deinit(void)
{
    lv_style_reset(&ic_style_bg);
    lv_style_reset(&ic_style_card);
    lv_style_reset(&ic_style_btn);
    lv_style_reset(&ic_style_label);
    lv_style_reset(&ic_style_title);
}

/* 构建单个窗口(懒构建并缓存实例) */
static lv_obj_t * ic_screen_get(ic_win_id_t id)
{
    if (ic_screens[id] == NULL && ic_builders[id] != NULL)
        ic_screens[id] = ic_builders[id]();     /* 构建函数内部 parent=ic_ui_root */
    return ic_screens[id];
}

/* 切屏生命周期钩子(监视屏开关预览) */
static void ic_win_transition(ic_win_id_t from, ic_win_id_t to)
{
    if (from == IC_WIN_MONITOR && to != IC_WIN_MONITOR) ic_monitor_on_leave();
    if (to   == IC_WIN_MONITOR && to != from)           ic_monitor_on_enter();
    if (from == IC_WIN_RECORD   && to != IC_WIN_RECORD) ic_record_on_leave();
    if (to   == IC_WIN_RECORD   && to != from)          ic_record_on_enter();
    if (from == IC_WIN_TALK     && to != IC_WIN_TALK)   ic_talk_on_leave();
    if (to   == IC_WIN_TALK     && to != from)          ic_talk_on_enter();
}

/* 切换窗口 */
void ic_ui_switch(ic_win_id_t id)
{
    if (id >= IC_WIN_COUNT) return;
    lv_indev_reset(NULL, NULL);
    ic_win_id_t from = ic_active;
    /* 隐藏当前屏 */
    if (ic_screens[ic_active])
        lv_obj_add_flag(ic_screens[ic_active], LV_OBJ_FLAG_HIDDEN);
    /* 取出(懒构建)并显示新屏 */
    ic_active = id;
    lv_obj_t * scr = ic_screen_get(id);
    if (scr)
        lv_obj_clear_flag(scr, LV_OBJ_FLAG_HIDDEN);
    ic_win_transition(from, id);
    printf("[ui] switch %d->%d\n", (int)from, (int)id);
}

/* 进入功能屏:把当前(非 HOME/LOCK)压栈后切换。 */
void ic_ui_push(ic_win_id_t id)
{
    if (id >= IC_WIN_COUNT || id == ic_active) return;
    if (id == IC_WIN_LOCK) { ic_ui_enter_lock(); return; }
    if (ic_active != IC_WIN_HOME && ic_active != IC_WIN_LOCK &&
        s_nav_top < IC_NAV_MAX - 1)
        s_nav[++s_nav_top] = ic_active;
    ic_ui_switch(id);
}

/* 返回:弹栈回上一屏;空栈回主页。 */
void ic_ui_back(void)
{
    if (s_nav_top >= 0) {
        ic_win_id_t id = s_nav[s_nav_top--];
        if (id == ic_active) {   /* 防抖:重复 back 直接回主页 */
            if (s_nav_top >= 0) id = s_nav[s_nav_top--];
            else { ic_ui_switch(IC_WIN_HOME); return; }
        }
        ic_ui_switch(id);
        return;
    }
    ic_ui_switch(IC_WIN_HOME);
}

/* 进入锁屏:记住当前屏,切到 LOCK,并真正熄屏(背光→0)。
 * 注:本板背光(gpio27 被 ak_fb 占用)内核关不掉,又禁用不可逆硬件 blank,
 * 故 ic_screen_set_power(0) 实际只置状态位/打no-op 兜底,不真正变黑——
 * 待机锁屏页原样显示(不搞黑色遮罩自欺欺人),见 ic_screen 注释。 */
void ic_ui_enter_lock(void)
{
    if (ic_active == IC_WIN_LOCK) return;
    s_lock_ret = ic_active;
    s_locked = 1;
    ic_ui_switch(IC_WIN_LOCK);
    ic_screen_set_power(0);          /* 背光关(原厂息屏=背光 PWM 占空比 0) */
}

/* 解锁:恢复背光,回原所在屏。 */
void ic_ui_exit_lock(void)
{
    s_locked = 0;
    ic_ui_activity();                /* 解锁即活动:否则闲置定时器 1s 内立刻再锁 ← 触摸"没反应" */
    ic_screen_set_power(1);          /* 唤醒屏幕 */
    ic_ui_switch(s_lock_ret);
}

/* root 触摸:唤醒屏幕 + 刷新活动时间;处于锁屏时即解锁。 */
static void root_press_cb(lv_event_t * e)
{
    (void)e;
    printf("[ui] root_press locked=%d\n", s_locked);
    ic_screen_set_power(1);          /* 任意触摸唤醒(即使不在锁屏,确保亮) */
    ic_ui_activity();
    if (s_locked) ic_ui_exit_lock();
}

/* 任意触摸活动:刷新闲置倒计时。输入层每次 PR(物理/注入)都会调用。
 * 若只靠 root_press,锁屏 tap / 各屏按钮(都是子对象,拦截事件)不落到 root,
 * 30s 空闲倒计时永远不会被重置 → 边操作边被锁。 */
void ic_ui_activity(void)
{
    s_last_activity = time(NULL);
}

/* ---- 远程唤醒/回主页请求(web 线程投递,主线程消费)----
 * 2026-09-28 修"网页刷新触发一次筒灯点击":旧 web 端每次打开/刷新预览都自动注入
 * "上滑"触点(512,540→512,160)当唤醒手势;注入只有 PR/REL 两点,LVGL 把它判成
 * press 点对象的 CLICKED(松手点不参与判定),(512,540) 落在首页磁贴上 = 每刷新
 * 一次点一次实体开关。现改为显式 /api/act wake|home:唤醒只解锁/亮屏/刷活动,
 * 不注入任何触点。
 * 同日修"返回首页没实现":旧 home 只调一次 ic_ui_back(弹一层,深层菜单回不到家),
 * 且锁屏时解锁后留在锁前屏。现 home=ic_ui_go_home(解锁+清栈直切 HOME)。 */
static volatile int s_wake_req = 0;          /* 0 无 / 1 唤醒 / 2 回主页 */
static volatile int s_page_req = 0;          /* 0 无 / >0 下一页 / <0 上一页 */

void ic_ui_wake_request(int go_home)
{
    s_wake_req = go_home ? 2 : 1;
}

void ic_ui_page_request(int dir)
{
    s_page_req = dir > 0 ? 1 : (dir < 0 ? -1 : 0);
}

/* 真回主页:解锁 + 清空导航栈 + 直切 HOME。只在 LVGL 主线程调。 */
void ic_ui_go_home(void)
{
    if (s_locked) {
        s_locked = 0;                    /* 解锁但不回锁前屏 —— 目标是家 */
        ic_ui_activity();
    }
    if (!ic_screen_is_on()) ic_screen_set_power(1);
    ic_ui_activity();
    s_nav_top = -1;                      /* 清栈:之后设备返回键也直接回 HOME */
    if (ic_active != IC_WIN_HOME) ic_ui_switch(IC_WIN_HOME);
}

static void wake_consume(void)
{
    int r = s_wake_req;
    if (!r) return;
    s_wake_req = 0;
    printf("[ui] wake req r=%d locked=%d act=%d\n", r, s_locked, (int)ic_active);
    if (r == 2) { ic_ui_go_home(); return; }
    if (s_locked) {
        ic_ui_exit_lock();                   /* 仅唤醒:解锁回锁前屏(原"上滑解锁"语义) */
        return;
    }
    if (!ic_screen_is_on()) ic_screen_set_power(1);
    ic_ui_activity();
}

/* 远程翻页(首页多屏左右切):不在首页/锁屏/熄屏时先真回首页,再按方向翻一页。 */
static void page_consume(void)
{
    int d = s_page_req;
    if (!d) return;
    s_page_req = 0;
    printf("[ui] page req dir=%d locked=%d act=%d\n", d, s_locked, (int)ic_active);
    if (s_locked || !ic_screen_is_on() || ic_active != IC_WIN_HOME)
        ic_ui_go_home();
    ic_home_page_step(d);
}

/* 首页布局热更:Web POST /api/home_layout 置脏,这里在主线程(aciv)空闲时重建。
   lv_timer 由 lv_timer_handler 在唯一渲染线程里跑 → 树操作安全。
   远程唤醒请求同在此消费(400ms 响应,无需另起定时器)。 */
static void layout_poll_cb(lv_timer_t * tm)
{
    (void)tm;
    wake_consume();
    page_consume();
    if (ic_home_layout_consume_dirty()) {
        printf("[ui] rebuild dirty -> ic_ui_rebuild(HOME)\n");   /* DIAG */
        ic_ui_rebuild(IC_WIN_HOME);
    }
}

/* 闲置定时器(1s):无操作达阈值→进锁屏;通话/监控中不锁。 */
static void idle_timer_cb(lv_timer_t * tm)
{
    (void)tm;
    if (s_locked || ic_active == IC_WIN_LOCK) return;
    if (ic_active == IC_WIN_TALK || ic_active == IC_WIN_MONITOR) return;
    if (ic_action_call_state() != IC_CALL_IDLE) return;   /* 通话中不锁 */
    time_t now = time(NULL);
    long idle_s = now - s_last_activity;
    /* 自动息屏/锁屏超时 = auto_off_min 分钟(设置屏「自动息屏」段)。
     * 0=常亮 → 回落默认 30s 待机锁(保留原锁屏安全行为)。 */
    long off_s = (long)ic_cfg_app()->auto_off_min * 60;
    if (off_s > 0) {
        if (idle_s >= off_s) ic_ui_enter_lock();
    } else if (idle_s >= IC_LOCK_IDLE_S) {
        ic_ui_enter_lock();
    }
}

ic_win_id_t ic_ui_active(void) { return ic_active; }
lv_obj_t * ic_ui_root_get(void) { return ic_ui_root; }

/* 窗口名 → 枚举(首页可配置布局 / 未来命令用) */
ic_win_id_t ic_ui_win_from_name(const char * name)
{
    if (!name || !*name) return IC_WIN_HOME;
    if (!strcmp(name, "home"))     return IC_WIN_HOME;
    if (!strcmp(name, "talk"))     return IC_WIN_TALK;
    if (!strcmp(name, "monitor"))  return IC_WIN_MONITOR;
    if (!strcmp(name, "elevator")) return IC_WIN_ELEVATOR;
    if (!strcmp(name, "alarm"))    return IC_WIN_ALARM;
    if (!strcmp(name, "record"))   return IC_WIN_RECORD;
    if (!strcmp(name, "settings")) return IC_WIN_SETTINGS;
    if (!strcmp(name, "lock"))     return IC_WIN_LOCK;
    if (!strcmp(name, "eng"))      return IC_WIN_ENG;
    if (!strcmp(name, "ha"))       return IC_WIN_HA;
    if (!strcmp(name, "dashboard"))return IC_WIN_HA;
    return IC_WIN_HOME;
}

/* 重建已缓存窗口(删除旧屏对象,下次访问重建)。 */
void ic_ui_rebuild(ic_win_id_t id)
{
    printf("[ui] rebuild id=%d enter\n", id);   /* DIAG */
    if (id >= IC_WIN_COUNT) return;
    if (ic_screens[id]) {
        if (id == IC_WIN_HOME) ic_home_invalidate();   /* 删前置空全局,防 2s/30s 定时器 UAF(不含主题缓存) */
        lv_obj_del(ic_screens[id]);
        ic_screens[id] = NULL;
        /* 2026-09-18 修复首页"保存并应用"崩溃:主题缓存必须等 lv_img 全部销毁后
         * 再释放。旧实现 ic_home_invalidate 在 lv_obj_del 之前 release_all →
         * 旧屏 lv_img 的 src 指着已 free 的 dsc,删除旧屏时 LVGL 触碰已释放内存
         * → heap 元数据被踩 → 稍后系统 free() 崩(free+0xcc,addr=0xc)。 */
        if (id == IC_WIN_HOME) ic_theme_release_all();
    }
    if (id == ic_active) ic_ui_switch(id);   /* 当前屏立即重建显示 */
    printf("[ui] rebuild id=%d exit\n", id);   /* DIAG */
}

void ic_ui_init(void)
{
    /* 必须先建公共样式:ic_theme_init() 曾从未被调用,ic_style_bg(CLR_BG 深蓝)停留在
     * 零初值(bg_opa=0 不绘背景)→ LVGL 默认主题白底穿出,整屏刷白(2026-09-11
     * 白屏第二根因,与 uint888 3字节步进叠加)。必须早于任何 build_* 窗口。 */
    ic_theme_init();

    ic_monitor_init();                  /* 预览缓冲 + 监控屏 LVGL 图源/定时器 */
    ic_record_init();                   /* 记录屏:同名共享缓冲的图源/定时器 */
    ic_talk_init();                     /* 对讲屏:共享预览缓冲图源/定时器 */

    /* 根容器:全屏、铺背景,作为所有窗口的父对象
     * 必须先 remove_style_all:lv_obj_create 会挂 LVGL 默认主题样式(含 ~2px 浅色边框)。
     * 若不清掉,子窗口(scr)被裁剪到根的"内容区"(边框内)→ 根那条默认浅边框会在整屏
     * 四条边露出成一条白环;且默认 bg 会在 ic_style_bg 盖不住时整屏穿白。 */
    ic_ui_root = lv_obj_create(lv_scr_act());
    lv_obj_remove_style_all(ic_ui_root);
    lv_obj_set_size(ic_ui_root, IC_W, IC_H);
    lv_obj_set_pos(ic_ui_root, 0, 0);
    lv_obj_add_style(ic_ui_root, &ic_style_bg, 0);

    /* 固定 1024x600 无滚动设计:根容器与屏(root)默认都是 SCROLLABLE,lv_obj_create
     * 创建的容器被拖拉会带着整页内容滚动(物理触摸启用后尤为明显)。这里整体关掉滚动,
     * 内容超出屏界统一裁剪隐藏,页面永不在拖动手势下滚动。子列表(如 WiFi/日志)属
     * 各自容器内滚动,不受影响。 */
    lv_obj_clear_flag(ic_ui_root, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(ic_ui_root, LV_SCROLLBAR_MODE_OFF);
    lv_obj_clear_flag(lv_scr_act(), LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(lv_scr_act(), LV_SCROLLBAR_MODE_OFF);

    for (int i = 0; i < IC_WIN_COUNT; i++) ic_screens[i] = NULL;
    ic_active = IC_WIN_HOME;

    /* root 捕获全局触摸:刷新活动时间 + 锁屏即解锁 */
    lv_obj_add_event_cb(ic_ui_root, root_press_cb, LV_EVENT_PRESSED, NULL);

    /* 闲置锁屏定时器(1s);通话/监控由其自身豁免 */
    s_nav_top = -1; s_locked = 0;
    s_last_activity = time(NULL);
    lv_timer_create(idle_timer_cb, 1000, NULL);
    lv_timer_create(layout_poll_cb, 400, NULL);   /* 首页布局热更轮询(主线程) */

    ic_ui_switch(IC_WIN_HOME);
}