#!/bin/bash
set -e
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
. "$ROOT/env.sh"
S="$SDK"
W=/tmp/cfg_work
rm -rf "$W"; mkdir -p "$W"

cat > "$W/app.sh" <<'INNER'
#!/bin/sh
[ -x /usr/bin/leelen_intercom ] && /usr/bin/leelen_intercom &
INNER
chmod 755 "$W/app.sh"
cp "$S/rootfs/rootfs/etc/config/wpa_supplicant.conf" "$W/wpa_supplicant.conf"
chmod 644 "$W/wpa_supplicant.conf"

# 新设备首次启动就有 DNS/时区(旧 CONFIG 分区里没有这两个文件):
# 只读根里的 /etc/resolv.conf、/etc/TZ 是指向本分区的软链(见 make_release.sh),
# 应用启动后还会按实际网关重写 resolv.conf。
printf 'nameserver 192.168.50.1\nnameserver 223.5.5.5\nnameserver 119.29.29.29\n' > "$W/resolv.conf"
printf 'CST-8\n' > "$W/TZ"
chmod 644 "$W/resolv.conf" "$W/TZ"

chmod 755 "$S/mkfs.jffs2"
"$S/mkfs.jffs2" -d "$W" -s 256 -e 8192 -m none -o "$S/image/config.jffs2"
ls -l "$S/image/config.jffs2"
python3 - "$S/image/config.jffs2" <<'PY'
import sys
d=open(sys.argv[1],'rb').read()
print('size',len(d))
print('head16', d[:16].hex(' '))
import re
s=d.decode('latin1','replace')
print('has app.sh:', 'app.sh' in s, '| has wpa:', 'wpa_supplicant.conf' in s)
PY
