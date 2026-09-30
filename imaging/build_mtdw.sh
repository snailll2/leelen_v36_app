#!/bin/bash
# build_mtdw.sh — 用 Anyka WSL 工具链交叉编译静态 NOR 烧录器 mtdw
set -e
mkdir -p /usr/lib/i386-linux-gnu
ln -sf /usr/lib/i386-linux-gnu/libmpfr.so.6.1.0 /usr/lib/i386-linux-gnu/libmpfr.so.4 2>/dev/null
ln -sf /usr/lib/i386-linux-gnu/libmpc.so.3.2.1 /usr/lib/i386-linux-gnu/libmpc.so.2 2>/dev/null
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
. "$ROOT/env.sh"
TC="$TCB"
K="$OS"
D="$IC_INPUTS"     # mtdw.c 随仓库走(imaging/inputs/mtdw.c)
export PATH=$TC:$PATH
cd "$D"
rm -f mtdw mtdw.log
set +e
arm-anykav500-linux-uclibcgnueabi-gcc -static -O2 -I "$K/include/uapi" -I "$K/include" -o mtdw mtdw.c > mtdw.log 2>&1
echo "BUILD RC=$?" | tee -a mtdw.log
ls -l mtdw 2>/dev/null
readelf -h mtdw 2>/dev/null | grep -E "Class|Machine"
cat mtdw.log | tail -20
echo BUILDSCRIPT_DONE