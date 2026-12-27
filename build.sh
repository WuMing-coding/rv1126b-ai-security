#!/usr/bin/env bash
set -euo pipefail

KIT_ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
SOURCE_ROOT=${KIT_ROOT}/source
BUILD_ROOT=${KIT_ROOT}/output/build
BUILD_JOBS=${BUILD_JOBS:-$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)}

case "$(uname -s):$(uname -m)" in
    Linux:x86_64) ;;
    *)
        echo "This kit requires an x86_64 Linux build host." >&2
        exit 1
        ;;
esac

for command_name in cmake make file sha256sum tar; do
    command -v "${command_name}" >/dev/null 2>&1 || {
        echo "Missing host command: ${command_name}" >&2
        exit 1
    }
done

# 编译工具链和链接库由 CMake 检查。板端 MPP 运行库只用于打包。
if [[ ! -f "$KIT_ROOT/runtime-libs/librockchip_mpp.so.1" ]]; then
    echo "Missing board runtime: librockchip_mpp.so.1" >&2
    exit 1
fi

cmake -S "${SOURCE_ROOT}" -B "${BUILD_ROOT}" \
    -DCMAKE_TOOLCHAIN_FILE="${KIT_ROOT}/cmake/toolchain-rv1126b-armhf.cmake" \
    -DCMAKE_BUILD_TYPE=Release

cmake --build "${BUILD_ROOT}" --parallel "${BUILD_JOBS}"
echo "Build completed: $BUILD_ROOT/myDemo"

# 输出目录和归档名称由打包脚本统一管理。
bash "$KIT_ROOT/package_runtime.sh" "$BUILD_ROOT/myDemo"
