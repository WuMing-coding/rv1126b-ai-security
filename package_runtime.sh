#!/usr/bin/env bash
set -euo pipefail

KIT_ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
BINARY=${1:-${KIT_ROOT}/output/build/myDemo}
destination=${2:-${KIT_ROOT}/output/project1-rv1126b-arm32}
RUNTIME_LIB=${KIT_ROOT}/runtime-libs

[[ -f "$BINARY" && -r "$BINARY" ]] || {
    echo "ARM32 binary not found: ${BINARY}" >&2
    exit 1
}

# 在改动旧包前确认输入是 ARM32 程序。
architecture=$(file -b "$BINARY")
if [[ ! $architecture =~ ELF\ 32-bit.*ARM ]]; then
    echo "Unexpected binary architecture: $architecture" >&2
    exit 1
fi

parent=$(dirname "$destination")
name=$(basename "$destination")
if [[ ! $name =~ ^[a-zA-Z0-9_][a-zA-Z0-9._-]*$ ]]; then
    echo "Invalid package name: $name" >&2
    exit 1
fi
destination="$parent/$name"
if [[ -e $destination || -L $destination ]]; then
    if [[ -L $destination || ! -f $destination/bin/myDemo || ! -f $destination/SHA256SUMS ]]; then
        echo "Refusing to replace unrelated directory: $destination" >&2
        exit 1
    fi
fi

# 新包生成成功后再替换旧目录。清理范围只限本次创建的临时目录。
mkdir -p "$parent"
work=$(mktemp -d "$parent/.package.XXXXXX")
trap 'rm -rf -- "$work"' EXIT
DIST="$work/$name"
mkdir -p "${DIST}/bin" "${DIST}/lib" "${DIST}/config" \
    "${DIST}/models" "${DIST}/media"

cp "${BINARY}" "${DIST}/bin/myDemo"
# 复制板端动态库，展开符号链接。
cp -L "${RUNTIME_LIB}"/*.so* "${DIST}/lib/"
cp "${KIT_ROOT}/assets/config/"*.conf "${DIST}/config/"
cp "${KIT_ROOT}/assets/models/"* "${DIST}/models/"
cp "${KIT_ROOT}/assets/media/"* "${DIST}/media/"
for script in run.sh start.sh stop.sh; do
    cp "$KIT_ROOT/runtime/$script" "$DIST/"
done
chmod +x "$DIST/bin/myDemo" "$DIST/"*.sh

(
    cd "${DIST}"
    find . -type f ! -name SHA256SUMS -print0 |
        sort -z | xargs -0 sha256sum >SHA256SUMS
)

tar -C "$work" --owner=0 --group=0 -cf "$work/$name.tar" "$name"

if [[ -d $destination ]]; then
    mv -- "$destination" "$work/.previous"
fi
if ! mv -- "$DIST" "$destination"; then
    trap - EXIT
    echo "Package move failed, retained files in $work" >&2
    exit 1
fi
mv -fT -- "$work/$name.tar" "$destination.tar"
echo "Runtime directory: $destination"
echo "Packaged: $destination.tar"
