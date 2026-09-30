/* nobind_dev.c — 测试用 LD_PRELOAD shim:中和 SO_BINDTODEVICE
 *
 * 背景:ic_sdp_server.c 的 udp_bind 绑死 eth0(现场网),Mac 在实验网(wlan0)发
 *   INVITE 会被内核直接过滤。本 shim 拦掉 setsockopt(SO_BINDTODEVICE) 让
 *   被叫 socket 也能从 wlan0 收包 —— **只用于测试**,生产二进制零改动:
 *     setsid LD_PRELOAD=/tmp/nobind_dev.so /usr/bin/leelen_intercom
 * 用完杀掉重起正常 app 即还原(过滤恢复)。
 */
#define _GNU_SOURCE
#include <sys/socket.h>
#include <dlfcn.h>

#ifndef RTLD_NEXT
#define RTLD_NEXT ((void *)-1)   /* 老 uclibc 头文件不导出 */
#endif

int setsockopt(int fd, int level, int optname, const void *optval, socklen_t optlen)
{
    static int (*real_setsockopt)(int, int, int, const void *, socklen_t);
    if (level == SOL_SOCKET && optname == SO_BINDTODEVICE)
        return 0;                      /* 静默吞掉:等效"绑所有接口" */
    if (!real_setsockopt) {
        real_setsockopt = (int (*)(int, int, int, const void *, socklen_t))
            dlsym(RTLD_NEXT, "setsockopt");
        if (!real_setsockopt) return -1;
    }
    return real_setsockopt(fd, level, optname, optval, optlen);
}
