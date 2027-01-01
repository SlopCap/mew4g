# Static musl + libc++

Goal: one self-contained i386 runtime binary whose C library is musl and whose
C++ library is libc++, with no glibc dependency at load time. The only library
loaded from the host is **SDL3**; SDL owns windowing, input, audio and the
graphics driver loading (X11/Wayland/EGL/GLX/Vulkan/ALSA/PipeWire).

This mode is fully functional: Mirror's Edge runs in gameplay with the bundled
DXVK (Vulkan) renderer, the built-in dxgl OpenGL renderer is available with
`MEW4G_FORCE_GL=1`, and the fixture test suite passes. Setting
`MEW4G_ENABLE_DXGL=OFF` keeps the legacy WineD3D fallback instead.

```
cmake --preset musl
cmake --build --preset musl --target mew4g
./build-musl/mew4g ...        # 34 MB, "not a dynamic executable"
```

## Bootstrap

The preset needs a prebuilt sysroot and the musl DXVK archives:

```
sh tools/build_musl_i386.sh
sh tools/build_libunwind_musl.sh
sh tools/build_libcxx_musl.sh
MUSL_SYSROOT=$PWD/toolchain/i386-musl \
LIBCXX_INCLUDE=$PWD/build/libcxx-musl/include \
MEW4G_STATIC_MUSL=1 sh tools/build_dxvk.sh
```

`build_dxvk.sh` mirrors the `MEW4G_ENABLE_DXVK_*` and `MEW4G_ENABLE_DXGL`
toggles from the environment: pass the same `OFF` values used for the CMake
configure, and it builds only the static archives the preset links (into
`build32-musl`).

`MEW4G_ENABLE_DXGL` (default `ON`) also builds DXVK-Sarek's OpenGL backend as
`src/dxgl/libdxgl.a` plus the GL DXBC/DXSO/D3D9/D3D11/DXGI static archives.
LTO is disabled for those targets because their symbols are renamed with a
`dxgl_` prefix by `tools/prefix_dxgl_symbols.py` into `dxgl-static/`, allowing
both backends to coexist in the single executable. dxgl resolves GL through
the runtime's hidden real-name `opengl32` wrapper symbols, so it needs no
WineD3D or host libGL DLLs.

## Toolchain

Two vendored source trees are used:

- `third_party/musl-1.2.6` — built static-only for i386 by
  `tools/build_musl_i386.sh` into `toolchain/i386-musl`.
- `third_party/libcxx`, `libcxxabi` — built static for that sysroot by
  `tools/build_libcxx_musl.sh`. The script writes a hand-maintained
  `__config_site` (`_LIBCPP_HAS_MUSL_LIBC=1`) and archives
  `libc++.a`/`libc++abi.a` into the sysroot.
- `third_party/libunwind` (LLVM) — built static by
  `tools/build_libunwind_musl.sh` with `-D_LIBUNWIND_HAS_NO_THREADS`. It
  replaces `libgcc_eh`: the GCC unwinder is compiled against the host headers
  and references pthread mutex/once/TLS-key calls plus emulated TLS, which
  would drag musl's pthread implementation into the runtime.

`libcxx/include/__chrono/duration.h` carries a local fix: the standard's year
length is written through floating-point arithmetic upstream, which GCC
truncates to 31556951 and breaks `year_month` subtraction. It uses the exact
value 31556952 here.

Optional xWMA decoding builds the vendored `third_party/FFmpeg-n9.1` as static
i386 archives, independent of this toolchain. Enable it with
`-DMEW4G_ENABLE_XWMA=ON`; it defaults to OFF. Only the WMA2 and WMA Pro
decoders are enabled, without FFmpeg threading or external libraries. CMake
builds these archives in the build directory; `make` is required. Static FFmpeg is licensed under LGPL; consult its license
and distribution requirements when shipping the resulting executable.

