#!/bin/bash
# =============================================================================
# env.sh — 发布链统一路径映射(所有 app/ imaging 脚本 source 它)
# -----------------------------------------------------------------------------
# AnyCloud SDK / BSP / 交叉工具链均为安凯闭源、随板分发(见 docs/BUILD.md 前置依赖),
# 不进本仓库。仓库脚本从这里取它们在【外部工作区】的位置。默认值指向本机开发机
# 原始工作区;换机器(或换目录)后二选一:
#   1) export INTERCOM_WS=/mnt/d/<新路径>/leelen_v36   然后跑任何脚本
#   2) 直接改下面 WS 那一行
# 仓库自带部分(app 源码、web 工具)一律相对自身定位,不经过这里。
# =============================================================================
WS="${INTERCOM_WS:-/Users/snail/WORK/IOT/leelen_intercom_opensrc/sdk}"

SDK="$WS/anycloud_bsp/ak-linux-sdk-main/AnyCloud37E_SDK_V1.08"   # AnyCloud SDK(BSP)
ROOTFS="$SDK/rootfs"
IMG="$SDK/image"
OS="$SDK/os"
TFTP="$WS/tftpboot"   # 已弃用:脚本不再读它;tftp 根 = IC_OUT(见下)。仅保留兼容
# (APP_SRC 现在指向仓库自带 app 源码,定义见下方 REPO 处——避免默认取外部旧树)

# 交叉工具链:WS 侧(原开发机)优先;不存在时回落到发布树自带那份
# (imaging/inputs/toolchain/... —— 换机器后不必再配工具链路径,make_release 的
#  strip 步骤直接可用。CC 只在原生 Linux 构建设置里用,交叉编译走 build_app_docker.sh)
TC_WS="$WS/SDK/toolchain/arm-anykav500-linux-uclibcgnueabi-gcc-4.9.4_0.0.17_temp/toolchain/linux_extract/arm-anykav500-linux-uclibcgnueabi/arm-anykav500-linux-uclibcgnueabi"
TC_REPO_REL="imaging/inputs/toolchain/arm-anykav500-linux-uclibcgnueabi-gcc-4.9.4_0.0.17_temp/toolchain/arm-anykav500-linux-uclibcgnueabi/arm-anykav500-linux-uclibcgnueabi"
TC="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/$TC_REPO_REL"
[ -d "$TC_WS/bin" ] && TC="$TC_WS"
TCB="$TC/bin"
CC="$TCB/arm-anykav500-linux-uclibcgnueabi-gcc"

# ---------------------------------------------------------------------------
# 自包含构建布局(发布树内,不依赖 WS/tftpboot):
#   IC_INPUTS — 黄金输入: u-boot.bin / uImage / uImage.initrd / data.jffs2 / _fwenv/
#               (构建只读;已从旧 tftpboot 移入本仓库,随仓库走)
#   IC_OUT    — 构建产物 + TFTP 根(tftpd64 根目录设成它;旧 tftpboot 不再被引用)
# 发布树根 = env.sh 所在目录的上一级(本文件位于 <repo>/env.sh)
# ---------------------------------------------------------------------------
REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# app 源码 = 发布树自带的 app/(编译产物 app/build/leelen_intercom)。
# 2026-09-18 改:旧默认指外部 $WS/SDK_unpacked/ak37e_lvgl8-main(旧仓库镜像),
# make_release 不带 argv1 时会打包旧 app,切片"看着是旧的"。仓库自带 app 随仓库走。。
APP_SRC="$REPO/app"
IC_INPUTS="$REPO/imaging/inputs"
IC_OUT="$REPO/imaging/output"
