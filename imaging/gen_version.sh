#!/bin/bash
# =============================================================================
# gen_version.sh — 生成 app/intercom/ic_version.h(发布版本号)
#
# 用户要求(2026-09-25):**每次发布更新版本号**。这里把号源放在 imaging/VERSION
# (三段的 主.次.修订),--bump 时 patch+1 并落盘;生成的头形如:
#     #define IC_VERSION_STR   "1.0.2+20260925-a1b2c3d4"
# 日期+git 短哈希用于现场对账(烧的是哪一版/哪天/哪次提交)。
#
# 用法:
#   bash imaging/gen_version.sh            # 用当前号生成(不升号)
#   bash imaging/gen_version.sh --bump     # 升 patch 后生成(发布用;release.sh 会调)
# =============================================================================
set -eu
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
VF="$ROOT/imaging/VERSION"
HDR="$ROOT/app/intercom/ic_version.h"

BUMP=0
[ "${1:-}" = "--bump" ] && BUMP=1

VER="$(cat "$VF" 2>/dev/null | tr -d ' \r\n' || true)"
[ -n "$VER" ] || VER="1.0.0"
# 三段式;只有两段(或一段)时补齐
case "$VER" in *.*.*) ;; *.*) VER="$VER.0" ;; *) VER="$VER.0.0" ;; esac
MAJ="${VER%%.*}"; REST="${VER#*.}"; MIN="${REST%%.*}"; PAT="${REST#*.}"

if [ "$BUMP" = 1 ]; then
    VER="$MAJ.$MIN.$((PAT + 1))"
    printf '%s\n' "$VER" > "$VF"
fi

DATE="$(date +%Y%m%d)"
if git -C "$ROOT" rev-parse --short=8 HEAD >/dev/null 2>&1; then
    HASH="$(git -C "$ROOT" rev-parse --short=8 HEAD)"
    DIRTY=""
    [ -n "$(git -C "$ROOT" status --porcelain 2>/dev/null)" ] && DIRTY="-dirty"
else
    HASH="nogit"; DIRTY=""
fi
FULL="$VER+$DATE-$HASH$DIRTY"

cat > "$HDR" <<EOF
/*
 * ic_version.h — 发布版本号(由 imaging/gen_version.sh 生成,每次发布自动递增)。
 * 本文件入库一份默认值,便于不跑脚本时直接编译;正式发布走 imaging/release.sh。
 * 格式: <主.次.修订>+<YYYYMMDD>-<git 短哈希>      号源: imaging/VERSION
 */
#ifndef IC_VERSION_H
#define IC_VERSION_H

#define IC_VERSION_STR   "$FULL"

#endif /* IC_VERSION_H */
EOF
echo "[ver] $FULL  ->  app/intercom/ic_version.h"
