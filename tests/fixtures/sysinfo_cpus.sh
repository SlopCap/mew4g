#!/bin/sh
# GetSystemInfo/GetNativeSystemInfo must report the CPUs the process can
# actually run on. Reporting a hardcoded 1 makes engines such as UE3 take the
# uniprocessor loading path, which defers the loading movie until after the
# load and leaves the screen frozen for seconds.
set -e

BIN=$1
EXE=$2
RUN=$(dirname "$0")/run.sh

cpus() {
    sed -n 's/^sysinfo cpus=\([0-9][0-9]*\)$/\1/p'
}

first_cpu=$(taskset -pc $$ | sed -n 's/.*: //p' | cut -d, -f1 | cut -d- -f1)
one=$(taskset -c "$first_cpu" sh "$RUN" "$BIN" "$EXE" | cpus)
if [ "$one" != "1" ]; then
    echo "expected cpus=1 on a single pinned CPU, got '$one'"
    exit 1
fi

total=$(nproc)
all=$(sh "$RUN" "$BIN" "$EXE" | cpus)
if [ "$all" != "$total" ]; then
    echo "expected cpus=$total from the inherited affinity, got '$all'"
    exit 1
fi

echo "sysinfo cpus ok"
