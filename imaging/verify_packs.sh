#!/bin/bash
# verify_packs.sh — 解包 root.sqsh4 / usr.sqsh4.new,核对内容就位
set -e
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
. "$ROOT/env.sh"      # SDK/APP_SRC
# 主机工具层:macOS 上 mksquashfs/unsquashfs/mkfs.jffs2/strip/stat 走 imaging/hosttools
# 同名包装(ELF→Docker,BSD stat→GNU 语义);Linux 宿主机上包装内部直接 exec 原生工具。
PATH="$(cd "$(dirname "${BASH_SOURCE[0]}")/hosttools" && pwd):$PATH"; export PATH


V1=/tmp/v_root; rm -rf "$V1"; mkdir -p "$V1"
cd "$V1" && unsquashfs -d . "$SDK/rootfs/root.sqsh4" >/dev/null 2>&1
echo "=== root.sqsh4 关键文件 ==="
ls -l etc/init.d/rc.local sbin/init 2>&1
# rc.local 尺寸随产品化补丁变(2026-09-23 加了控制台/驱动日志降噪,见 rc.local 注释);
# 这里只打印实际值 + md5 供比对,不再写死期望尺寸(写死会在每次补丁后误报)。
echo "rc.local: $(stat -c %s etc/init.d/rc.local) B  md5=$(md5sum etc/init.d/rc.local | cut -d' ' -f1)"
echo "rc.local md5: $(md5sum etc/init.d/rc.local | cut -c1-16)"
echo "rc.local 含 wifi 驱动(bulk_nak/atbm/gpio77): $(grep -c -E 'bulk_nak|atbm6032|gpio77' etc/init.d/rc.local) 处"
echo

V2=/tmp/v_usr; rm -rf "$V2"; mkdir -p "$V2"
cd "$V2" && unsquashfs -d . "$SDK/rootfs/usr.sqsh4.new" >/dev/null 2>&1
echo "=== usr.sqsh4.new app(打包源是 usr/ 本体,解包根=bin/lib/...) ==="
ls -l bin/leelen_intercom
echo "app md5: $(md5sum bin/leelen_intercom | cut -c1-16)  (期望 23067857b746bd34)"
echo "demo 残留数量(期望 0): $(ls bin/ 2>/dev/null | grep -c -E '^ak37e_lvgl_demo$|^ak_.*_sample$' || true)"
echo
echo "=== 对比源 ==="
echo "rootfs rc.local md5: $(md5sum "$SDK/rootfs/rootfs/etc/init.d/rc.local" | cut -c1-16)"
echo "build app      md5: $(md5sum "$APP_SRC/build/leelen_intercom" | cut -c1-16)"