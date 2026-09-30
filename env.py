#!/usr/bin/env python3
"""env.py — 发布链统一路径映射(Windows 宿主上的 python 工具用)。

SDK/BSP 不在本仓库(Anyka 闭源,随板分发)。换机器后二选一:
   1) set INTERCOM_WS=D:\\<新路径>\\leelen_v36    然后跑任何工具
   2) 改下面 WS 默认值
"""
import os

WS = os.environ.get("INTERCOM_WS") or r"D:\200-Person\leelen_v36"
SDK = os.path.join(WS, "anycloud_bsp", "ak-linux-sdk-main", "AnyCloud37E_SDK_V1.08")
ROOTFS = os.path.join(SDK, "rootfs")
APP_SRC = os.path.join(WS, "SDK_unpacked", "ak37e_lvgl8-main")

# 自包含构建布局(发布树内,不依赖 WS/tftpboot):
#   TFTP   — 仅作向后兼容别名,指向 IC_OUT(旧的 WS/tftpboot 不再使用)
#   IC_INPUTS — 黄金输入(u-boot.bin / uImage / uImage.initrd / data.jffs2 / _fwenv/)
#   IC_OUT    — 构建产物 + TFTP 根(见 imaging/make_release.sh)
REPO = os.path.dirname(os.path.abspath(__file__))   # env.py 位于仓库根
IC_INPUTS = os.path.join(REPO, "imaging", "inputs")
IC_OUT = os.path.join(REPO, "imaging", "output")
TFTP = IC_OUT