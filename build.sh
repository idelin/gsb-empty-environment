#!/bin/sh
#
# build.sh —— 构建 gsb::yubi 静态库、命令行工具与单元测试并运行测试。
#
# 用法:
#   ./build.sh                 # Release 构建 + 运行全部单元测试
#   ./build.sh debug           # Debug 构建（带调试符号）
#   BUILD_DIR=/path/to/build   # 自定义构建目录
#   CXX=clang++ ./build.sh     # 指定编译器
#
# 零第三方依赖：仅需 C++17 编译器与 CMake（>=3.16）+ make/ninja。
set -eu

ROOT="$(cd "$(dirname "$0")" && pwd)"

# 本任务运行环境在 run-1/<id>/bin 下提供了 clang++/cmake/make 包装符号链接；
# macOS 上 /usr/bin/ar 等是 xcode-select 垫片，在无活动开发者目录时会失败，
# 因此优先把 CommandLineTools 的真实工具目录加入 PATH。普通开发机上这些
# 目录/包装目录不存在时会自动跳过，回退到系统 PATH。
HARNESS_BIN="$(cd "${ROOT}/.." 2>/dev/null && pwd)/run-1/gsb-single-s1idpmwj/bin"
for tool_dir in "/Library/Developer/CommandLineTools/usr/bin" "${HARNESS_BIN}"; do
  if [ -d "${tool_dir}" ]; then
    export PATH="${tool_dir}:${PATH}"
  fi
done

BUILD_TYPE_ARG="${1:-Release}"
case "${BUILD_TYPE_ARG}" in
  Release|release|RELEASE) BUILD_TYPE=Release ;;
  Debug|debug|DEBUG)       BUILD_TYPE=Debug ;;
  *) echo "未知构建类型: $1（支持 release|debug）" >&2; exit 2 ;;
esac

BUILD_DIR="${BUILD_DIR:-${ROOT}/build}"
CXX_BIN="${CXX:-c++}"

# macOS 无活动 Xcode 开发者目录时，/usr/bin/ar 垫片会报错；
# 若 CLT 自带 ar/ranlib 则显式指定，保证静态库归档可用。
CMAKE_EXTRA_ARGS=""
if [ -x "/Library/Developer/CommandLineTools/usr/bin/ar" ]; then
  CMAKE_EXTRA_ARGS="-DCMAKE_AR=/Library/Developer/CommandLineTools/usr/bin/ar -DCMAKE_RANLIB=/Library/Developer/CommandLineTools/usr/bin/ranlib"
fi

echo "==> 项目根目录: ${ROOT}"
echo "==> 构建目录:   ${BUILD_DIR}"
echo "==> 构建类型:   ${BUILD_TYPE}"
echo "==> 编译器:     ${CXX_BIN} ($(${CXX_BIN} --version 2>/dev/null | head -1 || echo '未知'))"
cmake --version | head -1

echo "==> CMake 配置"
cmake -S "${ROOT}" -B "${BUILD_DIR}" \
  -DCMAKE_BUILD_TYPE="${BUILD_TYPE}" \
  -DCMAKE_CXX_COMPILER="${CXX_BIN}" \
  ${CMAKE_EXTRA_ARGS}

echo "==> 编译静态库 / ykotp / 示例 / 单元测试"
cmake --build "${BUILD_DIR}" --parallel

echo "==> 运行单元测试 (ctest)"
(cd "${BUILD_DIR}" && ctest --output-on-failure)

echo "==> 官方 ykparse 金标准向量冒烟"
# 真实 YubiKey 演示向量（Ruby yubikey README / Homebrew libyubikey 测试交叉确认），
# 预期解密 UID=8792ebfe26cc、use=19、session=17、CRC 剩余 0xF0B8，parse 成功返回 0。
"${BUILD_DIR}/ykotp" parse \
  ecde18dbe76fbd0c33330f1c354871db \
  dteffujehknhfjbrjnlnldnhcujvddbikngjrtgh

echo
echo "==> 全部完成。静态库: ${BUILD_DIR}/libyubi_otp.a"
echo "    测试二进制:       ${BUILD_DIR}/yubi_otp_tests"
echo "    命令行工具:       ${BUILD_DIR}/ykotp"
