#!/bin/sh
set -e
cd "$(dirname "$0")"
CLANG_CL=${CLANG_CL:-clang-cl}
LLD_LINK=${LLD_LINK:-}
if [ -z "$LLD_LINK" ]; then
    for c in /usr/lib/llvm-22/bin/lld-link /usr/lib/llvm-21/bin/lld-link \
             /usr/lib/llvm-20/bin/lld-link /usr/lib/llvm-19/bin/lld-link; do
        if [ -x "$c" ]; then LLD_LINK=$c; break; fi
    done
fi
if [ -z "$LLD_LINK" ]; then
    echo "lld-link not found; skipping MSVC EH fixture" >&2
    exit 0
fi
if ! command -v "$CLANG_CL" >/dev/null 2>&1; then
    echo "clang-cl not found; skipping MSVC EH fixture" >&2
    exit 0
fi
CC=${CC:-i686-w64-mingw32-gcc}
MSVCRT_LIB=$("$CC" -print-file-name=libmsvcrt.a)
KERNEL32_LIB=$("$CC" -print-file-name=libkernel32.a)
"$CLANG_CL" --target=i686-pc-windows-msvc /c /EHsc /GR- /O1 /GS- \
    /Fo/tmp/msvceh.obj msvceh.cpp
clang --target=i686-pc-windows-msvc -c msvceh_rt.asm -o /tmp/msvceh_rt.obj
"$LLD_LINK" /safeseh:no /entry:entry /subsystem:console /nodefaultlib \
    /out:msvceh.exe /tmp/msvceh.obj /tmp/msvceh_rt.obj "$MSVCRT_LIB" "$KERNEL32_LIB"
# The MSVC EH test uses Wine's built-in msvcrt as the guest C++ runtime.
for d in /usr/lib/i386-linux-gnu/wine/i386-windows/msvcrt.dll \
         /usr/lib/wine/i386-windows/msvcrt.dll; do
    if [ -f "$d" ]; then
        mkdir -p ../../prefix/drive_c/windows/system32
        cp "$d" ../../prefix/drive_c/windows/system32/msvcrt.dll
        break
    fi
done
