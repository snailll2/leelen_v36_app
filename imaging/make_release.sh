#!/bin/bash
# =============================================================================
# make_release.sh — SAP intercom 一键生成两个版本部署包
#
#   v1) RAM boot 三件套  -> imaging/output/{initramfs_mini.cpio.gz, dtb.initrd4, uImage.initrd}
#   v2) Flash 整片镜像   -> imaging/output/B_full_16MB_v4.bin  (NEW layout, 8 分区自检)
#
# 前置:
#   * leelen_intercom 已编译好(默认取环境 env.sh 的 APP_SRC=仓库自带 app/build/
#     —— 2026-09-18 起不再取外部 SDK_unpacked 旧树,防切片打包旧 app)
#   * 黄金输入已就位 imaging/inputs/:uImage(U-Boot 内核)、u-boot.bin、uImage.initrd、
#     data.jffs2(空)、_fwenv/(构建产物随仓库走,不再读 WS/tftpboot)
#   * WSL 可访问 /mnt/d (本机需开 WSL 发行版)
#   * Anyka dtc 在每个脚本内部依赖 /tmp,由 WSL 承担
#
# 用法(Windows Git Bash):
#   MSYS_NO_PATHCONV=1 wsl bash /mnt/d/200-Person/.../imaging/make_release.sh
#   可选 argv1: 指定 app 二进制绝对路径(WSL 视角)
#
# 发布版路径配置:
#   INTERCOM_WS  —— 工程工作区根,默认 /mnt/d/200-Person/leelen_v36。
#   把整个工程搬到新机器后,通常只改这一个变量(或 export 覆盖)。
#   产物/输入一律发布树自包含(imaging/inputs、imaging/output),不读 WS/tftpboot。
# =============================================================================
set -uo pipefail

# ====== 路径配置(发布版参数化) ======
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
. "$ROOT/env.sh"   # WS/SDK/ROOTFS/IMG/APP_SRC/IC_INPUTS/IC_OUT:export INTERCOM_WS 覆盖
# 主机工具层(macOS 必需):SDK 的 mksquashfs / *-strip 是 Linux ELF,stat 是 GNU 语法。
# imaging/hosttools/ 里同名包装把这三类透明重定向(ELF 走 Docker,stat 译 BSD);
# Linux 宿主机上包装内部直接 exec 原生工具,零开销。放在 PATH 最前,脚本正文不必改。
PATH="$ROOT/imaging/hosttools:$PATH"; export PATH
APPSRC="${IC_APP_SRC:-$APP_SRC}"
APP="${1:-$APPSRC/build/leelen_intercom}"
WK=/tmp/imgwork
mkdir -p "$WK"

[ -x "$APP" ] || { echo "[ERR] app 不存在/不可执行: $APP"; exit 1; }
echo "== App: $APP ($(stat -c %s "$APP") B) =="
echo "== 时间戳: $(date '+%Y-%m-%d %H:%M:%S') =="

# ---------------------------------------------------------------------------
# 打包定时:把打进镜像的文件 mtime 钉到同一时刻,让 make_release 幂等 —— 重跑产出
# 逐字节相同,README/flash 脚本里记录的 md5 才有意义。squashfs 的 inode 时间与 jffs2
# 节点时间都取自文件 mtime,不钉则每次构建都变(cp -f app 也会刷新 mtime)。
# ---------------------------------------------------------------------------
FIXED_TIME=202311140000.00
pin_mtimes() { find "$@" -exec touch -h -t "$FIXED_TIME" {} + 2>/dev/null || true; }

# ---------------------------------------------------------------------------
# 0) 应用 rootfs 产品化 overlay(干净 SDK 也能一台命令产品化;幂等)
#    rc.local / wifi_driver.sh / wpa_supplicant.conf / lib modules / 运维工具
#    原厂文件首次覆盖前备份到 $ROOTFS/rootfs/.product_backup/
# ---------------------------------------------------------------------------
echo; echo "########## [0/6] rootfs 产品化 overlay (sdk_patch/apply_rootfs_patch.sh) ##########"
bash "$ROOT/imaging/sdk_patch/apply_rootfs_patch.sh" || { echo "[ERR] rootfs overlay 应用失败"; exit 1; }

