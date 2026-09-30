#! /bin/sh
### BEGIN INIT INFO
# File:             wifi_driver.sh  (USB Altobeam atbm6032 版)
# Provides:         driver install/uninstall, operate as station/ap
# 2026-09-15: S1E WiFi 是 USB 接口的 atbm6032(非 SDIO atbm6031)。
#   上驱动前先给 gpio77 上电(原厂 dtb 的 usb_wifi pwr-gpios;mmc2 已 disable,
#   akmci 不再抢 gpio77),再起 USB 主机链 ak_hcd + atbm6032。
# 2026-09-18 极性(gpio77 【低有效】,真机 A/B 实测):echo 0 = 上电,echo 1 = 断电。
#   实测 gpio77=0 → 芯片上电(≤2s 枚举出 wlan0、连续 138s 不掉链、wpa COMPLETED);
#   gpio77=1 → 芯片断电(≤2s 掉 USB、wlan0 消失)。dtb usb_wifi/pwr-gpios 里
#   flags=0(ACTIVE_HIGH)与硬件相反且该节点无驱动消费(sysfs 写入立即生效),
#   勿照它推理。本文件下方原先写 echo 1"给芯片上电"实为断电 —— app 一起
#   (ic_main → ic_wifi_start)就把 rc.local 刚拉起的芯片关掉(boot 日志铁证:
#   00:19:04 写 1 → 00:19:05 USB disconnect),是 flash boot 无 wlan0 的根因。
# 2026-09-17 修复(flash boot WiFi 失联根因):
#   wifi_stop() 原来 rmmod ak_hcd/usbcore/usb-common —— 把 rc.local 以
#   bulk_nak_timeout_disabled=1 + autosuspend=-1 正确参数拉起的整条 USB 主机链
#   拆掉,再裸 insmod ak_hcd(无 bulk_nak_timeout_disabled=1)重载 → 固件下载
#   大块 OUT 恢复 EPROTO(-71)/RecvLength=0 掉链。RAM boot 能通正是因为其
#   wifi_driver.sh 从不触碰 ak_hcd/usbcore。现在本脚本与 RAM 版同哲学:
#   只杀用户态进程 + 卸载芯片驱动 atbm6032,绝不动 usbcore/ak_hcd 链。
# Required-Start:   $
# Required-Stop:
# Default-Start:
# Default-Stop:
# Short-Description: atbm6032 (USB) wifi script
# Author:
# Email:
# Date:                2020-02-28
### END INIT INFO

PATH=$PATH:/bin:/sbin:/usr/bin:/usr/sbin
MODE=$1
usage()
{
    echo "Usage: $0 MODE"
    echo "       MODE:    ap | sta | stop "
    echo "               ap         Start wifi as ap role"
    echo "               sta        Start wifi as station role"
    echo "               stop        Stop  wifi "
}

wifi_stop()
{
    killall wpa_supplicant
    killall udhcpc
    killall udhcpd
    killall hostapd
    sleep 1
    # 2026-09-17:不再 rmmod atbm6032/cfg80211。RAM 版为什么活着?
    # 它的 rmmod 目标是 atbm6031 —— 这个模块从不存在的名字,rmmod 是无操作,
    # 芯片驱动常驻不受扰。flash 版若真的 rmmod 掉 atbm6032 会逼芯片重枚举探,
    # 重复踩 2s 掉链。驱动链生命周期完全交给整机 reboot + rc.local 断电泄放控制。
    # 绝不动 usbcore/ak_hcd/usb-common(以 bulk_nak_timeout_disabled=1 关键参数加载)。
}

driver_install()
{
    # 链路已就绪(rc.local 已把 wlan0 拉起):只重启用户态进程(sta/ap 分支随后
    # 重新拉起 wpa/udhcpc),drv 不动。与 RAM 版 driver_install 行为一致。
    if [ -e /sys/class/net/wlan0 ]; then
        echo "wifi: wlan0 already up, userspace restart only"
        wifi_stop
        return 0
    fi
    wifi_stop
    # 若 USB 主机链尚未就绪(纯 RAM 场景),按 rc.local 同款参数补齐;
    # 已加载则 insmod 报 EEXIST 无害跳过,保留原链参数不变。
    if [ ! -e /sys/class/net/wlan0 ] || ! lsmod 2>/dev/null | grep -q ak_hcd; then
        echo 77 > /sys/class/gpio/export 2>/dev/null
        echo out > /sys/class/gpio/gpio77/direction 2>/dev/null
        insmod /usr/modules/usb-common.ko 2>/dev/null
        insmod /usr/modules/usbcore.ko 2>/dev/null
        echo -1 >/sys/module/usbcore/parameters/autosuspend 2>/dev/null
        insmod /usr/modules/ak_hcd.ko bulk_nak_timeout_disabled=1 2>/dev/null
        sleep 1
        insmod /usr/modules/cfg80211.ko 2>/dev/null
        insmod /usr/modules/mac80211.ko 2>/dev/null
        # 驱动链就绪后才给芯片上电(顺序关键:驱动先就绪、芯片后上电,否则
        # 错过 007a 枚举窗口 → wlan0 永不出来)。gpio77 低有效:0=上电。
        echo 0 > /sys/class/gpio/gpio77/value
        sleep 1
    fi
    insmod /usr/modules/atbm6032.ko 2>/dev/null
    sleep 2
}

####### main
case "$MODE" in
    ap)
        driver_install
        ifconfig wlan0  172.14.10.1
        mkdir -p /var/lib/misc/
        touch /var/lib/misc/udhcpd.leases
        rm -f /dev/random
        ln -s  /dev/urandom  /dev/random
        udhcpd /etc/config/udhcpd.conf -S
        hostapd /etc/config/hostapd.conf -B
        ;;
    sta)
        driver_install
        wpa_supplicant -Dnl80211 -i wlan0 -c /etc/config/wpa_supplicant.conf -B
        sleep 1
        udhcpc -i wlan0
        ;;
    stop)
        wifi_stop
        ;;
    *)
        usage
        ;;
esac
exit 0