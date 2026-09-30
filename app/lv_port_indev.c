/**
 * @file lv_port_indev_templ.c
 *
 */

 /*Copy this file as "lv_port_indev.c" and set this value to "1" to enable content*/
#if 1

/*********************
 *      INCLUDES
 *********************/
#include "lv_port_indev.h"
#include "intercom/ic_ui.h"          // ic_ui_activity():每次 PR 刷新闲置倒计时
#include "intercom/ic_screen.h"      // ic_screen_is_on/set_power:息屏时任意触摸唤醒
//#include "../../lvgl.h"   //注释掉，lvgl.h头文件本身就在lv_port_indev.h中被包含

int touch_fd = -1;
struct input_event touch_in_buf = {{0 ,0} , 0 , 0 , 0}; //触摸屏事件结构体
int touch_x = 0; //触摸坐标x
int touch_y = 0; //触摸坐标y

/* ---- Web 远程触摸注入(软件事件队列) ----
 * ic_web 线程 ic_indev_inject() 入队,LVGL 主线程触摸读取时且没有
 * 硬件输入时优先消费。自旋锁保护(无 SDK mutex;事件只十几字节)。*/
#define IC_SW_TOUCH_N 8   // 环形槽位,满则丢新事件
typedef struct { int x, y, down; } ic_sw_ev_t;
static ic_sw_ev_t      s_sw_ev[IC_SW_TOUCH_N];
static volatile unsigned char s_sw_head = 0;   // 写入游标
static volatile unsigned char s_sw_tail = 0;   // 消费游标
static volatile int    s_sw_lock  = 0;
static volatile int    s_sw_latch = 0;         // 注入按下保持(无新事件也给 LVGL 报 PR)

/* 按下超时自动抬起:远端释放注入(POST 丢失/断连)时,久按无新注入即自动松手,
 * 保证 LVGL 总能收到 PR→REL 的 CLICKED(锁屏解锁/按钮都依赖它)。*/
#define IC_SW_HOLD_MAX_MS   2500
static volatile uint32_t s_latch_last = 0;     // 最近一次注入按下(LVGL tick ms)

static void sw_lock(void)   { while (__sync_lock_test_and_set(&s_sw_lock, 1)) {} }
static void sw_unlock(void) { __sync_lock_release(&s_sw_lock); }

int ic_indev_inject(int x, int y, int down)
{
    sw_lock();
    unsigned char next = (unsigned char)((s_sw_head + 1) % IC_SW_TOUCH_N);
    if (next == s_sw_tail) { sw_unlock(); printf("[tch] inj FULL x=%d y=%d d=%d\n", x, y, down); return -1; }
    s_sw_ev[s_sw_head].x = x;
    s_sw_ev[s_sw_head].y = y;
    s_sw_ev[s_sw_head].down = down ? 1 : 0;
    s_sw_head = next;
    sw_unlock();
    printf("[tch] inj x=%d y=%d d=%d ok\n", x, y, down);
    return 0;
}

/* 弹一个注入事件;无则 -1,按下 1,抬起 0(按下置 latch 保持按下态) */
static int sw_pop(int *x, int *y)
{
    sw_lock();
    if (s_sw_head == s_sw_tail) { sw_unlock(); return -1; }
    *x = s_sw_ev[s_sw_tail].x;
    *y = s_sw_ev[s_sw_tail].y;
    int d = s_sw_ev[s_sw_tail].down;
    s_sw_tail = (unsigned char)((s_sw_tail + 1) % IC_SW_TOUCH_N);
    sw_unlock();
    if (d) { s_sw_latch = 1; s_latch_last = lv_tick_get(); } else s_sw_latch = 0;
    return d ? 1 : 0;
}

/*********************
 *      DEFINES
 *********************/

/**********************
 *      TYPEDEFS
 **********************/

/**********************
 *  STATIC PROTOTYPES
 **********************/

static void touchpad_init(void);
static void touchpad_read(lv_indev_drv_t * indev_drv, lv_indev_data_t * data);
static bool touchpad_is_pressed(void);

