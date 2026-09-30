/**
 * @file lv_port_disp_templ.c
 *
 */

 /*Copy this file as "lv_port_disp.c" and set this value to "1" to enable content*/
#if 1

/*********************
 *      INCLUDES
 *********************/
#include "lv_port_disp.h"
//#include "../../lvgl.h"   //注释掉，lvgl.h头文件本身就在lv_port_disp.h中被包含
#include "intercom/ic_capture.h"   //Web 远程投屏:抓帧/绘图互斥锁

#include <stdio.h>                 //printf(帧成本探针)
#include <stdlib.h>                //getenv(帧成本探针开关)
#include <sys/time.h>              //gettimeofday(帧耗时)

/*********************
 *      DEFINES
 *********************/

/**********************
 *      TYPEDEFS
 **********************/

/**********************
 *  STATIC PROTOTYPES
 **********************/
static void disp_init(void);

static void disp_flush(lv_disp_drv_t * disp_drv, const lv_area_t * area, lv_color_t * color_p);

/* ---- 帧成本探针(IC_PERF=1 启动时启用;默认零开销) ----
 * 滑动卡顿的量化手段:每次 flush 记面积/耗时,并记相邻 flush 的间隔(≈一帧墙钟时间),
 * 每 ~1s 打一行 [perf]。滑动一页 = 全容器(972×476 ≈ 462k 像素)重绘,看的就是这行。
 *   用法: IC_PERF=1 /tmp/leelen_sw > /tmp/ic.log 2>&1 &
 * 关掉时 perf_on() 只做一次 getenv,之后逐次只是 if(!s_perf_on) return。 */
static int s_perf_on = -1;
static struct timeval s_perf_t0, s_perf_last_end;
static unsigned s_perf_frames, s_perf_px;
static unsigned long long s_perf_flush_us, s_perf_copy_us, s_perf_gap_us;
static unsigned s_perf_flush_max, s_perf_gap_max;
static int s_perf_have_last;

static int perf_on(void)
{
    if (s_perf_on < 0) {
        const char * e = getenv("IC_PERF");
        s_perf_on = (e && e[0] == '1') ? 1 : 0;
        if (s_perf_on) gettimeofday(&s_perf_t0, NULL);
    }
    return s_perf_on;
}

static unsigned long long tus(const struct timeval * a, const struct timeval * b)
{
    return (unsigned long long)(b->tv_sec - a->tv_sec) * 1000000ULL
         + (unsigned long long)(b->tv_usec - a->tv_usec);
}

static void perf_account(const lv_area_t * area, const struct timeval * t0,
                         const struct timeval * tc, const struct timeval * t1)
{
    unsigned px = (unsigned)(lv_area_get_width(area) * lv_area_get_height(area));
    unsigned us = (unsigned)tus(t0, t1);
    unsigned copy_us = (unsigned)tus(t0, tc);
    s_perf_frames++;
    s_perf_px += px;
    s_perf_flush_us += us;
    s_perf_copy_us += copy_us;
    if (us > s_perf_flush_max) s_perf_flush_max = us;
    if (s_perf_have_last) {
        unsigned gap = (unsigned)tus(&s_perf_last_end, t0);
        s_perf_gap_us += gap;
        if (gap > s_perf_gap_max) s_perf_gap_max = gap;
    }
    s_perf_have_last = 1;
    s_perf_last_end = *t1;

    if (tus(&s_perf_t0, t1) >= 1000000ULL) {          /* 每 ~1s 一行 */
        unsigned f = s_perf_frames ? s_perf_frames : 1;
        printf("[perf] 1s: flush=%u px=%uK flush_ms=%u(copy=%u) gap_ms=%u maxflush=%u maxgap=%u\n",
               s_perf_frames, s_perf_px / 1024,
               (unsigned)(s_perf_flush_us / f / 1000),
               (unsigned)(s_perf_copy_us / f / 1000),
               (unsigned)((s_perf_have_last ? s_perf_gap_us / (f > 1 ? f - 1 : 1) : 0) / 1000),
               s_perf_flush_max / 1000, s_perf_gap_max / 1000);
        s_perf_frames = s_perf_px = 0;
        s_perf_flush_us = s_perf_copy_us = s_perf_gap_us = 0;
        s_perf_flush_max = s_perf_gap_max = 0;
        gettimeofday(&s_perf_t0, NULL);
    }
}
//static void gpu_fill(lv_disp_drv_t * disp_drv, lv_color_t * dest_buf, lv_coord_t dest_width,
//        const lv_area_t * fill_area, lv_color_t color);

