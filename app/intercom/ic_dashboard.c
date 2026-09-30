#include "ic_ui.h"
#include "ic_win.h"
#include "ic_entity.h"
#include "ic_action.h"
#include "ic_theme.h"   /* ic_theme_img_add:弹窗控制用主题图标钮 */

#include "../lvgl/src/misc/lv_txt.h"
LV_FONT_DECLARE(lv_font_cjk_16);   /* 控制面板里的中文(默认字体无 CJK 字形) */

#include <stdio.h>
#include <string.h>

/* =========================================================
 *  ic_dashboard - IC_WIN_HA 智能家居仪表盘(移植 Aqara s1e 卡片/
 *  dashboard 展示+控制)。
 *
 *    上区:HA 卡片网格(实体卡:图标+名称+状态),每卡点击弹控制面板;
 *    下区:本机 leelen 实体(开锁/免扰/振铃/呼叫)。
 *  1s lv_timer 重建(read-only 读 ic_entity 内存状态),零 IPC。
 *  控制经 ic_entity_control 按域发 REST POST,异步不阻塞 UI。
 * ========================================================= */

#define DASH_TOP    62          /* 顶栏高(对齐 V2 hbar) */
#define DASH_PAD    16
#define DASH_GAP    12
#define DASH_COLS   4
#define DASH_GBY    (DASH_TOP + 6)   /* s_grid 在屏上的 y 偏移:卡片/内容坐标需减去它 */

static lv_obj_t * s_scr   = NULL;
static lv_obj_t * s_grid  = NULL;   /* 卡片容器 */
static lv_obj_t * s_panel = NULL;   /* 控制弹出层(NULL=未开) */
static lv_obj_t * s_mask  = NULL;   /* 弹出层遮罩(与面板同生命周期) */
static lv_timer_t * s_timer = NULL;

static void dash_card_cb(lv_event_t * e);
static void panel_close(void);   /* 定义在下方;详情弹窗的图标钮回调要用 */
/* ================= 详情弹窗里的控制:与磁贴"内联控件"同一套观感 =================
 * 用户要求(2026-09-19):弹窗里的控制原来是一排文字大按钮("+温度"/"打开"/"关闭")
 * 和四格文字矩阵,跟卡片内联控件的主题图标钮完全两个风格。现统一改用主题
 * control_* 图标(control_ac_* / control_curtain_* / control_switch_*),
 * 选中态同样用金色描边(0xF1D25D)—— 与 ic_ent_tile.c 的做法一致。
 * 按钮 user_data 打包语义值:高位 = 注册表下标,低两位 = 模式/档位/动作。 */