# ---------------------------------------------------------------------------
# 1) 同步最新 app + fw_env 工具进 rootfs(两个版本共用的源)
# ---------------------------------------------------------------------------
echo; echo "########## [1/6] 同步 app + fw_printenv/fw_setenv ##########"
cp -f "$APP" "$ROOTFS/rootfs/usr/bin/leelen_intercom"
chmod 755 "$ROOTFS/rootfs/usr/bin/leelen_intercom"
md5sum "$ROOTFS/rootfs/usr/bin/leelen_intercom"

# 黄金输入 -> IC_OUT(自给自足:assemble 的 T 目录 + tftp 根都需要它们;
# 不进 WS/tftpboot,发布树 imaging/inputs 即唯一源)
mkdir -p "$IC_OUT"
for f in u-boot.bin uImage uImage.initrd data.jffs2 logo.bin; do
  cp -f "$IC_INPUTS/$f" "$IC_OUT/" 2>/dev/null \
    || { echo "[ERR] 黄金输入缺失: imaging/inputs/$f"; exit 1; }
done
echo "黄金输入已同步到输出目录: $IC_OUT"
ls -l "$IC_OUT"/u-boot.bin "$IC_OUT"/uImage "$IC_OUT"/uImage.initrd "$IC_OUT"/data.jffs2 2>/dev/null

# fw_printenv/fw_setenv(u-boot env 用户态读写,放 root 分区:sbin)
# 前置: imaging/inputs/_fwenv/ 已由 imaging/build_fwenv.sh 构建(随仓库走)
if [ -x "$IC_INPUTS/_fwenv/fw_printenv" ]; then
  cp -f "$IC_INPUTS/_fwenv/fw_printenv" "$ROOTFS/rootfs/sbin/fw_printenv"
  cp -f "$IC_INPUTS/_fwenv/fw_setenv"   "$ROOTFS/rootfs/sbin/fw_setenv"
  chmod 755 "$ROOTFS/rootfs/sbin/fw_printenv" "$ROOTFS/rootfs/sbin/fw_setenv"
  printf '# S1E AK37E NEW layout: ENV 4096B 单份 @ /dev/mtd1 (4K@0x74000)\n/dev/mtd1  0x0  0x1000  0x1000  1\n' \
      > "$ROOTFS/rootfs/etc/fw_env.config"
  chmod 644 "$ROOTFS/rootfs/etc/fw_env.config"
  echo "fw_printenv/fw_setenv synced -> /sbin (+ /etc/fw_env.config)"
else
  echo "[WARN] imaging/inputs/_fwenv/fw_printenv 不存在(先跑 imaging/build_fwenv.sh),跳过 fw_env 工具"
fi

# ---------------------------------------------------------------------------
# 1.5) 主题素材(实体磁贴背景 PNG)→ v1 initramfs 的 rootfs 树 + v2 DATA 分区 data.jffs2
#      IC_THEME_DIR=/data/theme/theme_default(ic_common.h)写死,故:
#        v1(initramfs,无 DATA 分区可挂):文件打进 rootfs 树的 /data
#        v2(flash boot):预置进 DATA 分区镜像 data.jffs2
# ---------------------------------------------------------------------------
echo; echo "########## [1.5/6] 同步主题素材 ##########"
THEME_TGZ="$IC_INPUTS/theme_default_dedup.tgz"
if [ -f "$THEME_TGZ" ]; then
    rm -rf "$WK/th" "$WK/j2d"; mkdir -p "$WK/th" "$WK/j2d/theme/theme_default"
    tar -xzf "$THEME_TGZ" -C "$WK/th" || { echo "[ERR] theme tgz 解包失败"; exit 1; }
    # v1 initramfs:主题【不进】rootfs 树 —— RAM boot 的 initrd 窗口被 u-boot 写死成
    #   0x82800000..0x83000000(上面就是 CMA,8MB 整),加了监控 app 后 cpio 已 ~7.4MB,
    #   再塞 1.5MB 主题就顶穿 CMA(2026-09-23 实测 make_release 在 [3/6] 直接报
    #   "initrd-end 撞 CMA!")。v1 里磁贴退化成纯色底,可接受。
    rm -rf "$ROOTFS/rootfs/data"
    mkdir -p "$ROOTFS/rootfs/data"
    # (历史:曾在 rootfs 树 /data/theme/theme_default 预置主题,仅 v1 受益,已移除)
    # v2 DATA 分区:jffs2 根被挂到 /data,根下 theme/theme_default/** 即 /data/theme/theme_default/**
    cp -a "$WK/th/." "$WK/j2d/theme/theme_default/"
    pin_mtimes "$WK/j2d"
    mkfs.jffs2 -d "$WK/j2d" -s 256 -e 8192 -m none --faketime -o "$IC_OUT/data.jffs2" >/dev/null 2>&1 \
      || mkfs.jffs2 -d "$WK/j2d" -s 256 -e 8192 -m none --faketime -o "$IC_OUT/data.jffs2"
    echo "data.jffs2(含 theme)  $(stat -c %s "$IC_OUT/data.jffs2") B  (cap 6.2M)"
    rm -rf "$WK/th" "$WK/j2d"
