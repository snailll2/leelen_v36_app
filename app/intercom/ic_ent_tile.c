#include "ic_ent_tile.h"
#include "ic_entity.h"
#include "ic_theme.h"     /* options.bg_image 主题 PNG 解码铺图 */
LV_FONT_DECLARE(lv_font_cjk_16);
#include "ic_action.h"   /* ic_action_pulse / IC_SW_UNLOCK(本机开锁) */

#include <string.h>
#include <stdio.h>

/* =========================================================
 *  实体磁贴:自定义样式 + 尺寸自适应内联操作(对齐 S1E compPreviewHtml)。
 *
 *  在 tile 上叠加:背景填充(bg)、边框(border)、标题色(name_color)、
 *  通态亮边(state_border)、名称显隐(show_name);并按 domain 在磁贴中部
 *  画内联控件(light 亮度·色温 / cover 开停关 / climate 模式·温度 / fan 风速 /
 *  switch 开关)。尺寸门槛照搬 S1E compPreviewHtml:rw/rh 为磁贴像素宽高。
 *  控件回调经 ic_entity_control 异步发 HA(不阻塞 UI)。
 * ========================================================= */

/* 目标控件在其代码里取 ic_ent_tile_t(user_data)。 */
static ic_ent_tile_t * RT(lv_obj_t * o)
{
    return (ic_ent_tile_t *)(uintptr_t)lv_obj_get_user_data(o);
}

static int is_wide(int rw, int rh) { return rw >= 160 && rh > 0 && (rw * 100 / rh) >= 135; }

/* 实体解析:注册表(g_ents)优先,查不到回落**全量发现池**。
 * 首页新加的实体在"布局保存 → 引擎重建注册表"之前的窗口里只存在于池中,旧代码
 * ic_entity_lookup 落空直接 "EL<0, skip controls" → 内联样式(控制条/开关)不显示
 * (用户 2026-09-19:「为什么新加的实体即使勾选了内联样式也不显示?」)。
 * 控制仍走 ic_entity_control(它自己也会回落池),这里只负责拿 domain/状态。 */
static const ic_entity_t * ent_resolve(const char * eid)
{
    int ei = ic_entity_lookup(eid);
    if (ei >= 0) return ic_entity_get(ei);
    int pi = ic_entity_pool_lookup(eid);
    return (pi >= 0) ? ic_entity_pool_get(pi) : NULL;
}

/* 四角版式边距(2026-09-19 用户:「左上图标(不展示背景)/右上开关/左下名称/右下快捷控制」
 *   IC_TILE_MARGIN   卡片左右边距 —— 图标块 x=20、总开关右缘 cw-20、控件盒右缘同值,四角对称
 *   IC_TILE_ICON_Y   图标块上边距(用户「往角落上面靠,边距太大」:22 → 12;块仍与名称左对齐
 *                    (IC_TILE_MARGIN),总开关按块中轴跟随 → swy = ICON_Y + (58-sw)/2)
 *   IC_TILE_GAP      名称右缘 → 控件盒左缘 的间距
 *   IC_TILE_NAME_BAND 名称行高(名称过长时控件盒吃满整宽并上移一行让位) */
#define IC_TILE_MARGIN    20
#define IC_TILE_ICON_Y    12
#define IC_TILE_GAP       16
#define IC_TILE_NAME_BAND 26
/* 主题图按钮(30/44/48px 素材缩放)的**墨迹**≈对象框 ±1px(实测右上角开关素材的墨迹
 * 反比对象框小 11px,素材自带透明边距;按钮行按素材贴边绘制,AA 溢出不超 1px):
 * 图标钮控件行底缘取 ybot-该值 —— 墨迹落在名称墨迹那一行,既不越界也仍算对齐
 * (用户 2026-09-19:「控制区域的底部不能超过名称区域的底部」)。
 * 滑条行不吃这个值 —— 标签与名称同为 cjk_16 且用同一对齐语义,底缘逐行相同。 */
#define IC_TILE_ART_PAD   3

/* ================= 控制发送 ================= */
static void ent_ctrl(const ic_home_comp_t * c, const char * svc, const char * data)
{
    if (!c || !c->entity_id[0]) return;
    if (!strcmp(svc, "toggle")) {
        /* 本机开锁用脉冲,其余按域直接开/关由调用方决定 service */
        return;
    }
    ic_entity_control(c->entity_id, svc, data);
}

/* ================= 内联控件回调 ================= */
static void toggle_cb(lv_event_t * ev)
{
    lv_obj_t * b = lv_event_get_target(ev);
    ic_ent_tile_t * rt = RT(b);
    const ic_home_comp_t * c = rt ? rt->comp : NULL;
    if (!c) return;
    const ic_entity_t * e = ent_resolve(c->entity_id);   /* 注册表 → 池兜底 */
    if (!e) return;
    printf("[ent] toggle_cb eid=%s is_on=%d\n", c->entity_id, e->is_on);
    /* 本机开锁 → 脉冲解锁,不切 switch */
    if (strstr(c->entity_id, "unlock")) { ic_action_pulse(IC_SW_UNLOCK, 0); return; }
    if (!e) return;
    /* 乐观切换:ic_entity_control 内部已先本地翻状态,这里立刻重绘本卡,
     * 不等 HA 回包/WS 同步(用户:「点击完先立即乐观切换状态」)。 */
    if (e->is_on) ic_entity_control(c->entity_id, "turn_off", NULL);
    else          ic_entity_control(c->entity_id, "turn_on",  NULL);
    (void)ic_ent_tile_refresh(rt);
}

static void slider_press_cb(lv_event_t * ev)
{
    ic_ent_tile_t * rt = RT(lv_event_get_target(ev));
    lv_obj_t * s = lv_event_get_target(ev);
    if (!rt) return;
    if (s == rt->bri_sl)   rt->bri_drag = 1;
    if (s == rt->cct_sl)   rt->cct_drag = 1;
    if (s == rt->speed_sl) rt->speed_drag = 1;
}
static void slider_rel_cb(lv_event_t * ev)
{
    lv_obj_t * s = lv_event_get_target(ev);
    ic_ent_tile_t * rt = RT(s);
    const ic_home_comp_t * c = rt ? rt->comp : NULL;
    if (!c) return;
    int val = lv_slider_get_value(s);
    if (s == rt->bri_sl) {
        rt->bri_drag = 0;
        char d[32]; snprintf(d, sizeof d, "\"brightness\":%d", (val * 255) / 100);
        ic_entity_control(c->entity_id, "turn_on", d);
    } else if (s == rt->cct_sl) {
        rt->cct_drag = 0;
        int kel = 3000 + (val * (6500 - 3000)) / 100;
        char d[32]; snprintf(d, sizeof d, "\"color_temp_kelvin\":%d", kel);
        ic_entity_control(c->entity_id, "turn_on", d);
    } else if (s == rt->speed_sl) {
        rt->speed_drag = 0;
        char d[24]; snprintf(d, sizeof d, "\"percentage\":%d", val);
        ic_entity_control(c->entity_id, "set_percentage", d);
    }
    (void)ic_ent_tile_refresh(rt);      /* 乐观值落卡,不等 HA 同步 */
}

