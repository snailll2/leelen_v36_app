#!/bin/bash
#
# build_arm.sh — drive the intercom ARM cmake build with the AnyCloud toolchain.
# WSL script: run via  wsl bash build_arm.sh(在仓库 app/ 目录内)
set -x
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
T="${INTERCOM_TC:-/mnt/d/200-Person/leelen_v36/SDK/toolchain/arm-anykav500-linux-uclibcgnueabi-gcc-4.9.4_0.0.17_temp/toolchain/linux_extract/arm-anykav500-linux-uclibcgnueabi/arm-anykav500-linux-uclibcgnueabi}"
[ -d "$T/bin" ] || { echo "ERR: toolchain not found: $T (export INTERCOM_TC)"; exit 9; }
export PATH="$T/bin:$PATH"
export LD_LIBRARY_PATH="$T/lib"
cd "$ROOT" || exit 9

echo "=== which gcc ==="
command -v arm-anykav500-linux-uclibcgnueabi-gcc || echo "GCC-NOT-ON-PATH"
echo "=== bin dir listing (gcc lines) ==="
ls -la "$T/bin/" | grep -i gcc || echo "no gcc in bin"

echo "=== configure (once) ==="
cmake -B build || echo "CONFIG-FAILED"

echo "=== build ==="
cmake --build build -j4
echo "BUILD_RC=$?"
ls -la build/leelen_intercom 2>/dev/null