#if 0
static void mouse_init(void);
static void mouse_read(lv_indev_drv_t * indev_drv, lv_indev_data_t * data);
static bool mouse_is_pressed(void);
static void mouse_get_xy(lv_coord_t * x, lv_coord_t * y);

static void keypad_init(void);
static void keypad_read(lv_indev_drv_t * indev_drv, lv_indev_data_t * data);
static uint32_t keypad_get_key(void);

static void encoder_init(void);
static void encoder_read(lv_indev_drv_t * indev_drv, lv_indev_data_t * data);
static void encoder_handler(void);

static void button_init(void);
static void button_read(lv_indev_drv_t * indev_drv, lv_indev_data_t * data);
static int8_t button_get_pressed_id(void);
static bool button_is_pressed(uint8_t id);
#endif

/**********************
 *  STATIC VARIABLES
 **********************/
lv_indev_t * indev_touchpad;

#if 0
lv_indev_t * indev_mouse;
lv_indev_t * indev_keypad;
lv_indev_t * indev_encoder;
lv_indev_t * indev_button;

static int32_t encoder_diff;
static lv_indev_state_t encoder_state;
#endif

/**********************
 *      MACROS
 **********************/

/**********************
 *   GLOBAL FUNCTIONS
 **********************/

void lv_port_indev_init(void)
{
    /**
     * Here you will find example implementation of input devices supported by LittelvGL:
     *  - Touchpad
     *  - Mouse (with cursor support)
     *  - Keypad (supports GUI usage only with key)
     *  - Encoder (supports GUI usage only with: left, right, push)
     *  - Button (external buttons to press points on the screen)
     *
     *  The `..._read()` function are only examples.
     *  You should shape them according to your hardware
     */

    static lv_indev_drv_t indev_drv;

    /*------------------
     * Touchpad
     * -----------------*/

    /*Initialize your touchpad if you have*/
    touchpad_init();

    /*Register a touchpad input device*/
    lv_indev_drv_init(&indev_drv);
    indev_drv.type = LV_INDEV_TYPE_POINTER;
    indev_drv.read_cb = touchpad_read;
    indev_touchpad = lv_indev_drv_register(&indev_drv);

#if 0
    /*------------------
     * Mouse
     * -----------------*/

    /*Initialize your mouse if you have*/
    mouse_init();

    /*Register a mouse input device*/
    lv_indev_drv_init(&indev_drv);
    indev_drv.type = LV_INDEV_TYPE_POINTER;
    indev_drv.read_cb = mouse_read;
    indev_mouse = lv_indev_drv_register(&indev_drv);

    /*Set cursor. For simplicity set a HOME symbol now.*/
    lv_obj_t * mouse_cursor = lv_img_create(lv_scr_act());
    lv_img_set_src(mouse_cursor, LV_SYMBOL_HOME);
    lv_indev_set_cursor(indev_mouse, mouse_cursor);

    /*------------------
     * Keypad
     * -----------------*/

    /*Initialize your keypad or keyboard if you have*/
    keypad_init();

    /*Register a keypad input device*/
    lv_indev_drv_init(&indev_drv);
    indev_drv.type = LV_INDEV_TYPE_KEYPAD;
    indev_drv.read_cb = keypad_read;
    indev_keypad = lv_indev_drv_register(&indev_drv);

    /*Later you should create group(s) with `lv_group_t * group = lv_group_create()`,
     *add objects to the group with `lv_group_add_obj(group, obj)`
     *and assign this input device to group to navigate in it:
     *`lv_indev_set_group(indev_keypad, group);`*/

    /*------------------
     * Encoder
     * -----------------*/

    /*Initialize your encoder if you have*/
    encoder_init();

    /*Register a encoder input device*/
    lv_indev_drv_init(&indev_drv);
    indev_drv.type = LV_INDEV_TYPE_ENCODER;
    indev_drv.read_cb = encoder_read;
    indev_encoder = lv_indev_drv_register(&indev_drv);

    /*Later you should create group(s) with `lv_group_t * group = lv_group_create()`,
     *add objects to the group with `lv_group_add_obj(group, obj)`
     *and assign this input device to group to navigate in it:
     *`lv_indev_set_group(indev_encoder, group);`*/

    /*------------------
     * Button
     * -----------------*/

    /*Initialize your button if you have*/
    button_init();

    /*Register a button input device*/
    lv_indev_drv_init(&indev_drv);
    indev_drv.type = LV_INDEV_TYPE_BUTTON;
    indev_drv.read_cb = button_read;
    indev_button = lv_indev_drv_register(&indev_drv);

    /*Assign buttons to points on the screen*/
    static const lv_point_t btn_points[2] = {
            {10, 10},   /*Button 0 -> x:10; y:10*/
            {40, 100},  /*Button 1 -> x:40; y:100*/
    };
    lv_indev_set_button_points(indev_button, btn_points);
#endif

}

