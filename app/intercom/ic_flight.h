#ifndef IC_FLIGHT_H
#define IC_FLIGHT_H

/* =========================================================
 *  ic_flight - 黑匣子飞行记录器(参照 AqaraS1E-GUI-app 的 flight recorder)
 *
 *  独立线程每 60s 采一行运行指标,环形写入**内存盘** /tmp(不擦写 SPI Flash):
 *    时间 | 运行时长 | 可用内存/总量 | 负载 | HA 连接 | 注册实体/发现池 | 屏幕 | 版本
 *  另记事件行(启动/重启检出/HA 掉线/布局保存/屏幕开关/控制失败…),便于事后复盘。
 *
 *  重启检出:内存盘在重启后清空,首行即 BOOT;若上一行的 uptime 大于本行 uptime,
 *  说明没走正常关机(看门狗/掉电/panic)→ 记一行 REBOOT。
 * ========================================================= */

/* 启动采样线程(幂等)。 */
void ic_flight_start(void);

/* 记一条事件(线程安全,可在任意线程调用)。 */
void ic_flight_event(const char * fmt, ...);

/* 取环形日志文本(供 web GET /api/flight);返回写入长度。 */
int  ic_flight_dump(char * out, int cap);

/* 行数 / 丢弃行数(环形覆盖计数)。 */
int  ic_flight_lines(void);
int  ic_flight_dropped(void);

/* 清空(供 web DELETE /api/flight)。 */
void ic_flight_clear(void);

#endif /* IC_FLIGHT_H */