else
    echo "[WARN] $THEME_TGZ 缺失,实体磁贴背景图不打包"
fi

# ---------------------------------------------------------------------------
# 1) v1: initramfs_mini.cpio.gz(瘦身 rootfs,内嵌最新 app)
# ---------------------------------------------------------------------------
echo; echo "########## [2/6] v1 initramfs_mini.cpio.gz ##########"
pin_mtimes "$ROOTFS/rootfs"
bash "$ROOT/imaging/sdk_patch/mk_initramfs_mini.sh" || { echo "[ERR] initramfs build 失败"; exit 1; }
cp -f "$ROOTFS/initramfs_mini.cpio.gz" "$IC_OUT/initramfs_mini.cpio.gz"

# ---------------------------------------------------------------------------
# 2) v1: dtb.initrd4(基板 dtb + usb_wifi + mmc1/2 disable + pwm0 + ION 4M +
#         initrd-start/end 随 cpio 真实尺寸)
# ---------------------------------------------------------------------------
echo; echo "########## [3/6] v1 dtb.initrd4 ##########"
bash "$ROOT/imaging/sdk_patch/_mk_wifi_dtb.sh" || { echo "[ERR] wifi dtb build 失败"; exit 1; }
cp -f "$IMG/dtb.initrd4" "$IC_OUT/dtb.initrd4"

echo "--- v1 三件套 ---"
ls -l "$IC_OUT/uImage.initrd" "$IC_OUT/initramfs_mini.cpio.gz" "$IC_OUT/dtb.initrd4"

# ---------------------------------------------------------------------------
# 3) v2: root.sqsh4 / usr.sqsh4.new / config.jffs2 / dtb_flash_wifi / env
# ---------------------------------------------------------------------------
echo; echo "########## [4/6] v2 flash 分区镜像 ##########"

# 3a] root.sqsh4: rootfs 去 usr/* 去 etc/config/* 去 /data 内容(仅留挂载点空目录)
#     /data 是 DATA 分区(main.sh 挂 jffs2)的挂载点;theme 素材已进 data.jffs2,
#     root.sqsh4 若打包 /data/theme(2.1M)会击穿 ROOTFS 2M cap。
rm -rf "$WK/rt"; mkdir -p "$WK/rt"
cp -a "$ROOTFS/rootfs/." "$WK/rt/"
rm -rf "$WK/rt/usr/"* "$WK/rt/etc/config/"* "$WK/rt/data"
# 3a-0] .product_backup 是 apply_rootfs_patch.sh 的脚手架(原厂文件备份 + 每次运行都重写、
#   带时间戳的 APPLY.log,812K)——绝不能进固件:既白占分区,又让每次构建 md5 都变。
rm -rf "$WK/rt/.product_backup"
mkdir -p "$WK/rt/data"
# 3a-1] /lib/modules 砍掉(2.8M 原始 / ~0.9M 压缩):这是 mdev 热插拔用的冗余模块树,
#   产品版模块一律走 /usr/modules(mtd6)+rc.local 里显式 insmod(从不 modprobe 按名),
#   mk_initramfs_mini.sh 早就同规则砍它。2026-09-23:不砍则 root.sqsh4 2.19M 顶穿
#   ROOTFS 2M 分区,assemble_v4 直接 [OVERFLOW] 拒绝出整片镜像。
rm -rf "$WK/rt/lib/modules"
# uClibc .so.0 别名族修复(2026-09-17 固化进主链路):工作树 rootfs/lib 的
# ld-uClibc.so.0/libc.so.0/libstdc++.so.6 等别名被 cp/打包压平丢失,动态 app
# (leelen_intercom, ELF interpreter /lib/ld-uClibc.so.0)exec 报 "not found"。
# 在 ext4 stage 里 ln -sf(零体积),mksquashfs 才会把链接写进镜像。
# 只补"真身存在"的别名;真身缺则跳过并告警。
for spec in \
  'ld-uClibc.so.0:ld-uClibc.so.1' \
  'libc.so.0:libuClibc-1.0.28.so' \
  'libstdc++.so.6:libstdc++.so.6.0.20' \
  'libgcc_s.so.0:libgcc_s.so.1' \
  'libatomic.so.1:libatomic.so.1.1.0' \
  'libcharset.so.1:libcharset.so.1.0.0' \
  'libiconv.so.2:libiconv.so.2.5.1' \
  'libitm.so.1:libitm.so.1.0.0' \
  'libiw.so.30:libiw.so.30.?.?' \
  'libtirpc.so.3:libtirpc.so.3.0.0' \
  ; do
  a="${spec%%:*}"; t="${spec##*:}"
  real="$(echo "$WK/rt/lib/"$t)"
  # shell 通配:找到第一个匹配的真身
  target="$(ls $WK/rt/lib/$t 2>/dev/null | head -1)"
  if [ -n "$target" ] && [ -e "$target" ]; then
    [ -e "$WK/rt/lib/$a" ] || ln -s "$(basename "$target")" "$WK/rt/lib/$a"
  fi
