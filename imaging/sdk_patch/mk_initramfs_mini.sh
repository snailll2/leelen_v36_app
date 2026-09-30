#!/bin/bash
# mk_initramfs_mini.sh — 为 RAM 启动做"瘦身版"initramfs:只留运行时必需,砍死重。
# 只在临时 stage 上删(不碰源 rootfs),保留全部 /usr/lib(媒体库,app dlopen 无风险)。
set -uo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
HERE="$ROOT/imaging/sdk_patch"
. "$ROOT/env.sh"   # 覆盖 SDK/ROOTFS
ROOTFS="$SDK/rootfs"
WORK_ROOT="$ROOTFS/rootfs"
STAGE="/tmp/initramfs_mini"
OUT="$ROOTFS/initramfs_mini.cpio.gz"

rm -rf "$STAGE"; mkdir -p "$STAGE"
cp -a "$WORK_ROOT/." "$STAGE/"

echo "== 砍掉非运行时死重 =="
# 内核模块:
#   * /lib/modules —— mdev 热插拔冗余树, 砍(2.8M)
#   * /usr/modules —— ！！！必须保留！！！
#     overlay stock uImage.initrd 未把驱动编入内核, main.sh 要逐个 insmod
#     (ak_rtc/ak_i2c/ak_pcm/ak_ion/ak_leds/ak_uio/ak_eth), 触摸 ts_icn85xx、
#     摄像头 sensor、WiFi atbm6031 等 28 个 .ko 全靠它;
#     且 initramfs 已带新 app, rc.local 会跳过 APP 分区 mount, 无后补机会。
#     删了就: 无 eth0(SIOCGIFFLAGS: No such device)、TDE DEV NOT OPEN。
rm -rf "$STAGE/lib/modules"
# .product_backup:apply_rootfs_patch.sh 的备份+日志脚手架(每次运行都重写 APPLY.log,
# 812K)——不进固件(2026-09-23:它曾让 initramfs/root.sqsh4 每次构建 md5 都变)
rm -rf "$STAGE/.product_backup"
# /sbin/wpa_supplicant(914K)+wpa_cli(67K):这两个是"flash 产品"的 WiFi 必备(原方案在 APP 分区
# /usr 里,而我们的 usr 镜像不含厂方那批文件 → 2026-09-24 决定放进 ROOTFS /sbin,见 overlay/sbin/)。
# 但 v1 initramfs 窗口只有 8MB,带上它们 cpio 会顶穿(实测 "initrd-end 撞 CMA!")→ v1 里剔掉。
# (v1 一直就没有这两工具,故不是回归;RAM boot 需要 WiFi 时用 flash 版。)
rm -f "$STAGE/sbin/wpa_supplicant" "$STAGE/sbin/wpa_cli"

# usr/bin 里的工具/示例(保留 leelen_intercom)
for b in tree sz lsz rz lrz iperf iperf3 hexmov ak_mux_sample ak_venc_sample ak_vad_sample ak_tde_sample ak_aenc_sample ak_vo_sample ak_vi_sample ak_adec_sample ak_aenc_test ak_ivr_sample ak_iat_sample; do
  rm -f "$STAGE/usr/bin/$b"
done
# usr/sbin:hostapd/iw* 是 SOFTAP/无线运维工具,产品走 STA 客户端(ic_wifi),
# RAM 调试路径用不到;wifi_driver.sh hostapd 分支仅设备自身当热点时触发。
# 砍掉给 /data 主题腾 0.9M initramfs 预算(initrd-end 须在 0x83000000 前,8M 硬顶)。
rm -f "$STAGE/usr/sbin/hostapd" "$STAGE/usr/sbin/hostapd_cli" \
      "$STAGE/usr/sbin/iwspy" "$STAGE/usr/sbin/iwpriv" "$STAGE/usr/sbin/iwlist" \
      "$STAGE/usr/sbin/iwgetid" "$STAGE/usr/sbin/iwconfig"