`MEW4G_ENABLE_AVIFILE` (off by default) gives `avifil32.dll` its FFmpeg-backed
AVI writer and therefore uses the same vendored archives, building the AVI
muxer plus the MJPEG and rawvideo encoders. `libavutil`'s CPU count calls
`sched_getaffinity`, and musl keeps that function in `affinity.o` next to the
`pthread_getaffinity_np` wrappers the pthread guard forbids, so
`src/win32/vfw.cpp` provides the call itself. Disabling the option drops the
AVI writer and its FFmpeg dependency.

The default preset is unchanged and keeps building the glibc runtime.

## Static dlopen

musl does not support `dlopen` in static binaries. `src/loader/static_dlopen.cpp`
implements the detour bootstrap:

1. The build embeds a tiny **dynamically linked i386 helper**
   (`tools/static_dlopen_stub.c`, built against the host glibc) into the runtime
   as a byte array.
2. At startup the helper is written to a memfd and mapped together with its
   `PT_INTERP` (`/lib/ld-linux.so.2`).
3. A synthetic initial stack (argc/argv/envp/auxv, with `AT_PHDR`, `AT_BASE`,
   `AT_ENTRY`, `AT_EXECFN` rewritten) is built, `setjmp` saves the runtime
   context, and control enters the host dynamic linker.
4. The helper's `main()` captures host `dlopen/dlsym/dlclose/dlerror` and
   longjmps back. Before the longjmp it saves the host `%gs` selector and
   restores musl's selector.
5. The host heap (`brk`) is fenced off with a `PROT_NONE` mapping so glibc's
   malloc cannot overlap the runtime image.

`mew4g_static_dlopen()` returns the captured table. `libSDL3.so.0` is the only
library the runtime asks for; SDL loads everything else itself. DXVK's Vulkan
loader is routed through `SDL_Vulkan_LoadLibrary` for the same reason.

## Threading and TLS ownership

i386 has a single thread pointer register (`%gs`) shared by all C libraries,
and the kernel gives each thread three GDT TLS slots. A runtime thread therefore
carries:

| slot | owner | contents |
|------|-------|----------|
| 1 | glibc  | host TCB (created by `pthread_create` inside SDL) |
| 2 | musl   | runtime TCB (static TLS image + TSD array) |
| 3 | musl   | Windows TEB (via `%fs`) |

Every thread is created by the host. There is no `pthread_create` symbol
interposition: the runtime calls `mew4g_thread_create` from
`src/core/sdl_thread.cpp`, which forwards to `SDL_CreateThread` (and installs
the musl TCB in the entry trampoline). The two runtime call sites are the
kernel timer queue and the WASAPI event thread.

libc++ is built with `_LIBCPP_HAS_THREAD_API_EXTERNAL`; the header
`src/bridge/libcxx-external/__external_threading` (copied next to
`__config_site` by the build script) maps the whole threading API, so DXVK,
OpenAL, FAudio and dsoal are covered without patching any of their call sites:

- `std::thread` uses `mew4g_thread_create` (SDL threads + musl TCB).
- `std::mutex`/`std::recursive_mutex`/`std::condition_variable`/`call_once`
  and TLS keys go through `src/core/sync.h`, the runtime's own SDL-backed
  primitive layer (`SDL_Mutex`, `SDL_Condition`, `SDL_TLS`). Objects are
  created lazily on first use so static initializers stay constant
  expressions.

Two consequences are handled explicitly:

- libc++ static constructors use `std::mutex` (the iostream/locale
  initialisation does), i.e. before `main()`. `src/core/early_init.cpp` is a
  `constructor(90)` that binds a throwaway TEB, bootstraps the host loader and
  resolves SDL, all before libc++'s priority-100 initialisers. `main()` calls
  `teb_unbind_current()` and binds the real TEB into the freed slot. The
  static-dlopen bootstrap reconstructs argc/envp/auxv from `environ` when no
  argv is available. `mew4g_sdl_ready()` repeats the bootstrap on demand as a
  fallback.
- libc++abi is built with `_LIBCXXABI_USE_FUTEX`, so function-local static
  initialisation uses raw futexes rather than the external mutex API.

