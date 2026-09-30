#!/bin/bash
set -e
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
. "$ROOT/env.sh"
# 主机工具层:macOS 上 mksquashfs/unsquashfs/mkfs.jffs2/strip/stat 走 imaging/hosttools
# 同名包装(ELF→Docker,BSD stat→GNU 语义);Linux 宿主机上包装内部直接 exec 原生工具。
PATH="$(cd "$(dirname "${BASH_SOURCE[0]}")/hosttools" && pwd):$PATH"; export PATH

S="$ROOTFS"
cd "$S"
echo "=== rc.local check ==="
ls -l rootfs/etc/init.d/rc.local
# 1) root.sqsh4 : 全 rootfs 减 usr/* 减 etc/config/* (wpa 放 CONFIG 分区, 不入 root)
#    工作区必须放 WSL ext4(/tmp):NTFS (/mnt/d) 上 mkdir+ln -s 符号链接会被 mksquashfs
#    展平/丢失 → uClibc 动态 app 缺 ld-uClibc.so.0 / libc.so.0 报 "not found"
#    (2026-09-16 实机 flash boot 验证失败后修复)
R=/tmp/root_work
rm -rf "$R"; mkdir -p "$R"
cp -af rootfs/* "$R/"
rm -rf "$R/usr"/* "$R/etc/config"/*
ln -s ld-uClibc.so.1 "$R/lib/ld-uClibc.so.0"          # program interpreter (app 依赖)
ln -s libuClibc-1.0.28.so "$R/lib/libc.so.0"          # uClibc libc (NEEDED libc.so.0)
:  # 打包走 PATH 上的 hosttools/mksquashfs(SDK 私有版)
echo "--- mksq root ---"
mksquashfs "$R/" root.sqsh4 -noappend -comp xz -quiet >/dev/null 2>&1 || { echo RETRY; mksquashfs "$R/" root.sqsh4 -noappend -comp xz; }
rm -rf "$R"
ls -l root.sqsh4
echo "=== root.sqsh4 内容抽查(应见 ld-uClibc.so.0/libc.so.0 软链) ==="
mksquashfs -e root.sqsh4 2>/dev/null | grep -E "ld-uClibc|libc\.so" | head -6 || true
echo "=== root.sqsh4 内容抽查 ==="
mksquashfs -e root.sqsh4 2>/dev/null | head -5 || true
# 2) usr.sqsh4.new (repack_usr.sh 同源简化)
U=/tmp/usr_work
rm -rf "$U"; mkdir -p "$U/usr"
cp -a rootfs/usr/. "$U/usr/"
cp -f "$APP_SRC/build/leelen_intercom" "$U/usr/bin/leelen_intercom"
chmod 755 "$U/usr/bin/leelen_intercom"
rm -f "$U/usr/bin/ak37e_lvgl_demo" "$U"/usr/bin/ak_*_sample
echo "--- mksq usr ---"
mksquashfs "$U/usr" usr.sqsh4.new -noappend -comp xz -quiet >/dev/null 2>&1 || { echo RETRY; mksquashfs "$U/usr" usr.sqsh4.new -noappend -comp xz; }
rm -rf "$U"
ls -l usr.sqsh4.new
echo "=== sizes vs partition limits ==="
python3 - <<'PY'
import os
print('root.sqsh4', os.path.getsize('root.sqsh4'), 'limit 2M =', 0x200000)
print('usr.sqsh4.new', os.path.getsize('usr.sqsh4.new'), 'limit 5M =', 0x500000)
PY
