#!/bin/sh
# Runs a fixture that exits with dep.dll loaded, then checks that the runtime
# delivered DLL_PROCESS_DETACH before the process went away. The exiting main
# thread must not also receive DLL_THREAD_DETACH, so the log is exactly "P".
set -eu

bin=$1
fixture=$2

here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
name=$(sed -n 's/^#define MEW4G_EXE "\(.*\)"$/\1/p' "$here/../../src/config.h")
if [ -z "$name" ]; then
    echo "dllnotify.sh: MEW4G_EXE not found in src/config.h" >&2
    exit 2
fi

stage=$(mktemp -d "${TMPDIR:-/tmp}/mew4g-dllnotify.XXXXXX")
xdg=$(mktemp -d "${TMPDIR:-/tmp}/mew4g-dllnotify-xdg.XXXXXX")
trap 'rm -rf "$stage" "$xdg"' EXIT HUP INT TERM

mkdir -p "$stage/$(dirname "$name")"
cp "$fixture" "$stage/$name"
cp "$here/dep.dll" "$stage/dep.dll"

XDG_DATA_HOME="$xdg" MEW4G_PE_PATH="$stage" "$bin" > "$stage/out.log" 2>&1 || true

if ! grep -q "dllexit running" "$stage/out.log"; then
    cat "$stage/out.log"
    exit 1
fi

log="$xdg/mew4g/mew4g/drive_c/dll.log"
if [ ! -f "$log" ]; then
    echo "dllnotify: dep.dll received no process detach" >&2
    exit 1
fi
markers=$(cat "$log")
if [ "$markers" != "P" ]; then
    echo "dllnotify: unexpected notifications '$markers'" >&2
    exit 1
fi
echo "dllnotify ok"
