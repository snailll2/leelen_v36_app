#!/usr/bin/env bash
# =============================================================================
# relocate.sh — 把构建/烧录脚本里硬编码的旧工作区路径一次性替换为新路径
#
# 整套 imaging/ 工具在开发机上硬编码了工作区根:
#     Linux(WSL 视角): /mnt/d/200-Person/leelen_v36
#     Windows(python 视角): D:\200-Person\leelen_v36
# 迁移到新机器 / 新目录发布后,在 imaging/ 目录下执行:
#     bash scripts/relocate.sh /新/工作区/根           (WSL 视角,Linux 路径)
#     bash scripts/relocate.sh --win 'D:\proj\s1e'     (Windows 路径)
# 它会把所有 .sh/.py 中的对应旧前缀替换为新前缀,并打印改动清单。
# =============================================================================
set -euo pipefail
cd "$(dirname "$0")/.."                      # imaging/

OLD_LINUX='/mnt/d/200-Person/leelen_v36'
OLD_WIN='D:\200-Person\leelen_v36'

if [ "${1:-}" = "--win" ]; then
    NEW="${2:?需要新 Windows 路径,例: --win 'D:\\proj\\s1e'}"
    MODE=win
    OLD="$OLD_WIN"
else
    NEW="${1:?用法: bash scripts/relocate.sh <新根/WSL视角> <或> --win '<D:\\新\\根>'}"
    MODE=linux
    OLD="$OLD_LINUX"
fi

echo "== [$MODE] 替换 $OLD -> $NEW =="
n=0
while IFS= read -r f; do
    if grep -qF "$OLD" "$f"; then
        sed -i "s|$OLD|$NEW|g" "$f"
        echo "  [$MODE] $f"
        n=$((n+1))
    fi
done < <(find . -type f \( -name '*.sh' -o -name '*.py' \) )
echo "== 共改动 $n 个文件。之后用 git diff 复核后再提交。 =="