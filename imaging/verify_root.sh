#!/bin/bash
# verify_root.sh — 校验 root.sqsh4 内容(改完 ROOTFS 打包后自查)
#
# 关键项(历史踩坑都在这几条):
#   * lib/ld-uClibc.so.0 / lib/libc.so.0 必须在 —— 缺了动态 app 直接 "not found"
#   * lib/modules 必须【不在】 —— 2MB ROOTFS 分区装不下(模块走 /usr/modules)
#   * usr/ 下不应有内容(usr 是独立 APP 分区,mtd6)
#   * data/ 只留挂载点空目录(主题在 data.jffs2 里)
#
# 用 imaging/hosttools 的 unsquashfs(SDK 没带;macOS 上走 Docker),只列不抽取。
set -uo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
. "$ROOT/env.sh"      # SDK
PATH="$(cd "$(dirname "${BASH_SOURCE[0]}")/hosttools" && pwd):$PATH"; export PATH

SQ="${1:-$SDK/rootfs/root.sqsh4}"
[ -f "$SQ" ] || { echo "[ERR] 找不到 $SQ"; exit 1; }

echo "== $SQ =="
unsquashfs -s "$SQ" | grep -E "Compression|Block size|Filesystem size|Number of inodes" || true
echo "  体积 $(stat -c %s "$SQ") B  (cap 2097152)"

L=/tmp/_verify_root.lst
unsquashfs -ll "$SQ" > "$L" 2>/dev/null || { echo "[ERR] unsquashfs 列目录失败"; exit 1; }

rc=0
chk_have() { if grep -qE "squashfs-root/$1\$" "$L"; then echo "  OK   $1"; else echo "  ★缺  $1"; rc=1; fi; }
chk_gone() { if grep -qE "squashfs-root/$1" "$L"; then echo "  ★多余 $1"; rc=1; else echo "  OK   无 $1"; fi; }

echo "-- 必需 --"
chk_have "lib/ld-uClibc.so.0"
chk_have "lib/libc.so.0"
chk_have "bin/busybox"
chk_have "etc/init.d/rc.local"
echo "-- 必须没有 --"
chk_gone "lib/modules"
chk_gone "usr/.+"
chk_gone "data/.+"
echo "-- 软链抽查 --"
grep -E "ld-uClibc\.so\.0$|libc\.so\.0$|libstdc\+\+\.so\.6$" "$L" | awk '{print "   ", $NF}' || true

if [ "$rc" = 0 ]; then echo "verify_root: PASS"; else echo "verify_root: FAIL"; fi
exit $rc