done
# /etc/resolv.conf 与 /etc/TZ → 指向可写的 CONFIG 分区(jffs2 挂到 /etc/config):
# 根是只读 squashfs,而解析器只认 /etc/resolv.conf、时区只认 /etc/TZ(或 TZ 环境变量)。
# udhcpc 的 default.script 已经把 DNS 写进 /etc/config/resolv.conf(RESOLV_CONF 指那里),
# 应用启动时也会补 TZ/DNS —— 这里只补两条零体积软链,把两边接通。
# 2026-09-19 用户:「添加 /etc/resolv.conf」(此前设备无 DNS:域名解析全失败)。
[ -e "$WK/rt/etc/resolv.conf" ] || ln -s /etc/config/resolv.conf "$WK/rt/etc/resolv.conf"
[ -e "$WK/rt/etc/TZ" ]          || ln -s /etc/config/TZ          "$WK/rt/etc/TZ"
ls -l "$WK/rt/etc/resolv.conf" "$WK/rt/etc/TZ"

# 收紧:必须存在的两个(无它们 app 必 not found),失败即报错退出
for a in ld-uClibc.so.0 libc.so.0; do
  if [ ! -e "$WK/rt/lib/$a" ]; then echo "[ERR] $a 软链补全失败"; exit 1; fi
done
# 定时必须在所有 ln -s / rm 之后:建删目录项会刷新父目录 mtime(踩过:软链在 pin 之后建,
# /lib /etc 的目录时间随构建时刻变 → root.sqsh4 md5 每次都不同)
pin_mtimes "$WK/rt"
mksquashfs "$WK/rt/" "$ROOTFS/root.sqsh4" -noappend -comp xz -mkfs-time 1700000000 -all-time 1700000000 -quiet >/dev/null 2>&1 \
  || mksquashfs "$WK/rt/" "$ROOTFS/root.sqsh4" -noappend -comp xz -mkfs-time 1700000000 -all-time 1700000000
echo "--- root.sqsh4 内 uClibc 软链抽查 ---"
unsquashfs -ll "$ROOTFS/root.sqsh4" 2>/dev/null | grep -E "lib/(ld-uClibc\.so\.0|libc\.so\.0|libstdc\+\+\.so\.6)$" | awk '{print "   ", $NF}' || true
rm -rf "$WK/rt"
echo "root.sqsh4  $(stat -c %s "$ROOTFS/root.sqsh4") B  (cap 2097152)"

# 3b] usr.sqsh4.new: 【厂方产品镜像】为基线 + 换成我们的 app。
#   ★ 2026-09-25 事故教训(真机踩过):此前用 SDK 树($ROOTFS/rootfs/usr)组装,产物少了
#     23 个厂方工具 —— wpa_supplicant/wpa_cli/iwconfig/hostapd/iw*/ak_ddr_param/传感器
#     脚本…… 烧进 mtd6 后设备"能起但 wlan0 关联不上、telnetd/ftpd 也连带受影响",
#     只能拆机用串口救回。**厂方 /usr 是产品镜像,比 SDK 派生版本多一批系统工具,
#     不能用 SDK 树替代**。基线 = imaging/inputs/usr_base.sqsh4(取自设备 mtd6 备份)。
USR_BASE="$IC_INPUTS/usr_base.sqsh4"
rm -rf "$WK/us"; mkdir -p "$WK/us/usr"
if [ -f "$USR_BASE" ]; then
    rm -rf "$WK/us_base"
    unsquashfs -d "$WK/us_base" -f "$USR_BASE" >/dev/null 2>&1 \
      || { echo "[ERR] 解包厂方 /usr 基线失败: $USR_BASE"; exit 1; }
    cp -a "$WK/us_base/." "$WK/us/usr/"
    rm -rf "$WK/us_base"
    echo "usr 基线: 厂方产品镜像 $(stat -c %s "$USR_BASE") B"