The runtime itself (`src/`) uses the same layer: the arena, TEB registry,
handle table, logging, UI bridge, sockets, winmm/opengl32/WASAPI locks and the
guest-visible Win32 synchronization objects (`CRITICAL_SECTION`, `Mutex`,
`Event`, `Semaphore`, `WaitForSingleObject`) are all SDL mutexes/conditions.
POSIX semaphores, C11 threads (`mtx_*`/`cnd_*`/`thrd_*`/`tss_*`) and
`pthread_*` are not used anywhere and are rejected by the guard.
`tools/check_no_musl_pthread.sh` runs after every link and fails the build if
any musl pthread symbol (or musl's C11/POSIX thread helpers `tss_*`, `mtx_*`,
`cnd_*`, `sem_*`) ends up in the image.

The unwinder is LLVM's libunwind, built with `_LIBUNWIND_HAS_NO_THREADS` so it
has no thread/threading dependency at all. On ELF it locates FDEs through
`dl_iterate_phdr()` (the `_dl_find_object` fast path is a glibc-only CMake
option and is not enabled). Static executables need
`-Wl,--eh-frame-hdr` on the link so the linker emits the sorted `.eh_frame_hdr`
index (`PT_GNU_EH_FRAME`); otherwise the unwinder cannot find any handler and
every throw terminates.

The binary contains no pthread-named symbol at all. musl's own
cancellation-aware code (DNS resolver, passwd/group lookups, `sem_open`) masks
cancellation around its work; musl is built with `-DMEW4G_NO_CANCELLATION`,
which turns those public calls into compile-time no-ops
(`include/pthread.h`), and `res_msend.c` calls its cleanup handler directly
instead of through `pthread_cleanup_push/pop`. musl's Makefile tracks no
header dependencies, so the musl build script runs `make clean` first.

The only synchronization left outside SDL is musl-internal: the futex lock in
the allocator and the stdio file locks (`__lock`/`__unlock`/`__lockfile`).
Those cannot move to SDL, because SDL itself allocates memory and uses stdio.

The new thread's entry trampoline installs a musl TCB
(`__mew4g_tls_install`, `third_party/musl-1.2.6/src/env/mew4g_tls.c`), which
copies the static TLS image, allocates the TSD array, sets the canary and
switches `%gs`. It deliberately does **not** call `set_tid_address` (glibc owns
that) and does not register in musl's thread list. `libc.threads_minus_1` is
incremented because musl's `__lock`/malloc fast path is a no-op while it is
zero, which would make concurrent malloc corrupt the heap.

`clone()` copies `%fs`, so a fresh host thread inherits the creator's TEB. The
TEB records its owning host thread id at `0xE0C` and
`mew4g_host_thread_enter()` only trusts the inherited TEB when it belongs to the
current thread; otherwise it installs a fresh TCB and TEB. This path attaches
SDL audio callbacks and any other host thread that calls into runtime code.

### The libc (`%gs`) and FP boundary