/**********************
 *   STATIC FUNCTIONS
 **********************/

/*------------------
 * Touchpad
 * -----------------*/

/*Initialize your touchpad*/
/* GT911 开机自愈(2026-09-25 真机踩到):
 * 内核内置 goodix 驱动**只 probe 一次**;上电初期 I2C 时序不对会
 *   Goodix-TS 0-0014: I2C transfer error: -111 / I2C write end_cmd error
 * 但 /dev/input/event0 仍被建出来 —— rc.local 那段自愈只看"节点是否存在",
 * 于是立刻退出、没重绑;驱动其实不工作 ⇒ 整段开机时间**零触摸事件**(真机实测:
 * 5 分钟 0 次 phys PR),用户看到的是"屏幕唤不醒、什么也点不动、亮度也调不了"。
 * 这里在打开输入设备前做一次 unbind/bind 重探:probe 失败过的芯片此时已就绪,
 * 重探即成功(dmesg 出现 "Goodix-TS 0-0014: ID 911, version: 1060"),
 * 本来正常时多这一次也无害。必须在 open 之前(重绑会重建 input 设备,旧 fd 失效)。 */
static void gw(const char * path, const char * v)
{
    FILE * f = fopen(path, "w");
    if (f) { fputs(v, f); fclose(f); }
}

/* GT911 硬件复位握手(RST=gpio68, INT=gpio69;复位释放瞬间的 INT 电平选 I2C 地址)。
 * 2026-09-28 真机坐实:芯片上电后**不会自己加载配置** —— 直读 0x8047 配置区 186 字节
 * 全 0(分辨率 0/0、触点 0、触发位 0、校验 0),goodix 驱动因此拿不到有效配置、
 * IRQ 永不触发(IRQ125 计数恒 0)、物理按压零响应;而 power cycle 也救不回来。
 * 跑一遍本握手后同一读数变 119/186 非零(原始数据 4c 00 04 58 02 … = 1024×600)。
 * 原厂把这件事写在 /usr/sbin/service.sh;2026-09-28 那次 usr 容量清理重建镜像时
 * 源走的是 SDK 原始 rootfs,握手被丢掉 ⇒ 触摸整段失效(本文件自身没被改过)。
 * 必须放在 unbind 与 bind 之间:驱动先放开 gpio69 上的 IRQ,握手期间不会和中断打架,
 * 随后 probe 读到的才是刚载入的配置(触发方式位也才准,边沿配错照样不出中断)。 */
static void gt911_hw_reset(void)
{
    gw("/sys/class/gpio/export", "68");
    gw("/sys/class/gpio/export", "69");
    gw("/sys/class/gpio/gpio68/direction", "out");
    gw("/sys/class/gpio/gpio68/value", "0");
    usleep(30 * 1000);
    gw("/sys/class/gpio/gpio69/direction", "out");
    gw("/sys/class/gpio/gpio69/value", "1");
    usleep(2 * 1000);
    gw("/sys/class/gpio/gpio68/value", "1");
    usleep(10 * 1000);
    gw("/sys/class/gpio/gpio68/direction", "in");
    gw("/sys/class/gpio/gpio69/direction", "out");
    gw("/sys/class/gpio/gpio69/value", "0");
    usleep(60 * 1000);
    gw("/sys/class/gpio/gpio69/direction", "in");
}