else
    # 没有基线时退回 SDK 树,但**大声警告**:这样出来的镜像很可能缺厂方工具
    cp -a "$ROOTFS/rootfs/usr/." "$WK/us/usr/"
    echo "[WARN] 缺厂方 /usr 基线($USR_BASE):回退用 SDK 树组装。"
    echo "[WARN] 该树不含 wpa_supplicant/iwconfig/hostapd 等厂方工具,烧上去设备会掉 WiFi ——"
    echo "[WARN] 从设备 mtd6 备份截一份存成 $USR_BASE 再重跑。"
fi
cp -f "$APP" "$WK/us/usr/bin/leelen_intercom"
chmod 755 "$WK/us/usr/bin/leelen_intercom"
# NOR 烧写器随固件走(2026-10-01):Web OTA(/api/update/apply)用它刷 mtd6,
# 设备上有了就不再需要每次从电脑侧传(imaging/captures/mtdw 同源编译)
if [ -f "$ROOT/imaging/captures/mtdw" ]; then
    cp -f "$ROOT/imaging/captures/mtdw" "$WK/us/usr/bin/mtdw"
    chmod 755 "$WK/us/usr/bin/mtdw"
fi
# HTTPS 下载器随固件走(2026-10-01):OTA 的 /api/update/check|download 用它
# 直连 GitHub(imaging/https_get.c 编译产物,组合厂方 busybox ssl_client)
if [ -f "$ROOT/imaging/https_get" ]; then
    cp -f "$ROOT/imaging/https_get" "$WK/us/usr/bin/https_get"
    chmod 755 "$WK/us/usr/bin/https_get"
fi
# 生效驱动以 sdk_patch overlay 为准(用户选定原厂版;64K 修复版留作备选)
if [ -f "$ROOT/imaging/sdk_patch/rootfs_overlay/usr/modules/atbm6032.ko" ]; then
    cp -f "$ROOT/imaging/sdk_patch/rootfs_overlay/usr/modules/atbm6032.ko" "$WK/us/usr/modules/atbm6032.ko"
fi
pin_mtimes "$WK/us"
# 3b-0] 厂方工具自检:缺任一就【拒绝出镜像】。这些是设备能不能上网/能不能被远程管的关键,
#   而且丢了要拆机(2026-09-25 就是靠串口救的),绝不能让"看着能启动"的镜像流出去。
for f in sbin/wpa_supplicant sbin/wpa_cli sbin/iwconfig sbin/iwlist sbin/hostapd \
         sbin/telnetd sbin/ftpd sbin/ntpd bin/lrz; do
    p="$WK/us/usr/$f"
    [ -e "$p" ] || [ -L "$p" ] || { echo "[ERR] usr 镜像缺厂方工具: $f"; echo "     基线应为厂方产品镜像($USR_BASE),不是 SDK 树。拒绝出镜像。"; exit 1; }
done
echo "厂方工具自检: OK(wpa_supplicant/iw*/hostapd/telnetd/ftpd/ntpd/lrz 都在)"
# 3b-1] 发布路径 strip(2026-09-19):加了监控(RTSP 客户端+硬解)后 app 顶破 APP 分区
#    (usr.sqsh4 5.34MB > 5MB cap)。开发用的 app/build/leelen_intercom 保持带符号
#    (崩溃探针要靠符号定位),只 strip 打进镜像的这一份。
STRIP="$(command -v arm-anykav500-linux-uclibcgnueabi-strip 2>/dev/null || echo "${TCB:-}/arm-anykav500-linux-uclibcgnueabi-strip")"
if [ -x "$STRIP" ]; then
  before=$(stat -c %s "$WK/us/usr/bin/leelen_intercom")
  "$STRIP" "$WK/us/usr/bin/leelen_intercom" || echo "[WARN] strip 失败,按原大小继续"
  after=$(stat -c %s "$WK/us/usr/bin/leelen_intercom")
  echo "app strip: $before -> $after B"
