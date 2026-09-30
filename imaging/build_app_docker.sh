#!/bin/bash
# =============================================================================
# build_app_docker.sh — 在 Docker(amd64 + OrbStack Rosetta)里用 Anyka 工具链
# 交叉编译自研 app(含 ic_sdp / ic_sdp_client)。
#
# 背景:Anyka GCC 4.9.4 是 x86-64 Linux ELF,Mac(arm64)不能原生跑。本机
# Docker(OrbStack)支持 Rosetta 模拟 amd64 容器,Docker Hub 直连被挡但有
# DaoCloud 镜像源。本地已有 docker.m.daocloud.io/library/debian:bullseye。
#
# 用法:  bash imaging/build_app_docker.sh
# 产物:  app/build/leelen_intercom (ARM uClibc 动态 ELF)
#
# 关键:
#   - 工具链放 imaging/inputs/toolchain/(gitignored,闭源不入库)
#   - 挂载 app/ 为容器内 /app;首次 cmake 在容器内生成 build/
#   - 容器内 apt 只装 cmake make(网络走 daocloud 源,已在镜像内配好)
# =============================================================================
set -e

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
TC_REL="imaging/inputs/toolchain/arm-anykav500-linux-uclibcgnueabi-gcc-4.9.4_0.0.17_temp/toolchain/arm-anykav500-linux-uclibcgnueabi/arm-anykav500-linux-uclibcgnueabi"
TC="$REPO/$TC_REL"
IMG="${INTERCOM_TC_IMG:-docker.m.daocloud.io/library/s1e-bullseye-cmake:latest}"

[ -d "$TC/bin" ] || { echo "ERR: 工具链缺失: $TC (先把 zip 解到 imaging/inputs/toolchain/)"; exit 9; }

echo "=== 工具链: $TC ==="
ls "$TC/bin/" | grep -m1 gcc

# 启动容器:挂载仓库根为 /ws,工具链在 /ws/imaging/inputs/toolchain
# 容器内工作目录 /ws/app。cmake 复用已有 build/ 的话清除 CMakeCache 中 host 编译痕迹
docker run --rm --platform linux/amd64 \
  -v "$REPO:/ws" \
  -w /ws/app \
  -e INTERCOM_TC="/ws/$TC_REL" \
  -e LD_LIBRARY_PATH="/ws/$TC_REL/lib" \
  -e PATH="/ws/$TC_REL/bin:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin" \
  -v "$REPO/imaging/_docker_build_inner.sh:/tmp/build.sh:ro" \
  "$IMG" bash /tmp/build.sh
echo "BUILD_RC=$?"