static void ts_selfheal(void)
{
    if (access("/sys/bus/i2c/drivers/Goodix-TS/unbind", W_OK) != 0) return;
    FILE * f = fopen("/sys/bus/i2c/drivers/Goodix-TS/unbind", "w");
    if (f) { fputs("0-0014", f); fclose(f); }
    usleep(400 * 1000);
    gt911_hw_reset();               /* 先让芯片把片内配置载入,再重探 */
    f = fopen("/sys/bus/i2c/drivers/Goodix-TS/bind", "w");
    if (f) { fputs("0-0014", f); fclose(f); }
    usleep(1500 * 1000);
    printf("[tch] GT911 已重探(开机自愈,含 RST/INT 握手)\n");
}

static void touchpad_init(void)
{
    /*Your code comes here*/

    ts_selfheal();                       /* 先确保 goodix 真的 probe 成功(见上) */

    //此处触摸屏设备文件绝对路径为/dev/input/event0，以只读方式打开它
    /*此处 open函数 的标志 O_NONBLOCK 极其重要，是一个困扰我数周的BUG，若没有该标志，
      则接下来 LVGL 周期调用 touchpad_read函数，去读取触摸屏设备文件内容时，若没有触摸，
      无触摸输入可读，则read会处于阻塞状态，导致整个 LVGL 事件处理停滞，必须触摸 触摸屏，
      LVGL才能继续*/
    touch_fd = open("/dev/input/event0" , O_RDONLY | O_NONBLOCK);
    //若打开失败，不用退出程序，因为根据后面程序代码逻辑，除了无法获取触摸屏事件响应触摸，其余功能仍可进行
    if(touch_fd < 0)
        perror("[ touch device open failed ]");
}

/*Will be called by the library to read the touchpad*/
static void touchpad_read(lv_indev_drv_t * indev_drv, lv_indev_data_t * data)
{
    static lv_coord_t last_x = 0;
    static lv_coord_t last_y = 0;
    static unsigned hb = 0;
    static int       pr_was = -1;      /* 上次 latch 状态(-1 未知) */
    static int       ph_pr  = 0;       /* 上次物理触点 PR 状态 */

    /* ---- 探针:证明 read timer 在跑(每 ~1000 tick ≈ 33s 一次) ---- */
    if ((hb++ % 1000) == 0) printf("[tch] alive tick=%u\n", hb);

    /* ---- Web 注入优先 ----
     * 有注入事件则直接产出(POINTER 按下/抬起 + 坐标),不再走硬件
     * 时序过滤;latch 保持期间连续报 PR,直到收到注入"抬起"。 */
    int sx, sy, sv = sw_pop(&sx, &sy);
    if (sv >= 0) {
        printf("[tch] rd sv=%d pt=(%d,%d) latch->%d\n", sv, sx, sy, (int)s_sw_latch);
        last_x = sx;
        last_y = sy;
    }
    if (s_sw_latch) {
        /* 保险:释放注入(POST 失误/断连)丢失时,久按自动抬起 —— 否则 LVGL
         * 一直停在 PR,屏上点按(锁屏解锁/按钮)依赖的 CLICKED(PR→REL)永远不发。 */
        if (lv_tick_elaps((uint32_t)s_latch_last) > IC_SW_HOLD_MAX_MS) {
            printf("[tch] latch TIMEOUT auto-rel pt=(%d,%d)\n", (int)last_x, (int)last_y);
            s_sw_latch = 0;
        } else {
            if (pr_was != 1) printf("[tch] LAT on (%d,%d)\n", (int)last_x, (int)last_y);
            pr_was = 1;
            ic_ui_activity();          /* 注入按下 = 活动 → 重置闲置锁 */
            if (!ic_screen_is_on()) ic_screen_set_power(1);   /* 息屏时注入点击也唤醒(同物理路径) */
            data->state = LV_INDEV_STATE_PR;
            data->point.x = last_x;
            data->point.y = last_y;
            return;
        }
    }
    if (pr_was == 1) printf("[tch] LAT off\n");
    pr_was = 0;

    /* ---- 物理触摸(edge 跟踪) ----
     * 触点状态跨 tick 记忆:按住不动、本 tick 无新事件时空 drain 仍报 PR。
     * 修旧实现(每次排空后立即 REL):按住不动会 PR/REL 反复翻转;而快速点按
     * 若在两次读之间进出,更会被整吞 → LVGL 只见 REL,屏上点按全部失效。 */
    bool pr = touchpad_is_pressed();
    if (pr != ph_pr) {
        if (pr) printf("[tch] phys PR (%d,%d)\n", touch_x, touch_y);
        else    printf("[tch] phys REL\n");
        ph_pr = pr;
    }
    if (pr) {
        if (touch_x >= 0) { last_x = touch_x; last_y = touch_y; } /* 无新坐标沿用上次 */
        ic_ui_activity();          /* 物理按下 = 活动 → 重置闲置锁 */
        /* ★息屏状态下**任何触摸都点回来**(2026-09-26 用户报"屏幕暗、调不亮"):
         * 原先"任意触摸唤醒"只写在 root_press 回调里,而锁屏/监控页上的点击会被
         * 子对象(按钮/图片/列表)拦截、事件不落到 root ⇒ 背光一直是 0,看着像亮度坏了
         * (真机查实:phys PR 已收到 17 次、root_press 恒为 0)。这里按屏态唤醒,不看落在哪个对象。 */
        if (!ic_screen_is_on()) ic_screen_set_power(1);
        data->state = LV_INDEV_STATE_PR;
    } else {
        data->state = LV_INDEV_STATE_REL;
    }

    /*Set the last pressed coordinates*/
    data->point.x = last_x;
    data->point.y = last_y;
}