/**********************
 *  STATIC VARIABLES
 **********************/
static const uint8_t * s_drawbuf;      /* LVGL 绘制缓冲(lv_port_disp_init 里指向 buf_1) */

/**********************
 *      MACROS
 **********************/

/**********************
 *   GLOBAL FUNCTIONS
 **********************/

void lv_port_disp_init(void)
{
    /*-------------------------
     * Initialize your display
     * -----------------------*/
    disp_init();

    /*-----------------------------
     * Create a buffer for drawing
     *----------------------------*/

    /**
     * LVGL requires a buffer where it internally draws the widgets.
     * Later this buffer will passed to your display driver's `flush_cb` to copy its content to your display.
     * The buffer has to be greater than 1 display row
     *
     * There are 3 buffering configurations:
     * 1. Create ONE buffer:
     *      LVGL will draw the display's content here and writes it to your display
     *
     * 2. Create TWO buffer:
     *      LVGL will draw the display's content to a buffer and writes it your display.
     *      You should use DMA to write the buffer's content to the display.
     *      It will enable LVGL to draw the next part of the screen to the other buffer while
     *      the data is being sent form the first buffer. It makes rendering and flushing parallel.
     *
     * 3. Double buffering
     *      Set 2 screens sized buffers and set disp_drv.full_refresh = 1.
     *      This way LVGL will always provide the whole rendered screen in `flush_cb`
     *      and you only need to change the frame buffer's address.
     */

    /* Example for 1) */
    static lv_disp_draw_buf_t draw_buf_dsc_1;
    /* ★绘制缓冲从"整屏 1024x600(=2.4MB 常驻)"改成"整宽 N 行条带"(2026-09-26 省内存):
     * 本机 39.5MB 里有 20MB 被 ION 占走,app 空转 RSS 7.5MB 中这一块独占 2.4MB ——
     * 设备 /proc/<pid>/smaps 实测这就是**常驻内存里最大的一项**;而它每帧都被 LVGL
     * 画满 ⇒ 没法靠"不触碰"省,只能改小。
     * LVGL 在缓冲装不下整屏时按**整行条带**切分(area = 连续若干行;本驱动的 flush 正是
     * 逐行按 area 宽度打包拷贝,两种缓冲都正确)。全屏重绘只是多几次 flush,总像素工作量
     * 不变;静态页面的失效区本来就不足一条,行为与整屏缓冲完全一致。
     * 注意:诊断接口 ic_capture_debug_rect(src=1) 读的就是这块缓冲,它只在"最近一次
     * flush 的那条带"内有效 —— 跨带读到的不是屏上那一块(仅诊断用,不影响功能)。 */
    #define IC_DISP_STRIP_ROWS 160
    static lv_color_t buf_1[ANYKA_LCD_W * IC_DISP_STRIP_ROWS];                    /*A buffer for 160 rows*/
    lv_disp_draw_buf_init(&draw_buf_dsc_1, buf_1, NULL, ANYKA_LCD_W * IC_DISP_STRIP_ROWS);   /*Initialize the display buffer*/
    s_drawbuf = (const uint8_t *)buf_1;   /* 诊断:见 lv_port_disp_drawbuf() */

    /* Example for 2) */
    //static lv_disp_draw_buf_t draw_buf_dsc_2;
    //static lv_color_t buf_2_1[MY_DISP_HOR_RES * 10];                        /*A buffer for 10 rows*/
    //static lv_color_t buf_2_2[MY_DISP_HOR_RES * 10];                        /*An other buffer for 10 rows*/
    //lv_disp_draw_buf_init(&draw_buf_dsc_2, buf_2_1, buf_2_2, MY_DISP_HOR_RES * 10);   /*Initialize the display buffer*/

    /* Example for 3) also set disp_drv.full_refresh = 1 below*/
    //static lv_disp_draw_buf_t draw_buf_dsc_3;
    //static lv_color_t buf_3_1[MY_DISP_HOR_RES * MY_DISP_VER_RES];            /*A screen sized buffer*/
    //static lv_color_t buf_3_2[MY_DISP_HOR_RES * MY_DISP_VER_RES];            /*Another screen sized buffer*/
    //lv_disp_draw_buf_init(&draw_buf_dsc_3, buf_3_1, buf_3_2, MY_DISP_VER_RES * LV_VER_RES_MAX);   /*Initialize the display buffer*/

    /*-----------------------------------
     * Register the display in LVGL
     *----------------------------------*/

    static lv_disp_drv_t disp_drv;                         /*Descriptor of a display driver*/
    lv_disp_drv_init(&disp_drv);                    /*Basic initialization*/

    /*Set up the functions to access to your display*/

    /*Set the resolution of the display*/
    disp_drv.hor_res = ANYKA_LCD_W;
    disp_drv.ver_res = ANYKA_LCD_H;

    /*Used to copy the buffer's content to the display*/
    disp_drv.flush_cb = disp_flush;

    /*Set a display buffer*/
    disp_drv.draw_buf = &draw_buf_dsc_1;

    /*Required for Example 3)*/
    //disp_drv.full_refresh = 1

    /* Fill a memory array with a color if you have GPU.
     * Note that, in lv_conf.h you can enable GPUs that has built-in support in LVGL.
     * But if you have a different GPU you can use with this callback.*/
    //disp_drv.gpu_fill_cb = gpu_fill;

    /*Finally register the driver*/
    lv_disp_drv_register(&disp_drv);
}

