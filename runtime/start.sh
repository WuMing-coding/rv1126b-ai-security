#!/bin/sh
set -eu

PACKAGE_ROOT=$(cd "$(dirname "$0")" && pwd)
PID_FILE=${PACKAGE_ROOT}/myDemo.pid
LOG_FILE=${LOG_FILE:-${PACKAGE_ROOT}/myDemo.log}

if [ -f "${PID_FILE}" ]; then
    old_pid=$(cat "${PID_FILE}")
    # 拒绝无效 PID，避免向进程组发送信号。
    case "$old_pid" in
        ''|0*|1|*[!0-9]*) echo "Invalid PID file: $PID_FILE" >&2; exit 1 ;;
    esac
    if kill -0 "${old_pid}" 2>/dev/null; then
        if [ ! "/proc/$old_pid/exe" -ef "$PACKAGE_ROOT/bin/myDemo" ]; then
            echo "PID $old_pid does not belong to this package" >&2
            exit 1
        fi
        echo "Already running: PID ${old_pid}"
        exit 0
    fi
    rm -f "${PID_FILE}"
fi

# 配置参数交给 run.sh 处理，前后台使用相同的默认值。
nohup "${PACKAGE_ROOT}/run.sh" "$@" >"${LOG_FILE}" 2>&1 &
pid=$!
echo "${pid}" >"${PID_FILE}"
# 这里只检查进程是否过早退出，推理状态需查看日志。
sleep 2
if ! kill -0 "${pid}" 2>/dev/null; then
    echo "Startup failed; inspect ${LOG_FILE}" >&2
    tail -n 80 "${LOG_FILE}" >&2 || true
    rm -f "${PID_FILE}"
    exit 1
fi
echo "Started: PID ${pid}; log ${LOG_FILE}"
