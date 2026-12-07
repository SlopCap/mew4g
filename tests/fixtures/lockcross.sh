#!/bin/sh
# Byte-range locks must exclude another mew4g process, not just another handle
# inside the same process. Two instances share C:\lockcross_* marker files:
# the primary locks [0,4), the peer (a separate process) must fail to lock the
# same range and must be able to lock the adjacent [4,8) range.
set -eu

BIN=$1
EXE=$2
RUN=$(dirname "$0")/run.sh
PRIMARY_OUT=$(mktemp "${TMPDIR:-/tmp}/mew4g-lockcross.XXXXXX")
PEER_OUT=$(mktemp "${TMPDIR:-/tmp}/mew4g-lockcross-peer.XXXXXX")
XDG_DIR=$(mktemp -d "${TMPDIR:-/tmp}/mew4g-lockcross-xdg.XXXXXX")
export XDG_DATA_HOME="$XDG_DIR"
PRIMARY_PID=

cleanup() {
    if [ -n "$PRIMARY_PID" ]; then
        kill "$PRIMARY_PID" 2>/dev/null || true
    fi
    rm -rf "$PRIMARY_OUT" "$PEER_OUT" "$XDG_DIR"
}
trap cleanup EXIT HUP INT TERM

sh "$RUN" "$BIN" "$EXE" primary >"$PRIMARY_OUT" 2>&1 &
PRIMARY_PID=$!

i=0
while [ "$i" -lt 500 ]; do
    if grep -q "primary locked" "$PRIMARY_OUT" 2>/dev/null; then
        break
    fi
    if ! kill -0 "$PRIMARY_PID" 2>/dev/null; then
        break
    fi
    sleep 0.02
    i=$((i + 1))
done
if ! grep -q "primary locked" "$PRIMARY_OUT" 2>/dev/null; then
    echo "primary did not lock"
    cat "$PRIMARY_OUT"
    exit 1
fi

if ! sh "$RUN" "$BIN" "$EXE" peer >"$PEER_OUT" 2>&1; then
    echo "peer failed"
    cat "$PEER_OUT"
    exit 1
fi
if ! grep -q "peer blocked" "$PEER_OUT"; then
    echo "peer did not report exclusion"
    cat "$PEER_OUT"
    exit 1
fi

if ! wait "$PRIMARY_PID"; then
    echo "primary failed"
    cat "$PRIMARY_OUT"
    exit 1
fi
PRIMARY_PID=

if ! grep -q "primary released" "$PRIMARY_OUT"; then
    echo "primary did not release"
    cat "$PRIMARY_OUT"
    exit 1
fi

echo "lockcross ok"
