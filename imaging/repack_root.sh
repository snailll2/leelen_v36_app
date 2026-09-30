#!/bin/bash
# repack_root.sh — 只重打 root.sqsh4(含 uClibc 软链修复),输出到 SDK rootfs/ 目录
set -e
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
. "$ROOT/env.sh"
# 主机工具层:macOS 上 mksquashfs/unsquashfs/mkfs.jffs2/strip/stat 走 imaging/hosttools
# 同名包装(ELF→Docker,BSD stat→GNU 语义);Linux 宿主机上包装内部直接 exec 原生工具。
PATH="$(cd "$(dirname "${BASH_SOURCE[0]}")/hosttools" && pwd):$PATH"; export PATH

SDK="$ROOTFS"
cd "$SDK"
R=/tmp/root_work
rm -rf "$R"; mkdir -p "$R"
cp -af rootfs/* "$R/"
rm -rf "$R/usr"/* "$R/etc/config"/*
# uClibc 动态 app 依赖(pgm interp /lib/ld-uClibc.so.0 + NEEDED libc.so.0),SDK 源树无软链须补
ln -s ld-uClibc.so.1 "$R/lib/ld-uClibc.so.0"
ln -s libuClibc-1.0.28.so "$R/lib/libc.so.0"
# 同类:libstdc++/libgcc/其余 lib*.so.N 别名族(2026-09-17 与 make_release.sh 3a 同步)
ln -s libstdc++.so.6.0.20   "$R/lib/libstdc++.so.6"  2>/dev/null || true
ln -s libgcc_s.so.1         "$R/lib/libgcc_s.so.0"   2>/dev/null || true
echo "--- 软链确认 ---"
ls -la "$R/lib/" | grep -E "ld-uClibc\.so\.0|\.so\.0$|libstdc\+\+\.so\.6" || true
echo "--- mksquashfs(root) ---"
:  # 打包走 PATH 上的 hosttools/mksquashfs
mksquashfs "$R/" root.sqsh4 -noappend -comp xz -quiet >/dev/null 2>&1 || mksquashfs "$R/" root.sqsh4 -noappend -comp xz
rm -rf "$R"
ls -l root.sqsh4
echo "--- sqsh 内软链抽查 ---"
mksquashfs -e root.sqsh4 2>/dev/null | grep -E "ld-uClibc\.so\.0|libc\.so\.0" | head -4 || true