static void cover_cb(lv_event_t * ev)
{
    lv_obj_t * b = lv_event_get_target(ev);
    ic_ent_tile_t * rt = RT(b);
    const ic_home_comp_t * c = rt ? rt->comp : NULL;
    if (!c) return;
    const char * svc = b == rt->oc_open  ? "open_cover" :
                       b == rt->oc_close ? "close_cover" : "stop_cover";
    ic_entity_control(c->entity_id, svc, NULL);
    (void)ic_ent_tile_refresh(rt);      /* 右上角读数/亮边立即跟手 */
}

static void climate_mode_icon_cb(lv_event_t * ev)
{
    lv_obj_t * b = lv_event_get_target(ev);
    ic_ent_tile_t * rt = RT(b);
    const ic_home_comp_t * c = rt ? rt->comp : NULL;
    printf("[ent] climate_mode_cb b=%p\n", (void*)lv_event_get_target(ev));
    if (!c) return;
    static const char * modes[] = { "cool","heat","fan_only","dry" };
    int id = -1;
    for (int i = 0; i < 4; i++)
        if (rt->mode_btns[i] == b) { id = i; break; }
    if (id < 0) return;
    char d[40]; snprintf(d, sizeof d, "\"hvac_mode\":\"%s\"", modes[id]);
    ic_entity_control(c->entity_id, "set_hvac_mode", d);
    (void)ic_ent_tile_refresh(rt);      /* 金边选中态立即跟手 */
}

static void climate_temp_icon_cb(lv_event_t * ev)
{
    lv_obj_t * b = lv_event_get_target(ev);
    ic_ent_tile_t * rt = RT(b);
    const ic_home_comp_t * c = rt ? rt->comp : NULL;
    printf("[ent] climate_temp_cb b=%p rt=%p comp=%s\n", (void*)b, (void*)rt, c ? c->entity_id : "-");
    if (!c) return;
    const ic_entity_t * e = ent_resolve(c->entity_id);
    int nt = (e ? e->temp : 26) + (rt->temp_dn == b ? -1 : 1);
    if (nt < 5) nt = 5; if (nt > 40) nt = 40;
    char d[32]; snprintf(d, sizeof d, "\"temperature\":%d", nt);
    ic_entity_control(c->entity_id, "set_temperature", d);
    (void)ic_ent_tile_refresh(rt);      /* 读数立即跟手(+/- 连点不丢) */
}

/* climate 风速三档钮(low/medium/high):HA climate 用 set_fan_mode,非 fan 域的 set_percentage */
static void climate_fan_icon_cb(lv_event_t * ev)
{
    lv_obj_t * b = lv_event_get_target(ev);
    ic_ent_tile_t * rt = RT(b);
    const ic_home_comp_t * c = rt ? rt->comp : NULL;
    if (!c) return;
    static const char * fm[] = { "low", "medium", "high" };
    int id = -1;
    for (int i = 0; i < 3; i++)
        if (rt->fan_speed[i] == b) { id = i; break; }
    if (id < 0) return;
    char d[32]; snprintf(d, sizeof d, "\"fan_mode\":\"%s\"", fm[id]);
    ic_entity_control(c->entity_id, "set_fan_mode", d);
    (void)ic_ent_tile_refresh(rt);
}

