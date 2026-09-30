#!/bin/bash
# 容器内构建脚本(由 build_app_docker.sh 挂载执行,避免多层引号转义)
set -e
echo "=== which gcc ==="
command -v arm-anykav500-linux-uclibcgnueabi-gcc || { echo "GCC-NOT-FOUND"; exit 9; }
arm-anykav500-linux-uclibcgnueabi-gcc --version | head -1

echo "=== 工具链缺失包检查 ==="
if ! command -v cmake >/dev/null; then
  echo "装 cmake make (apt,阿里源,只用主源避开 security 版本漂移)…"
  cat > /etc/apt/sources.list <<'EOF'
deb http://mirrors.aliyun.com/debian/ bullseye main contrib non-free
deb http://mirrors.aliyun.com/debian/ bullseye-updates main contrib non-free
EOF
  # 清理 security 残留条目(若有)
  rm -f /etc/apt/sources.list.d/*.list 2>/dev/null || true
  apt-get update -qq
  apt-get install -y -qq cmake make
fi
echo "cmake: $(cmake --version | head -1)"

echo "=== 配置(增量:复用已有 build 缓存,只重编改动文件) ==="
if [ ! -f build/CMakeCache.txt ]; then
  echo "首次/缓存缺失:configure"
  cmake -B build -DCMAKE_C_COMPILER="$(command -v arm-anykav500-linux-uclibcgnueabi-gcc)" || { echo CONFIG-FAILED; exit 9; }
else
  echo "复用 build 缓存(增量编译;若换工具链/CMakeCache 损坏,删 build/ 重配)"
fi
echo "=== build ==="
cmake --build build -j4 || { echo BUILD-FAILED; exit 9; }
echo "=== 产物 ==="
ls -la build/leelen_intercom
# 架构自证:不依赖 `file`(宿主机 macOS 没有,末行报 command not found 会让整个构建
# 看起来像失败返回 127)。直接读 ELF 头:e_machine 偏移 18 小端,machine=0x28 即 ARM。
od -An -tx1 -j18 -N2 build/leelen_intercom | awk '{print "ELF e_machine=0x" $2 $1 " (0x0028=ARM)"}'
md5sum build/leelen_intercom