static lv_obj_t * panel_icon_btn(lv_obj_t * p, const char * key, int size,
                                 int x, int y, lv_event_cb_t cb, int val)
{
    lv_obj_t * b = lv_btn_create(p);
    lv_obj_remove_style_all(b);
    lv_obj_set_style_bg_opa(b, LV_OPA_TRANSP, 0);
    lv_obj_set_size(b, size, size);
    lv_obj_set_pos(b, x, y);
    lv_obj_set_style_radius(b, 12, 0);
    lv_obj_set_style_border_width(b, 2, 0);
    lv_obj_set_style_border_color(b, lv_color_hex(0xF1D25D), 0);
    lv_obj_set_style_border_opa(b, LV_OPA_TRANSP, 0);
    lv_obj_set_user_data(b, (void *)(uintptr_t)val);
    if (cb) lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    ic_theme_img_add(b, key, 0, 0, size, size, 1);
    return b;
}
static void panel_gold(lv_obj_t * b, int on)
{
    if (b) lv_obj_set_style_border_opa(b, on ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
}

static void p_toggle_cb(lv_event_t * ev)          /* switch/light/fan:开关 */
{
    int idx = (int)(uintptr_t)lv_obj_get_user_data(lv_event_get_target(ev));
    const ic_entity_t * e = ic_entity_get(idx);
    if (!e) { panel_close(); return; }
    if (strstr(e->entity_id, "unlock")) { ic_entity_control(e->entity_id, "pulse", NULL); panel_close(); return; }
    ic_entity_control(e->entity_id, e->is_on ? "turn_off" : "turn_on", NULL);
    panel_close();
}
static void p_cover_cb(lv_event_t * ev)           /* cover:开/停/关 */
{
    int val = (int)(uintptr_t)lv_obj_get_user_data(lv_event_get_target(ev));
    static const char * svc[] = { "open_cover", "stop_cover", "close_cover" };
    const ic_entity_t * e = ic_entity_get(val >> 2);
    if (!e) { panel_close(); return; }
    ic_entity_control(e->entity_id, svc[val & 3], NULL);
    panel_close();
}
static void p_ac_mode_cb(lv_event_t * ev)         /* climate:模式 */
{
    int val = (int)(uintptr_t)lv_obj_get_user_data(lv_event_get_target(ev));
    static const char * modes[] = { "cool", "heat", "fan_only", "dry" };
    const ic_entity_t * e = ic_entity_get(val >> 2);
    if (!e) { panel_close(); return; }
    char d[40]; snprintf(d, sizeof d, "\"hvac_mode\":\"%s\"", modes[val & 3]);
    ic_entity_control(e->entity_id, "set_hvac_mode", d);
    panel_close();
}
static void p_temp_cb(lv_event_t * ev)            /* climate:温度 ±1 */
{
    int val = (int)(uintptr_t)lv_obj_get_user_data(lv_event_get_target(ev));
    const ic_entity_t * e = ic_entity_get(val >> 1);
    if (!e) { panel_close(); return; }
    int nt = e->temp + ((val & 1) ? 1 : -1);
    if (nt < 5) nt = 5;
    if (nt > 40) nt = 40;
    char d[32]; snprintf(d, sizeof d, "\"temperature\":%d", nt);
    ic_entity_control(e->entity_id, "set_temperature", d);
    panel_close();
}
static void p_ac_speed_cb(lv_event_t * ev)        /* climate:风速档 */
{
    int val = (int)(uintptr_t)lv_obj_get_user_data(lv_event_get_target(ev));
    static const char * fm[] = { "low", "medium", "high" };
    const ic_entity_t * e = ic_entity_get(val >> 2);
    if (!e) { panel_close(); return; }
    char d[40]; snprintf(d, sizeof d, "\"fan_mode\":\"%s\"", fm[val & 3]);
    ic_entity_control(e->entity_id, "set_fan_mode", d);
    panel_close();
}


static void dash_panel_open(int idx);

/* 面板/遮罩被任何路径删除(含父容器销毁)时置空全局,防悬垂指针 */
static void dash_panel_gone_cb(lv_event_t * e)
{
    lv_obj_t * o = lv_event_get_target(e);
    if (o == s_panel) s_panel = NULL;
    if (o == s_mask)  s_mask  = NULL;
}

/* ---- 图标(按域) ---- */
static const char * dash_icon(const char * d)
{
    if (!d) return LV_SYMBOL_SETTINGS;
    if (strcmp(d,"switch")==0 || strcmp(d,"light")==0) return LV_SYMBOL_POWER;
    if (strcmp(d,"cover")==0)  return LV_SYMBOL_DRIVE;
    if (strcmp(d,"climate")==0)return LV_SYMBOL_SETTINGS;
    if (strcmp(d,"fan")==0)    return LV_SYMBOL_REFRESH;
    if (strcmp(d,"sensor")==0) return LV_SYMBOL_WARNING;
    return LV_SYMBOL_SETTINGS;
}

/* ---- 状态文本(按域) ---- */
static void dash_state(const ic_entity_t * e, char * buf, int cap)
{
    const char * d = e->domain;
    if (!strcmp(d,"switch") || !strcmp(d,"light") || !strcmp(d,"fan")) {
        if (e->is_local && strstr(e->entity_id, "unlock")) snprintf(buf, cap, "开锁");
        else snprintf(buf, cap, "%s", e->is_on ? "已开" : "已关");
        return;
    }
    if (!strcmp(d,"sensor")) {
        if (e->unit[0]) snprintf(buf, cap, "%s %s", e->state, e->unit);
        else            snprintf(buf, cap, "%s", e->state);
        return;
    }
    if (!strcmp(d,"cover"))  { snprintf(buf, cap, "位置 %d%%", e->pos); return; }
    if (!strcmp(d,"climate")){ snprintf(buf, cap, "目标%d° 当前%d°", e->temp, e->cur_temp); return; }
    snprintf(buf, cap, "%s", e->state);
}

static void dash_back_cb(lv_event_t * e) { (void)e; ic_ui_back(); }

/* ---- 单个卡片 ----
 * 卡片挂在 s_grid(容器,屏上 y=DASH_GBY),坐标为容器相对;absx/absy 是屏坐标。
 * 内容 label 也挂在 s_grid(非样式容器),用 short-form lv_obj_align(相对父),
 * 走已验证正确的定位路径——避免样式卡片子控件渲染 y 整体偏下的偏移 bug。 */
static void make_card(int idx, int absx, int absy, int w, int h)
{
    const ic_entity_t * e = ic_entity_get(idx);
    if (!e) return;
    int x = absx;                      /* s_grid x 偏移 = 0 */
    int y = absy - DASH_GBY;           /* 换成容器相对 y */
    lv_obj_t * c = lv_obj_create(s_grid);
    /* 保留 SCROLL_CHAIN:卡片自身不滚,但手势须传导给 s_grid 滚动容器
     * (清了链 → find_scroll_obj 在卡片处 break → 拖卡片滚不动列表,同 ic_layout 修复) */
    lv_obj_clear_flag(c, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_SCROLL_MOMENTUM);
    lv_obj_add_style(c, &ic_style_card, 0);
    lv_obj_set_size(c, w, h);
    lv_obj_set_pos(c, x, y);
    lv_obj_set_user_data(c, (void *)(uintptr_t)idx);
    lv_obj_add_event_cb(c, dash_card_cb, LV_EVENT_CLICKED, NULL);

    char sb[64]; dash_state(e, sb, sizeof(sb));
    lv_obj_t * ico = lv_label_create(s_grid); lv_label_set_text(ico, dash_icon(e->domain));
    lv_obj_add_style(ico, &ic_style_title, 0);
    lv_obj_t * st  = lv_label_create(s_grid); lv_label_set_text(st, sb);
    lv_obj_add_style(st,  &ic_style_title, 0);
    const char * nm_s = e->friendly ? e->friendly : "";
    lv_obj_t * nm  = lv_label_create(s_grid); lv_label_set_text(nm, nm_s);
    lv_obj_add_style(nm,  &ic_style_label, 0);

    lv_coord_t tih = lv_font_get_line_height(lv_obj_get_style_text_font(ico, 0));
    lv_coord_t nih = lv_font_get_line_height(lv_obj_get_style_text_font(nm, 0));
    const char * itxt = dash_icon(e->domain);
    lv_coord_t iw = lv_txt_get_width(itxt, (uint32_t)strlen(itxt),
                                     lv_obj_get_style_text_font(ico, 0), 0, LV_TEXT_FLAG_NONE);
    lv_coord_t sw = lv_txt_get_width(sb, (uint32_t)strlen(sb),
                                     lv_obj_get_style_text_font(st, 0), 0, LV_TEXT_FLAG_NONE);
    lv_coord_t nw = lv_txt_get_width(nm_s, (uint32_t)strlen(nm_s),
                                     lv_obj_get_style_text_font(nm, 0), 0, LV_TEXT_FLAG_NONE);

    lv_obj_align(ico, LV_ALIGN_TOP_LEFT, x + (w - iw) / 2, y + 10);
    lv_coord_t sy = y + (h - tih) / 2; if (sy < y + 42) sy = y + 42;  /* 保证不被图标压住 */
    lv_obj_align(st,  LV_ALIGN_TOP_LEFT, x + (w - sw) / 2, sy);
    lv_obj_align(nm,  LV_ALIGN_TOP_LEFT, x + (w - nw) / 2, y + h - nih - 12);
}

static void dash_card_cb(lv_event_t * e)
{
    if (s_panel) return;
    lv_obj_t * t = lv_event_get_target(e);
    int idx = (int)(uintptr_t)lv_obj_get_user_data(t);
    if (idx >= ic_entity_count()) return;
    if (ic_entity_get(idx)->domain && strcmp(ic_entity_get(idx)->domain,"sensor") != 0)
        dash_panel_open(idx);
}

/* 重建网格:卡片(remote,is_card)网格 + 本机 leelen 区 */
static void dash_rebuild(void)
{
    if (!s_grid) return;
    lv_obj_clean(s_grid);
    int n = ic_entity_count();
    if (n <= 0) return;

    /* 上区卡片网格 */
    int colW = (IC_W - 2 * DASH_PAD - (DASH_COLS - 1) * DASH_GAP) / DASH_COLS;
    int gridH = 320;
    int ncards = 0;
    for (int i = 0; i < n; i++) if (ic_entity_get(i)->is_card) ncards++;
    int rows = (ncards + DASH_COLS - 1) / DASH_COLS; if (rows < 1) rows = 1;
    if (rows > 2) rows = 2;
    int rowH = (gridH - (rows - 1) * DASH_GAP) / rows;
    int c = 0;
    for (int i = 0; i < n; i++) {
        if (!ic_entity_get(i)->is_card) continue;
        int col = c % DASH_COLS, row = c / DASH_COLS;
        if (row >= rows) break;
        make_card(i, DASH_PAD + col * (colW + DASH_GAP),
                  DASH_TOP + 6 + row * (rowH + DASH_GAP), colW, rowH);
        c++;
    }

    /* 下区本机实体 */
    int ly = DASH_TOP + gridH + 10;
    lv_obj_t * lt = lv_label_create(s_grid); lv_label_set_text(lt, "本机");
    lv_obj_add_style(lt, &ic_style_label, 0);
    lv_obj_set_pos(lt, DASH_PAD, ly - DASH_GBY);   /* 容器相对 y */
    int local = 0;
    for (int i = 0; i < n; i++) if (ic_entity_get(i)->is_local) local++;
    int lw = (IC_W - 2 * DASH_PAD - (local - 1) * DASH_GAP) / (local ? local : 1);
    int lc = 0;
    for (int i = 0; i < n; i++) {
        if (!ic_entity_get(i)->is_local) continue;
        make_card(i, DASH_PAD + lc * (lw + DASH_GAP), ly + 30, lw, 104);
        lc++;
    }
}

static void dash_timer_cb(lv_timer_t * tm)
{
    (void)tm;
    if (s_panel) return;      /* 控制面板打开时不动网格 */
    if (!s_grid || !lv_obj_is_valid(s_grid)) return;   /* 窗口未建/已重建:别碰悬垂指针 */
    dash_rebuild();
}

/* ================= 控制面板(逐域) ================= */

/* 通用:关闭并重建网格。
 * 面板与遮罩都要删(遮罩原来是独立的、只删面板 → 每开一次留一块整屏半透明层);
 * 网格只在仪表盘已构建且对象仍有效时重建(从首页弹面板时 s_grid 可能未建/已删)。 */
static void panel_close(void)
{
    if (s_panel) { lv_obj_del(s_panel); s_panel = NULL; }   /* DELETE 钩子再兜一次置空 */
    if (s_mask)  { lv_obj_del(s_mask);  s_mask  = NULL; }
    if (s_grid && lv_obj_is_valid(s_grid)) dash_rebuild();
}
static void panel_close_cb(lv_event_t * e) { (void)e; panel_close(); }

/* 把 user_data 里存的 idx 取出 */
static int pid(lv_obj_t * o) { return (int)(uintptr_t)lv_obj_get_user_data(o); }

static void ctl_send(int idx, const char * service, const char * data)
{
    const ic_entity_t * e = ic_entity_get(idx);
    if (e) ic_entity_control(e->entity_id, service, data);
    panel_close();
}
static void preset_cb(lv_event_t * ev)  /* cover open/close; hand via data on button label */
{
    int idx = pid(lv_event_get_target(ev));
    lv_obj_t * b = lv_event_get_target(ev);
    lv_obj_t * lab = lv_obj_get_child(b, 0);
    const char * txt = lab ? lv_label_get_text(lab) : "";
    if (strstr(txt, "开")) ctl_send(idx, "open_cover", NULL);
    else                  ctl_send(idx, "close_cover", NULL);
}

/* 滑块 RELASED → 发送(亮度/色温/位置/风速) */
static void slider_ctl_cb(lv_event_t * ev)
{
    lv_obj_t * s = lv_event_get_target(ev);
    int idx = pid(s);
    int val = lv_slider_get_value(s);
    /* user_data 高 16 位存类型标签,低 16 位 idx 不便;改用控件 child label 判*/
    lv_obj_t * tag = lv_obj_get_child(s, 0);
    const char * t = tag ? lv_label_get_text(tag) : "";
    const ic_entity_t * e = ic_entity_get(idx);
    if (!e) return;
    if (strstr(t, "亮度")) {
        char d[32]; snprintf(d, sizeof(d), "\"brightness\":%d", (val * 255) / 100);
        ic_entity_control(e->entity_id, "turn_on", d);
    } else if (strstr(t, "色温")) {
        int kel = 3000 + (val * (6500 - 3000)) / 100;
        char d[32]; snprintf(d, sizeof(d), "\"color_temp_kelvin\":%d", kel);
        ic_entity_control(e->entity_id, "turn_on", d);
    } else if (strstr(t, "位置")) {
        char d[24]; snprintf(d, sizeof(d), "\"position\":%d", val);
        ic_entity_control(e->entity_id, "set_cover_position", d);
    } else if (strstr(t, "风速")) {
        char d[24]; snprintf(d, sizeof(d), "\"percentage\":%d", val);
        ic_entity_control(e->entity_id, "set_percentage", d);
    }
}
static void mk_slider(lv_obj_t * parent, const char * tag, int val, int y, int idx)
{
    lv_obj_t * lab = lv_label_create(parent); lv_label_set_text(lab, tag);
    lv_obj_add_style(lab, &ic_style_label, 0); lv_obj_set_pos(lab, 24, y);
    lv_obj_t * sl = lv_slider_create(parent);
    lv_obj_set_pos(sl, 120, y); lv_obj_set_size(sl, 260, 16);
    lv_slider_set_range(sl, 0, 100);
    lv_slider_set_value(sl, val, LV_ANIM_OFF);
    /* 把 idx 与标签塞给滑块:user_data=idx */
    lv_obj_set_user_data(sl, (void *)(uintptr_t)idx);
    /* 用第一个子 label 作为类型标记 */
    lv_obj_t * taglab = lv_label_create(sl); lv_label_set_text(taglab, tag);
    lv_label_set_long_mode(taglab, LV_LABEL_LONG_SCROLL);
    lv_obj_add_event_cb(sl, slider_ctl_cb, LV_EVENT_RELEASED, NULL);
}



static lv_obj_t * panel_title(lv_obj_t * p, const char * txt)
{
    lv_obj_t * t = lv_label_create(p); lv_label_set_text(t, txt);
    lv_obj_add_style(t, &ic_style_title, 0);
    lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 8);
    return t;
}

