#ifndef IC_TYPES_H
#define IC_TYPES_H

#include "../lvgl/lvgl.h"
#include "../ak37e/vo.h"   /* 提供 ANYKA_LCD_W/H(1024x600),与模板显示分辨率同源 */

/* ================= 屏幕(来自 vo.h,保持一致) ================= */
#define IC_W ANYKA_LCD_W   /* 1024 */
#define IC_H ANYKA_LCD_H   /* 600  */

/* ================= 窗口枚举(功能地图,见 UI_DESIGN.md §2) ================= */
typedef enum {
    IC_WIN_HOME = 0,      /* 主页/主屏 */
    IC_WIN_TALK,          /* 对讲 */
    IC_WIN_MONITOR,       /* 监控 门口机1..6 */
    IC_WIN_ELEVATOR,      /* 梯控 */
    IC_WIN_ALARM,         /* 报警 */
    IC_WIN_RECORD,        /* 记录/抓拍 */
    IC_WIN_SETTINGS,      /* 设置 */
    IC_WIN_LOCK,          /* 待机锁屏 */
    IC_WIN_ENG,           /* 工程 */
    IC_WIN_HA,            /* HA 智能家居仪表盘(实体卡片网格) */
    IC_WIN_COUNT
} ic_win_id_t;

/* ================= 主题色板(参照 V2 玻璃拟态,UI_DESIGN.md §4 演进) ================= */
#define CLR_BG       lv_color_hex(0x070A10)   /* 深邃近黑藏青,底=沉浸 */
#define CLR_SURFACE  lv_color_hex(0x141A24)   /* 玻璃卡片面(深色半透明感) */
#define CLR_SURFACE2 lv_color_hex(0x1C2430)   /* 抬升面/按钮渐变上端(更亮) */
#define CLR_BORDER   lv_color_hex(0x222A37)
#define CLR_PRIMARY  lv_color_hex(0x38BDF8)   /* sky,焦点/高亮(V2) */
#define CLR_ACCENT   lv_color_hex(0xFBBF24)   /* amber,强调(V2) */
#define CLR_TEXT_ON  lv_color_hex(0xF1F5F9)
#define CLR_TEXT_OFF lv_color_hex(0x94A3B8)
#define CLR_DANGER   lv_color_hex(0xF87171)   /* rose,告警(V2) */
#define CLR_OK       lv_color_hex(0x34D399)   /* emerald,在线/成功(V2) */
#define CLR_TEAL     lv_color_hex(0x2DD4BF)   /* teal,环境湿度(V2) */
#define CLR_SHADE    lv_color_hex(0x000000)   /* 抬升/背光投影色 */

/* ================= 全局公共样式(各屏共享,复用内存) ================= */
lv_style_t ic_style_bg;      /* 整屏背景 */
lv_style_t ic_style_card;    /* 卡片底:surface + border + radius */
lv_style_t ic_style_btn;     /* 功能大按钮 */
lv_style_t ic_style_label;   /* 正文文字 */
lv_style_t ic_style_title;   /* 标题文字 */

/* 初始化/析构公共样式 */
void ic_theme_init(void);
void ic_theme_deinit(void);

#endif /* IC_TYPES_H */