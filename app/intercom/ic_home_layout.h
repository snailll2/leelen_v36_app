#ifndef IC_HOME_LAYOUT_H
#define IC_HOME_LAYOUT_H

#include <stdint.h>
#include "ic_types.h"

/* =========================================================
 *  ic_home_layout - 主页可配置布局(对齐 S1E app_ui_dashboard 的数据模型)。
 *
 *  主页 = 可左右滑动的**多屏 dashboard**:每屏(screen)是网格( cols×rows ),
 *  顶层 `default_screen`(屏 id)指定默认页。设备端渲染用 LVGL(ic_layout_render_cells),
 *  数据文件与 S1E web 编辑器输出同源,便于整个 web 编辑器前端复用。
 *
 *  数据文件 /etc/config/intercom/home_layout.json(与 S1E 序列化一致):
 *    { "version":2, "theme":"dark_modern", "default_screen":"s1",
 *      "screens":[
 *        { "id":"s1","name":"主页","grid":{"cols":4,"rows":2},"background":"",
 *          "components":[
 *            { "id":"c1","type":"feature","name":"对讲","icon":"...","target":"talk",
 *              "col":0,"row":0,"w":1,"h":1,"enabled":true,
 *              "options":{"bg":"#38bdf8"} },
 *            { "id":"c2","type":"entity","entity_id":"sensor.x","name":"客厅温度",
 *              "col":1,"row":0,"w":1,"h":1,"enabled":true }
 *          ] } ] }
 *
 *  组件类型(type 为字符串,对齐 S1E):
 *    "entity"  : HA 实体卡(复用 ic_cards/ic_entity);点按 → IC_WIN_HA,副标题实时状态。
 *    "feature" : 我们的扩展 —— 功能入口;`target`=窗口名串 talk/monitor/.../unlock。
 *    "clock"   : 时钟磁贴(参照 S1E:大号白 HH:MM + 石板灰日期;style=analog_clock
 *                时用指针表盘)。样式 digital_minimal/digital_card_2_4/digital_card
 *                统一数字式,analog_clock 才换表盘。
 *    "weather" : 天气磁贴(参照 S1E:青蓝主值 + 手绘太阳;HA 无 weather 域实体时
 *                回落顶栏温度绑定/搜索 temperature)。
 *    (S1E 物理继电器 relay_1/2/3 已随 2026-09-18 网页控制台裁剪全部移除)
 *  设备端只按配置展示,不提供拖拽/编辑。无配置 → 默认单屏 4×2 八功能,向后兼容。
 * ========================================================= */

#define IC_HOME_LAYOUT_PATH_DEV "/etc/config/intercom/home_layout.json"
#define IC_HOME_SCREEN_MAX      8     /* 与 S1E MAX_SCREENS 一致 */
#define IC_HOME_COMP_MAX        24

typedef struct {
    char     id[24];          /* 组件 id */
    char     type[16];        /* feature|entity|clock|weather(其余忽略) */
    char     style[24];       /* S1E per-type style(本设备可忽略) */
    int      enabled;         /* 1=渲染 */
    char     label[48];       /* 显示名(S1E 里 comp «name») */
    char     icon[64];        /* LV_SYMBOL_* 文本(S1E comp.icon)*认可主题图 key(screen/<key>.png) */
    char     des[64];         /* 副标题(feature 固定文案;entity 渲染时被实时状态覆盖) */
    uint32_t color;           /* ARGB(来自 options.bg 的 #hex;0 → 默认色) */
    char     target[24];      /* feature: talk/monitor/.../unlock(动作,空=动作) */
    /* ---- S1E options(对齐 s1e `comp.options` 内联操作/样式;0/NULL → 默认) ---- */
    uint32_t name_color;      /* options.name_color #hex(0 → 默认标题色) */
    uint32_t border;          /* options.border #hex(0 → 默认边框) */
    int      state_border;    /* options.state_border 1=仅实体通态亮边框 */
    int      show_actions;    /* options.show_actions 1=磁贴上画内联控件 */
    int      inline_style;    /* options.inline_style 0=详细控制栏|1=只保留开关(缺省 0,兼容旧配置) */
    int      action_mode;     /* options.action_mode 0直接开关|1打开详情|2智能 */
    int      show_name;       /* options.show_name 1=显示名称(0=隐藏) */
    char     entity_id[160];  /* entity: HA 实体 id */
    char     city[48];        /* weather: options.city 城市/地址(空=从「××天气」实体名自动取) */
    char     bg_image[64];    /* options.bg_image:主题 PNG key(实体艺术/壁纸;空=纯色) */
    int      col, row, w, h;  /* 网格坐标与跨格(>=1) */
} ic_home_comp_t;

typedef struct {
    char            id[24];
    char            name[48];    /* 屏名(web 显示) */
    int             cols, rows;  /* 网格(JSON 里为 grid.{cols,rows}) */
    int             gap;         /* 本设备扩展并入的间隔(默认 12) */
    char            background[64];   /* S1E 壁纸 key(本设备忽略) */
    int             comp_count;
    ic_home_comp_t  comps[IC_HOME_COMP_MAX];
} ic_home_screen_t;

typedef struct {
    int              version;
    int              screen_count;                 /* ≤ IC_HOME_SCREEN_MAX */
    ic_home_screen_t screens[IC_HOME_SCREEN_MAX];
    int              default_idx;                  /* 解析结果:默认屏下标(-1=无) */
    char             default_screen_id[24];        /* 顶层 default_screen(屏 id) */
} ic_home_layout_t;

/* 载入:无文件/空 → 默认单屏 4×2 八功能(`default_idx=0`)。返回屏数。 */
int  ic_home_layout_load(ic_home_layout_t * out);

/* 保存当前布局落盘。返回 1=成功。 */
int  ic_home_layout_save(const ic_home_layout_t * l);

/* 序列化为 JSON 文本(与磁盘/S1E 同格式),供 save / GET 复用。 */
int  ic_home_layout_serialize(const ic_home_layout_t * l, char * out, size_t cap);

/* 重置为默认(单屏 4×2 八功能入口,`default_idx=0`),向后兼容。 */
void ic_home_layout_default(ic_home_layout_t * l);

/* 布局配置变更通知(LVGL 线程外,如 Web 线程)置脏;
 * 由主线程 lv_timer 轮询 consume_dirty() 再重建主页 —— 避免跨线程动对象树。 */
void ic_home_layout_set_dirty(void);
int  ic_home_layout_consume_dirty(void);

#endif /* IC_HOME_LAYOUT_H */