else
  echo "[WARN] 未找到 strip($STRIP),app 带符号进镜像(可能超 APP 分区)"
fi
rm -f "$WK/us/usr/bin/ak37e_lvgl_demo" "$WK/us"/usr/bin/ak_*_sample
# 3b-2] 容量清理(2026-09-28 用户授权)—— 与 build_usr_64k.sh / mk_initramfs_mini.sh **同一套**。
#   本步基线是厂方产品镜像(含 tree/atbm6031/传感器 ko),而我方 app 比厂方那份大 ~45KB:
#   不做清理则 2026-09-28 实测 usr.sqsh4 = 5246976 > 5242880,assemble_v4 直接 [OVERFLOW]
#   拒绝出整片镜像。两条打包路径曾各清各的、产生分叉 —— 改这里之前先看 build_usr_64k.sh。
#   依据(见 build_usr_64k.sh 注释):零脚本引用且 lsmod 从未出现;rz/sz 与 lrz/lsz 是同一二进制。
rm -f "$WK/us/usr/bin/tree" \
      "$WK/us/usr/modules/atbm6031.ko" "$WK/us/usr/modules/ak_image_capture.ko" \
      "$WK/us/usr/modules/sensor_tp9950.ko" "$WK/us/usr/modules/sensor_gc032a.ko" \
      "$WK/us/usr/modules/sensor_gc0308.ko" "$WK/us/usr/modules/sensor_gc0328.ko" \
      "$WK/us/usr/modules/ak_motor.ko" "$WK/us/usr/modules/ak_cs42l52.ko" \
      "$WK/us/usr/modules/ak_udc.ko" "$WK/us/usr/modules/ak_efuse.ko" \
      "$WK/us/usr/modules/ak_ramdisk.ko" "$WK/us/usr/modules/ak_adc_key.ko"
if [ -e "$WK/us/usr/bin/rz" ] && [ -e "$WK/us/usr/bin/lrz" ]; then
    rm -f "$WK/us/usr/bin/rz"; ln -sf lrz "$WK/us/usr/bin/rz"
fi
if [ -e "$WK/us/usr/bin/sz" ] && [ -e "$WK/us/usr/bin/lsz" ]; then
    rm -f "$WK/us/usr/bin/sz"; ln -sf lsz "$WK/us/usr/bin/sz"
fi
# 分叉哨兵:这三样只要有一个还在,说明清理没跑/基线换了,点名出来。
for probe in bin/tree modules/atbm6031.ko modules/sensor_tp9950.ko; do
    [ ! -e "$WK/us/usr/$probe" ] || { echo "[ERR] 容量清理没生效:$probe 仍在"; exit 1; }
done
echo "容量清理: tree/atbm6031/传感器ko 已剔除,rz/sz 已转符号链接"
# 3b-0] atbm6032.ko 64K RX 修复版断言(2026-09-18 固化):
#    否则烧旧板 WiFi 必现 wsm->len/RecvLength=0 掉链(原厂 d72023af 818832B 无该修复)。
#    真源=rootfs_overlay/usr/modules/atbm6032.ko(apply_rootfs_patch.sh 已注入)。
# 驱动版本二选一(2026-09-24 起可切换):
#   * 64K RX 修复版(项目重建,修扫描吞大帧/掉链) md5 35b4e8c0…
#   * 原厂原版(保真对照用)                md5 d72023af…
# 切换方式:把想要的那份覆盖到 rootfs_overlay/usr/modules/atbm6032.ko(两份都随仓库走)。
ATBM_MD5="$(md5sum "$WK/us/usr/modules/atbm6032.ko" 2>/dev/null | cut -d' ' -f1)"
case "$ATBM_MD5" in
  35b4e8c01345b4cdc4cf1ac11167fe88) echo "atbm6032.ko = 64K RX 修复版(项目版)" ;;
  d72023af4b2ec144b5361fb208a75924) echo "atbm6032.ko = 原厂原版(用户指定对照)" ;;
  *) echo "[ERR] 未知的 atbm6032.ko(md5 $ATBM_MD5):既不是 64K 修复版也不是原厂版,拒绝打包。"
     echo "     overlay 目录里应放 atbm6032.ko(生效那份);另有 atbm6032_64k_rx.ko 备选。"
     exit 1 ;;
