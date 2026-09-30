#!/bin/bash
# =============================================================================
# _in_docker.sh — 在 Docker(x86-64 Debian bullseye)里跑一个 Linux-only 主机工具
#
#   用法:  _in_docker.sh <工具路径> [参数...]
#          <工具路径> 可以是宿主绝对路径(自动挂载),也可以是容器内路径
#          (如 /usr/sbin/mkfs.jffs2 —— 宿主上没有,就不挂)
#
# 背景:AnyCloud SDK 自带的主机工具都是 x86-64 / i386 Linux ELF,在 macOS 上
# 直接跑会 "exec format error" 或装载缺库。以前每个工具各写一个包装脚本,路径
# 一换就挂(曾因 $0 是相对路径导致 docker -v 卷名非法)。这里统一成一个运行器,
# 按参数自动推导挂载点。
#
# 挂载策略:容器内路径与宿主完全一致 —— 工具看到的绝对路径不变,产物直接落回宿主。
#   * 恒挂 /tmp(所有中间工作树都在这里)
#   * 工具自身所在目录(限宿主路径)
#   * 每个参数:若以 / 开头,向上找到最深的存在目录并挂它
#     (目标文件可能还不存在,所以挂其父目录而非自身)
# =============================================================================
set -uo pipefail

[ $# -ge 1 ] || { echo "用法: _in_docker.sh <tool> [args...]" >&2; exit 2; }
TOOL="$1"; shift

# Linux 宿主机(WSL/CI):这些工具本来就是原生 ELF,直接跑(不需要 Docker)
if [ "$(uname -s)" = "Linux" ]; then
    [ -x "$TOOL" ] || { echo "[ERR] 工具不存在/不可执行: $TOOL" >&2; exit 2; }
    exec "$TOOL" "$@"
fi

IMG="${HOSTTOOL_DOCKER_IMG:-s1e-hosttools:latest}"
HOST_TOOL=""
if [ -x "$TOOL" ]; then HOST_TOOL="$TOOL"; fi

mounts=(-v /tmp:/tmp)
declare -a seen=()

# 相对路径先转绝对:容器里只挂绝对目录,工具收到相对路径会 No such file
abs_path() {
    local p="$1" d b
    case "$p" in
        /*) printf '%s' "$p"; return ;;
    esac
    d="$(dirname "$p")"; b="$(basename "$p")"
    if [ -d "$d" ]; then ( cd "$d" && printf '%s/%s' "$(pwd)" "$b" ); else printf '%s' "$p"; fi
}

add_mount() {
    local p="$1" d
    d="$(dirname "$p")"
    while [ ! -d "$d" ] && [ "$d" != "/" ]; do d="$(dirname "$d")"; done
    [ "$d" = "/" ] && return 0
    local s
    for s in ${seen[@]+"${seen[@]}"}; do [ "$s" = "$d" ] && return 0; done
    seen+=("$d"); mounts+=(-v "$d:$d")
}

[ -n "$HOST_TOOL" ] && add_mount "$HOST_TOOL"

# 参数:绝对化后逐个补挂载(工具也拿绝对路径)
declare -a newargs=()
for a in "$@"; do
    case "$a" in
        /*) A="$a" ;;
        ./*|../*|*/*) A="$(abs_path "$a")" ;;
        *) A="$a" ;;
    esac
    newargs+=("$A")
    case "$A" in /*) add_mount "$A" ;; esac
done
if [ ${#newargs[@]} -gt 0 ]; then set -- "${newargs[@]}"; else set --; fi

exec docker run --rm --platform linux/amd64 ${mounts[@]+"${mounts[@]}"} "$IMG" "$TOOL" ${@+"$@"}
