#!/bin/bash
# flash_ram_boot.sh — 转发到发布树 authoritative 版本(单源防漂移)。
# 权威实现: imaging/flash_ram_boot.sh(读取 env.sh → IC_INPUTS/IC_OUT)。
# 用法与 imaging/ 版完全一致: [--no-build|--flash]
# 历史: 本文件曾是与 imaging/ 平行的旧副本(硬编码 WS/tftpboot + SDK 侧脚本),
#       已被拒绝; 任何修复只做在 imaging/ 版, 本文件保持不动。
exec bash "$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)/imaging/flash_ram_boot.sh" "$@"