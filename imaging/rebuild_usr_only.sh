#!/bin/bash
# rebuild_usr_only.sh — rebuild ONLY usr.sqsh4.new (APP partition content) in WSL
# so symlinks (busybox etc.) are preserved and xz is used. Same as build_sqsh.sh
# stage 2. Skipping root.sqsh4 intentionally: flash ROOTFS partition is untouched.
set -uo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
. "$ROOT/env.sh"
S="$ROOTFS"
MKQ="$S/mksquashfs"
cp "$MKQ" /tmp/mksq; chmod 755 /tmp/mksq
U=/tmp/usr_work
rm -rf "$U"; mkdir -p "$U/usr"
cp -a "$S/rootfs/usr/." "$U/usr/"
chmod 755 "$U/usr/sbin/wifi_driver.sh"
chmod 755 "$U/usr/bin/leelen_intercom" 2>/dev/null
rm -f "$U/usr/bin/ak37e_lvgl_demo" "$U"/usr/bin/ak_*_sample
/tmp/mksq "$U/usr" "$S/usr.sqsh4.new" -noappend -comp xz -quiet >/dev/null 2>&1 \
  || /tmp/mksq "$U/usr" "$S/usr.sqsh4.new" -noappend -comp xz
rm -rf "$U"
echo "usr.sqsh4.new $(stat -c %s "$S/usr.sqsh4.new") B (limit 5242880)"
md5sum "$S/usr.sqsh4.new"
echo "=== 内容抽查 wifi_driver.sh ==="
/tmp/mksq -e "$S/usr.sqsh4.new" 2>/dev/null | grep -E "wifi_driver|wpa_supplicant|atbm6032|hostapd" | head -10 || true
echo "=== 内容抽查 busybox 软链(应见 sbin/telnetd->.. busybox) ==="
/tmp/mksq -e "$S/usr.sqsh4.new" 2>/dev/null | grep -E "sbin/telnetd|sbin/udhcpc" | head -4 || true