/**********************
 *   STATIC FUNCTIONS
 **********************/

/* 诊断用:LVGL 绘制缓冲(buf_1,lv_color_t 内存序 [B,G,R,A],1024x600)的只读指针。
 * 与屏上帧缓冲(anyka_gui_info.vir_addr)对照读同一矩形,可判定"绿底"是绘制
 * 阶段产生的还是没被落屏/局部失效覆盖的残留 —— 见 ic_capture_debug_rect。 */
const uint8_t * lv_port_disp_drawbuf(void) { return s_drawbuf; }

/*Initialize your display and the required peripherals.*/
static void disp_init(void)
{
    /*You code here*/
	
    anyka_vo_init();
}

/*Flush the content of the internal buffer the specific area on the display
 *You can use DMA or any hardware acceleration to do this operation in the background but
 *'lv_disp_flush_ready()' has to be called when finished.*/
static void disp_flush(lv_disp_drv_t * disp_drv, const lv_area_t * area, lv_color_t * color_p)
{
    /*The most simple case (but also the slowest) to put all pixels to the screen one-by-one*/

    //int32_t x;
    //int32_t y;
    //for(y = area->y1; y <= area->y2; y++) {
     //   for(x = area->x1; x <= area->x2; x++) {
     //       /*Put a pixel to the display. For example:*/
     //       /*put_px(x, y, *color_p)*/
    //        color_p++;
    //    }
    //}

    //获取anyka gui图层的虚拟内存地址，并将color_p内存的像素写入gui图层
    //图层格式铁证(2026-09-11):vo.c 里 ak_vo_create_gui_layer 用 GP_FORMAT_RGB888
    //(24-bit, 3 字节/像素, layer_size=1024*600*3=1843200);SDK tde sample 的 RGB888
    //通道偏移 RED=16/GREEN=8/BLUE=0 → LE 内存字节序 [B,G,R]。
    //lv_color_t(32bit)内存 [B,G,R,A],丢掉 alpha 字节即得 [B,G,R] = 硬件布局。
    //之前坑:一步写成 4 字节/像素(步进 4 ≠ 硬件扫描 3)→ 每像素错位 1 字节
    //→ 硬件扫描花屏(能隐约见日期);再往前模板 uint888 3字节步进但 LVGL 24-bit
    //旧时代才匹配。必须是「3 字节步进 + 丢 alpha」。
    uint8_t *gui8 = (uint8_t *)(anyka_gui_info.vir_addr);
    const uint8_t *cv = (const uint8_t *)color_p;
    int16_t x , y;
    int perf = perf_on();
    struct timeval t0, tc, t1;
    if (perf) gettimeofday(&t0, NULL);
    //拷贝像素期间与 Web 抓帧(ic_capture)互斥,防止读到半帧;
    //临界区只是纯内存拷贝(短),refresh/flush_ready 在锁外。
    ic_capture_lock();
    /* 2026-09-19 提速:滑动一页 = 全容器重绘(972×476≈462k 像素),这条纯拷贝循环
     * 实测占一帧的一半以上(逐字节 3 存 + 逐像素 4 载 ≈ 7M px/s)。改成
     * **4 像素/轮:4 次 32bit 载入 → 3 次 32bit 存储**(12B = 4×RGB,LE 拼接),
     * 每条目访问次数从 7 降到 1.75;目的地址先补到 4 字节对齐(每行行首偏移不同,
     * 故前缀在行内做),尾数回退标量。写出的字节与原来逐像素写法完全一致。 */
    for(y = area->y1 ; y <= area->y2 ; y++)
    {
        uint8_t *dst = gui8 + (size_t)y * ANYKA_LCD_W * 3 + (size_t)area->x1 * 3;
        const uint8_t *src = cv;
        int n = (int)area->x2 - (int)area->x1 + 1;
        cv += (size_t)n * 4;                 /* lv_color_t32 步进 4 字节 */

        /* 行首补到 4 字节对齐的**像素**数 = 当前字节偏移本身(dst&3):
         * 每像素 3 字节 ≡ -1 (mod 4),写 offset 个像素正好前进 offset+3*offset≡0。
         * 2026-09-19 修正:原写 (4-(dst&3))&3 是"还差几个**字节**",当成像素数用
         * 了 —— 偏移 0/2 恰好巧合正确,偏移 1/3 会补错 2 字节,后续 32bit 存落到
         * 非 4 字节对齐地址 → ARMv5 静默做字内字节旋转 → 该块(通常正是一个
         * label 紧框,用户看到的"文字背后橄榄绿块")出现 4 像素周期的错位色。 */
        int lead = (int)((uintptr_t)dst & 3u);
        if (lead > n) lead = n;
        for (x = 0; x < lead; x++) { dst[0] = src[0]; dst[1] = src[1]; dst[2] = src[2]; dst += 3; src += 4; }
        n -= lead;
        while (n >= 4) {
            const uint32_t *sp = (const uint32_t *)src;
            uint32_t s0 = sp[0], s1 = sp[1], s2 = sp[2], s3 = sp[3];
            uint32_t *dp = (uint32_t *)dst;
            dp[0] = (s0 & 0x00FFFFFFu) | (s1 << 24);              /* B0 G0 R0 B1 */
            dp[1] = ((s1 >> 8) & 0x0000FFFFu) | (s2 << 16);       /* G1 R1 B2 G2 */
            dp[2] = ((s2 >> 16) & 0x000000FFu) | (s3 << 8);       /* R2 B3 G3 R3 */
            dst += 12; src += 16; n -= 4;
        }
        while (n-- > 0) { dst[0] = src[0]; dst[1] = src[1]; dst[2] = src[2]; dst += 3; src += 4; }
    }
    /* 诊断(IC_FLUSHCHK=1):落屏后按"期望 3 字节形式"逐像素回读校验,打印不匹配
     * 像素数 + 首个不匹配处的坐标/屏上字节/绘制缓冲字节。用于判定 4 像素周期
     * 错位(4B/px 源写进 3B/px 屏)发生在 拷贝 还是 绘制 阶段:全 0 = 拷贝无罪。 */
    {
        static int chk = -1;
        if (chk < 0) { const char * e = getenv("IC_FLUSHCHK"); chk = (e && e[0] == '1'); }
        if (chk) {
            const uint8_t * s0 = (const uint8_t *)color_p;
            int nrow = (int)area->x2 - (int)area->x1 + 1;
            long bad = 0; int fx = -1, fy = -1;
            uint8_t eb[3] = {0}, gb[3] = {0}, sb[4] = {0};
            for (int yy = area->y1; yy <= area->y2; yy++) {
                const uint8_t * sp = s0 + (size_t)(yy - area->y1) * nrow * 4;
                const uint8_t * dp = gui8 + (size_t)yy * ANYKA_LCD_W * 3 + (size_t)area->x1 * 3;
                for (int xx = 0; xx < nrow; xx++) {
                    const uint8_t * s = sp + (size_t)xx * 4;
                    const uint8_t * d = dp + (size_t)xx * 3;
                    if (d[0] != s[0] || d[1] != s[1] || d[2] != s[2]) {
                        if (bad == 0) {
                            fx = area->x1 + xx; fy = yy;
                            eb[0] = s[0]; eb[1] = s[1]; eb[2] = s[2];
                            gb[0] = d[0]; gb[1] = d[1]; gb[2] = d[2];
                            sb[0] = s[3]; sb[1] = s[4]; sb[2] = s[5]; sb[3] = s[6];
                        }
                        bad++;
                    }
                }
            }
            printf("[flushchk] area=(%d,%d)-(%d,%d) %dx%d mism=%ld",
                   (int)area->x1, (int)area->y1, (int)area->x2, (int)area->y2,
                   nrow, (int)(area->y2 - area->y1 + 1), bad);
            if (bad)
                printf(" first=(%d,%d) panel=[%02X %02X %02X] buf=[%02X %02X %02X] buf+1px=[%02X %02X %02X %02X]",
                       fx, fy, gb[0], gb[1], gb[2], eb[0], eb[1], eb[2],
                       sb[0], sb[1], sb[2], sb[3]);
            printf("\n");
        }
    }
    if (perf) gettimeofday(&tc, NULL);
    ic_capture_unlock();
    /* ★只有**最后一条带**才刷面板(2026-09-26 治"切屏卡顿+撕裂"):
     * 绘制缓冲从整屏改成 N 行条带后,一次切屏(整屏失效)会被 LVGL 切成 4 条、每条都调
     * 到这里 —— 原来每条都 ak_vo_refresh_screen(),于是面板在整段渲染期间被反复推着扫描
     * "半新半旧"的 GUI 层:肉眼就是撕裂,而且 refresh 是同步 ioctl(要等一次面板更新),
     * 一次切屏等 4 次 ⇒ 卡顿。
     * LVGL 给了 lv_disp_flush_is_last():非最后一条只把像素拷进 GUI 层、**不刷新**,
     * 最后一条拷完再刷一次 ⇒ 撕裂窗口缩回"一次拷贝"的时长(与当初整屏缓冲时一致),
     * 同步等待也从 4 次降到 1 次。局部更新(正常情况)只有一条,行为不变。 */
    if (lv_disp_flush_is_last(disp_drv))
        ak_vo_refresh_screen(AK_VO_REFRESH_GUI_GROUP);//刷新gui图层
    if (perf) { gettimeofday(&t1, NULL); perf_account(area, &t0, &tc, &t1); }

    /*IMPORTANT!!!
     *Inform the graphics library that you are ready with the flushing*/
    lv_disp_flush_ready(disp_drv);
}

/*OPTIONAL: GPU INTERFACE*/

/*If your MCU has hardware accelerator (GPU) then you can use it to fill a memory with a color*/
//static void gpu_fill(lv_disp_drv_t * disp_drv, lv_color_t * dest_buf, lv_coord_t dest_width,
//                    const lv_area_t * fill_area, lv_color_t color)
//{
//    /*It's an example code which should be done by your GPU*/
//    int32_t x, y;
//    dest_buf += dest_width * fill_area->y1; /*Go to the first line*/
//
//    for(y = fill_area->y1; y <= fill_area->y2; y++) {
//        for(x = fill_area->x1; x <= fill_area->x2; x++) {
//            dest_buf[x] = color;
//        }
//        dest_buf+=dest_width;    /*Go to the next line*/
//    }
//}


#else /*Enable this file at the top*/

/*This dummy typedef exists purely to silence -Wpedantic.*/
typedef int keep_pedantic_happy;
#endif
