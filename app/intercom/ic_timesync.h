#ifndef IC_TIMESYNC_H
#define IC_TIMESYNC_H

/* =========================================================
 *  ic_timesync - 日期时间自动同步
 *
 *  设备没有可用 RTC(开机从 2000-01-01 00:00 起算),也没有 DNS,所以:
 *    - 时间源 = **HA 主机 HTTP 响应的 Date 头**(GMT,HA 自己已 NTP 对时);
 *      HA 地址是内网 IP,不依赖 DNS,也不依赖外网。
 *    - 首次每 30s 重试,成功后台每 6 小时再对一次;
 *    - 对时成功后 `hwclock -w` 写入 RTC,重启能直接接上;
 *    - 时区:补 /etc/TZ = CST-8(UTC+8),否则界面显示的是 UTC 而非本地时间。
 * ========================================================= */

void ic_timesync_start(void);   /* 启动同步线程(幂等) */

/* 立即同步一次(供启动流程/web 调用);返回 1=成功。 */
int  ic_timesync_once(void);

/* 上次成功同步的时间(unix 秒;0=从未成功)。 */
long ic_timesync_last_ok(void);

#endif /* IC_TIMESYNC_H */