rm -f "$STAGE/usr/sbin/ak_ddr_param" "$STAGE/usr/sbin/ak_env_key"
# usr/modules 里的 WiFi 冗余副本(共 2.5M),和 build_usr_64k.sh 从 usr 镜像剔的是同一批:
#   atbm6031.ko         = SDIO 变体,wifi_driver.sh 注释明说本机是 USB atbm6032,永不加载
#   atbm6032_vendor.ko  = 原厂驱动存档(调试用)
#   atbm6032_64k_rx.ko  = 64K RX 变体存档(调试用)
# rc.local/main.sh 只 insmod atbm6032.ko。2026-09-28 实测:不砍这三个 cpio=8,582,595B
# 超出 initrd 8M 硬顶(0x82800000+8M=0x83000000),_mk_wifi_dtb.sh 直接 "initrd-end 撞 CMA!"
# 中止 —— DTB 管线因此断在 step3。
rm -f "$STAGE/usr/modules/atbm6031.ko" \
      "$STAGE/usr/modules/atbm6032_vendor.ko" \
      "$STAGE/usr/modules/atbm6032_64k_rx.ko"
# 开发/文档目录
# 保留 usr/share/udhcpc/default.script —— busybox udhcpc 没它拿不到 DHCP IP,
# RAM boot 网络自启(post-authorization 2026-09-11)全靠它;删之前先挪走再放回。
if [ -d "$STAGE/usr/share/udhcpc" ]; then mv "$STAGE/usr/share/udhcpc" "$STAGE/usr/udhcpc.keep"; fi
rm -rf "$STAGE/usr/share" "$STAGE/usr/include" "$STAGE/usr/src" "$STAGE/usr/games" \
       "$STAGE/usr/local" "$STAGE/usr/libexec" "$STAGE/usr/arm-linux-gnueabihf" \
       "$STAGE/usr/lib64" 2>/dev/null
if [ -d "$STAGE/usr/udhcpc.keep" ]; then mkdir -p "$STAGE/usr/share"; mv "$STAGE/usr/udhcpc.keep" "$STAGE/usr/share/udhcpc"; fi
# /opt 之类的开发残留
rm -rf "$STAGE/opt" 2>/dev/null

echo "== 权限修正 =="
chmod 755 "$STAGE/usr/bin/leelen_intercom"
chmod 755 "$STAGE/usr/sbin/main.sh" "$STAGE/usr/sbin/service.sh" 2>/dev/null
chmod 755 "$STAGE/bin/busybox" 2>/dev/null
chmod 755 "$STAGE/etc/init.d/rcS" "$STAGE/etc/init.d/rc.local" 2>/dev/null

echo "== 重建 uClibc .so.0 别名符号链接(真机靠这解析 app 的 loader/NEEDED) =="
# 源 rootfs 重打包时整套 .so.0 符号链接被压平成普通文件丢了,
# 导致 app 的 interpreter(/lib/ld-uClibc.so.0)与 NEEDED libc.so.0 解析失败 -> \"not found\"。
# STAGE 是 WSL 原生 ext4,符号链接可靠。别名全指向同一 uClibc 真身,零体积。
ln -sf ld-uClibc.so.1     "$STAGE/lib/ld-uClibc.so.0"
ln -sf libuClibc-1.0.28.so "$STAGE/lib/libc.so.0"
ln -sf libuClibc-1.0.28.so "$STAGE/lib/libc.so.1"
for a in libpthread.so.0 libm.so.0 libdl.so.0 librt.so.0 libutil.so.0 \
         libcrypt.so.0 libnsl.so.0 libresolv.so.0 libuClibc.so.0 libuClibc.so.1; do
  ln -sf libuClibc-1.0.28.so "$STAGE/lib/$a"
done
echo "--- lib 别名检验 ---"
ls -la "$STAGE/lib/" | grep -E "so\.0|so\.1" | head -20

