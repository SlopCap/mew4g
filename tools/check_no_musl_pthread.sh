#!/bin/sh
# Fail if the static-musl runtime links musl's pthread implementation, or if
# GCC's unwinder (libgcc_eh) comes back.
#
# No pthread-named symbol at all is allowed: threads, mutexes, conditions,
# semaphores, once, TLS and cancellation masking are all SDL-based or
# compile-time no-ops. musl internals such as __pthread_*, tss_*, mtx_*,
# cnd_*, sem_* and pthread_create must stay out of the image as well.
set -eu

BIN=$1

ALLOWED=""

fail=0
for sym in $(nm "$BIN" | awk '$2 ~ /^[TW]$/ { print $3 }'); do
    case "$sym" in
        pthread_*)
            case " $(echo $ALLOWED) " in
                *" $sym "*) ;;
                *) echo "error: unexpected pthread symbol '$sym' linked" >&2; fail=1 ;;
            esac
            ;;
        __pthread_*|_pthread_*|tss_*|thrd_*|mtx_*|cnd_*|sem_*)
            echo "error: musl thread/threading symbol '$sym' linked" >&2
            fail=1
            ;;
    esac
done

# The LLVM unwinder must be the only unwinder: libgcc_eh would reintroduce
# pthread mutex/once/TLS references and its own FDE registry.
# NOTE: _Unwind_Find_FDE is deliberately not listed: LLVM libunwind provides
# it in UnwindLevel1-gcc-ext.o alongside _Unwind_Backtrace (used by the
# profiler), so its presence alone says nothing. libgcc_eh's variant cannot
# slip in silently anyway: it needs _dl_find_object, which musl lacks, so any
# libgcc_eh FDE machinery fails the link itself before this script runs.
for sym in __register_frame_info __deregister_frame_info; do
    if nm "$BIN" | awk '{ print $3 }' | grep -qx "$sym"; then
        echo "error: libgcc_eh symbol '$sym' linked (libunwind should provide the unwinder)" >&2
        fail=1
    fi
done

# The unwinder needs the linker-generated FDE index.
if ! readelf -lW "$BIN" | grep -q GNU_EH_FRAME; then
    echo "error: no PT_GNU_EH_FRAME segment (link with -Wl,--eh-frame-hdr)" >&2
    fail=1
fi

[ "$fail" -eq 0 ] || exit 1
echo "pthread/unwinder guard: no musl pthread, libunwind unwind tables present"