esac
echo "atbm6032.ko 已校验 ($(stat -c %s "$WK/us/usr/modules/atbm6032.ko") B, md5 $ATBM_MD5)"
mksquashfs "$WK/us/usr" "$ROOTFS/usr.sqsh4.new" -noappend -comp xz -mkfs-time 1700000000 -all-time 1700000000 -quiet >/dev/null 2>&1 \
  || mksquashfs "$WK/us/usr" "$ROOTFS/usr.sqsh4.new" -noappend -comp xz -mkfs-time 1700000000 -all-time 1700000000
rm -rf "$WK/us"
echo "usr.sqsh4.new  $(stat -c %s "$ROOTFS/usr.sqsh4.new") B  (cap 5242880)"
# 3b-3] 产物级守门:GT911 RST/INT 握手必须真的在【打出来的镜像】里。
#   2026-09-28 触摸失效的根因就是这条:打包基线 usr_base.sqsh4 里有握手
#   (md5 52d27fb5),而设备在跑的那份是另一条分叉打出来的 —— 没有握手,
#   /usr/sbin/service.sh 是 171B 的厂方原件,于是每次开机触摸全死、
#   而且"文件一个没少、校验全绿",纯文本丢失根本查不出来。故验产物,不验源。
rm -rf "$WK/svcchk"; mkdir -p "$WK/svcchk"
unsquashfs -f -d "$WK/svcchk" "$ROOTFS/usr.sqsh4.new" sbin/service.sh >/dev/null 2>&1
if grep -q gpio68 "$WK/svcchk/sbin/service.sh" 2>/dev/null; then
  echo "产物守门: usr.sqsh4.new 内 sbin/service.sh 含 GT911 握手  OK"
else
  echo "[ERR] 产物 usr.sqsh4.new 的 sbin/service.sh 缺 GT911 RST/INT 握手(gpio68)"
  echo "      基线应为 imaging/inputs/usr_base.sqsh4(md5 52d27fb5…);拒绝出镜像。"
  rm -rf "$WK/svcchk"
  exit 1
fi
rm -rf "$WK/svcchk"
if [ "$(stat -c %s "$ROOTFS/usr.sqsh4.new")" -gt 5242880 ]; then
  # 硬门:原先只 WARN,后面 assemble_v4 才 [OVERFLOW] 拒绝,报错点离病因太远。
  echo "[ERR] usr.sqsh4.new 超 APP 分区 5M($(stat -c %s "$ROOTFS/usr.sqsh4.new") > 5242880)"
  echo "      先跑 3b-2 的容量清理,再考虑砍 app(看 build_usr_64k.sh 与 app/CMakeLists.txt)"
  exit 1
fi

# 3c] config.jffs2: root 平铺 app.sh + wpa_supplicant.conf(mount 到 /etc/config 后路径正确)
#     真实 wpa 配置含 PSK 不入库(已 gitignore):本机有就用,缺失回退 .example 占位并告警
rm -rf "$WK/cfg"; mkdir -p "$WK/cfg"
WPACFG="$ROOTFS/rootfs/etc/config/wpa_supplicant.conf"
if [ ! -f "$WPACFG" ]; then
    WPACFG="$ROOTFS/rootfs/etc/config/wpa_supplicant.conf.example"
    echo "[WARN] 无真实 wpa_supplicant.conf(含 PSK 不入库),打包用 example 占位 —— 烧前务必替换!"
fi
cp -f "$WPACFG" "$WK/cfg/wpa_supplicant.conf"
printf '#!/bin/sh\n[ -x /usr/bin/leelen_intercom ] && /usr/bin/leelen_intercom &\n' > "$WK/cfg/app.sh"
chmod 644 "$WK/cfg/wpa_supplicant.conf"; chmod 755 "$WK/cfg/app.sh"
pin_mtimes "$WK/cfg"
mkfs.jffs2 -d "$WK/cfg" -s 256 -e 8192 -m none --faketime -o "$IMG/config.jffs2" >/dev/null 2>&1 \
  || mkfs.jffs2 -d "$WK/cfg" -s 256 -e 8192 -m none --faketime -o "$IMG/config.jffs2"
rm -rf "$WK/cfg"
echo "config.jffs2  $(stat -c %s "$IMG/config.jffs2") B"

# 3d] dtb_flash_wifi: dtb.initrd4 上把 initrd-start/end 清零(flash 无 initramfs)
python3 "$ROOT/imaging/sdk_patch/patch_initrd.py" "$IMG/dtb.initrd4" 0 0 "$IMG/dtb_flash_wifi.dtb" || exit 1
cp -f "$IMG/dtb_flash_wifi.dtb" "$IC_OUT/dtb_flash_wifi.dtb"
echo "dtb_flash_wifi.dtb  $(stat -c %s "$IMG/dtb_flash_wifi.dtb") B"