echo "== 剩余体积(应 ~12-15M,远小于全量 18M) =="
du -sh "$STAGE"
echo "--- 砍后顶层 ---"
du -sh "$STAGE"/* 2>/dev/null | sort -rh | head

# 打包前把 stage 全部条目(含目录/软链)时间钉死:目录 mtime 会随"往里建文件"变成构建
# 时刻,软链若是 ln -s 新建也一样 —— 不钉则 cpio 仅 mtime 字段每次都不同(md5 抖动)。
find "$STAGE" -exec touch -h -t 202311140000.00 {} + 2>/dev/null || true

echo "== 打 cpio initramfs =="
# gzip -n:不写原文件名与时间戳 —— BSD gzip 从 stdin 压缩时会填【当前时间】到 MTIME,
# 导致同内容产出不同 md5(踩过:cpio 已逐字节一致,md5 仍变)。
# cpio_norm.py:BSD cpio 会把 st_ino 写进镜像(每次 stage 重建都不同) → gzip 尺寸抖动
# → dtb.initrd4 的 initrd-end 跟着变,整链不可复现。归一化清零 inode/设备号。
# 2026-09-28 踩坑:原来这里在 ( cd "$STAGE" && ... ) 子 shell 里现算 `dirname "${BASH_SOURCE[0]}"`。
# 用相对路径调用本脚本时,BASH_SOURCE 是 `imaging/sdk_patch/...`,cd 进 STAGE 后就解析不到 →
# cd 报错、python3 开不到 cpio_norm.py,而脚本没有 set -e 照样把产物写出去 ——
# 得到一个 **20 字节的空包**。改成脚本开头就固化的 $HERE,并加尺寸守卫(防空包也防顶穿 8M)。
( cd "$STAGE" && find . | cpio -o -H newc 2>/dev/null \
    | python3 "$HERE/cpio_norm.py" | gzip -n > "$OUT" ) || { echo "[ERR] cpio 打包失败"; exit 1; }
echo "OUT: $OUT"
ls -la "$OUT"

# 尺寸守卫:下限挡"打成空包"(实测踩过 20B),上限是 initrd 硬顶(0x82800000+8M=0x83000000)。
OUTSZ=$(wc -c < "$OUT" | tr -d ' ')
if [ -z "$OUTSZ" ] || [ "$OUTSZ" -lt 1048576 ] || [ "$OUTSZ" -gt 8388608 ]; then
    echo "[ERR] cpio 尺寸异常: ${OUTSZ:-空} B (须在 1M..8M —— 1M 挡空包,8M 是 initrd 硬顶)"
    exit 1
fi
echo "cpio $OUTSZ B  (<= 8388608 OK)"

echo "== 校验关键文件在不在 + 权限 =="
rm -rf /tmp/mk_mini_v; mkdir -p /tmp/mk_mini_v
( cd /tmp/mk_mini_v && gzip -dc "$OUT" | cpio -id --quiet 2>/dev/null )
mfail=0
for f in bin/busybox sbin/init usr/bin/leelen_intercom usr/lib/libakmedia.so usr/sbin/main.sh etc/init.d/rc.local; do
  if [ -e "/tmp/mk_mini_v/$f" ]; then echo "OK  $f  ($(stat -c %a /tmp/mk_mini_v/$f))"; else echo "[ERR] MISSING $f"; mfail=1; fi
done
# 2026-09-28 真踩:做 usr 容量清理时重建镜像的源走成了 SDK 原始 rootfs,
# /usr/sbin/service.sh 里那段 GT911 RST/INT 握手被丢掉 → 刷上去触摸整段失效,
# 且上面这些文件一个都没少,纯文本丢失、校验全绿。这里把握手本身也设成硬门。
if grep -q "gpio68" /tmp/mk_mini_v/usr/sbin/service.sh 2>/dev/null; then
  echo "OK  usr/sbin/service.sh  (GT911 RST/INT 握手在位)"
else
  echo "[ERR] usr/sbin/service.sh 缺 GT911 RST/INT 握手(gpio68) —— 刷上去触摸全死,已中止"
  echo "      修复:确认 \$ROOTFS/rootfs/usr/sbin/service.sh 里有握手段后再重跑(见该文件内注释)"
  mfail=1
fi
[ $mfail -eq 0 ] || exit 1
echo "DONE"