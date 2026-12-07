#!/bin/sh
set -e
cd "$(dirname "$0")"
CC=${CC:-i686-w64-mingw32-gcc}
CFLAGS="-Os -nostdlib -fno-stack-protector -Wl,--subsystem,console"
"$CC" $CFLAGS -Wl,--entry=_entry -o hello.exe hello.c -lkernel32
# The setjmp fixture must not be optimized across its returns-twice function pointer.
"$CC" $CFLAGS -O0 -Wl,--entry=_entry -o loadmsvcrt.exe loadmsvcrt.c -lkernel32
"$CC" $CFLAGS -Wl,--entry=_entry -o host.exe host.c -lkernel32
"$CC" $CFLAGS -Wl,--entry=_entry -o file.exe file.c -lkernel32
"$CC" $CFLAGS -Wl,--entry=_entry -o threads.exe threads.c -lkernel32
"$CC" $CFLAGS -Wl,--entry=_entry -o fibers.exe fibers.c -lkernel32
"$CC" $CFLAGS -Wl,--entry=_entry -o filechange.exe filechange.c -lkernel32
"$CC" $CFLAGS -Wl,--entry=_entry -o pipes.exe pipes.c -lkernel32
"$CC" $CFLAGS -Wl,--entry=_entry -o threadwin.exe threadwin.c -lkernel32 -luser32
"$CC" $CFLAGS -Wl,--entry=_entry -o sockets.exe sockets.c -lkernel32 -lws2_32
"$CC" $CFLAGS -Wl,--entry=_entry -o registry.exe registry.c -lkernel32 -ladvapi32
"$CC" $CFLAGS -Wl,--entry=_entry -o shell.exe shell.c -lkernel32 -lshell32 -lole32
"$CC" $CFLAGS -Wl,--entry=_entry -o comctl.exe comctl.c -lkernel32 -lcomctl32
"$CC" $CFLAGS -Wl,--entry=_entry -o crypto.exe crypto.c -lkernel32 -ladvapi32
"$CC" $CFLAGS -Wl,--entry=_entry -o dinput.exe dinput.c -lkernel32
"$CC" $CFLAGS -Wl,--entry=_entry -o stubs.exe stubs.c -lkernel32
"$CC" $CFLAGS -Wl,--entry=_entry -o findtime.exe findtime.c -lkernel32 -lwinmm
"$CC" $CFLAGS -Wl,--entry=_entry -o mmio.exe mmio.c -lkernel32 -lwinmm
"$CC" $CFLAGS -Wl,--entry=_entry -o wmv.exe wmv.c -lkernel32
"$CC" $CFLAGS -Wl,--entry=_entry -o fpu_audio.exe fpu_audio.c -lkernel32
"$CC" $CFLAGS -Wl,--entry=_entry -o controls.exe controls.c -lkernel32 -luser32 -lcomctl32
"$CC" $CFLAGS -Wl,--entry=_entry -o dib.exe dib.c -lkernel32 -luser32 -lgdi32
"$CC" $CFLAGS -Wl,--entry=_entry -o align.exe align.c -lkernel32
"$CC" $CFLAGS -Wl,--entry=_entry -o absload.exe absload.c -lkernel32
"$CC" $CFLAGS -Wl,--entry=_entry -o libex.exe libex.c -lkernel32
"$CC" $CFLAGS -Wl,--entry=_entry -o dllexit.exe dllexit.c -lkernel32
"$CC" $CFLAGS -Wl,--entry=_entry -o dlldetach.exe dlldetach.c -lkernel32
"$CC" $CFLAGS -Wl,--entry=_entry -o timer.exe timer.c -lkernel32 -luser32
"$CC" $CFLAGS -Wl,--entry=_entry -o ole.exe ole.c -lkernel32 -lole32 -lshell32 -luuid -lrpcrt4
"$CC" $CFLAGS -Wl,--entry=_entry -o seh.exe seh.c -lkernel32
"$CC" $CFLAGS -Wl,--entry=_entry -o fileinfo.exe fileinfo.c -lkernel32
"$CC" $CFLAGS -Wl,--entry=_entry -o lockfile.exe lockfile.c -lkernel32
"$CC" $CFLAGS -Wl,--entry=_entry -o lockcross.exe lockcross.c -lkernel32
"$CC" $CFLAGS -Wl,--entry=_entry -o hardfault.exe hardfault.c -lkernel32
"$CC" $CFLAGS -Wl,--entry=_entry -o sehresume.exe sehresume.c -lkernel32
"$CC" $CFLAGS -msse2 -Wl,--entry=_entry -o hardresume.exe hardresume.c -lkernel32
"$CC" $CFLAGS -Wl,--entry=_entry -o sysinfo.exe sysinfo.c -lkernel32
"$CC" $CFLAGS -Wl,--entry=_entry -o heapscale.exe heapscale.c -lkernel32
"$CC" $CFLAGS -Wl,--entry=_entry -o collate.exe collate.c -lkernel32
"$CC" $CFLAGS -Wl,--entry=_entry -o proc.exe proc.c -lkernel32
"$CC" $CFLAGS -Wl,--entry=_entry -o shapes.exe shapes.c -lkernel32 -luser32 -lgdi32
"$CC" $CFLAGS -Wl,--entry=_entry -o dinputcom.exe dinputcom.c -lkernel32 -lole32
"$CC" $CFLAGS -Wl,--entry=_entry -o rtlunwind.exe rtlunwind.c -lkernel32
"$CC" $CFLAGS -Wl,--entry=_entry -o psapi.exe psapi.c -lkernel32 -lpsapi
"$CC" $CFLAGS -Wl,--entry=_entry -o imagelist.exe imagelist.c -lkernel32 -luser32 -lgdi32 -lcomctl32
"$CC" $CFLAGS -Wl,--entry=_entry -o oleauto.exe oleauto.c -lkernel32 -loleaut32
"$CC" $CFLAGS -Wl,--entry=_entry -o mapping.exe mapping.c -lkernel32
"$CC" $CFLAGS -Wl,--entry=_entry -o sockets2.exe sockets2.c -lkernel32 -lws2_32
"$CC" $CFLAGS -Wl,--entry=_entry -o wininet.exe wininet.c -lkernel32 -luser32 -lws2_32 -lwininet
"$CC" $CFLAGS -Wl,--entry=_entry -o services.exe services.c -lkernel32 -ladvapi32 -lws2_32 -lwinhttp -lwinmm -liphlpapi
"$CC" $CFLAGS -Wl,--entry=_entry -o shlwapi.exe shlwapi.c -lkernel32 -lshlwapi
"$CC" $CFLAGS -Wl,--entry=_entry -o security2.exe security2.c -lkernel32 -ladvapi32
"$CC" $CFLAGS -Wl,--entry=_entry -o ole2.exe ole2.c -lkernel32 -lole32 -loleaut32 -ladvapi32
"$CC" $CFLAGS -Wl,--entry=_entry -o rtlunwindresume.exe rtlunwindresume.c -lkernel32
"$CC" $CFLAGS -Wl,--entry=_entry -o wsaevent.exe wsaevent.c -lkernel32 -lws2_32
"$CC" $CFLAGS -Wl,--entry=_entry -o dinput2.exe dinput2.c -lkernel32
"$CC" $CFLAGS -Wl,--entry=_entry -o dinput3.exe dinput3.c -lkernel32
"$CC" $CFLAGS -Wl,--entry=_entry -o dinput4.exe dinput4.c -lkernel32 -ldinput8
"$CC" $CFLAGS -Wl,--entry=_entry -o wgl.exe wgl.c -lkernel32
"$CC" $CFLAGS -Wl,--entry=_entry -o wglshare.exe wglshare.c -lkernel32 -luser32 -lgdi32
"$CC" $CFLAGS -Wl,--entry=_entry -o dxvk.exe dxvk.c -lkernel32
"$CC" $CFLAGS -Wl,--entry=_entry -o ddraw.exe ddraw.c -lkernel32 -luser32 -lgdi32 -lddraw -ldxguid
"$CC" $CFLAGS -Wl,--entry=_entry -o steam.exe steam.c -lkernel32
"$CC" $CFLAGS -DCOBJMACROS -Wl,--entry=_entry -o wasapi.exe wasapi.c -lole32 -lkernel32
"$CC" $CFLAGS -Wl,--entry=_entry -o xaudio.exe xaudio.c -lxaudio2_8 -lole32 -lkernel32
"$CC" $CFLAGS -Wl,--entry=_entry -o waveout.exe waveout.c -lwinmm -lkernel32 -luser32
"$CC" $CFLAGS -Wl,--entry=_entry -o waitabletimer.exe waitabletimer.c -lkernel32
"$CC" $CFLAGS -Wl,--entry=_entry -o profile.exe profile.c -lkernel32
"$CC" $CFLAGS -Wl,--entry=_entry -o exception.exe exception.c -lkernel32
"$CC" $CFLAGS -Wl,--entry=_entry -o dsound.exe dsound.c -lkernel32
mkdir -p ../../prefix/drive_c
cp plugin.dll ../../prefix/drive_c/plugin.dll
"${CC%-gcc}-windres" resources.rc -O coff -o resources.res.o
"$CC" $CFLAGS -Wl,--entry=_entry -o resources.exe resources.c resources.res.o -lkernel32 -luser32
rm -f resources.res.o
"$CC" $CFLAGS -Wl,--entry=_entry -o security.exe security.c -lkernel32 -ladvapi32
"$CC" $CFLAGS -Wl,--entry=_entry -o window.exe window.c -lkernel32 -luser32
"$CC" $CFLAGS -Wl,--entry=_entry -o text.exe text.c -lkernel32 -luser32 -lgdi32
"$CC" $CFLAGS -Wl,--entry=_entry -o gdi_probe.exe gdi_probe.c -lkernel32 -luser32 -lgdi32
# Dependency pair for DLL reference counting and unload.
"$CC" -Os -shared -nostdlib -fno-stack-protector -Wl,--entry=_DllMain@12 \
    -o dep.dll dep.c -lkernel32 -Wl,--out-implib,libdep.a
"$CC" -Os -shared -nostdlib -fno-stack-protector -Wl,--entry=_DllMain@12 \
    -o user.dll user.c -lkernel32 -L. -ldep
rm -f libdep.a
"$CC" -Os -shared -nostdlib -fno-stack-protector -Wl,--entry=_DllMain@12 -Wl,--kill-at \
    -o plugin.dll plugin.c -lkernel32
"$CC" -Os -shared -nostdlib -fno-stack-protector -DFAIL_AFTER_DEPENDENCY -Wl,--entry=_DllMain@12 \
    -o broken.dll plugin.c -lkernel32

# Optional MSVC-ABI C++ EH fixture (clang-cl + Wine msvcrt).
if [ -x ./build_msvc_eh.sh ]; then
    ./build_msvc_eh.sh || true
fi