/* ================= 控件构建 ================= */
static lv_obj_t * mk_toggle(ic_ent_tile_t * rt, lv_obj_t * tile, const ic_home_comp_t * c,
                            int x, int w, int y)
{
    /* x/w = 控件盒(右下角区)左缘与宽度;y = 盒内顶(调用方按盒底回算) */
    lv_obj_t * b = lv_btn_create(tile);
    lv_obj_remove_style_all(b);
    lv_obj_set_style_bg_color(b, lv_color_hex(0x1E293B), 0);   /* 比磁贴面更深一档高亮 */
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(b, lv_color_hex(0x38BDF8), 0);/* 强调描边(开态刷新变实体) */
    lv_obj_set_style_border_width(b, 2, 0);
    lv_obj_set_style_radius(b, 20, 0);
    lv_obj_set_style_text_color(b, lv_color_hex(0xE2E8F0), 0);
    lv_obj_set_style_text_font(b, &lv_font_cjk_16, 0);
    lv_obj_set_size(b, w, 40);
    lv_obj_set_pos(b, x, y);
    lv_obj_set_user_data(b, (void *)(uintptr_t)rt);
    lv_obj_add_event_cb(b, toggle_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t * lab = lv_label_create(b);
    lv_label_set_text(lab, "…");
    lv_obj_center(lab);
    rt->toggle = b;
    return lab;
}

/* 一行 = [灰标签][滑条],整行落在控件盒(x0..x0+w);off = 该行**标签底缘**相对内容区
 * 底边的偏移(与名称同轴 = -FB,上一行 = -FB-28)。
 *   ① 标签用与名称**完全相同**的对齐语义(BOTTOM_LEFT, off),底缘/墨迹逐行相同;
 *   ② 滑条 14px 底缘取 off-4:knob 的**下沿外溢 = LV_PART_KNOB 的 pad**(本移植版
 *      lv_slider:knob 尺寸 = 对象高 14 + 上下 pad,不是 width/height 样式;主题默认
 *      pad=6 → knob 26px、往下探出 6px,那才是"控制底部超过名称底部"的根源)。
 *      收到 pad=3(knob 20px,仍是够大的触摸目标)后外溢 3px → knob 墨迹 = 名称墨迹,
 *      轨道中线只比标签墨迹中线高 2px(文字仍与名称逐行齐平)。
 * 标签占 46px(2 汉字 cjk_16 ≈ 32 + 14 间隙),滑条吃掉余宽。 */
#define IC_TILE_KNOB_PAD  3
static void mk_slider(ic_ent_tile_t * rt, lv_obj_t * tile, int x0, int w,
                      lv_obj_t ** p, const char * tag, int off)
{
    lv_obj_t * lab = lv_label_create(tile);
    lv_label_set_text(lab, tag);
    lv_obj_add_style(lab, &ic_style_label, 0);
    lv_obj_set_style_text_color(lab, CLR_TEXT_OFF, 0);
    lv_obj_align(lab, LV_ALIGN_BOTTOM_LEFT, x0, off);   /* 与名称同一底轴 */
    lv_obj_t * sl = lv_slider_create(tile);
    lv_obj_set_size(sl, w - 46, 14);
    lv_obj_set_style_pad_all(sl, IC_TILE_KNOB_PAD, LV_PART_KNOB);
    lv_obj_align(sl, LV_ALIGN_BOTTOM_LEFT, x0 + 46, off - 4);
    lv_slider_set_range(sl, 0, 100);
    lv_slider_set_value(sl, 0, LV_ANIM_OFF);
    lv_obj_set_user_data(sl, (void *)(uintptr_t)rt);
    lv_obj_add_event_cb(sl, slider_press_cb, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(sl, slider_rel_cb,  LV_EVENT_RELEASED, NULL);
    *p = sl;
}

/* 主题控件图按钮:无样式透明钮 + homepage/screen 图标图(ic_theme_img_add 缩放居中),
 * 点按回调 cb。控件图标 48×48 原生,渲染尺寸 size(参考设计稿 48×48 圆角色块钮)。 */
static lv_obj_t * mk_icon_btn(ic_ent_tile_t * rt, lv_obj_t * tile, const char * key,
                              int size, lv_coord_t x, lv_coord_t y, lv_event_cb_t cb)
{
    lv_obj_t * b = lv_btn_create(tile);
    lv_obj_remove_style_all(b);
    lv_obj_set_style_bg_opa(b, LV_OPA_TRANSP, 0);
    lv_obj_set_size(b, size, size);
    lv_obj_set_pos(b, x, y);
    lv_obj_set_user_data(b, (void *)(uintptr_t)rt);
    if (cb) lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    ic_theme_img_add(b, key, 0, 0, size, size, 1);
    return b;
}

/* 右上角总开关适用域:有 on/off 语义且不自带开关控件。
 * cover 的 turn_on/off 对 HA 无意义(它用 open/close/stop 三键);
 * sensor/device_tracker/camera 等只读域也没有可切状态。 */
static int dom_has_switch(const char * d)
{
    static const char * no[] = { "cover", "sensor", "binary_sensor", "device_tracker",
                                 "camera", "image", "scene", "script", "button", NULL };
    for (int i = 0; no[i]; i++) if (!strcmp(d, no[i])) return 0;
    return 1;
}

/* ================= 磁贴叠加主入口 ================= */

/* 图标块内的字形左对齐:块内字形默认居中(视觉左缘比名称缩进 ≈20px),
 * 四角版式里图标左缘要与名称左缘同一条竖线。**只在有控件的卡调用** ——
 * 居中版式(ent_tile_quiet_center)里块本身是居中的,字形必须继续居中。 */
static void icon_glyph_left(ic_ent_tile_t * rt)
{
    lv_obj_t * blk = (rt && rt->tile) ? lv_obj_get_child(rt->tile, 0) : NULL;
    if (!blk || lv_obj_check_type(blk, &lv_label_class) ||
        lv_obj_check_type(blk, &lv_img_class)) return;
    for (uint32_t i = 0; i < lv_obj_get_child_cnt(blk); i++) {
        lv_obj_t * g = lv_obj_get_child(blk, i);
        if (lv_obj_check_type(g, &lv_label_class))
            lv_obj_align(g, LV_ALIGN_LEFT_MID, 0, 0);
    }
}

/* 窗帘状态读数(右上角开关位):全开 / 全关 / 打开百分比。
 * HA cover 的 current_position 100=全开、0=全关;中途优先报百分比 ——
 * 起始瞬间(opening 且 pos=0)也如实报 0%/100%,不误报成"全关/全开"。 */
static void cover_state_text(const ic_entity_t * e, char * buf, int cap)
{
    int p = e ? e->pos : 0;
    if (p < 0) p = 0;
    if (p > 100) p = 100;
    const char * s = e ? e->state : "";
    if (!s[0] || !strcmp(s, "unavailable") || !strcmp(s, "unknown")) {
        snprintf(buf, cap, "--");               /* 离线/未知:不误报"全关" */
        return;
    }
    if (p > 0 && p < 100)                       snprintf(buf, cap, "%d%%", p);
    else if (!strcmp(s, "open") || p >= 100)    snprintf(buf, cap, "全开");
    else if (!strcmp(s, "closed") && p == 0)    snprintf(buf, cap, "全关");
    else if (!strcmp(s, "opening") || !strcmp(s, "closing")) snprintf(buf, cap, "%d%%", p);
    else if (p == 0)                            snprintf(buf, cap, "全关");
    else                                        snprintf(buf, cap, "%d%%", p);
}

/* 详细控制栏模式下顶行被 [图标块][名称] 占着:控件行矩形与之相交就**不排**该行
 * (宁可少一行,也不许控件压住图标/名称)。nm_* 为顶行名称矩形(未使用传 0)。 */
static int row_hits_head(int x, int y, int w, int h,
                         int nm_x0, int nm_x1, int nm_y1)
{
    if (x < IC_TILE_MARGIN + 58 && x + w > IC_TILE_MARGIN &&
        y < IC_TILE_ICON_Y + 58 && y + h > IC_TILE_ICON_Y) return 1;
    if (nm_x1 > nm_x0 && x < nm_x1 && x + w > nm_x0 &&
        y < nm_y1 && y + h > IC_TILE_ICON_Y) return 1;
    return 0;
}

/* 无内联控制的实体卡:把 tile_decor 的 [blk,label,des] 底部锚改为整体竖直居中。
 * 2026-09-18 布局优化(用户:「没有控制控件时居中」)。
 * 注意:bg_img/控件在 rt->lbl/name_lbl 捕获后追加子对象,不能按当前 child 数
 * 定位 —— 一律用装饰时捕获的引用;blk 恒为 0 号位(tile_decor 创建的容器)。 */
static void ent_tile_quiet_center(ic_ent_tile_t * rt, lv_obj_t * tile)
{
    if (!rt) return;
    /* 名称若被 show_name 隐藏,整体视觉中心上移:blk(58×58)居中、des 紧随其下 */
    int name_hidden = rt->name_lbl &&
                      lv_obj_has_flag(rt->name_lbl, LV_OBJ_FLAG_HIDDEN);
    lv_obj_t * blk = lv_obj_get_child_cnt(tile) > 0 ? lv_obj_get_child(tile, 0) : NULL;
    if (blk && rt->lbl)               /* 有 blk+des 才抬 blk(纯文本卡不动 0 号) */
        lv_obj_align(blk, LV_ALIGN_CENTER, 0, name_hidden ? -16 : -42);
    if (rt->name_lbl && !name_hidden)
        lv_obj_align(rt->name_lbl, LV_ALIGN_CENTER, 0, 4);
    if (rt->lbl)
        lv_obj_align(rt->lbl, LV_ALIGN_CENTER, 0, name_hidden ? 4 : 28);
}

int ic_ent_tile_decor(ic_ent_tile_t * rt, lv_obj_t * tile,
                      const ic_home_comp_t * comp, int scr_idx, int comp_idx)
{
    if (!rt || !tile || !comp) return 0;
    memset(rt, 0, sizeof *rt);
    rt->init = 1;
    rt->tile = tile;
    rt->comp = comp;
    rt->scr_idx = scr_idx;
    rt->comp_idx = comp_idx;

    /* 2026-09-13:decor 在 ic_build_home 里叠于 render_cells 之后立即执行,
     * 此时 tile 尺寸尚未进布局过(父链没 measure)→ get_width/height 返回 0,
     * 内联按钮按 0 宽/负高定位全部不可见。先强制算一轮布局再取尺寸。 */
    lv_obj_update_layout(tile);
    int rw = lv_obj_get_width(tile);
    int rh = lv_obj_get_height(tile);
    int wide = is_wide(rw, rh);
    printf("[ent] decor comp=%s eid=%s sh=%d am=%d rw=%d rh=%d\n",
           comp->type, comp->entity_id, comp->show_actions, comp->action_mode, rw, rh);

    /* ---- 副标题 = 磁贴最后子对象(ic_layout tile_decor 生成的 des label) ----
     * tile 直接子对象构成需与 ic_layout.c tile_decor 严格对应:
     *   icon+ico_clr → [blk(label 建在 blk 内), label, des] = 3 个;
     *   icon 无 ico_clr → [ico, label, des];无 icon → [label, des]。
     * 实体卡渲染恒走 icon=LV_SYMBOL_HOME 兜底 + ico_clr 非 0(ic_home.c:466-469),
     * 故恒为 [blk, label, des];des=最后子(idx2,下面 lbl),label=倒数第二(idx1)。 */
    int cnt = lv_obj_get_child_cnt(tile);
    if (cnt > 0) {
        rt->lbl = lv_obj_get_child(tile, (uint16_t)(cnt - 1));
        /* 主标题名字 label = 副标题的上一兄弟(倒数第二),name_color/show_name 命中它 */
        if (cnt >= 2)
            rt->name_lbl = lv_obj_get_child(tile, (uint16_t)(cnt - 2));
    }

    /* ---- 左上角图标:去底色 + 贴角 + 字形左对齐(2026-09-19 用户:「图标不展示背景」
     *      →「往角落上面靠,边距太大;图标的左边要跟名称的左边对齐」)----
     * tile_decor 把图标塞在 58×58 圆角色块 blk 里(ico_clr 约 26% 淡填充),块在 (20,22),
     * 字形还在块内**居中** —— 视觉左缘比名称缩进约 20px。实体卡:
     *   ① 清块填充/描边/阴影(blk 只留作定位容器);
     *   ② 块上移到 IC_TILE_ICON_Y(上边距比左右小的视觉补偿);
     *   ③ 块内**字形**改左中对齐 → 字形左缘贴块左缘 = 名称左缘(IC_TILE_MARGIN);
     *      主题图是 (0,0) 铺满块,左缘本来就是块左缘,不动(素材自带的透明边距不可控)。 */
    if (cnt > 0) {
        lv_obj_t * blk = lv_obj_get_child(tile, 0);
        if (blk && !lv_obj_check_type(blk, &lv_label_class) &&
                   !lv_obj_check_type(blk, &lv_img_class)) {
            lv_obj_set_style_bg_opa(blk, LV_OPA_TRANSP, 0);
            lv_obj_set_style_border_width(blk, 0, 0);
            lv_obj_set_style_shadow_width(blk, 0, 0);
            lv_obj_set_pos(blk, IC_TILE_MARGIN, IC_TILE_ICON_Y);

            /* ---- 左上角图标随开关状态切 _nor/_abnor(2026-09-19 用户:「图标可以根据
             * 开关状态自动显示那个不同状态的 nor 或者 abnor 图标」)----
             * 主题素材成套:`xxx_nor`=亮(开)、`xxx_abnor`=灭(关/离线),25 套全部成对。
             * 配的 key 以 _nor/_abnor 结尾时,**两张都建好**,刷新只切 HIDDEN
             * (与右上角总开关同一手法:不在运行中删/建对象)。缺素材 → alt=NULL,只留原图。 */
            rt->ico_main = lv_obj_get_child(blk, 0);
            if (comp->icon[0]) {
                size_t kl = strlen(comp->icon);
                char alt[96];
                if (kl > 5 && !strcmp(comp->icon + kl - 4, "_nor")) {
                    snprintf(alt, sizeof alt, "%.*s_abnor", (int)(kl - 4), comp->icon);
                    rt->ico_alt = ic_theme_img_add(blk, alt, 0, 0, 58, 58, 1);
                } else if (kl > 7 && !strcmp(comp->icon + kl - 6, "_abnor")) {
                    snprintf(alt, sizeof alt, "%.*s_nor", (int)(kl - 6), comp->icon);
                    rt->ico_alt = ic_theme_img_add(blk, alt, 0, 0, 58, 58, 1);
                    rt->ico_inv = 1;                 /* 主图是灭态 → 映射反相 */
                }
                if (rt->ico_alt) lv_obj_add_flag(rt->ico_alt, LV_OBJ_FLAG_HIDDEN);
                rt->ico_lit = -1;
            }
        }
    }

    /* ---- 自定义样式 ---- */
    if (comp->color) {                 /* options.bg → 磁贴背景淡填充 */
        lv_obj_set_style_bg_color(tile, lv_color_hex(comp->color), 0);
        lv_obj_set_style_bg_opa(tile, 0x14, 0);
    }
    if (comp->border || comp->state_border) {
        lv_obj_set_style_border_width(tile, 2, 0);
        uint32_t accent = comp->border ? comp->border : 0x38BDF8;   /* CLR_PRIMARY */
        if (comp->state_border) {
            rt->border_cfg = 2;
            rt->border_on  = accent & 0xFFFFFF;
            rt->border_off = 0x222A37;                 /* 断态淡边框 */
        } else {
            rt->border_cfg = 1;
            lv_obj_set_style_border_color(tile, lv_color_hex(accent & 0xFFFFFF), 0);
        }
    }
    if (rt->name_lbl && comp->name_color)
        lv_obj_set_style_text_color(rt->name_lbl, lv_color_hex(comp->name_color & 0xFFFFFF), 0);
    if (!comp->show_name && rt->name_lbl)
        lv_obj_add_flag(rt->name_lbl, LV_OBJ_FLAG_HIDDEN);

    /* ---- 主题 PNG 背景(options.bg_image)----
     * lay_* 键=布局模板整铺背景(铺满磁贴,裁边);其余=实体艺术居中(整体可见)。
     * dsc 由 ic_theme 缓存统一管,重建屏时 ic_home_invalidate→release_all 释放。 */
    rt->bg_img = NULL;
    if (comp->bg_image[0]) {
        int layers = strncmp(comp->bg_image, "lay_", 4) == 0 ? 1 : 0;
        rt->bg_img = ic_theme_img_add(tile, comp->bg_image, 0, 0, rw, rh, layers);
    }

    /* ---- 内联操作(只看 show_actions)----
     * 2026-09-19(用户:「操作模式不应该影响内联样式的展示」):action_mode 只管**点主体**的
     * 行为(直接开关/进详情/智能),内联控件与样式由 show_actions + inline_style 决定 ——
     * 旧代码 action_mode==1 时整块跳过内联(退化成居中卡),现在不再耦合。 */
    if (!comp->show_actions) {
        ent_tile_quiet_center(rt, tile);   /* 无内联:图标+名称+状态 整体居中 */
        return 1;
    }

    int ei = ic_entity_lookup(comp->entity_id);
    const ic_entity_t * ee = ent_resolve(comp->entity_id);
    if (!ee) { printf("[ent] EL <0(注册表+池都没有), skip controls\n");
               ent_tile_quiet_center(rt, tile); return 1; }
    const char * d = ee->domain;
    if (!d || !d[0]) { printf("[ent] no domain\n"); ent_tile_quiet_center(rt, tile); return 1; }
    if (ei < 0) printf("[ent] pool-only %s dom=%s(注册表重建前先用池状态)\n",
                       comp->entity_id, d);
    printf("[ent] MAKE %s dom=%s rw=%d rh=%d\n", comp->entity_id, d, rw, rh);

    /* 2026-09-19 修"控制元素从卡片底部溢出来"(用户实测):
     * 子对象坐标是相对父的**内容区**(padding+border 之内)的,而 tile 由
     * lv_obj_create 建、吃默认主题的 card 样式 —— 实测 pad≈24 + 1px 边框。
     * 旧代码按"卡片整高 rh"算 y(=rh-FB-14 等),落到内容区坐标里就整体下移了
     * 一个 pad → 底部控件(风扇/亮度滑条、空调温度行、窗帘三键)被卡底裁掉。
     * 现在把内容区取出来:所有域的 y 基准 = ch(内容区顶 → 卡底内 FB),x 基准 = cw
     * (内容区宽,顺便修掉"控件整体右偏一个左 pad"的居中误差);各域的门限也改成
     * 按"控件块自身高度"判断 —— 有控件时整体上移,任意卡片尺寸都不出框。 */
    const int FB = 10;                   /* 控件区下缘到卡片底边留白 */
    lv_coord_t bw = lv_obj_get_style_border_width(tile, LV_PART_MAIN);
    int pt = lv_obj_get_style_pad_top(tile, LV_PART_MAIN) + bw;
    int pl = lv_obj_get_style_pad_left(tile, LV_PART_MAIN) + bw;
    int pr = lv_obj_get_style_pad_right(tile, LV_PART_MAIN) + bw;
    int cw = rw - pl - pr;               /* 内容区宽(x 基准) */
    int ch = rh - pt - FB;               /* 可用高(y 基准:内容区顶 → 卡底内 FB) */
    if (cw < 40) cw = rw;                /* 无 padding 或异常尺寸 → 退回整卡 */
    if (ch < 40) ch = rh - FB;
    printf("[ent] geom dom=%s rw=%d rh=%d pad=%d/%d cw=%d ch=%d\n", d, rw, rh, pt, pl, cw, ch);
    int has_ctrl = 0;

    /* ---- 内联操作样式(2026-09-19 用户:「加个样式选择:只保留开关,或者显示详细控制栏」)----
     * options.inline_style:0/缺省=详细控制栏(默认,旧配置行为不变)|1=只保留开关。
     *   详细控制栏 → 名称移到**图标后面**(顶行 [图标][名称] … [开关]),控件行独占底部
     *     整宽(不再需要给左下角名称让位),状态文字(cover)留在左下角底轴;
     *   只保留开关 → 不排任何控件行,名称仍在左下角底轴,状态由开关素材表达(隐藏)。 */
    int switch_only = (comp->inline_style == 1);

    /* 控件盒(详细控制栏):吃卡片整宽,左/右缘各留 IC_TILE_MARGIN(ybot 见下) */
    int bx0 = IC_TILE_MARGIN, box_w = cw - 2 * IC_TILE_MARGIN, ybot = ch;
    /* ---- 右上角总开关几何:先算,域分支要按"开关占了右上角"给控件盒让右缘 ----
     * 与左上角图标同一中轴(y = 22+58/2 = 51),右边距 IC_TILE_MARGIN(与图标左距对称)。 */
    int sw_sz = 44;
    if (sw_sz > ch) sw_sz = ch;
    int will_sw = (!rt->toggle && dom_has_switch(d) && sw_sz >= 24);
    int swy = IC_TILE_ICON_Y + (58 - sw_sz) / 2;   /* 与图标块同一中轴(块已上移到 ICON_Y) */
    {   int swmax = ch - sw_sz;
        if (swy > swmax) swy = swmax;
        if (swy < 4) swy = 4;   }
    int sw_x = cw - sw_sz - IC_TILE_MARGIN;
    /* 盒内高于开关下缘的行(如空调模式/风速行,比开关底还高)右缘退到开关左侧 8px,
     * 不与开关相碰;开关下方的行(滑条/温度行)用满盒宽,与开关同一右缘。 */
    int box_r    = cw - IC_TILE_MARGIN;
    int box_hi_y = will_sw ? (swy + sw_sz + 4) : 0;
    int box_r_hi = will_sw ? (sw_x - 8) : box_r;
    if (box_r_hi > box_r) box_r_hi = box_r;
    /* 顶行名称矩形(详细控制栏:名称在图标后面) —— 控件行避让用 */
    int hd_x0 = 0, hd_x1 = 0, hd_y1 = 0;
    if (!switch_only && rt->name_lbl) {
        lv_obj_update_layout(rt->name_lbl);
        hd_x0 = IC_TILE_MARGIN + 58 + IC_TILE_GAP;
        hd_x1 = hd_x0 + lv_obj_get_width(rt->name_lbl);
        hd_y1 = IC_TILE_ICON_Y + 29 + lv_obj_get_height(rt->name_lbl) / 2;
    }
    printf("[ent] box dom=%s style=%d bx0=%d box_w=%d ybot=%d sw=%d@%d,%d hi=%d/%d head=%d..%d/%d\n",
           d, comp->inline_style, bx0, box_w, ybot, will_sw, sw_x, swy, box_hi_y, box_r_hi,
           hd_x0, hd_x1, hd_y1);

    if (switch_only) {
        /* 只保留开关:控件行全部不排(开关/名称/状态在函数尾部落位) */
    }
    else if (!strcmp(d, "switch")) {
        /* switch 域自身不再单独摆中间大开关:统一由下面"右上角总开关"承载
         * (主题 switch on/off 图当按钮底,点按 toggle_cb),卡片回到居中版式。 */
    }
    else if (!strcmp(d, "light")) {
        /* 滑条行整行落在控件盒(右下角),底行贴盒底 ybot;
         * 两条 = 色温(下) + 亮度(上),行距 28 → 需盒高 ≥ 46(14+28+4 余量)。
         * 门限按盒宽/盒高判,不再用旧的"整卡 rh>=150/124"魔术数。 */
        if (box_w >= 120 && ybot >= 25) {
            int r2 = (ybot - 17 < box_hi_y) ? box_r_hi : box_r;  /* 底行右缘(避开开关) */
            int r1 = (ybot - 45 < box_hi_y) ? box_r_hi : box_r;
            int two_ok = (ybot >= 47) &&
                         !row_hits_head(bx0, ybot - 47, box_w, 19, hd_x0, hd_x1, hd_y1);
            if (two_ok) {                                  /* 两行:19 行高 + 28 行距 */
                mk_slider(rt, tile, bx0, r2 - bx0, &rt->cct_sl, "色温", -FB);
                mk_slider(rt, tile, bx0, r1 - bx0, &rt->bri_sl, "亮度", -FB - 28);
            } else {
                mk_slider(rt, tile, bx0, r2 - bx0, &rt->bri_sl, "亮度", -FB);
            }
            has_ctrl = 1;
        } else {
            int ty = ybot - IC_TILE_ART_PAD - 40; if (ty < 0) ty = 0;
            lv_obj_t * lab = mk_toggle(rt, tile, comp, bx0, box_w, ty);
            (void)lab; has_ctrl = 1;
        }
    }
    else if (!strcmp(d, "cover")) {
        /* 窗帘三态图标钮(开/暂停/关):控件盒内**右缘对齐**(与右上角总开关同一右缘),
         * 窄盒自适应缩小;盒高不足时缩到盒高。 */
        if (box_w >= 120 && ybot >= 44) {
            int m6 = 6;
            int sz = (box_w - 2 * m6) / 3; if (sz > 48) sz = 48;
            if (sz > ybot) sz = ybot;
            int y  = ybot - IC_TILE_ART_PAD - sz;   /* 按钮墨迹不探出名称底缘 */
            int r  = (y < box_hi_y) ? box_r_hi : box_r;
            int x0 = r - (3 * sz + 2 * m6);
            if (x0 < bx0) x0 = bx0;
            rt->oc_open  = mk_icon_btn(rt, tile, "control_curtain_open",  sz, x0, y, cover_cb);
            rt->oc_stop  = mk_icon_btn(rt, tile, "control_curtain_pause", sz, x0 + sz + m6, y, cover_cb);
            rt->oc_close = mk_icon_btn(rt, tile, "control_curtain_close", sz, x0 + 2 * (sz + m6), y, cover_cb);
            has_ctrl = 1;
        } else {
            int ty = ybot - 40; if (ty < 0) ty = 0;
            lv_obj_t * lab = mk_toggle(rt, tile, comp, bx0, box_w, ty);
            (void)lab; has_ctrl = 1;
        }
    }
    else if (!strcmp(d, "climate")) {
        /* 控件块(右下的控件盒内)自底向上:温度行 30 → 空 8 → 模式行 bmh → 空 8 → 风速行 30。
         * 模式/风速行都在**盒内居中**,温度行的加减钮贴盒左右缘(与其它行的边距同一套)。 */
        if (box_w >= 120 && ybot >= 60) {
            int bmh = (ybot >= 160) ? 40 : 30;
            int ty = ybot - IC_TILE_ART_PAD - 30;   /* 温度行(30高):图标墨迹不探出名称底缘 */
            int y  = ty - 8 - bmh;                  /* 模式行在温度行上方 8px */
            if (y < 0) y = 0;
            /* 模式行 = 4 个主题空调模式图标钮(cool/heat/fan_only/dry),选中金边 */
            static const char * keys[] = { "control_ac_cool","control_ac_warm",
                                           "control_ac_fan","control_ac_dry" };
            int mw = (y < box_hi_y) ? (box_r_hi - bx0) : box_w;   /* 模式行右缘避开开关 */
            int msz = (mw - 3 * 4) / 4; if (msz > bmh) msz = bmh; if (msz < 22) msz = 22;
            int mx = bx0 + (mw - (4 * msz + 3 * 4)) / 2; if (mx < bx0) mx = bx0;
            /* 模式行与顶行(图标/名称)相交时整行不排(详细控制栏:名称在图标后面) */
            if (!row_hits_head(mx, y, 4 * msz + 3 * 4, msz, hd_x0, hd_x1, hd_y1)) {
                for (int i = 0; i < 4; i++) {
                    rt->mode_btns[i] = mk_icon_btn(rt, tile, keys[i], msz,
                                                   mx + i * (msz + 4), y, climate_mode_icon_cb);
                    lv_obj_set_style_radius(rt->mode_btns[i], 12, 0);
                    lv_obj_set_style_border_width(rt->mode_btns[i], 2, 0);
                    lv_obj_set_style_border_color(rt->mode_btns[i], lv_color_hex(0xF1D25D), 0);
                    lv_obj_set_style_border_opa(rt->mode_btns[i], LV_OPA_TRANSP, 0);
                }
                has_ctrl = 1;
            }
            /* 风速三档行(low/medium/high):模式行上方留 6px,且不与顶行(图标/名称)相交才排
             * (详细控制栏把名称挪到图标后面,顶行变高,这一行在 316×150 卡上通常就放不下了) */
            {
                static const char * fk[] = { "control_ac_speed_low","control_ac_speed_medium",
                                             "control_ac_speed_high" };
                int fsz = 30;
                int fsy = y - 8 - fsz;
                int fw = (fsy < box_hi_y) ? (box_r_hi - bx0) : box_w;
                int fx = bx0 + (fw - (3 * fsz + 2 * 6)) / 2; if (fx < bx0) fx = bx0;
                if (fsy >= 6 && !row_hits_head(fx, fsy, 3 * fsz + 2 * 6, fsz,
                                               hd_x0, hd_x1, hd_y1)) {
                    for (int j = 0; j < 3; j++) {
                        rt->fan_speed[j] = mk_icon_btn(rt, tile, fk[j], fsz,
                                                       fx + j * (fsz + 6), fsy, climate_fan_icon_cb);
                        lv_obj_set_style_radius(rt->fan_speed[j], 10, 0);
                        lv_obj_set_style_border_width(rt->fan_speed[j], 2, 0);
                        lv_obj_set_style_border_color(rt->fan_speed[j], lv_color_hex(0xF1D25D), 0);
                        lv_obj_set_style_border_opa(rt->fan_speed[j], LV_OPA_TRANSP, 0);
                    }
                    has_ctrl = 1;
                }
            }
            /* 温度行:读数在盒内居中(先量宽再落位,盒已不在卡片正中);
             * 加减钮贴盒左右缘(bx0 / bx0+box_w-30),与滑条行、右上开关同一套边距。 */
            {
                lv_obj_t * t = lv_label_create(tile);
                char tb[24]; snprintf(tb, sizeof tb, "%d°", ee->temp);
                lv_label_set_text(t, tb);
                lv_obj_add_style(t, &ic_style_title, 0);
                lv_obj_update_layout(t);
                int tw = lv_obj_get_width(t);
                int tr = (ty < box_hi_y) ? box_r_hi : box_r;   /* 温度行右缘避开开关 */
                lv_obj_set_pos(t, bx0 + (tr - bx0 - tw) / 2, ty);
                rt->tmp = t;
                rt->temp_dn = mk_icon_btn(rt, tile, "control_ac_turn_down", 30, bx0, ty, climate_temp_icon_cb);
                rt->temp_up = mk_icon_btn(rt, tile, "control_ac_turn_up",   30, tr - 30, ty, climate_temp_icon_cb);
            }
        }
    }
    else if (!strcmp(d, "fan")) {
        if (box_w >= 120 && ybot >= 25) {
            int r2 = (ybot - 17 < box_hi_y) ? box_r_hi : box_r;
            mk_slider(rt, tile, bx0, r2 - bx0, &rt->speed_sl, "风速", -FB);
            has_ctrl = 1;
        } else {
            int ty = ybot - IC_TILE_ART_PAD - 40; if (ty < 0) ty = 0;
            lv_obj_t * lab = mk_toggle(rt, tile, comp, bx0, box_w, ty);
            (void)lab; has_ctrl = 1;
        }
    }

    /* ---- 右上角总开关(2026-09-19 用户要求)----
     * 用主题 switch on/off 图当按钮底(control_switch_off/on/offline,48×48 素材,
     * ic_theme_img_add 按按钮尺寸预缩放),点按走 toggle_cb(turn_on/off;unlock 脉冲)。
     * 状态换图在 ic_ent_tile_refresh 的 sw_img 分支(含 unavailable → offline)。
     * 有自带开关控件的域不重复摆:cover(开/停/关三键)、窄卡兜底大按钮(mk_toggle);
     * 只读域(sensor/device_tracker/...)也不给。几何(sw_sz/sw_x/swy)已在域分支前算好
     * (本次 2026-09-19 四角版式:域控件盒要按开关占位让右缘)。 */
    if (will_sw) {
        /* 三态图(on/off/offline)一次建好,刷新只切显隐 —— 不在运行中
         * lv_obj_del + 重建 img(实测那样会在"改状态那一帧"出现贴图异常:
         * 有一帧 on 态盘面颜色不对,重进屏就正常;对象churn 期间绘制
         * 拿到的是半更新状态)。 */
        static const char * skeys[3] = { "control_switch_off", "control_switch_on",
                                         "control_switch_offline" };
        rt->sw_btn = lv_btn_create(tile);
        lv_obj_remove_style_all(rt->sw_btn);
        lv_obj_set_style_bg_opa(rt->sw_btn, LV_OPA_TRANSP, 0);
        lv_obj_set_size(rt->sw_btn, sw_sz, sw_sz);
        lv_obj_set_pos(rt->sw_btn, sw_x, swy);
        lv_obj_add_flag(rt->sw_btn, LV_OBJ_FLAG_IGNORE_LAYOUT);
        lv_obj_set_user_data(rt->sw_btn, (void *)rt);
        lv_obj_add_event_cb(rt->sw_btn, toggle_cb, LV_EVENT_CLICKED, NULL);
        for (int i = 0; i < 3; i++) {
            rt->sw_img3[i] = ic_theme_img_add(rt->sw_btn, skeys[i], 0, 0, sw_sz, sw_sz, 1);
            if (rt->sw_img3[i] && i != 0) lv_obj_add_flag(rt->sw_img3[i], LV_OBJ_FLAG_HIDDEN);
        }
        rt->sw_state = 0;
        rt->sw_img = rt->sw_img3[0];
    }

    /* TEMP-DBG:IC_DUMP=1 时打印这张卡的对象树 + 每层 bg_opa/bg_color/text */
    {
        static int dump = -1;
        if (dump < 0) { const char * e = getenv("IC_DUMP"); dump = (e && e[0] == '1'); }
        if (dump) {
            printf("[dump] card dom=%s rw=%d rh=%d\n", d, rw, rh);
            for (uint32_t i = 0; i < lv_obj_get_child_cnt(tile); i++) {
                lv_obj_t * ch = lv_obj_get_child(tile, i);
                const char * kk = lv_obj_check_type(ch, &lv_label_class) ? "label" :
                                  lv_obj_check_type(ch, &lv_img_class)   ? "img"   :
                                  lv_obj_check_type(ch, &lv_btn_class)   ? "btn"   :
                                  lv_obj_check_type(ch, &lv_slider_class)? "slider": "obj";
                lv_color_t bc = lv_obj_get_style_bg_color(ch, LV_PART_MAIN);
                int bo = lv_obj_get_style_bg_opa(ch, LV_PART_MAIN);
                char txt[40] = "";
                if (lv_obj_check_type(ch, &lv_label_class)) {
                    const char * t = lv_label_get_text(ch);
                    if (t) snprintf(txt, sizeof txt, " text=\"%s\"", t);
                }
                printf("[dump]   #%u %-6s pos=%d,%d sz=%dx%d bg_opa=%d bg=(%d,%d,%d)%s\n",
                       (unsigned)i, kk, (int)lv_obj_get_x(ch), (int)lv_obj_get_y(ch),
                       (int)lv_obj_get_width(ch), (int)lv_obj_get_height(ch), bo,
                       bc.ch.red, bc.ch.green, bc.ch.blue, txt);
            }
        }
    }
    /* 名称/状态落位(2026-09-19 四角版式 + 内联样式分支)
     *   详细控制栏(has_ctrl):名称移到**顶行图标后面**(竖向对齐图标中轴),状态(cover)
     *     独占左下角底轴;
     *   只保留开关 / 只读域:名称左下角底轴(用户:「名称底缘 = 控件区底缘」),状态在其上
     *     26px 或(有开关图时)隐藏 —— 开关素材本身表达 on/off,「已开/已关」是重复信息。 */
    {
        icon_glyph_left(rt);                     /* 字形左缘 = 名称左缘(居中版式不走这里) */
        /* 状态文字只在真正需要时报:有总开关图 → 开关素材本身表达 on/off;
         * cover(窗帘开/停/关三键)→ 用户要求去掉「opening」这类状态文字(2026-09-19)。 */
        if ((rt->sw_img || !strcmp(d, "cover")) && rt->lbl) {
            lv_obj_add_flag(rt->lbl, LV_OBJ_FLAG_HIDDEN);
            rt->lbl = NULL;                      /* 刷新不再写 */
        }
        /* 窗帘状态读数:占右上角总开关的位置(cover 没有开关,用状态读数填这个角) */
        if (!strcmp(d, "cover") && !rt->cov_st) {
            lv_obj_t * st = lv_label_create(tile);
            char sb[16];
            cover_state_text(ei >= 0 ? ic_entity_get(ei) : NULL, sb, sizeof sb);
            lv_label_set_text(st, sb);
            lv_obj_add_style(st, &ic_style_label, 0);       /* 与名称同字号 cjk_16 */
            lv_obj_set_style_text_color(st, CLR_TEXT_ON, 0);
            lv_obj_update_layout(st);
            lv_obj_align(st, LV_ALIGN_TOP_RIGHT, -IC_TILE_MARGIN,
                         IC_TILE_ICON_Y + 29 - lv_obj_get_height(st) / 2);
            rt->cov_st = st;
        }
        if (has_ctrl) {
            if (rt->name_lbl) {
                lv_obj_update_layout(rt->name_lbl);
                int nh = lv_obj_get_height(rt->name_lbl);
                int nx = IC_TILE_MARGIN + 58 + IC_TILE_GAP;       /* 图标右缘 + 间距 */
                lv_obj_align(rt->name_lbl, LV_ALIGN_TOP_LEFT, nx, IC_TILE_ICON_Y + 29 - nh / 2);
                /* 名字太长 → 省略号截断,绝不让它压到右上角开关 */
                int avail = (will_sw ? sw_x : cw - IC_TILE_MARGIN) - 12 - nx;
                lv_obj_update_layout(rt->name_lbl);
                if (avail > 20 && lv_obj_get_width(rt->name_lbl) > avail) {
                    lv_obj_set_width(rt->name_lbl, avail);
                    lv_label_set_long_mode(rt->name_lbl, LV_LABEL_LONG_DOT);
                }
            }
            if (rt->lbl) lv_obj_align(rt->lbl, LV_ALIGN_BOTTOM_LEFT, IC_TILE_MARGIN, -FB);
        } else if (rt->name_lbl) {
            if (rt->lbl) {
                lv_obj_align(rt->lbl,      LV_ALIGN_BOTTOM_LEFT, IC_TILE_MARGIN, -FB);
                lv_obj_align(rt->name_lbl, LV_ALIGN_BOTTOM_LEFT, IC_TILE_MARGIN,
                             -FB - IC_TILE_NAME_BAND);
            } else {
                lv_obj_align(rt->name_lbl, LV_ALIGN_BOTTOM_LEFT, IC_TILE_MARGIN, -FB);
            }
        }
    }
    return 1;
}

/* ================= 每 tick 刷新 ================= */

/* 刷新后整卡重绘(2026-09-19):卡内控件/文字/开关图是“就地改内容”,
 * 局部失效由各子对象自己报;实测状态变化后卡面会残留小块旧像素(用户在
 * 真机看到“色温/亮度/风速/空调温度/天气/状态文字 背后有绿色块”,整屏重建
 * 即恢复)。这里在刷新结束时把整张磁贴失效一次,保证卡内不残留旧像素 ——
 * 只在状态真的发生变化时多做一次 316×150 重绘,代价可忽略。 */
int ic_ent_tile_refresh(ic_ent_tile_t * rt)
{
    if (!rt || !rt->init || !rt->comp) return 0;
    const ic_home_comp_t * c = rt->comp;
    const ic_entity_t * e = ent_resolve(c->entity_id);
    if (!e) {
        if (rt->lbl) lv_label_set_text(rt->lbl, "-- 离线");
        return 0;
    }

    /* 状态指纹:只有真的变了才重绘 —— 变了就整卡失效(见函数头注释:
     * 局部失效会残留旧像素,用户在真机看到"文字背后有绿色块")。 */
    uint32_t sig = 2166136261u;
    for (const char * p_ = e->state; p_ && *p_; p_++) sig = (sig ^ (unsigned char)*p_) * 16777619u;
    sig = sig * 31 + (uint32_t)e->is_on;   sig = sig * 31 + (uint32_t)(e->bri + 1);
    sig = sig * 31 + (uint32_t)(e->cct + 1); sig = sig * 31 + (uint32_t)(e->speed + 1);
    sig = sig * 31 + (uint32_t)(e->temp + 1000); sig = sig * 31 + (uint32_t)(e->mode + 1);
    sig = sig * 31 + (uint32_t)(e->pos + 1);          /* cover 位置(右上角读数) */
    if (sig == rt->sig) return 0;
    rt->sig = sig;

    /* 副标题 = 实时状态 */
    char buf[80];
    if (e->state[0] && strcmp(e->state, "unavailable") && strcmp(e->state, "unknown") &&
        strcmp(e->state, "none") && strcmp(e->state, "off")) {
        if (e->unit[0]) snprintf(buf, sizeof buf, "%s%s", e->state, e->unit);
        else            snprintf(buf, sizeof buf, "%s", e->state);
    } else snprintf(buf, sizeof buf, "%s", e->is_on ? "已开" : "已关");
    if (rt->lbl) lv_label_set_text(rt->lbl, buf);

    /* state_border 动态亮边 */
    if (rt->border_cfg == 2) {
        lv_obj_set_style_border_color(rt->tile,
            lv_color_hex(e->is_on ? rt->border_on : rt->border_off), 0);
    }

    /* 右上角总开关:按实体状态切 on/off/offline **显隐**(三张图建卡时已备好,
     * 见 ic_ent_tile_decor;只动 LV_OBJ_FLAG_HIDDEN,不删不建对象)。 */
    if (rt->sw_btn) {
        int st = 0;
        if (!e->state[0] || !strcmp(e->state, "unavailable") ||
            !strcmp(e->state, "unknown") || !strcmp(e->state, "none"))
            st = 2;
        else st = e->is_on ? 1 : 0;
        if (st != rt->sw_state) {
            for (int i = 0; i < 3; i++) {
                if (!rt->sw_img3[i]) continue;
                if (i == st) lv_obj_clear_flag(rt->sw_img3[i], LV_OBJ_FLAG_HIDDEN);
                else         lv_obj_add_flag(rt->sw_img3[i],   LV_OBJ_FLAG_HIDDEN);
            }
            rt->sw_state = st;
            rt->sw_img = rt->sw_img3[st];
        }
    }

    /* 左上角图标两态:开 → _nor(亮),关/离线 → _abnor(灭);配的是 abnor 则反相 */
    if (rt->ico_alt && rt->ico_main) {
        int lit = e->is_on ? 1 : 0;
        if (rt->ico_inv) lit = !lit;
        if (lit != rt->ico_lit) {
            if (lit) {
                lv_obj_clear_flag(rt->ico_main, LV_OBJ_FLAG_HIDDEN);
                lv_obj_add_flag(rt->ico_alt, LV_OBJ_FLAG_HIDDEN);
            } else {
                lv_obj_add_flag(rt->ico_main, LV_OBJ_FLAG_HIDDEN);
                lv_obj_clear_flag(rt->ico_alt, LV_OBJ_FLAG_HIDDEN);
            }
            rt->ico_lit = lit;
        }
    }

    /* 内联控件状态同步(拖拽中不强制) */
    if (rt->toggle) {
        lv_obj_t * lab = lv_obj_get_child(rt->toggle, 0);
        if (lab) lv_label_set_text(lab, strstr(c->entity_id, "unlock") ? "开锁" :
                                    (e->is_on ? "关闭" : "打开"));
        /* 开态实体填充为强调色,断态描边 -- 一眼可辨可点 */
        uint32_t ac = c->border ? c->border : 0x38BDF8;
        if (e->is_on) {
            lv_obj_set_style_bg_color(rt->toggle, lv_color_hex(ac & 0xFFFFFF), 0);
            lv_obj_set_style_text_color(rt->toggle, lv_color_hex(0x0B0F17), 0);
        } else {
            lv_obj_set_style_bg_color(rt->toggle, lv_color_hex(0x1E293B), 0);
            lv_obj_set_style_text_color(rt->toggle, lv_color_hex(0xE2E8F0), 0);
        }
    }
    if (rt->bri_sl && !rt->bri_drag) lv_slider_set_value(rt->bri_sl, e->bri, LV_ANIM_OFF);
    if (rt->cct_sl && !rt->cct_drag) lv_slider_set_value(rt->cct_sl, e->cct, LV_ANIM_OFF);
    if (rt->speed_sl && !rt->speed_drag) lv_slider_set_value(rt->speed_sl, e->speed, LV_ANIM_OFF);
    if (rt->oc_open || rt->oc_stop || rt->oc_close) {
        /* cover 状态:停/POS 无静态高亮,保持中性(不强刷按钮) */
    }
    if (rt->cov_st) {                            /* 窗帘状态读数:全开/全关/百分比 */
        char sb[16]; cover_state_text(e, sb, sizeof sb);
        lv_label_set_text(rt->cov_st, sb);
    }
    if (rt->tmp) {
        char tb[24]; snprintf(tb, sizeof tb, "%d°", e->temp);
        lv_label_set_text(rt->tmp, tb);
    }
    /* climate 模式选中态:当前模式钮点金边(主题金黄=激活;用户点钮已回写 e->mode) */
    if (rt->mode_btns[0]) {
        int mo = e->mode; if (mo < 0) mo = 0; if (mo > 3) mo = 3;
        for (int i = 0; i < 4; i++)
            lv_obj_set_style_border_opa(rt->mode_btns[i],
                (i == mo) ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    }
    /* climate 风速档高亮:e->speed=fan_mode 映射(≤40=low,≤70=medium,其他=high) */
    if (rt->fan_speed[0]) {
        int sp = e->speed;
        int si = (sp <= 40) ? 0 : (sp > 70 ? 2 : 1);
        for (int j = 0; j < 3; j++)
            lv_obj_set_style_border_opa(rt->fan_speed[j],
                (j == si) ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    }
    /* 整卡失效(见函数头注释):状态变化后清掉卡内残留旧像素 */
    if (rt->tile) lv_obj_invalidate(rt->tile);
    return 1;
}