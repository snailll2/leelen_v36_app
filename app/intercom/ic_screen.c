#include "ic_screen.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <stdint.h>
#include <linux/fb.h>

/* =========================================================
 * ic_screen - 屏幕开/关 + 背光亮度
 *
 * 本板硬件实测(2026-09-12):
 *   - 背光 LED = gpio27,被内核 ak_fb 驱动占用并主动拉高(active=1),本内核关不掉;
 *     /sys/class/backlight 内核未编译、pwm5 直控/GPIO 寄存器直写均无物理效果。
 *   - LCDC 空白寄存器直写(MAP /dev/mem 0x200100AC)破坏性、不可逆:写 1 连 DSI
 *     扫屏一起关,写 0 恢复不了,需内核重 probe panel init → 弃用。
 *   - 故"息屏"只能做到"画面盖黑"这一层,背光微光无法消除。
 *
 * 本版实现(2026-09-13 更):背光真通道 = GPIO82 → PWM0。旧以为 gpio27 关不掉,
 * 实为 dtb /pwm0 缺 pinctrl 致 pin82 停在 SPI0_CS1 的误判;已把 dtb /pwm0 接上
 * pwm0_pins(pin82/fn1),pwm0 duty→0 真灭背光。内建 pwm0_probe()/pwm0_set() 写
 * /sys/class/pwm/pwmchip0/pwm0 占空比:灭=0,亮=按亮度映射。ic_ui 进锁屏即
 * ic_screen_set_backlight_driver 留作外部覆写兜底;本板走内建 PWM 即真灭。
 * sysfs(/sys/class/backlight)/fb_error_blank 仅兜底(本板多为 no-op)。
 * ========================================================= */

/* 当前屏幕状态(1=开,0=息屏/灭) */
static volatile int s_on = 1;
/* 当前背光亮度占空比 0..100(默认 80,与原厂默认一致) */
static volatile int s_duty = 80;

/* 外部板极背光驱动钩子(NULL=用内置 Linux 驱动) */
static ic_backlight_fn s_backlight = NULL;

/* ---- 内置 Linux 背光(cache) ---- */
static char s_bl_bright[160] = "";    /* /sys/class/backlight/<d>/brightness */
static char s_bl_max[160]    = "";
static int  s_bl_maxv = 100;          /* 读出的 max_brightness */
static int  s_fb_fd = -1;             /* /dev/fb0 (FBI OBLANK) */

/* ---- 灭屏实现 ----
 * 曾尝试 mmap /dev/mem 直写 LCDC 空白寄存器 0x200100AC 来"息屏",实测破坏性、
 * 不可逆:写 1 会把 LCDC/DSI 扫屏真正关掉,再写 0 也恢复不了,必须内核重 probe
 * 列 panel init(2026-09-12 实测整屏黑死)。故舍弃硬件 blank。
 * 现改为 100% 可逆的软方案:由 ic_ui 在顶层挂一块全屏黑色 LVGL 遮罩,经
 * ic_screen_set_backlight_driver() 注册为背光驱动——熄屏=显遮罩(内容盖黑),
 * 亮屏=撤遮罩(LVGL 自然重绘露出内容)。不碰面板硬件、不破坏扫屏链路。
 * 背光 LED(gpio27 被 ak_fb 驱动占用)始终亮,本内核关不掉 → 见 memory。 */

/* 探测 sysfs 背光设备(首个 backlight),并缓存 max_brightness */
static void linux_bl_probe(void)
{
    DIR * d = opendir("/sys/class/backlight");
    if (!d) return;
    struct dirent * de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') continue;
        snprintf(s_bl_max, sizeof(s_bl_max),
                 "/sys/class/backlight/%s/max_brightness", de->d_name);
        snprintf(s_bl_bright, sizeof(s_bl_bright),
                 "/sys/class/backlight/%s/brightness", de->d_name);
        FILE * f = fopen(s_bl_max, "r");
        if (f) { if (fscanf(f, "%d", &s_bl_maxv) != 1) s_bl_maxv = 100; fclose(f); }
        break;
    }
    closedir(d);
    if (s_bl_bright[0] == 0) s_bl_bright[0] = 0, s_bl_max[0] = 0;
    printf("[screen] backlight sysfs: %s (max=%d)\n",
           s_bl_bright[0] ? s_bl_bright : "(none)", s_bl_maxv);
}

