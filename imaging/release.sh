#!/bin/bash
# =============================================================================
# release.sh — 一键发布(用户要求:每次发布自动升版本号)
#   1) 升版本号并生成 app/intercom/ic_version.h
#   2) Docker 交叉编译 app
#   3) make_release 打包出厂镜像(usr.sqsh4.new / B_full_16MB_v4.bin …)
# 用法:
#   bash imaging/release.sh              # 升 patch 号 → 编译 → 打包(标准发布)
#   bash imaging/release.sh --no-bump    # 不升号,重打同一版(仅重编译用)
# 烧写(第二步,持久化):
#   bash imaging/flash_usr.sh 192.168.50.239
# =============================================================================
set -eu
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"

BUMP=1
[ "${1:-}" = "--no-bump" ] && BUMP=0

echo "########## [1/3] 版本号 ##########"
if [ "$BUMP" = 1 ]; then bash imaging/gen_version.sh --bump; else bash imaging/gen_version.sh; fi
VER="$(grep -oE '"1?[0-9]+\.[0-9]+\.[0-9]+[^"]*"' app/intercom/ic_version.h | tr -d '"')"

echo "########## [2/3] 编译 app ##########"
bash imaging/build_app_docker.sh 2>&1 | tail -4

echo "########## [3/3] 打包出厂镜像 ##########"
bash imaging/make_release.sh 2>&1 | grep -E "usr.sqsh4.new|APP     |整片|完成" | tail -6

echo
echo "==================== 发布完成 ===================="
echo "  版本号     : $VER"
echo "  app md5    : $(md5sum app/build/leelen_intercom | cut -d' ' -f1)"
echo "  镜像 md5   : $(md5sum imaging/output/usr.sqsh4.new | cut -d' ' -f1)"
echo "  下一步烧写 : bash imaging/flash_usr.sh 192.168.50.239"