/*Return true is the touchpad is pressed
 * 2026-09-11 重写第 2 版(edge 跟踪):原版把 pending 队列排干后由"本 tick 有无
 * 事件"直接判定接触 —— 按住不动时空 drain 立即 REL(PR/REL 反复翻转),快速点按
 * 在两次读之间进出一整个 tap 被吞(只见 REL)→ 屏上点按全部失效,正是"触摸屏
 * 好像没有正常驱动"的真身。新版:抬起事件才真正松手(t_contact=false);按住
 * 不动时沿用接触状态并附上最近一次坐标,直到 LMGL 收到抬起/移动事件为止。*/
static bool   t_contact  = false;   /* 触点仍接触(跨 tick 记忆) */
static bool   t_coord_ok = false;   /* 是否已有有效坐标 */

static bool touchpad_is_pressed(void)
{
    touch_x = -1;
    touch_y = -1;
    bool act = false, rel = false;

    struct input_event ev;
    while (read(touch_fd, &ev, sizeof(ev)) == (ssize_t)sizeof(ev))
    {
        if (ev.type == EV_ABS) {
            switch (ev.code) {
            case ABS_MT_POSITION_X:  touch_x = ev.value; break;
            case ABS_MT_POSITION_Y:  touch_y = ev.value; break;
            case ABS_MT_TOUCH_MAJOR: if (ev.value != 0) act = true; else rel = true; break;
            case ABS_MT_TRACKING_ID: if (ev.value >= 0) act = true; else rel = true; break;
            case ABS_MT_SLOT:        /* 多指槽位,忽略 */      break;
            default:                 break;
            }
        } else if (ev.type == EV_KEY && ev.code == BTN_TOUCH) {
            if (ev.value != 0) act = true; else rel = true;
        }
        /* EV_SYN / 其它类型忽略 */
    }

    if (rel)           t_contact = false;
    if (act) {         t_contact = true;  t_coord_ok = true; }
    if (touch_x >= 0)  t_coord_ok = true;

    return t_contact && t_coord_ok;
}

#if 0
/*------------------
 * Mouse
 * -----------------*/

/*Initialize your mouse*/
static void mouse_init(void)
{
    /*Your code comes here*/
}

