#!/bin/bash
# =============================================================================
# apply_rootfs_patch.sh — 把 rootfs 产品化补丁(overlay)应用到 AnyCloud SDK
# -----------------------------------------------------------------------------
# 背景:AnyCloud37E_SDK_V1.08 的 rootfs 是"出厂原厂"样子;本工程在其上做了一组
#       产品化修改(rc.local 全量重写 / wifi_driver.sh / wpa_supplicant.conf /
#       USB+WiFi kernel modules / 常用运维小工具)。这些改动此前只存在于工作区,
#       换一份干净 SDK 就全部丢失。
#
# 本脚本把 sdk_patch/rootfs_overlay/ 里的"权威产品文件"幂等地铺到 SDK rootfs 工作树
# ($ROOTFS/rootfs),让干净 SDK 一条命令即可产品化。只碰 root 分区工作树,
# 不碰 kernel/os/flash/u-boot env。
#
# 行为(默认=应用模式):
#   * 目标文件与 overlay 一致  -> 跳过(=)
#   * 目标文件不存在          -> 安装(+)
#   * 目标文件为其它内容      -> 首次备份进 $ROOTFS/rootfs/.product_backup/ 再覆盖(U)
#   --backup 目录保留的是【首次应用时】的原厂原件,后续重复运行不覆盖备份。
#
# 用法:
#   bash apply_rootfs_patch.sh            # 应用(幂等,可重复)
#   bash apply_rootfs_patch.sh -n         # dry-run,只打印将做什么,不写盘
#   bash apply_rootfs_patch.sh -c         # check:任一项未同步则 exit 1(CI 用)
#   bash apply_rootfs_patch.sh -r         # 仅打印已应用汇总(上次运行信息)
# =============================================================================
set -uo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
OV="$HERE/rootfs_overlay"

# 路径映射(INTERCOM_WS 覆盖)
[ -f "$HERE/../../env.sh" ] && . "$HERE/../../env.sh"
[ -n "${ROOTFS:-}" ] || { echo "[ERR] 无法定位 SDK rootfs:请先 export INTERCOM_WS=<工作区根>"; exit 2; }
ROOT="$ROOTFS/rootfs"
BACKUP="$ROOT/.product_backup"

MODE=apply   # apply | dry-run | check | report
for a in "$@"; do
  case "$a" in
    -n|--dry-run) MODE=dry-run ;;
    -c|--check)   MODE=check ;;
    -r|--report)  MODE=report ;;
    *) echo "[WARN] 忽略未知参数: $a" ;;
  esac
done

[ "$MODE" = report ] && { cat "$BACKUP/APPLY.log" 2>/dev/null || echo "(从未执行过 apply_rootfs_patch.sh)"; exit 0; }

[ -d "$ROOT" ] || { echo "[ERR] $ROOT 不存在(SDK rootfs 工作树缺失)"; exit 2; }
[ -d "$OV" ]   || { echo "[ERR] $OV 不存在(overlay 缺失)"; exit 2; }

need_exec() { echo "$1" | grep -Eq '^(etc/init.d/rc.local|usr/sbin/wifi_driver.sh|usr/bin/)'; }

ts() { date '+%Y-%m-%d %H:%M:%S'; }
n=0; inst=0; skip=0; up=0
CHANGED=0
for rel in $(cd "$OV" && find . -type f | sed 's|^\./||' | sort); do
  n=$((n+1))
  src="$OV/$rel"; dst="$ROOT/$rel"

  if [ -f "$dst" ] && cmp -s "$src" "$dst"; then
    skip=$((skip+1))
    [ "$MODE" != check ] && echo "   =  $rel"
    continue
  fi

  if [ ! -f "$dst" ]; then
    case "$MODE" in
      check) CHANGED=$((CHANGED+1)); echo "   MISS  $rel" ;;
      dry-run) inst=$((inst+1)); echo "   +  $rel (将安装)" ;;
      *) mkdir -p "$(dirname "$dst")"; cp -a "$src" "$dst"; inst=$((inst+1)); echo "   +  $rel" ;;
    esac
  else
    case "$MODE" in
      check) CHANGED=$((CHANGED+1)); echo "   CHG  $rel" ;;
      dry-run) up=$((up+1)); echo "   U  $rel (将覆盖,原文件将备份)" ;;
      *)
        mkdir -p "$BACKUP/$(dirname "$rel")"
        [ -f "$BACKUP/$rel" ] || cp -a "$dst" "$BACKUP/$rel"   # 首次原件保留
        cp -a "$src" "$dst"; up=$((up+1))
        echo "   U  $rel (原厂备份 -> .product_backup/$rel)"
        ;;
    esac
  fi

  need_exec "$rel" && chmod 755 "$dst" 2>/dev/null || true
done

case "$MODE" in
  check)
    echo; echo "==================== 校验 ===================="
    if [ "$CHANGED" -eq 0 ]; then echo "OK: 全部 $n 项均与 overlay 同步"; exit 0; fi
    echo "未同步: $CHANGED / $n 项"; exit 1
    ;;
  apply)
    echo; echo "==================== 应用完成 ===================="
    echo "overlay 项: $n   新装: $inst   覆盖升级: $up   已一致跳过: $skip"
    [ "$up" -gt 0 ] && echo "原厂备份(勿删): $BACKUP  —— 首次应用时的原件。"
    mkdir -p "$BACKUP"
    { echo "== APPLY $(ts) | 新装 $inst | 覆盖 $up | 一致 $skip | ROOT=$ROOT"; \
      (cd "$OV" && find . -type f | sed 's|^\./||' | sort | xargs md5sum); \
    } > "$BACKUP/APPLY.log" 2>/dev/null || true
    ;;
  dry-run)
    echo; echo "==================== dry-run ===================="
    echo "将应用 $((inst+up)) 项(新装 $inst / 覆盖 $up);$skip 项已一致,不改动。"
    ;;
esac
exit 0