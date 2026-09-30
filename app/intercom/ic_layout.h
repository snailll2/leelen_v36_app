#ifndef IC_LAYOUT_H
#define IC_LAYOUT_H

#include "ic_ui.h"
#include "ic_types.h"

/* =========================================================
 *  ic_layout - 极简布局引擎(设计 §6.3 缺的 JSON 布局)。
 *
 *  目标:把一屏的组件声明(网格 tiles / 按钮 / 标签)从代码里
 *  抽成"数据",由一个 resolver 统一落成 LVGL 对象,便于换肤/
 *  换布局不动逻辑。当前实现:
 *    - 网格(tiles): 由描述表 + 行/列/gap 渲染成宫格按钮;
 *    - 每个 tile 可带 图标/文案/目标屏(action)。
 *  首页宫格即首个数据驱动消费者(见 ic_home 的 layout_home)。
 * ========================================================= */

/* 网格中的一个 tile
 * 对齐 V2(UI_PREVIEW_v2): 彩色圆角图标块 + 主标题 + 副标题。
 * des/ico_clr 均可选:des=NULL 且 ico_clr=0 时保持旧两行布局。 */
typedef struct {
    const char * icon;         /* LV_SYMBOL_*(可 NULL) */
    const char * label;        /* 主标题文案 */
    ic_win_id_t  target;       /* IC_WIN_HOME=动作tile(cb 内处理) */
    const char * des;          /* 副标题(可 NULL → 不渲染) */
    uint32_t     ico_clr;      /* 图标/色块 ARGB hex(0 → 旧布局,默认色) */
} ic_layout_tile_t;

/* 网格描述 */
typedef struct {
    int cols;                  /* 列数 */
    int gap;                   /* 格间距 */
    int x0, y0;                /* 起始坐标(相对 parent) */
    int w, h;                  /* 每格宽高 */
    const ic_layout_tile_t * tiles;
    int n;                     /* tile 数 */
    lv_event_cb_t  on_tile;    /* 点击回调(可见 tiles[] 与 user_data=idx) */
} ic_layout_grid_t;

/* 渲染一个网格到 parent(自动行布局);返回创建的 tile 数。 */
int ic_layout_render_grid(lv_obj_t * parent, const ic_layout_grid_t * g);

/* ================= 显式放置网格(跨格,首页可配置布局用) =================
 * 与自动流式相反:每格按 col/row/w/h 显式摆放,支持 w/h>1 跨格。
 * 单元格宽 = (av_w - (cols-1)*gap)/cols,高同理;tile 可视化与 grid 同一套
 * (彩色圆角图标块 + 主/副标题)。点击回调 user_data = 该格下标(与 cells[] 对应)。 */
typedef struct {
    const char * icon;       /* LV_SYMBOL_*(可 NULL) */
    const char * label;      /* 主标题 */
    const char * des;        /* 副标题(可 NULL → 不渲染) */
    uint32_t     ico_clr;    /* ARGB hex(0 → 旧布局) */
    int col, row, w, h;      /* 网格位置与跨格(>=1) */
} ic_layout_cell_t;

typedef struct {
    int cols, rows, gap;            /* 网格元 */
    int x0, y0;                     /* 网格左上角(相对 parent) */
    int av_w, av_h;                 /* 可用宽/高 → 单元格尺寸(自动推导) */
    const ic_layout_cell_t * cells;
    int n;                          /* 格数 */
    lv_event_cb_t on_tap;           /* 点击回调(可见 user_data=idx) */
} ic_layout_cells_t;

int ic_layout_render_cells(lv_obj_t * parent, const ic_layout_cells_t * g);

#endif /* IC_LAYOUT_H */