/* 写背光亮度 0..100(按 sysfs max 缩放);无 sysfs 返回 -1 */
static int sysfs_set_brightness(int duty)
{
    if (!s_bl_bright[0]) return -1;
    if (duty < 0) duty = 0;
    if (duty > 100) duty = 100;
    int val = (s_bl_maxv > 0) ? (duty * s_bl_maxv + 50) / 100 : duty;
    FILE * f = fopen(s_bl_bright, "w");
    if (!f) return -1;
    fprintf(f, "%d", val);
    fclose(f);
    return 0;
}

/* ifb 层屏亮灭(尽量打开 fb0 后 ioctl)。blank:0=亮,4=POWERDOWN */
static int fb_blank(int blank)
{
#if defined(FBIOBLANK)
    if (s_fb_fd < 0 && blank) s_fb_fd = open("/dev/fb0", O_RDONLY);
    if (s_fb_fd >= 0) {
        int a = blank;
        if (ioctl(s_fb_fd, FBIOBLANK, a) == 0) {
            if (!blank) { close(s_fb_fd); s_fb_fd = -1; }
            return 0;
        }
    }
#else
    (void)blank;
#endif
    return -1;
}

/* ---- PWM0 真背光(板级真相:背光 = pin82 → PWM0) ----
 * 2026-09-13 根因找到并实测:背光不是 GPIO27/29,而是 GPIO82 经 PWM0。
 * - dtb 的 /pwm0 原无 pinctrl ⇒ pin82 mux 停在 SPI0_CS1,内核 pwm0 duty 无物理效果。
 *   已把 dtb /pwm0 接上 pwm0_pins(anyka,pins=<82> function=<1>),boot 后 pin82
 *   自动切到 PWM0,ak_pwm_char.ko 给出 /sys/class/pwm/pwmchip0/pwm0。
 * - 实测:RAM boot + `echo 0 > duty_cycle` 背光真灭,`echo 1000000` 真亮,可逆。
 *   这就是原厂"定时自动熄屏"的物理通道(lcd_set_brightness→PWM0 duty 0)。
 * 本函数即注册/内建到此背光通道:关=duty 0,开=按亮度 duty 0..100 映射。
 */
static char s_pwm_duty[160]   = "";
static char s_pwm_period[160] = "";
static char s_pwm_enable[160] = "";
static long s_pwm_period_ns   = 1000000;   /* 1MHz,dtb /pwm0 period */

static void pwm0_probe(void)
{
    DIR * d = opendir("/sys/class/pwm/");
    if (!d) { printf("[screen] no /sys/class/pwm\n"); return; }
    struct dirent * de;
    while ((de = readdir(d)) != NULL) {
        if (strncmp(de->d_name, "pwmchip", 7)) continue;
        char p[192];
        snprintf(p, sizeof p, "/sys/class/pwm/%s/pwm0", de->d_name);
        if (access(p, F_OK)) {                     /* 未导出 → export 通道 0 */
            snprintf(p, sizeof p, "/sys/class/pwm/%s/export", de->d_name);
            FILE * e = fopen(p, "w");
            if (!e) continue;
            fprintf(e, "0"); fclose(e);
            snprintf(p, sizeof p, "/sys/class/pwm/%s/pwm0", de->d_name);
            if (access(p, F_OK)) continue;         /* export 失败,试下一个 chip */
        }
        snprintf(s_pwm_period, sizeof s_pwm_period, "%s/period", p);
        snprintf(s_pwm_enable, sizeof s_pwm_enable, "%s/enable", p);
        snprintf(s_pwm_duty,   sizeof s_pwm_duty,   "%s/duty_cycle", p);
        FILE * pr = fopen(s_pwm_period, "w");      /* 定为 1MHz */
        if (pr) { fprintf(pr, "%ld", s_pwm_period_ns); fclose(pr); }
        printf("[screen] PWM backlight at %s (period %ld ns)\n",
               s_pwm_duty, s_pwm_period_ns);
        break;
    }
    closedir(d);
}

