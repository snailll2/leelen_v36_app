#ifndef IC_ENT_TILE_H
#define IC_ENT_TILE_H

#include "ic_layout.h"
#include "ic_home_layout.h"
#include "ic_ui.h"

/* =========================================================
 *  ic_ent_tile - 实体磁贴(对齐 S1E compPreviewHtml 的内联操作/
 *  自定义样式/尺寸自适应)。
 *
 *  在 ic_layout_render_cells 生成的实体磁贴(tile)上叠加:
 *    - 自定义样式: options.bg(背景填充)、border(边框)、
 *      name_color(标题色)、state_border(实体通态亮边)、show_name;
 *    - 内联操作(show_actions && action_mode!=1):按 domain 且磁贴够大时
 *      在磁贴中部画逐域控件(switch 开关 / light 亮度·色温 / cover 开停关 /
 *      climate 温度·模式 / fan 风速),经 ic_entity_control 异步发 HA;
 *    - 副标题(lbl)= 磁贴 des label,ic_ent_tile_refresh 刷新为实体实时状态,
 *      同时刷新内联控件值/state_border。
 *  每 tick(2s)由 ic_home 循环调 ic_ent_tile_refresh。
 * ========================================================= */

typedef struct {
    int init;
    int scr_idx, comp_idx;              /* 扁平索引(定位 comp) */
    lv_obj_t * tile;                    /* 磁贴本身(tile_make 产物) */
    const ic_home_comp_t * comp;        /* 指向 g_home 数组(rebuild 前稳定) */

    lv_obj_t * lbl;                     /* 副标题(状态)label —— tile 最后子对象 */
    lv_obj_t * ico_main;                /* 左上角图标主图(blk 的第一个子对象) */
    lv_obj_t * ico_alt;                 /* 成套素材的另一态(_nor/_abnor 配对);无=NULL */
    int        ico_inv;                 /* 1=主图配的是 _abnor(灭态) → 映射反相 */
    int        ico_lit;                 /* 当前显示的是亮态(1)/灭态(0)/未定(-1) */
    lv_obj_t * name_lbl;                /* 主标题 label(若命中的话) */
    lv_obj_t * bg_img;                  /* options.bg_image 主题 PNG(lay_*整铺,其余居中);无=NULL */

    /* 内联控件(逐域,未建的为 NULL;2026-09-18 改版:控件用 homepage/screen 主题图标) */
    lv_obj_t * toggle;                  /* 窄卡兜底开关按钮(子 label=文案) */
    lv_obj_t * sw_btn;                  /* 右上角总开关按钮(主题 switch 图当底) */
    lv_obj_t * sw_img3[3];              /* 三态图:0=off 1=on 2=offline,建卡时一次建好 */
    int        sw_state;                /* 当前显示的是哪一态(索引同上) */
    lv_obj_t * sw_img;                  /* = sw_img3[sw_state],当前可见的那张 */
    lv_obj_t * bri_sl, * cct_sl;        /* light 亮度/色温滑块 */
    int        bri_drag, cct_drag;      /* 拖拽中 → refresh 不强制 sync */
    lv_obj_t * oc_open, * oc_stop, * oc_close;   /* cover 开/停/关(主题窗帘图标钮) */
    lv_obj_t * cov_st;                  /* cover 状态读数(右上角开关位:全开/全关/N%) */
    lv_obj_t * tmp;                     /* climate 温度读数 label */
    lv_obj_t * temp_dn, * temp_up;      /* climate 温度 ± 图标钮(control_ac_turn_*) */
    lv_obj_t * mode_btns[4];            /* climate 模式图标钮(cool/warm/fan/dry) */
    lv_obj_t * fan_speed[3];            /* climate 风速三档图标钮(low/medium/high) */
    lv_obj_t * speed_sl;                /* fan 风速滑块 */
    int        speed_drag;

    uint32_t sig;                       /* 上一次刷新用的状态指纹(变了才重绘整卡) */
    uint32_t border_on, border_off;     /* state_border 通/断边色 */
    int      border_cfg;                /* 0 默认 | 1 固定 border | 2 动态 state_border */
} ic_ent_tile_t;

/* 在已由 ic_layout_render_cells 生成的实体磁贴 tile 上叠加样式+内联控件。
 * 只有 comp->type=="entity" 才该调用;rt 为调用方提供的运行时(首次 memset 0)。
 * 返回 1=叠加成功(可入刷新表)。 */
int  ic_ent_tile_decor(ic_ent_tile_t * rt, lv_obj_t * tile,
                       const ic_home_comp_t * comp, int scr_idx, int comp_idx);

/* 刷新副标题状态 + 内联控件值 + state_border。每 tick 调。 */
int  ic_ent_tile_refresh(ic_ent_tile_t * rt);   /* 返回 1 = 状态有变化(整卡已失效) */

#endif /* IC_ENT_TILE_H */