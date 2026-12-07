#!/bin/sh
# Runs the services fixture with the deterministic libcurl stub in front of any
# real libcurl, so the WinHTTP checks need neither network access nor a 32-bit
# system libcurl.
set -eu

bin=$1
fixture=$2
shift 2

here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
tmp=$(mktemp -d "${TMPDIR:-/tmp}/mew4g-services.XXXXXX")
trap 'rm -rf "$tmp"' EXIT HUP INT TERM

gcc -m32 -shared -fPIC -Os -o "$tmp/libcurl.so.4" "$here/fake_libcurl.c"
LD_LIBRARY_PATH="$tmp${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export LD_LIBRARY_PATH

sh "$here/run.sh" "$bin" "$fixture" "$@"