# 3e] env_v4.img: NEW 布局 + root=/dev/mtdblock4 (发布树脚本,非 tftpboot 副本)
python3 "$ROOT/imaging/gen_env_v4.py" "$IC_OUT/env_v4.img"
echo "env_v4.img  $(stat -c %s "$IC_OUT/env_v4.img") B"

# 3f] 单分区镜像同步到输出目录(IC_OUT 同时是 tftp 根,flash_usr.sh 从这里取 usr.sqsh4.new)。
#   不搬的话 build_* 段只写到 $ROOTFS/$IMG,IC_OUT 里会留上一次(甚至别的树跑出来的)旧镜像 ——
#   flash_usr.sh 校验的是"本地文件自己的 md5",旧文件自己跟自己比永远通过,烧进去就是旧 app。
for f in root.sqsh4 usr.sqsh4.new; do
  cp -f "$ROOTFS/$f" "$IC_OUT/$f" || { echo "[ERR] 同步 $f 到输出目录失败"; exit 1; }
  echo "同步 $f -> $IC_OUT  $(stat -c %s "$IC_OUT/$f") B  md5 $(md5sum "$IC_OUT/$f" | cut -d' ' -f1)"
done
if [ -f "$IMG/config.jffs2" ]; then
  cp -f "$IMG/config.jffs2" "$IC_OUT/config.jffs2"
  echo "同步 config.jffs2 -> $IC_OUT  $(stat -c %s "$IC_OUT/config.jffs2") B"
fi

# ---------------------------------------------------------------------------
# 4) v2: 组装 B_full_16MB_v4.bin + 全区自检
# ---------------------------------------------------------------------------
echo; echo "########## [5/6] 组装 B_full_16MB_v4.bin ##########"
python3 "$ROOT/imaging/assemble_v4.py" "$IC_OUT" "$SDK" "$IC_OUT/B_full_16MB_v4.bin" || exit 1
echo "########## [5+] 刷新分区烧录切片(output/_imgwork/slices/ 与装配同源) ##########"
python3 "$ROOT/imaging/split_v4.py" "$IC_OUT/_imgwork/slices" "$SDK" || { echo "[ERR] split_v4.py 切片失败"; exit 1; }
echo "切片已刷新: $(ls -1 "$IC_OUT/_imgwork/slices/"*.bin | wc -l) 个分区 bin + manifest(burn_parts_v4 读取源)"

# ---------------------------------------------------------------------------
echo; echo "==================== 完成 ===================="
ls -l "$IC_OUT/initramfs_mini.cpio.gz" "$IC_OUT/dtb.initrd4" "$IC_OUT/B_full_16MB_v4.bin"
echo
echo "[v1] RAM boot 三件套(tftp 加载地址固定):"
echo "     tftp 0x80008000 uImage.initrd; tftp 0x82800000 initramfs_mini.cpio.gz; tftp 0x81300000 dtb.initrd4; bootm 0x80008000 - 0x81300000"
echo "[v2] Flash 整片:  $IC_OUT/B_full_16MB_v4.bin"
echo "     u-boot: setenv serverip 192.168.50.220; tftp \${loadaddr} B_full_16MB_v4.bin; sf probe; sf erase 0 1000000; sf update \${loadaddr} 0 \${filesize}"
echo "[v3] 单分区烧录(推荐:跳过 UBOOT/ENV 生死区,每区烧完 crc32 回读校验,断电只坏该区):"
echo "     cd $ROOT/imaging"
echo "     python3 burn_parts_v4.py                        # 默认七区 DTB/KERNEL/ROOTFS/CONFIG/APP/LOGO/DATA"
echo "     python3 burn_parts_v4.py --parts APP            # 只重烧指定一区(如改完 app)"
echo "     改 LOGO 首次须: python3 burn_parts_v4.py --parts ENV LOGO   # 新 mtdparts 才有 LOGO 分区"
echo "     前置: u-boot 已联网 tftp(serverip 由 --host 决定,默认 192.168.50.220;TFTP 根目录 = $IC_OUT)"
echo "     串口: Windows 默认 COM3;macOS 自动探测 USB 串口(--port 可指定,--host auto 自动取宿主 IP)"