/* 写 PWM 占空比:on=1 → duty00(0..100) 映射到 period;on=0(或 duty<=0) → 0(背光灭) */
static void pwm0_set(int on, int duty00)
{
    if (!s_pwm_duty[0]) return;                    /* 无 PWM 通道 → no-op */
    FILE * en = fopen(s_pwm_enable, "w");
    if (en) { fprintf(en, "1"); fclose(en); }
    long ns = on ? (s_pwm_period_ns * duty00) / 100 : 0;
    if (ns < 0) ns = 0;
    if (ns > s_pwm_period_ns) ns = s_pwm_period_ns;
    FILE * f = fopen(s_pwm_duty, "w");
    if (f) {
        fprintf(f, "%ld", ns); fclose(f);
        printf("[screen] PWM duty -> %ld ns (%s)\n", ns, on ? "on" : "off");
    }
}

/* 内置底层驱动(默认兜底):本板无 --sys/class/backlight、FBIOBLANK 因 lcd-blank-sel=0
 * 空转、硬件 blank 不可逆,故这里除了尝试 fb_error_blank/sysfs 外不碰任何破坏性硬件。
 * 真正"画面变黑"由 ic_ui 注册的 LVGL 遮罩背光驱动负责(set_power → backlight_apply
 * 会优先走 s_backlight;只因注册前被直接调用才落这里兜底)。
 * 注意:这里严禁再写 LCDC 空白寄存器(lcdc_blank),会永久弄黑面板。 */
static int linux_backlight(int on, int duty)
{
    pwm0_set(on, on ? duty : 0);       /* 真 PWM0 背光(dtb 已接 pin82);无通道则为 no-op */
    if ((!on) || (duty <= 0)) {
        sysfs_set_brightness(0);       /* /sys/class/backlight 兜底,本板无(no-op) */
        fb_blank(FB_BLANK_POWERDOWN);
        return 0;
    }
    fb_blank(FB_BLANK_UNBLANK);
    sysfs_set_brightness(duty);
    return 0;
}

/* ---- 对外接口 ---- */
static void backlight_apply(void);     /* init 里要立即上背光(见下) */

void ic_screen_init(void)
{
    s_on = 1;
    s_duty = 80;
    printf("[screen] init on\n");
    linux_bl_probe();
    pwm0_probe();                      /* 探测 PWM0 真背光通道(pin82→PWM0,dtb 已接) */
    backlight_apply();                 /* 开机即上背光(默认 80):否则 pwm0_set 后
                                          duty 停在 sysfs 初值 0,屏一开机就黑。 */
}

int ic_screen_set_backlight_driver(ic_backlight_fn fn)
{
    s_backlight = fn;
    return 0;
}

static void backlight_apply(void)
{
    int on = s_on;
    int duty = (on && s_duty >= 0) ? s_duty : 0;
    if (s_backlight) {
        s_backlight(on, duty);
        return;
    }
    linux_backlight(on, duty);
    printf("[screen] %s duty=%d\n", on ? "on" : "off", duty);
}

void ic_screen_set_power(int on)
{
    on = on ? 1 : 0;
    if (on == s_on) return;          /* 幂等 */
    s_on = on;
    backlight_apply();
}

void ic_screen_on(void)  { ic_screen_set_power(1); }
void ic_screen_off(void) { ic_screen_set_power(0); }

void ic_screen_toggle(void)
{
    ic_screen_set_power(!s_on);
}

int ic_screen_is_on(void)
{
    return s_on;
}

void ic_screen_set_backlight_duty(int duty)
{
    if (duty < 0) duty = 0;
    if (duty > 100) duty = 100;
    if (duty == s_duty) return;
    s_duty = duty;
    backlight_apply();
}

int ic_screen_get_backlight_duty(void) { return s_duty; }