**Hard rule:** every call into a host-loaded dynamic library (`libSDL3`, Vulkan
loader/ICD, OpenGL/GLX/EGL, `libcurl`/OpenSSL/GnuTLS, etc.) MUST wrap **both**
the TLS selector (`%gs` -> host glibc TLS) **and** the floating-point state
(`HostCallFp` or the assembly trampoline's CW/MXCSR side stack). Conversely,
**never** call any musl libc function (including `malloc`, `free`, or string
helpers like `strncasecmp`) while host glibc TLS is active: switch back to musl
TLS first on every host->runtime callback entry and re-enter host TLS only
around host calls and immediately before returning.

`struct TEB` reserves `host_gs_sel`/`musl_gs_sel` at `0xE00`/`0xE04`, a
per-thread return-address side stack at `0xF10`, and per-thread x87 CW / MXCSR
side stacks at `0xD00`/`0xD44`.

- `tools/gen_sdl_wrappers.py` emits one assembly stub per SDL3 export and per
  Vulkan core entry point (717 of them), plus a return trampoline. A stub saves
  the caller's return address, x87 control word, and MXCSR on the TEB side
  stacks, loads the host default FP environment (`0x037f`/`0x1f80`), switches
  `%gs` to the host selector, and tail-jumps to the real function. The
  trampoline restores `%gs`, x87 CW, and MXCSR and returns. This is
  argument-count agnostic (variadics, struct returns) and keeps the stack
  layout identical.
- `src/bridge/sdl_dlopen.cpp` loads the host SDL and fills the per-symbol
  slots. SDL3 exports every entry point under the `SDL3_0.0.0` version node, so
  each symbol is resolved with `dlvsym(handle, name, "SDL3_0.0.0")` first and
  only falls back to plain `dlsym` (with a warning) for unversioned builds.
- `src/bridge/vk_bridge.cpp` replaces the entry points DXVK gets from
  `vkGetInstanceProcAddr`/`vkGetDeviceProcAddr` with the Vulkan stubs, so the
  loader and the ICD always run on glibc TLS with a clean host FP environment.
- `src/win32/opengl32.cpp`, `tools/gen_gl_wrappers.py`, and
  `src/bridge/gl_context.cpp` switch `%gs` and apply `HostCallFp` around every
  GL/GLX/EGL call. The generated GL wrappers carry
  `__attribute__((force_align_arg_pointer))` (the guest may call them with a
  misaligned stack) and fetch the real host entry point at lookup time —
  `wglGetProcAddress()` and `GetProcAddress(opengl32.dll, ...)` resolve it
  while the caller's context is current; the wrapper keeps a lazy fallback for
  direct imports and for lookups made before a context existed. The same
  wrappers are exported as hidden C symbols under their real GL names so the
  statically linked dxgl backend can call them directly without going through
  the guest module table or host libGL.
- `src/win32/winhttp.cpp` and `src/win32/wininet.cpp` wrap all host `libcurl`
  calls in `HostCallFp` + `sdl_host_enter()`/`sdl_host_leave()`, and their
  callbacks (`curl_write`, `curl_header`, `curl_cookie_header`) immediately
  switch back to musl TLS before running any runtime/musl code.
- All other callbacks from host code into the runtime (GL debug callbacks, SDL
  audio, SDL file dialogs, SDL thread entry) enter musl TLS first and reset the
  host FP environment on new thread entry.

## Current state

- `mew4g-static-probe` (`tools/static_probe.cpp`) is the bring-up gate; it is
  part of `ctest` in this preset.
- `ctest --test-dir build-musl` passes 60/60 tests.
- Mirror's Edge reaches the main menu and gameplay with DXVK; D3D9 and D3D11
  rendering works through dxgl on X11 and Wayland as well.

## Remaining work / caveats

1. **Per-thread TCB/TEB lifetime.** `__mew4g_tls_install` allocates from a
   4 MiB pool (1024 concurrent threads per process) and `__mew4g_tls_release`
   returns the slot on thread exit so TCBs are reused. Regular `CreateThread`
   TEBs remain arena-allocated until process exit (thread-pool guest TEBs are
   freed on join).
2. **Audio callback threads.** SDL's audio thread is attached on first callback
   (`mew4g_host_thread_enter`); its TCB lives until the process exits.
3. **Unwrapped host entry points.** A Vulkan extension entry point that is not in
   `vulkan_core.h` falls back to the raw pointer (warned once). Adding it to the
   generator's input fixes that.
4. **Exit path.** The static build calls `_exit()` after the guest process ends:
   host/libc++ static destructors are not run.
5. **Allocator ownership.** Objects crossing the boundary must be freed by the
   allocator that created them: the runtime only passes its own memory to SDL,
   and `HeapAlloc`/CRT allocations come from the arena-backed guest heap rather
   than host `malloc`. (`LocalAlloc`/`GlobalAlloc` currently wrap host
   `malloc`/`calloc` and must be matched with `LocalFree`/`GlobalFree`, not
   `HeapFree`.)