static void dash_panel_open(int idx)
{
    const ic_entity_t * e = ic_entity_get(idx);
    if (!e) return;

    /* 父 = **root**(所有窗口的共同父,见 ic_ui.c:窗口靠 HIDDEN 切换,不是 lv_scr_load)。
     * 取实时指针而不是构建时缓存的 s_scr —— 首页点卡弹窗时仪表盘可能还没构建过。
     * 挂 root 保证面板恒在最上层,且切窗不会把它带走。 */
    lv_obj_t * root = ic_ui_root_get();
    if (!root || s_panel) return;

    lv_obj_t * p = lv_obj_create(root);
    lv_obj_set_size(p, 540, 360);
    lv_obj_center(p);
    lv_obj_add_style(p, &ic_style_card, 0);
    /* 固定无滚动:详情面板默认 SCROLLABLE,拖动会带着内部控件滚 */
    lv_obj_clear_flag(p, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(p, LV_SCROLLBAR_MODE_OFF);
    s_panel = p;
    lv_obj_add_event_cb(p, dash_panel_gone_cb, LV_EVENT_DELETE, NULL);

    /* 半透明遮罩盖住背后(层序 = 窗口 < 遮罩 < 面板;原实现把遮罩 move 到最底,
     * 等于压在窗口下面:既不起暗化作用,也点不到它关闭)。 */
    lv_obj_t * mask = lv_obj_create(root);
    lv_obj_remove_style_all(mask);
    lv_obj_set_size(mask, IC_W, IC_H); lv_obj_set_pos(mask, 0, 0);
    lv_obj_add_flag(mask, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(mask, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(mask, LV_OPA_50, 0);
    s_mask = mask;
    lv_obj_add_event_cb(mask, dash_panel_gone_cb, LV_EVENT_DELETE, NULL);
    lv_obj_move_foreground(mask);
    lv_obj_move_foreground(p);
    lv_obj_add_event_cb(mask, panel_close_cb, LV_EVENT_CLICKED, NULL);

    const char * d = e->domain;
    /* 关锁/免扰/振铃/开关 → 开关按钮 */
    if (!strcmp(d,"switch") || !strcmp(d,"light") && !strstr(e->entity_id,"screen")) {
        panel_title(p, e->friendly);
        /* 开关:直接用主题 switch on/off 图(与磁贴右上角总开关同素材,一眼可辨) */
        panel_icon_btn(p, e->is_on ? "control_switch_on" : "control_switch_off", 96,
                       (540 - 96) / 2, 84, p_toggle_cb, idx);
        {
            lv_obj_t * hint = lv_label_create(p);
            lv_label_set_text(hint, strstr(e->entity_id, "unlock") ? "点击开锁" :
                                    (e->is_on ? "已开 · 点击关闭" : "已关 · 点击打开"));
            lv_obj_add_style(hint, &ic_style_label, 0);
            lv_obj_set_style_text_color(hint, CLR_TEXT_OFF, 0);
            lv_obj_align(hint, LV_ALIGN_TOP_MID, 0, 188);
        }
        if (!strcmp(d,"light")) {
            mk_slider(p, "亮度", e->bri, 212, idx);
            mk_slider(p, "色温", e->cct, 252, idx);
        }
    }
    else if (!strcmp(d,"cover")) {
        panel_title(p, e->friendly);
        /* 开/停/关:主题窗帘三键图标(与磁贴内联三键同素材),等距居中 */
        {
            const int cs = 64, cg = 28;
            int cx0 = (540 - (3 * cs + 2 * cg)) / 2;
            static const char * ck[] = { "control_curtain_open", "control_curtain_pause",
                                         "control_curtain_close" };
            for (int k = 0; k < 3; k++)
                panel_icon_btn(p, ck[k], cs, cx0 + k * (cs + cg), 84, p_cover_cb, (idx << 2) | k);
        }
        mk_slider(p, "位置", e->pos, 206, idx);
    }
    else if (!strcmp(d,"climate")) {
        panel_title(p, e->friendly);
        /* 模式行:主题空调模式图标(control_ac_cool/warm/fan/dry),
         * 当前模式用金色描边(与磁贴内联模式行同一表达) */
        {
            static const char * mk[] = { "control_ac_cool", "control_ac_warm",
                                         "control_ac_fan",  "control_ac_dry" };
            static const char * mn[] = { "制冷", "制热", "送风", "除湿" };
            const int ms = 54, mg = 20;
            int mx = (540 - (4 * ms + 3 * mg)) / 2;
            for (int k = 0; k < 4; k++)
                panel_gold(panel_icon_btn(p, mk[k], ms, mx + k * (ms + mg), 70,
                                          p_ac_mode_cb, (idx << 2) | k), k == e->mode);
            lv_obj_t * ml = lv_label_create(p);
            int mo = (e->mode >= 0 && e->mode < 4) ? e->mode : 0;
            lv_label_set_text(ml, mn[mo]);
            lv_obj_add_style(ml, &ic_style_label, 0);
            lv_obj_set_style_text_color(ml, lv_color_hex(0xF1D25D), 0);
            lv_obj_align(ml, LV_ALIGN_TOP_MID, 0, 128);
        }
        /* 温度行:读数居中,左右用主题加减图标钮(control_ac_turn_down/up) */
        {
            const int bs = 44;
            char tb[24]; snprintf(tb, sizeof tb, "%d°", e->temp);
            lv_obj_t * t = lv_label_create(p);
            lv_label_set_text(t, tb);
            lv_obj_add_style(t, &ic_style_title, 0);
            lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 162);
            panel_icon_btn(p, "control_ac_turn_down", bs, 196,                   156, p_temp_cb, (idx << 1) | 0);
            panel_icon_btn(p, "control_ac_turn_up",   bs, 540 - 196 - bs,        156, p_temp_cb, (idx << 1) | 1);
        }
        /* 风速档行:低/中/高三档图标,当前档金色描边 */
        {
            static const char * fk[] = { "control_ac_speed_low", "control_ac_speed_medium",
                                         "control_ac_speed_high" };
            int sp = e->speed, si = (sp <= 40) ? 0 : (sp > 70 ? 2 : 1);
            const int fs = 40, fg = 26;
            int fx = (540 - (3 * fs + 2 * fg)) / 2;
            for (int k = 0; k < 3; k++) {
                lv_obj_t * b2 = panel_icon_btn(p, fk[k], fs, fx + k * (fs + fg), 208,
                                               p_ac_speed_cb, (idx << 2) | k);
                panel_gold(b2, k == si);
            }
        }
    }
    else if (!strcmp(d,"fan")) {
        panel_title(p, e->friendly);
        panel_icon_btn(p, e->is_on ? "control_switch_on" : "control_switch_off", 80,
                       (540 - 80) / 2, 84, p_toggle_cb, idx);
        mk_slider(p, "风速", e->speed, 200, idx);
    }
    else {   /* sensor 等仅展示 */
        panel_title(p, e->friendly);
        lv_obj_t * st = lv_label_create(p); char sb[64]; dash_state(e, sb, sizeof(sb));
        lv_label_set_text(st, sb); lv_obj_add_style(st, &ic_style_title, 0);
        lv_obj_align(st, LV_ALIGN_CENTER, 0, 0);
    }

    /* 关闭按钮 */
    lv_obj_t * x = lv_btn_create(p);
    lv_obj_add_style(x, &ic_style_btn, 0);
    lv_obj_set_size(x, 100, 40); lv_obj_align(x, LV_ALIGN_BOTTOM_MID, 0, -12);
    lv_obj_add_event_cb(x, panel_close_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t * xl = lv_label_create(x); lv_label_set_text(xl, "关闭"); lv_obj_center(xl);
}

/* 首页实体卡"详情"入口:按 entity_id 弹同一套控制面板。
 * 是否弹窗 vs 直接操作由布局的 action_mode 决定(见 ic_home_tile_cb):
 *   1 = 点主体进详情(本函数);0/2 = 可开关实体(switch/light)点主体即开关。
 * 返回 0 = 该实体不在注册表(调用方兜底走仪表盘页)。 */
int ic_dashboard_entity_panel(const char * entity_id)
{
    if (!entity_id || !entity_id[0]) return 0;
    int idx = ic_entity_lookup(entity_id);
    if (idx < 0) return 0;
    if (!ic_entity_get(idx)) return 0;
    if (s_panel) panel_close();          /* 连点两张卡:先收旧的再开新的 */
    dash_panel_open(idx);
    return s_panel != NULL;
}

lv_obj_t * ic_build_ha_dashboard(void)
{
    s_scr = ic_ui_root_get();
    lv_obj_t * scr = lv_obj_create(s_scr);
    lv_obj_remove_style_all(scr);
    lv_obj_set_size(scr, IC_W, IC_H);
    lv_obj_set_pos(scr, 0, 0);
    lv_obj_add_style(scr, &ic_style_bg, 0);
    /* 固定无滚动:屏容器默认 SCROLLABLE,关闭以免拖动手势带着整屏滚 */
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(scr, LV_SCROLLBAR_MODE_OFF);

    /* V2 winbar:左上 ‹ 返回 + 标题(仅 dashboard 用左上返回) */
    ic_win_header(scr, "智能家居", NULL, dash_back_cb);

    s_grid = lv_obj_create(scr);
    lv_obj_remove_style_all(s_grid);
    lv_obj_set_size(s_grid, IC_W, IC_H - DASH_TOP - 6);
    lv_obj_clear_flag(s_grid, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(s_grid, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_pos(s_grid, 0, DASH_TOP + 6);

    s_panel = NULL;
    dash_rebuild();
    s_timer = lv_timer_create(dash_timer_cb, 1000, NULL);
    return scr;
}