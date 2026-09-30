#!/bin/bash
# build_fwenv.sh — 交叉编译 fw_printenv/fw_setenv (u-boot tools/env)
# 用法: wsl bash /mnt/d/200-Person/leelen_intercom_opensrc/imaging/build_fwenv.sh
# 输出到 imaging/inputs/_fwenv/(随仓库走,不含 WS/tftpboot)
#
# 关键点:
#  * 静态链接(板子 rootfs 无 ld-uClibc.so.0,只有 .so.1;静态零依赖最稳)
#  * CONFIG_FILE 改指 /etc/fw_env.config(不改模板,用 sed 副本)
#  * **0xff-padding 兼容补丁**:本板 gen_env_v4.py 的 env 是"单NUL + 0xff pad"
#    (u-boot 原生 saveenv 是双 NUL)。fw_env 追加写的定位循环
#    `for(env=data; *env || *(env+1); ++env)` 只认双 NUL,遇 0xff 一路扫到边界
#    -> 误判 overflow。补丁:遇到 "\0 后跟 0xff" 也视为 env 末尾。
#  * 输出两份同名 binary: fw_printenv / fw_setenv(靠 argv[0] 区分行为)
set -e
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
. "$ROOT/env.sh"
UB="$OS/uboot"
T="$TC"
TCB="$T/bin"
CC="$TCB/arm-anykav500-linux-uclibcgnueabi-gcc"
export LD_LIBRARY_PATH="$T/lib"
WK=$(mktemp -d /tmp/fwenv.XXXXXX)
echo "workspace: $WK"

# --- 准备头文件副本:CONFIG_FILE 指 /etc/fw_env.config ---
sed 's|#define CONFIG_FILE     "./fw_env.config"|#define CONFIG_FILE     "/etc/fw_env.config"|' \
    "$UB/tools/env/fw_env.h" > "$WK/fw_env.h"

# --- fw_env.c 副本 + 0xff-padding 宽容补丁 ---
python3 - "$UB" "$WK" <<'PYEOF'
import sys
ub, wk = sys.argv[1], sys.argv[2]
src = open(f'{ub}/tools/env/fw_env.c').read()
OLD = "for (env = environment.data; *env || *(env + 1); ++env);"
NEW = ("for (env = environment.data; *env ||\n"
       "\t\t\t(*(env + 1) != '\\0' && (unsigned char)*(env + 1) != 0xff); ++env);")
assert src.count(OLD) == 1, f'pattern count={src.count(OLD)}'
src = src.replace(OLD, NEW)
open(f'{wk}/fw_env.c', 'w').write(src)
print('[patched fw_env.c tail-scan]')
PYEOF

cp "$UB/tools/env/fw_env_main.c" "$WK/"

cd "$UB"
SRCS="$WK/fw_env.c $WK/fw_env_main.c lib/crc32.c lib/ctype.c lib/linux_string.c common/env_attr.c common/env_flags.c"
echo "== compiling (static, patched) =="
"$CC" -O2 -static -DUSE_HOSTCC -idirafter include -idirafter tools/env -I "$WK" \
      -o "$WK/fw_printenv" $SRCS 2>"$WK/err.log" && echo "[gcc OK]" || { echo "[gcc FAIL]"; tail -30 "$WK/err.log"; exit 1; }
# strip(去 debug_info,减小 rootfs 占用)
"$TCB/arm-anykav500-linux-uclibcgnueabi-strip" "$WK/fw_printenv" 2>/dev/null || true
cp "$WK/fw_printenv" "$WK/fw_setenv"
file "$WK/fw_printenv"
ls -la "$WK/fw_printenv" "$WK/fw_setenv"
# 拷回发布树交付目录(黄金输入,随仓库走)
OUT="$IC_INPUTS/_fwenv"
mkdir -p "$OUT"
cp "$WK/fw_printenv" "$WK/fw_setenv" "$OUT/"
chmod +x "$OUT/fw_printenv" "$OUT/fw_setenv"
echo "== DONE -> $OUT =="