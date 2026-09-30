#ifndef IC_SCREEN_H
#define IC_SCREEN_H

/* =========================================================
 * ic_screen - 屏幕开/关接口
 *
 * 用途:本机暂无人体靠近距离传感器,由外部调用方(外部传感器 /
 * HA / Web / 其它进程)触发开屏或关屏。核心只暴露:
 *     ic_screen_set_power(1/0) / ic_screen_toggle()
 *     ic_screen_is_on()
 * 以及一个"背光驱动"钩子:因为板上背光接 PWM 还是 GPIO 是
 * 板级事实,统一在这里留一个可覆写的回调,接上后熄屏才真正灭灯。
 * 在背光钩子填好前,set_power 只改状态位(进程照跑)。
 * ========================================================= */

/* 背光驱动回调:on=1 亮/on=0 灭,duty=背光占空比 0..100(仅 on=1 时有效)。
 * 由调用方按板级接法填(ak_pwm_char PWM 占空比 或 GPIO)。
 * 不填则默认无实际灭灯(仅状态 + GUI 冻结占位)。返回 0 成功。 */
typedef int (*ic_backlight_fn)(int on, int duty);

/* 注册/替换背光驱动;传 NULL 卸载。返回 0。 */
int ic_screen_set_backlight_driver(ic_backlight_fn fn);

/* 主接口:on=1 开屏,on=0 关屏。幂等。 */
void ic_screen_set_power(int on);
void ic_screen_on(void);
void ic_screen_off(void);
void ic_screen_toggle(void);

/* 当前屏幕状态:1=开,0=关 */
int ic_screen_is_on(void);

/* 背光亮度(duty 0..100,钳位)。改后立即驱动背光;持久化由调用方负责。 */
void ic_screen_set_backlight_duty(int duty);
int  ic_screen_get_backlight_duty(void);

/* 初始化(状态默认开)。应在 ic_main_init 早期调用。 */
void ic_screen_init(void);

#endif /* IC_SCREEN_H */