#!/bin/sh
set -eu

PACKAGE_ROOT=$(cd "$(dirname "$0")" && pwd)
PID_FILE=${PACKAGE_ROOT}/myDemo.pid

if [ ! -f "${PID_FILE}" ]; then
    echo "Not running (PID file absent)"
    exit 0
fi

pid=$(cat "${PID_FILE}")
# 拒绝无效 PID，避免向进程组发送信号。
case "$pid" in
    ''|0*|1|*[!0-9]*) echo "Invalid PID file: $PID_FILE" >&2; exit 1 ;;
esac
if kill -0 "${pid}" 2>/dev/null; then
    # PID 可能已被复用，先核对实际运行的程序。
    if [ ! "/proc/$pid/exe" -ef "$PACKAGE_ROOT/bin/myDemo" ]; then
        echo "PID $pid does not belong to this package" >&2
        exit 1
    fi
    # 给解码器和 NPU 留出释放资源的时间。
    kill "$pid"
    count=0
    while kill -0 "${pid}" 2>/dev/null && [ "${count}" -lt 20 ]; do
        sleep 1
        count=$((count + 1))
    done
    if kill -0 "${pid}" 2>/dev/null; then
        echo "Process did not stop: PID ${pid}" >&2
        exit 1
    fi
fi
rm -f "${PID_FILE}"
echo "Stopped: PID ${pid}"
