#ifndef IC_UI_H
#define IC_UI_H

#include "ic_types.h"

/* 记录屏/MONITOR 切屏时开关预览的钩子(由 ic_ui 调度) */
void ic_record_init(void);
/* 录像/抓拍相册目录(监控屏抓拍复用同一目录,记录屏可直接浏览) */
const char * ic_record_dir(void);
void ic_record_on_enter(void);
void ic_record_on_leave(void);

/* 对讲屏:切屏开关预览 + 呼叫状态复位 */
void ic_talk_init(void);
void ic_talk_on_enter(void);
void ic_talk_on_leave(void);

/* 每个窗口模块必须实现的构建函数:返回挂到 ic_ui_root 下的完整屏对象 */
lv_obj_t * ic_build_home(void);
lv_obj_t * ic_build_talk(void);
lv_obj_t * ic_build_monitor(void);
lv_obj_t * ic_build_elevator(void);
lv_obj_t * ic_build_alarm(void);
lv_obj_t * ic_build_record(void);
lv_obj_t * ic_build_settings(void);
lv_obj_t * ic_build_lock(void);
lv_obj_t * ic_build_eng(void);
lv_obj_t * ic_build_ha_dashboard(void);

/* 实体"详情"弹窗(与仪表盘卡片同一套控制面板),任意窗口下都可弹在最上层。
 * 首页实体卡按 action_mode 决定:1 → 弹这个;0/2 且 switch/light → 直接开关。
 * 返回 1 = 已弹出;0 = 实体不在注册表(调用方自行兜底)。 */
int ic_dashboard_entity_panel(const char * entity_id);

/* 窗口状态机 */
void ic_ui_init(void);                 /* 初始化:建主题 + root 容器,默认切到首页 */
void ic_ui_switch(ic_win_id_t id);     /* 切换到指定窗口(隐藏其它) */
ic_win_id_t ic_ui_active(void);        /* 当前窗口 */
lv_obj_t * ic_ui_root_get(void);       /* 取顶层容器(各屏模块的父对象) */

/* 导航栈:push 进入功能屏并压入上一屏;back 弹回上一屏(空栈回主页)。 */
void ic_ui_push(ic_win_id_t id);
void ic_ui_back(void);

/* 锁屏:进入锁屏(记住返回屏),解锁(ic_ui_exit_lock)回原屏。
 * 空闲锁屏由 ic_ui 内部 1s 定时器驱动(通话/监控中不锁)。 */
void ic_ui_enter_lock(void);
void ic_ui_exit_lock(void);

/* 任意触摸活动通知:刷新闲置计时。输入层在每次 PR(物理/注入)时调用,
 * 否则任何非 root 的按钮/滑块都不会重置 30s 倒计时,即使一直点也会被锁。 */
void ic_ui_activity(void);

/* 远程唤醒/回主页请求(web 线程投递,主线程 lv_timer 消费,树操作安全)。
 * go_home=0:仅唤醒(锁屏→解锁回原屏;亮屏;刷活动) —— 不注入触点、不切屏;
 * go_home=1:再显式回主页(ic_ui_go_home:解锁+清栈直切 HOME,任意深度都到家)。
 * 2026-09-28 修"网页刷新触发一次筒灯点击":旧 web 端预览唤醒靠注入"上滑"触点,
 * press 点 (512,540) 落在首页磁贴上被 LVGL 判成 CLICKED → 每次刷新点一次实体开关。 */
void ic_ui_wake_request(int go_home);

/* 远程"返回首页"真回主页(2026-09-28 修旧实现只弹一层栈、锁屏时解锁后留在锁前屏):
 * 解锁 + 清空导航栈 + 直切 HOME,monitor 离屏钩子仍经 ic_win_transition 照跑。
 * 树操作,仅 lv_timer 消费线程可直接调;web 线程一律走 ic_ui_wake_request(1)。 */
void ic_ui_go_home(void);

/* 远程翻页请求(web /api/act prev|next 投递,主线程 lv_timer 消费)。
 * dir>0 下一页(首页内容左移一屏),dir<0 上一页;不在首页时先回首页再翻。 */
void ic_ui_page_request(int dir);

/* 首页翻页(ic_home.c):以当前已提交页为基准步进一页并 160ms 吸附。
 * 仅首页多屏时有效(单屏 no-op);须在 LVGL 主线程调用。 */
void ic_home_page_step(int dir);

/* 窗口名 → 枚举("talk"/"monitor"/"ha"...);未知返回 IC_WIN_HOME。 */
ic_win_id_t ic_ui_win_from_name(const char * name);

/* 重建已缓存窗口(删除旧屏对象,下次访问重建)。
 * 供配置热更(如首页布局变更后 ic_ui_rebuild(IC_WIN_HOME))。
 * 若目标正是当前屏则立即重建。 */
void ic_ui_rebuild(ic_win_id_t id);

/* 首页对象被删前的钩子:置空首页被周期定时器持有的 label 全局 + 清实体索引,
 * 防止删后定时器对已释放对象写 → LVGL UAF 崩溃(见 ic_home.c 实现)。 */
void ic_home_invalidate(void);

/* 诊断(GET /api/uidump):整屏对象树 dump 成文本(绝对坐标 + 每层 bg_opa/bg_color/
 * 圆角/文本/HIDDEN),用于定位"这块区域被谁画成了绿色"。返回写入长度。 */
int ic_home_uidump(char * out, int cap);

#endif /* IC_UI_H */