/*Will be called by the library to read the mouse*/
static void mouse_read(lv_indev_drv_t * indev_drv, lv_indev_data_t * data)
{
    /*Get the current x and y coordinates*/
    mouse_get_xy(&data->point.x, &data->point.y);

    /*Get whether the mouse button is pressed or released*/
    if(mouse_is_pressed()) {
        data->state = LV_INDEV_STATE_PR;
    } else {
        data->state = LV_INDEV_STATE_REL;
    }
}

/*Return true is the mouse button is pressed*/
static bool mouse_is_pressed(void)
{
    /*Your code comes here*/

    return false;
}

/*Get the x and y coordinates if the mouse is pressed*/
static void mouse_get_xy(lv_coord_t * x, lv_coord_t * y)
{
    /*Your code comes here*/

    (*x) = 0;
    (*y) = 0;
}

/*------------------
 * Keypad
 * -----------------*/

/*Initialize your keypad*/
static void keypad_init(void)
{
    /*Your code comes here*/
}

/*Will be called by the library to read the mouse*/
static void keypad_read(lv_indev_drv_t * indev_drv, lv_indev_data_t * data)
{
    static uint32_t last_key = 0;

    /*Get the current x and y coordinates*/
    mouse_get_xy(&data->point.x, &data->point.y);

    /*Get whether the a key is pressed and save the pressed key*/
    uint32_t act_key = keypad_get_key();
    if(act_key != 0) {
        data->state = LV_INDEV_STATE_PR;

        /*Translate the keys to LVGL control characters according to your key definitions*/
        switch(act_key) {
        case 1:
            act_key = LV_KEY_NEXT;
            break;
        case 2:
            act_key = LV_KEY_PREV;
            break;
        case 3:
            act_key = LV_KEY_LEFT;
            break;
        case 4:
            act_key = LV_KEY_RIGHT;
            break;
        case 5:
            act_key = LV_KEY_ENTER;
            break;
        }

        last_key = act_key;
    } else {
        data->state = LV_INDEV_STATE_REL;
    }

    data->key = last_key;
}

/*Get the currently being pressed key.  0 if no key is pressed*/
static uint32_t keypad_get_key(void)
{
    /*Your code comes here*/

    return 0;
}

/*------------------
 * Encoder
 * -----------------*/

/*Initialize your keypad*/
static void encoder_init(void)
{
    /*Your code comes here*/
}

/*Will be called by the library to read the encoder*/
static void encoder_read(lv_indev_drv_t * indev_drv, lv_indev_data_t * data)
{

    data->enc_diff = encoder_diff;
    data->state = encoder_state;
}

/*Call this function in an interrupt to process encoder events (turn, press)*/
static void encoder_handler(void)
{
    /*Your code comes here*/

    encoder_diff += 0;
    encoder_state = LV_INDEV_STATE_REL;
}

/*------------------
 * Button
 * -----------------*/

/*Initialize your buttons*/
static void button_init(void)
{
    /*Your code comes here*/
}

/*Will be called by the library to read the button*/
static void button_read(lv_indev_drv_t * indev_drv, lv_indev_data_t * data)
{

    static uint8_t last_btn = 0;

    /*Get the pressed button's ID*/
    int8_t btn_act = button_get_pressed_id();

    if(btn_act >= 0) {
        data->state = LV_INDEV_STATE_PR;
        last_btn = btn_act;
    } else {
        data->state = LV_INDEV_STATE_REL;
    }

    /*Save the last pressed button's ID*/
    data->btn_id = last_btn;
}

/*Get ID  (0, 1, 2 ..) of the pressed button*/
static int8_t button_get_pressed_id(void)
{
    uint8_t i;

    /*Check to buttons see which is being pressed (assume there are 2 buttons)*/
    for(i = 0; i < 2; i++) {
        /*Return the pressed button's ID*/
        if(button_is_pressed(i)) {
            return i;
        }
    }

    /*No button pressed*/
    return -1;
}

/*Test if `id` button is pressed or not*/
static bool button_is_pressed(uint8_t id)
{

    /*Your code comes here*/

    return false;
}
#endif

#else /*Enable this file at the top*/

/*This dummy typedef exists purely to silence -Wpedantic.*/
typedef int keep_pedantic_happy;
#endif
