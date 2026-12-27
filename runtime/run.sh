#!/bin/sh
set -eu

PACKAGE_ROOT=$(cd "$(dirname "$0")" && pwd)
export PACKAGE_ROOT
CONFIG_FILE=${1:-${PACKAGE_ROOT}/config/test.conf}

[ -f "${CONFIG_FILE}" ] || { echo "Config not found: ${CONFIG_FILE}" >&2; exit 1; }
[ -x "${PACKAGE_ROOT}/bin/myDemo" ] || { echo "Missing bin/myDemo" >&2; exit 1; }

# 配置使用 shell 语法，自动导出每路 STREAM_URL_* 供 C++ 读取。
set -a
# shellcheck source=/dev/null
. "${CONFIG_FILE}"
set +a

: "${STREAM_COUNT:=4}"
: "${RTMP_URL:=off}"
: "${OPENCV_THREADS:=2}"
export OPENCV_THREADS
# 后处理模块也从环境读取模型目录。
export RV1126B_MODEL_DIR=${RV1126B_MODEL_DIR:-${PACKAGE_ROOT}/models}
export LD_LIBRARY_PATH="${PACKAGE_ROOT}/lib${LD_LIBRARY_PATH:+:${LD_LIBRARY_PATH}}"

# 保持后台记录的 PID 与主程序一致。
exec "${PACKAGE_ROOT}/bin/myDemo" "${STREAM_COUNT}" "${RTMP_URL}" "${RV1126B_MODEL_DIR}"
