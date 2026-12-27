#!/usr/bin/env bash
set -euo pipefail

KIT_ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
BOARD=${1:-root@192.168.137.134}
REMOTE_PARENT=${2:-/userdata}
APP_NAME=project1-rv1126b-arm32
ARCHIVE="$KIT_ROOT/output/$APP_NAME.tar"

# SSH 会再次解析远端命令，只允许普通绝对路径。
if [[ ! $REMOTE_PARENT =~ ^/[a-zA-Z0-9_./-]*$ ]]; then
    echo "Invalid remote directory: $REMOTE_PARENT" >&2
    exit 1
fi

test -f "${ARCHIVE}" || {
    echo "Missing ${ARCHIVE}; run bash build.sh first." >&2
    exit 1
}
command -v ssh >/dev/null 2>&1 || { echo "Missing host command: ssh" >&2; exit 1; }
command -v scp >/dev/null 2>&1 || { echo "Missing host command: scp" >&2; exit 1; }

scp "$ARCHIVE" "$BOARD:$REMOTE_PARENT/"

# 以下命令在开发板的 /bin/sh 中执行。先校验新包，缩短旧服务停机时间。
ssh "$BOARD" "sh -s -- '$REMOTE_PARENT' '$APP_NAME'" <<'BOARD_SCRIPT'
set -eu
cd "$1"
app=$2
stage=$(mktemp -d "./.deploy.XXXXXX")
trap 'rm -rf "$stage"' EXIT

tar -xf "$app.tar" -C "$stage"
incoming="$stage/$app"
(cd "$incoming" && sha256sum -c SHA256SUMS)
chmod +x "$incoming/"*.sh "$incoming/bin/myDemo"

# 更新时保留现场配置。旧目录保存在同一分区，方便手动回退。
if [ -L "$app" ]; then
    echo "Refusing to replace a symbolic link: $app" >&2
    exit 1
fi
if [ -d "$app" ]; then
    [ -x "$app/stop.sh" ] && [ -f "$app/bin/myDemo" ] || exit 1
    cp -p "$app/config/"*.conf "$incoming/config/"
    backup="$app.previous.$(date +%Y%m%d%H%M%S)"
    [ ! -e "$backup" ] || exit 1
    "$app/stop.sh"
    mv "$app" "$backup"
    echo "Previous version: $backup"
fi

mv "$incoming" "$app"
"$app/start.sh"
BOARD_SCRIPT
