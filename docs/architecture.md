# mew4g architecture

## Goals

Reimplement the parts of the runtime needed to load 32-bit Windows
game executables and run their non-graphics Win32 code, with a clean-room
C-like C++ core.
D3D/DXGI are provided by the merged DXVK-Sarek backend (Vulkan or its built-in
dxgl OpenGL backend). XAudio2 is provided by FAudio. Steamworks is bridged to
the host Steam client shim.

This is a game runtime, not a general-purpose Windows replacement. Two
simplifications are deliberate: child-process creation is not implemented,
including launching service processes, and `WinVerifyTrust` returns success
without validating Authenticode signatures. The latter is a compatibility shim,
not a security boundary: do not rely on it to establish trust in guest files.
Games or launchers that require child processes are consequently unsupported.

## Address space

The host ELF is linked non-PIE at the standard i386 base (`0x08048000`, below
the guest arena). The guest arena starts at `0x20000000` (`kArenaBase`) and
reserves `MEW4G_ARENA_SIZE` (default `0x60000000`, 1.5 GiB, `0x20000000-0x7fffffff`,
with a `kArenaSizeMin = 0x4ff00000` / 1279 MiB fallback if host mappings
collide) as a contiguous `PROT_NONE` range managed by the page allocator.

- Guest images and `VirtualAlloc` allocations come from the arena.
- Guest thread stacks also come from the arena, so stack addresses are low
  like Windows.
- A PE with a preferred base outside the arena is mapped directly there with
  `MAP_FIXED_NOREPLACE` if the address is free. This supports DLLs such as
  mingw-built plugins that have no relocation directory.
- Under `MEW4G_STATIC_MUSL`, `src/core/early_init.cpp` reserves the arena
  range before the host dynamic linker maps glibc/SDL so host libraries land
  outside it.

The page allocator keeps both a `first_free` watermark (everything below it is
known used) and a `last_free` watermark (everything above it is known used), and
scans the one-byte-per-page bitmap word-at-a-time, honoring `VirtualAlloc`'s
64 KiB granularity; `mprotect` runs outside the arena lock and allocation sizes
live in a per-page table (`alloc_size[first_page]`), so `arena_free` is O(1).
This is not micro-optimisation: loading a map performs roughly 350,000
allocations, and the previous first-fit-from-zero scan plus a linear search
through the live-allocation list cost several seconds of startup on its own.

Arena invariants to preserve:

- **Top-down vs. bottom-up placement (`arena_alloc_top`)**: `VirtualAlloc`
  (unless `MEM_TOP_DOWN` is requested) and large direct heap blocks grow
  bottom-up from `first_free`. Small-block heap slabs
  (`src/core/heap.cpp`) and guest thread stacks/TEBs
  (`src/core/guest_thread.cpp`) allocate top-down from `last_free` via
  `arena_alloc_top`. Putting small-block slabs at the bottom pins
  holes inside freed `VirtualAlloc`/large-block regions and fragments the arena
  under large-map loads; each size class caches at most one empty slab, freeing
  additional empty slabs back to the arena immediately and reclaiming cached
  ones on OOM or `HeapCompact`. Under `MEW4G_STATIC_MUSL`, exited guest threads
  also free their arena stack and signal altstack once control returns to the
  host pthread stack.
- **Slack page vs. fixed-address (`require_preferred`)**: committed allocations
  of at least 64 KiB reserve one extra mapped slack page so minor guest
  overruns (such as SR2's texture loader) do not fault on an adjacent
  `PROT_NONE` page. `PROT_NONE` reservations and `require_preferred` requests
  must *not* add a slack page, or fixed-address `VirtualAlloc` calls collide
  with neighbouring blocks.
- **Fixed-address probes are not OOM**: hook libraries (e.g. SafetyHook /
  Juiced) walk `VirtualQuery` and probe `VirtualAlloc(lpAddress, ...)` at
  addresses that round down onto an occupied 64 KiB boundary before falling
  back to `lpAddress = NULL`. Failed `require_preferred` requests log at
  `DEBUG`, reserving `WARN arena: out of memory` for genuine exhaustion.
- **Lockless `arena_readable()` and nullable `arena_query()`**: pages are
  marked `kPageNoAccess` before `mprotect()` on alloc and before
  `mmap(PROT_NONE)` on free so lockless `arena_readable()` never vouches for
  uncommitted or freed memory. Every out-parameter of `arena_query()` is
  optional (`VirtualProtect` and `WriteProcessMemory` pass `nullptr` for unused
  fields).

## Guest threads and TEB/PEB

The host main thread owns SDL. The guest entry point
runs on a separate pthread. Each guest thread gets:

- A 4 KiB TEB at FS base, installed with the i386 `set_thread_area` syscall.
  glibc uses GS for its own TLS, so FS is free.
- A PEB with image base and basic fields.
- A stack allocated from the arena — installed with `pthread_attr_setstack` in
  the glibc build, or entered via `mew4g_call_on_stack` from an
  `SDL_CreateThread` host thread in the `MEW4G_STATIC_MUSL` build.

Important TEB offsets (Windows x86 ABI): `FS:[0]` SEH chain, `FS:[4]` stack
base, `FS:[8]` stack limit, `FS:[0x18]` self, `FS:[0x30]` PEB, `FS:[0x34]`
last error, TLS slots at `0xE10`.

## Windows ABI

Guest-callable functions across all Win32 calling conventions (`MEW4GAPI`
stdcall, `MEW4GCDECL` cdecl, `MEW4GFASTCALL` fastcall, and `MEW4GTHIS`
thiscall) carry `force_align_arg_pointer`. Windows x86 guarantees only 4-byte
stack alignment, while Linux/GCC may generate 16-byte-aligned SSE accesses, so
every PE-reachable host function realigns its stack in the prologue. Static
host libraries invoked directly from guest code (such as OpenAL Soft via
`dsoal-aldrv.dll`) are compiled with `-mstackrealign` for the same reason.
Assembly fallback stubs are scalar-only and call a realigning logging function.
PE entry points are called with no arguments; DllMain and TLS callbacks use
stdcall with `(base, reason, reserved)`.

The same rule applies to internal helpers that host 16-byte-aligned FP save
images and are reached from guest-aligned or signal stacks (`MEW4GALIGN`):
`fxsave`/`fxrstor` fault with a general-protection exception on a misaligned
operand.

Two build-wide runtime constraints apply across all Win32/core code:

- **64-bit file offsets (`_FILE_OFFSET_BITS=64`)**: the 32-bit i386 runtime is
  built with 64-bit `off_t`/`stat` so >2 GiB game archives do not fail with
  `EOVERFLOW` or truncate offsets in `SetFilePointerEx` / `GetFileSizeEx`.
- **No musl `pthread_mutex_*` in `mew4g`**: under `MEW4G_STATIC_MUSL`, runtime
  locks must use `core/sync.h` (`mew4g_mutex_t`, `mew4g_cond_t`), never
  `pthread_mutex_t`. A post-link guard rejects any build that pulls musl's
  `pthread_mutex_*` into the binary.
- **String conversion NUL-termination**: `utf8_to_utf16` / `utf16_to_utf8` in
  `src/core/strings.cpp` safely handle `NULL` inputs and always NUL-terminate
  output buffers on truncation.

## FP environment across host<->guest boundaries

**Hard rule:** every foreign call boundary — guest->host, host->guest, and new
thread entry — must isolate the floating-point environment (x87 control word,
x87 register stack, and MXCSR). Never assume a host driver or library uses only
SSE or tolerates guest FP state.

Guest PE code runs on host threads and freely mutates the x87 register stack,
control word, and MXCSR. Two real failure modes make isolation mandatory in both
directions:

- **Dirty x87 stack into host code:** a `DllMain` or game routine that leaves
  values on the x87 stack makes the next host `fld` overflow, produce an
  indefinite NaN, and break FP comparisons (e.g. GLib/GTK loaded via SDL's
  libdecor aborts in cairo).
- **Narrowed x87 precision into host libraries and child threads:** D3D9 without
  `D3DCREATE_FPU_PRESERVE` sets the x87 control word to 24-bit precision
  (`0x007f`). Linux `clone()`/`pthread_create()` inherits the creator's x87 CW
  onto newly spawned threads, so any host library or worker thread (FFmpeg
  `wmapro` IMDCT/`exp2`, OpenGL/Vulkan drivers, SDL3, FAudio, OpenAL, FreeType,
  `libcurl`/TLS) running without a host FP reset silently computes corrupted
  results.

`src/core/fp_state.h` and `src/core/teb.h` enforce this boundary everywhere:

- `HostCallFp` brackets every guest->host library call in C++ (OpenGL wrappers
  in `tools/gen_gl_wrappers.py`, `winhttp.cpp`/`wininet.cpp` `libcurl` calls,
  `wmvcore.cpp`, `vfw.cpp`, `audio_out.cpp`, `xaudio.cpp`, `openal_driver.cpp`,
  `dsound.cpp`, and FreeType via `FtLock` in `gdi_internal.h`): it saves the
  caller's FP state, loads the host default (`0x037f`/`0x1f80`), and restores
  the caller's state on return.
- The generated SDL3 and Vulkan assembly trampolines (`tools/gen_sdl_wrappers.py`)
  perform the same save/reset/restore automatically using per-thread x87 CW and
  MXCSR side stacks in `TEB` (`0xD00` / `0xD44`), so every `SDL_*` and `vk*`
  call is isolated without per-call-site boilerplate.
- `fp_reset_host_env()` runs at the entry of every runtime and guest thread
  trampoline (`src/core/sdl_thread.cpp`, `src/core/guest_thread.cpp`) so child
  threads never inherit a guest's narrowed x87 CW across `clone()`.
- `GuestCallFp` brackets every host->guest call (PE entry, DllMain, TLS
  callbacks, thread starts, window-procedure dispatches, DirectInput
  enumeration callbacks, WinHTTP status callbacks, and XAudio2/FAudio voice
  callbacks): the guest starts with a clean environment like a Windows thread,
  and the host default is restored when the call returns.
- `GuestFpContext` is used where the runtime dispatches guest SEH handlers
  (fault handlers, `RaiseException`, `RtlUnwind`): runtime code runs with the
  host default, each guest handler runs with the guest's own environment,
  and what a handler leaves stays visible to the next handler and to the
  resumed guest, as on Windows.
- `seh_resume` restores the FP environment from the CONTEXT
  (`ExtendedRegisters` fxsave image, like `NtContinue` with
  `CONTEXT_EXTENDED_REGISTERS`) before transferring control; synthesized
  unwind-target contexts get a sane default environment, matching the
  volatility of FP state across an abnormal transfer.

Implemented exports are installed by `module_set_export_fn`. The rest point to
generated stubs that log once, set `ERROR_CALL_NOT_IMPLEMENTED`, clear the
return value, and execute `ret N`, where `N` is the stdcall argument byte count.
This lets missing APIs return failure without corrupting the guest stack.
Exports whose ABI cannot be recovered keep the terminating fallback.

## PE loader

1. Validate DOS/NT headers, PE32 magic, i386 machine, section count.
2. Reserve/map `SizeOfImage`; copy headers and sections; zero-fill.
3. Apply `IMAGE_REL_BASED_HIGHLOW` relocations when the image moved.
4. Register the module before resolving imports (supports circular imports).
5. Parse the export directory into host-owned `ModuleExport` entries.
6. Resolve normal and delay-load imports by name or ordinal, recursively
   loading disk DLLs.
7. Run TLS callbacks, then DllMain (DLL) or the entry point (EXE).
   `LoadLibraryEx` with datafile-style flags maps the image and parses exports
   but skips import binding and DllMain.
8. `FreeLibrary` currently decrements refcounts; unmapping is deferred.

Built-in modules are assigned synthetic `HMODULE` base addresses starting at
`0xF0000000` (above the `0x20000000-0x7fffffff` guest arena) so they never
collide with `VirtualAlloc` regions or mapped PE images.

## Threads and synchronization

`CreateThread` allocates a guest `ThreadObj` and a handle, then starts a guest
pthread with a TEB and an arena-backed stack. `CREATE_SUSPENDED` is honored:
the guest entry point blocks on a per-thread gate until `ResumeThread`, so
Win32 code that creates a thread suspended and resumes it after setup keeps
its ordering (UE3 starts its game thread this way; running the entry point
early makes the engine tick before its world exists). `SuspendThread` can
increment the count of an already-suspended startup thread, but returns
`ERROR_CALL_NOT_IMPLEMENTED` for a running thread. A host signal cannot safely
park a thread that may be holding runtime, allocator, or SDL locks; callbacks
can execute guest code while such locks remain held, so the instruction pointer
alone is not a reliable safe-point test. Only the main guest thread sets
the process-exited flag when it returns; secondary threads notify their wait
objects and terminate. Events, mutexes, semaphores, and critical sections are
implemented with host pthread mutexes/condvars and guest-visible handles or
pointers. `WaitForMultipleObjects` is a polling layer over the per-object waits.

## Registry, shell, and other DLLs

The guest environment is isolated: `getenv`/`_wgetenv` and `GetEnvironmentVariable*` never see host
variables, and `SetEnvironmentVariable*` writes only to a dummy in-runtime table that the guest can
read back. `oleaut32` implements BSTR and VARIANT basics. `ws2_32` also implements WSA event objects and network-event selection with
poll-backed eventfds. `psapi` enumerates the game's own module table and exposes its memory
counters; every query accepts only `GetCurrentProcess()`'s pseudo-handle, so no other process is
ever visible. The remaining entry points are stubs. Matching K32* aliases are added to kernel32
for modern import tables.
`ole32` provides COM initialization/security, the task allocator, GUID helpers,
OLE lifecycle entry points, property variants, and `CoCreateInstance`/
`CoCreateInstanceEx` for DirectInput8.
`advapi32` keeps an in-memory key/value tree with UTF-16 string values and
persists it to `<prefix>/registry.yaml` (created at startup when missing,
read back when present, and rewritten on every guest mutation, all under the
registry lock). `shell32` maps CSIDL folders to the
prefix and uses the VFS for directory creation. `comctl32` implements image
lists, common-control entry points, and default control window classes;
`dinput8` exposes minimal IDirectInput8 and device COM vtables. Each object
carries independent ANSI and Unicode interface views over shared state, so
`EnumDevices`, `EnumObjects`, `GetDeviceInfo` and the effect-info calls fill
the `W` structures (UTF-16 names, twice the name field) only for callers that
asked for the `W` interface.
`Poll` returns `DIERR_NOTACQUIRED` until the device is acquired, matching real
DirectInput: UE3 only calls `SetCooperativeLevel`/`Acquire` from the failure
path after `Poll`, so returning `DI_OK` unconditionally left the mouse
unacquired and the game received no buffered input. Mouse motion is queued as
buffered `DIDEVICEOBJECTDATA` (DIMOFS_X == 0, DIMOFS_Y == 4, wheel == 8,
buttons == 12..), with SDL's fractional relative deltas accumulated so slow
mouselook is not truncated to zero. Each acquired device owns its buffer, so
two keyboards or mice never consume each other's events, and only events seen
while a device is acquired are queued. `GetDeviceData` reports the offsets the
guest's installed `DIDATAFORMAT` assigns to those objects (dropping objects the
format does not describe), carries the tick each event happened at, and
answers `DI_BUFFEROVERFLOW` when the buffer dropped events. `Acquire` and
`Unacquire` only gate whether new input is stored: they never discard events
already buffered, because UE3 pumps `Unacquire` -> `SetCooperativeLevel` ->
`Acquire` at the top of every `FViewport::UpdateInput` and a flush there would
swallow the previous frame's cursor motion before `GetDeviceData` ran. SDL
relative mode (unbounded deltas) is
enabled once the game creates its DirectInput mouse, but only for as long as
the guest keeps the Windows cursor hidden: SDL stops moving the hardware cursor
in relative mode, so a game that leaves the OS cursor on would have a frozen
pointer in menus. Just Cause 2, for example, never imports `ShowCursor` and
uses `SetCursor(NULL)` for gameplay versus `SetCursor(hCursor)` for menus; the
cursor state is re-evaluated on every `ShowCursor`/`SetCursor`, switching back
to absolute mode (real, moving OS cursor) while it is visible and into
relative mode again for mouselook. Games that hide the cursor for the whole
session and draw their own pointer (UE3) keep relative mode throughout.
`ClipCursor` rects are tracked for `GetClipCursor` and applied as a host
barrier during relative mouselook; with the guest's cursor visible and the
window windowed the pointer belongs to the user, and enforcing a viewport rect
just traps it inside a rectangle (a client-area clip, a stale rect from an
earlier resolution, or the letterboxed image of a different aspect ratio).
A fullscreen guest is different: desktop fullscreen keeps the monitor's mode,
so during relative mouselook the pointer is clipped by hand to the guest's
presented image (the letterbox bars are outside the resolution it renders)
whether or not the guest also set a clip rect. A rect that covers the guest's
client area is the whole screen from the guest's point of view, so when it is
enforced it is mapped onto that image, or onto the whole window for windowed
relative mouselook. Absolute mode never gets a manual barrier: the cursor is
the user's own, host pixels map to guest pixels across the whole scaled image,
and only relative mode confines a pointer in the first place. The barrier is
re-derived when the window, fullscreen state or resolution changes, and it is
released outright when the window loses focus, is minimized or hidden, is torn
down, or leaves fullscreen: no barrier outlives the state that justified it, so
a stale rect can never leave the real cursor trapped in a window the user
cannot see or click.
An
earlier idle fallback switched back to absolute after one second without a
DirectInput read; a movie or loading screen creates exactly that gap, and the
next mouse movement then left the game in absolute mode permanently, where
mouselook stops once the pointer reaches the window edge - the guest's cursor
state does not have that problem. Relative mode is a per-SDL-window property,
so it is re-applied to the focused window on focus gain and when a window is
shown. `ShowCursor`/`SetCursor`/`GetCursorInfo` track the Windows display count
and the current cursor. Keyboard
`WM_KEYDOWN`/`WM_KEYUP` messages carry the DIK scan code in lParam bits 16-23
(UE3 uses it to tell LeftShift from RightShift), and the side-specific virtual
keys (`VK_LSHIFT`..`VK_RMENU`) are kept in sync for GetKeyState polling.
`kernelbase` supplies Fls/time/locale helpers used by modern import tables. Security APIs expose non-privileged token/SID/ACL
objects so games can query identity and privileges without aborting. File
enumeration is implemented on top of the VFS with Windows wildcard matching and
`WIN32_FIND_DATA` translation.

## Synchronization and UI bridge

**Hard constraint:** all SDL windowing and input calls happen on the main
thread. There are no exceptions. Guest code calls UI functions that
need SDL through `ui_bridge_call(fn, arg)`: the guest enqueues a call and waits
on a per-call condvar; the main thread drains the queue, executes the function,
and signals completion. `ui_bridge_assert_main_thread` aborts on violations.
The sole non-main-thread SDL calls are SDL3's explicitly thread-safe
`SDL_AudioStream` queue operations (`SDL_GetAudioStreamQueued` and
`SDL_PutAudioStreamData`), called from the dedicated `mew4g-audio-mix` host
thread in `src/bridge/audio_out.cpp` (never from guest threads); audio device
lifecycle still stays on the main thread.
`ui_bridge_call` also pushes a registered SDL user event, so the main loop
blocks in `ui_bridge_wait` for SDL events or bridge calls instead of polling;
its timeout is bounded by the next Win32 timer (10 ms otherwise).
Posted Win32 messages are routed per target thread as on Windows: window
messages go to the thread that created the window, `PostThreadMessage` and
`PostQuitMessage` to their target/posting thread, and posts made from the
host/SDL thread to the primary guest thread. A single shared queue is not
equivalent: the game's input thread could steal the splash screen's
`WM_DESTROY`, dispatch it on the wrong thread and leave the splash thread
blocked in `GetMessage` forever, hanging startup. Guest wait
APIs use the process-wide generation/condvar in `src/core/wait_wake.cpp`, and
event/mutex/semaphore/message state changes broadcast it.
Plain GDI windows (the startup splash) are created as *software* SDL windows
without a Vulkan/OpenGL surface; GDI paints into the per-window ARGB back
buffer and `EndPaint` uploads it to a streaming texture and presents it with
`SDL_RenderPresent` (`ui_bridge_present_pixels`). `LoadImageW/A` loads real `.bmp` files through
the VFS (`gdi_bitmap_load_file`) so `GetObject` reports the true dimensions —
UE3 sizes its splash window from that — and `DrawStateW`/`DrawStateA`
(`DST_BITMAP`) blit the bitmap into the window. Before this, the splash was a
32x32 stub with no window at all, so the whole engine-startup/map-load phase
(where UE3 has not created the D3D device yet) showed nothing on screen.
All SDL windows are created hidden. `ShowWindow` only records the guest's
intent; the window is mapped at the first actual swap: `SDL_RenderPresent` for
software windows, and the D3D9/DXGI/OpenGL present hooks
(`mew4g_window_before_present` / `mew4g_frame_presented`,
`ui_bridge_present_window`) for 3D windows. This is why the splash appears
fully painted and the game window appears with its first real frame (the
loading screen) instead of an empty white/black window.

The D3D9/DXGI pre-present hook runs before the presenter creates its Vulkan
surface and swap chain, and the show path blocks in `SDL_SyncWindow` until the
window manager has mapped and configured the window. Mapping the window after
the first swap made the surface extent change while the next present was
recreating the swap chain, which occasionally failed with "Failed to recreate
swap chain" at startup. Swap-chain recreation is also retried briefly for
transient out-of-date surface states.

The SDL gamecontroller backend is isolated in `src/bridge/gamepad.cpp`; XInput
modules only read a mutex-protected snapshot and marshal rumble through the
bridge. Window creation/destruction, position/size, title, show/hide, and
message boxes go through `ui_bridge_*` window helpers, and GL entry-point lookup
goes through `sdl_gl_getprocaddress`; they all self-check main-thread affinity
before touching SDL.

Window events are translated on the main thread into `WM_*` messages and
pushed into a global message queue. Guest threads block in `GetMessage` on a
condvar. `PeekMessage(PM_NOREMOVE)` returns the first matching message in
place without removing it; only `PM_REMOVE` dequeues. (Popping and re-posting
on a mere peek reorders key/mouse messages and lets a peek-then-remove pump
process the same key press more than once.) Keyboard messages follow Windows'
state-transition model: a `WM_KEYDOWN` is emitted for every SDL press (auto-
repeat presses carry the previous-state bit in `lParam`), but a `WM_KEYUP` is
only emitted when the key was actually down. SDL can report a release without
a matching press after device hotplug or a focus resync; forwarding it would
run UE3 `OnRelease` bindings twice. SDL keycodes with no Windows virtual-key
equivalent are dropped instead of being passed through, since the guest
indexes its key tables by virtual-key code.

The key state returned by `GetKeyState`/`GetAsyncKeyState`/`GetKeyboardState`
is applied when the `WM_KEY*` message is dispatched to the guest, not when SDL
reports the event. UE3 polls `GetKeyState` for every virtual key in its
per-frame input update *and* handles `WM_KEYDOWN`/`WM_KEYUP`; if the polled
state changes before the message is processed, the poll synthesises a release
and the message handler fires a second one. In the front-end that executes
`OnRelease PauseGame` twice, so pressing Escape opens the quit confirmation
and dismisses it again within one frame ("inputs are duplicated" in menus).
Applying the transition at dispatch time makes both paths observe the same
ordering they do on Windows. `DestroyWindow` sends `WM_DESTROY` synchronously before invalidating
the window handle, matching Windows ordering. SDL focus changes are translated
to `WM_ACTIVATE`/`WM_SETFOCUS` and `WM_KILLFOCUS`/`WM_ACTIVATE(WA_INACTIVE)`:
UE3 marks the viewport active from those messages and only polls joystick
including XInput state while the viewport is active, so without them the
initial "Press Any Key" screen never sees a gamepad even though the menus
afterwards do.

Windows destroys a thread's windows when the thread terminates, without the
program calling `DestroyWindow`. This is not a corner case: Mirror's Edge runs
its splash screen on a dedicated thread and asks that thread to quit by posting
`WM_DESTROY`; the splash disappears only because its owning thread exits. The
runtime performs the same teardown from the guest thread exit path
(`user32_detach_thread`, called by `thread_start` and `ExitThread`): the window
object is released immediately and the SDL window is destroyed on the next
main-thread pump, so a splash or any other window created on a worker thread
cannot outlive it. Windows that may still own a 3D swap chain are kept alive
until shutdown instead, because DXVK can call into SDL with the window while
releasing the device after `WM_DESTROY`.

### Startup and transition loading screens

`GetSystemInfo` must report the host's processor count. UE3 branches on it in
`UGameEngine::LoadMap`: with more than one processor it starts the load-map
movie first and loads asynchronously while the game thread keeps drawing the
transition (the chapter clip plus the localized `[TdTransition]` text, e.g.
"LOADING MAIN MENU"); with a single processor it loads synchronously first and
only then plays the movie, i.e. the loading screen appears after the wait that
it was supposed to cover.

mew4g used to hardcode `dwNumberOfProcessors = 1` (and a one-bit affinity
mask). That put the engine on the uniprocessor path, so every load was a
several-second frozen frame followed by a ~0.2 s glimpse of the loading movie,
at startup and on every chapter transition alike. `GetSystemInfo` /
`GetNativeSystemInfo` now fill in the online CPU count and affinity mask from
`sched_getaffinity` (falling back to `sysconf(_SC_NPROCESSORS_ONLN)`), clamped
to the 32 CPUs a 32-bit `SYSTEM_INFO` can describe.

No rendering-side workaround is needed: the loading movie is a normal engine
frame, and the engine keeps it on screen for the real duration of the load.

## VFS

The VFS resolves Windows paths against mount points. Defaults:

- `C:` -> `<prefix>/drive_c` (writable)
- `C:\gamedir` -> `MEW4G_GAMEDIR_HOST` from `src/config.h`, resolved against
  the startup directory (`.` = the startup directory, `..` = its parent).
  This is the game root: `MEW4G_EXE` is resolved below it when it is not in
  `MEW4G_PE_PATH`, so `Binaries/Game.exe` keeps the whole game tree visible at
  `C:\gamedir`. `MEW4G_PE_PATH` is queried first for every `.dll`/`.exe` load
  (main and fallback executables, imports, `LoadLibrary*` including explicit
  paths, and built-in DLL names); if the file is not there, normal resolution
  falls back to the game tree, startup directory, prefix, and built-ins. The
  guest starts with its current directory set to the executable's directory
  inside the root (`C:\gamedir\Binaries`), as a Windows launch does. The mount
  is writable, as the install directory is on Windows, so writes from the
  guest (settings trees, save probes) land in the real installation.

Paths are normalized, separators are unified, and each component is resolved
case-insensitively by scanning the parent directory. This covers the common
game case (`DATA\Foo.ini` vs `data\foo.ini`) without an archive reader.
Directory enumeration follows the Windows wildcard rules: `?` matches one
character, `*` matches any run, and a trailing `.*` is optional (DOS legacy),
so the package scan's `*.*` also matches extensionless names such as
directories and the scan recurses into them.

`GetModuleFileNameA/W` always report the fully qualified guest path; modules
loaded from relative paths are resolved through the VFS first, because guests
  derive their base directory by stripping the file name.

Win32 console and null device names (`CONOUT$`, `CONIN$`, `NUL`, with optional
`\\.\` / `\\?\` prefixes) are intercepted in `CreateFile` before VFS
resolution and backed by `dup(1)`, `dup(0)`, and `/dev/null`. Routing them
through the VFS would resolve a guest character device against the mounted
file tree, so UCRT `freopen("CONOUT$", "w", stdout)` would get an ordinary
file or none at all and close `stdout` (`_file = -1`), aborting on the next
`printf` with `STATUS_INVALID_CRUNTIME_PARAMETER` (`0xC0000417`).

## Networking

`ws2_32` and `wsock32` share one BSD-socket backend. Winsock `SOCKET` values
are handles pointing at a host fd; `fd_set`/`timeval` conversions are done at
the boundary. `WSAGetLastError` is a separate thread-local value; host errno
is mapped to the Winsock error space. `XInput` similarly maps SDL
GameController state into the XInput packet format.

## GDI and FreeType

`gdi32` maintains a font database by scanning system font directories and
loading each face through FreeType to read its family name. `CreateFontA/W`
selects the best family match and sets a pixel size. A DC holds a target
surface, selected font, colors, alignment, and clip.

Text rendering decodes UTF-8 to code points, maps them to glyph indices,
renders grayscale glyphs with FreeType, and alpha-blends them into a 32-bit
BGRA surface. Window DCs point at a per-window software backbuffer; all drawing
stays in that CPU buffer. There is no SDL renderer/present path for GDI -
window presentation belongs to D3D, DirectDraw, or OpenGL.

## Exceptions

`RaiseException` builds an `EXCEPTION_RECORD`/`EXCEPTION_POINTERS` pair, walks
the guest `FS:[0]` SEH registration chain, and calls each handler with the
Windows x86 handler ABI. Handlers that return `ExceptionContinueExecution` are
honored, including restoring the guest context when they set a new `Eip`.
Otherwise the registered unhandled/vectored filters run. Hardware faults
(SIGSEGV/SIGFPE/SIGILL/SIGBUS) are captured on a per-thread altstack, converted
to Windows exception records, and dispatched through the same chain. When a
handler returns `ExceptionContinueExecution` and sets `Eip`/`Esp`, the guest
context is restored and execution resumes; this also works for hardware faults.
`RtlUnwind` walks the chain up to the target frame, invokes handlers with
`EXCEPTION_UNWINDING`, and transfers control to the target IP/frame.

When no real `msvcrt.dll` is present in the prefix, `msvcrt_init_fallback()`
registers the built-in CRT, which supplies the MSVC x86 EH layer:

- `_CxxThrowException` copies the thrown object and raises SEH code
  `0xE06D7363` with the classic `FuncInfo`/`ThrowInfo` arguments.
- `__CxxFrameHandler`/`2`/`3` parse `TryBlockMap`/`HandlerType` tables, match
  catch types by RTTI name, copy the exception object to the catch slot, run
  destructor funclets from the unwind map, unwind inner frames with `RtlUnwind`,
  and transfer control to the compiler-generated catch funclet.
- `_except_handler3`, `_local_unwind2`, and `_global_unwind2` implement MSVC
  `__try`/`__except`/`__finally`, including filter execution and finally
  cleanup. A non-C++ SEH record only matches `catch(...)` in functions built
  with `/EHa`; C++ exceptions remain visible to SEH `__except` filters.

## Vulkan / OpenGL backend selection

The backend is detected once at startup, before the built-in D3D modules are
registered. `src/bridge/gfx_backend.cpp` loads the Vulkan loader through
`SDL_Vulkan_LoadLibrary`, creates a temporary `VkInstance`, enumerates physical
devices and rejects CPU-only implementations (`VK_PHYSICAL_DEVICE_TYPE_CPU`,
i.e. llvmpipe/lavapipe):

- an accelerated device exists -> DXVK (Vulkan)
- no accelerated device -> OpenGL:
  - DXVK-Sarek's built-in dxgl backend when `MEW4G_ENABLE_DXGL` is on
    (the default), with no external DLLs needed
  - otherwise WineD3D, using the `d3d9.dll` + `wined3d.dll` pair next to the
    game executable

An explicit `MEW4G_DLL_OVERRIDES` entry still wins over the built-in modules.
`MEW4G_DISABLE_DXVK` also disables dxgl, so the OpenGL path requires the
WineD3D DLL pair in that configuration.

`MEW4G_DISABLE_GL_FALLBACK` in `src/config.h` skips the probe and keeps DXVK
unconditionally, even when the only physical device is a CPU implementation
(llvmpipe/lavapipe). The OpenGL fallback is not necessarily an improvement
there, and without dxgl it additionally requires the WineD3D DLL pair;
`MEW4G_GL_FALLBACK_EXE` is ignored in that configuration.

`MEW4G_FORCE_GL` / `MEW4G_FORCE_OPENGL` skip the probe and start in OpenGL
mode (dxgl by default); `MEW4G_FORCE_VK` / `MEW4G_FORCE_VULKAN` skip it and
start in Vulkan mode (useful with a software Vulkan device). If both are set,
OpenGL wins. `MEW4G_FORCE_GL` still selects OpenGL when
`MEW4G_DISABLE_GL_FALLBACK` is set.

The built-in dxgl backend works with both X11/Xwayland and native Wayland SDL
windows through the runtime's `opengl32` context implementation. The legacy
WineD3D fallback remains sensitive to EGL context hand-off between the splash
and game windows on native Wayland. No `SDL_VIDEODRIVER` setting is required
for either path.

DXVK drops do not ship `wined3d.dll`, so they are left alone. An explicit
override also works: built-in modules win over files in the game directory, so
a native module can be named in `MEW4G_DLL_OVERRIDES` in `src/config.h`, which
keeps it from being registered as a builtin and lets the loader resolve the PE
from the game search path. Both `name` and `name=native` select the native
DLL, while `name=builtin` keeps the builtin:

```
mew4g                       # auto: Vulkan if accelerated
MEW4G_FORCE_GL=1 mew4g      # force OpenGL (dxgl, or WineD3D if dxgl is off)
MEW4G_FORCE_VK=1 mew4g      # force DXVK/Vulkan
```

With `MEW4G_DLL_OVERRIDES "d3d9"` in `src/config.h`, mew4g leaves `d3d9.dll`
to the DLL next to the executable.

`MEW4G_ASI_LOADER` in `src/config.h` builds the equivalent of an
Ultimate-ASI-Loader proxy into the runtime: on the first load of one of the DLLs
named in `MEW4G_ASI_TRIGGER_DLLS` (for example `d3d9`, `dinput8` or `version`),
`src/loader/asi_loader.cpp` scans the game root and the executable's directory
for `.asi` plugins, in the root and in its `scripts`, `plugins` and `update`
subfolders, one level of subfolders deep and alphabetically within each folder.
Each plugin loads with the current directory set to its folder and gets an
`InitializeASI` call when it exports one. `"*"` in the trigger list loads the
plugins right after the executable instead, for games that never reference a
proxy DLL. A plugin is loaded at most once, and the scan does not run when
`MEW4G_ASI_LOADER` is 0.

WineD3D's path touches a number of Win32 contracts that DXVK does not, all of
which the runtime now provides:

- **Adapter LUID**: `AllocateLocallyUniqueId` (advapi32) is required for the
  synthetic adapter LUID. Without it `Direct3DCreate9` fails and games
  dereference a null device.
- **Display modes**: `EnumDisplaySettingsA/W/ExA/ExW` enumerate the primary
  display's SDL fullscreen modes (plus a synthetic desktop entry when SDL is
  not up yet), and `ChangeDisplaySettings*` report success. An empty mode list
  makes WineD3D report zero modes and games bail out of renderer init before
  `CreateDevice`. Display-mode changes never switch the monitor: the window is
  made desktop-fullscreen, the guest client follows the requested mode size
  (which is what WineD3D renders and presents at), and the GL present path
  scales that frame to the drawable with the configured letterbox/stretch
  rules; leaving the mode restores the windowed client size. The Vulkan D3D9
  present honours the same setting: a fullscreen swap chain asks
  `mew4g_fullscreen_fit_rect` (in `src/win32/d3d_bridge.cpp`) for an
  aspect-fitted destination rect, and DXVK's swap chain blitter clears the
  rest of the image to black, so a 4:3 frame is pillarboxed instead of
  stretched over a 16:9 monitor. (The DXGI/D3D11 swap chain still stretches.)
  DXVK reaches the display through
  its SDL3 WSI and never requests Vulkan exclusive fullscreen:
  `VK_EXT_full_screen_exclusive` is left disabled on the device and the
  presenter always passes `VK_FULL_SCREEN_EXCLUSIVE_DISALLOWED_EXT`, so even
  a swap chain that asks for exclusive mode cannot get ownership.
- **Zero-size heap allocations**: `HeapAlloc(GetProcessHeap(), 0, 0)` must
  return a valid pointer, not `NULL`. Wine 8's `d3d9!device_init` seeds its
  FVF declaration array with exactly that call and aborts device creation if
  it sees `NULL`.
- **Rect helpers**: WineD3D imports `SetRect`, `IntersectRect`, `EqualRect`,
  `IsRectEmpty`, `UnionRect`, `OffsetRect`, `InflateRect` and `PtInRect` from
  user32. A no-op `SetRect` leaves the caller's rectangle uninitialized, which
  surfaces as `GL_INVALID_VALUE in glScissor` and an unrendered (black) frame.
- **Pixel formats**: `wglChoosePixelFormatARB`/`wglGetPixelFormatAttribivARB`
  must describe one consistent format. In particular the WGL attribute
  constants are not contiguous: `WGL_BLUE_BITS_ARB` is `0x2019` (not
  `0x2017`) and `WGL_SWAP_METHOD_ARB` is `0x2007` (not `0x201F`). WineD3D
  validates the reported color depths before accepting a format.
- **Swap lookup**: WineD3D resolves its present entry point with
  `wglGetProcAddress("wglSwapBuffers")` rather than importing it, so
  `wglGetProcAddress` must serve the plain WGL 1.0 names too.
- **Swap thread**: `SDL_GL_SwapWindow` and `SDL_GL_SetSwapInterval` always run
  on the SDL main thread. Rather than moving a guest context onto the visible
  window, `wglSwapBuffers` snapshots the guest's private drawable into a shared
  texture with a `GLsync` fence and marshals `present_on_main` to the SDL main
  thread, which binds the share group's anchor context to the visible window,
  blits, and swaps. `ui_bridge_present_window` still maps the window on the
  first swap.
- **GL debug callbacks**: `GLDEBUGPROC` is stdcall in the guest and cdecl in
  the host GL library. Passing the guest callback straight to
  `glDebugMessageCallback` corrupts the host stack on the first GL error (the
  host then returns into the message string). The generated wrappers register
  a host trampoline instead, which calls the guest callback with stdcall.

The `wglshare.exe` ctest fixture also runs against this path.

## WGL / OpenGL bring-up

`opengl32.dll` is a built-in module. SDL GL context creation, deletion,
swap-interval updates, and buffer swaps are all performed on the SDL main
thread through `src/bridge/gl_context.cpp` and `ui_bridge_call()`. Guest
threads only render into their own private hidden drawables.
`wglGetProcAddress` and the module exports return generated stdcall wrappers
for 3,132 desktop GL functions; the wrappers load host GL entry points through
SDL on first use. Each wrapper is also exported as a hidden C symbol under its
real GL name (`glFoo`, with `mew4g_glFoo` as the internal alias) so the
statically linked dxgl backend can call the runtime's wrappers directly
without interposing on host `libGL`. Pixel-format selection is a single 32-bit
RGBA/24-bit depth/8-bit stencil format. Windows are created with
`SDL_WINDOW_OPENGL` when the automatic backend selection chose OpenGL (or when
`MEW4G_FORCE_GL` is set). This is the backend used by the built-in dxgl OpenGL
backend and by WineD3D when dxgl is disabled; the generated wrapper list lives
in `src/generated/gl_wrappers.h` and is rebuilt by `tools/gen_gl_wrappers.py`.

WGL sharing cannot be expressed directly with SDL: SDL only shares with the
context that is current on the creating thread, while `wglShareLists` and
`wglCreateContextAttribsARB` allow sharing without either context being
current, and guest contexts may be current on arbitrary guest threads. The
runtime therefore models WGL share groups explicitly:

- `HGLRC` values are deferred handles. No GL context is created until the
  first `wglMakeCurrent`, by which time `wglShareLists` has established the
  group. Context creation uses a private hidden drawable sized from that
  make-current call.
- Every share group owns a private **anchor** context that only the SDL main
  thread ever makes current. New guest contexts are created with
  `SDL_GL_SHARE_WITH_CURRENT_CONTEXT` while the anchor is current, so sharing
  never depends on a guest-visible context's currentness or thread. The anchor
  also serves as the main-thread presenter for its share group, reading each
  member's shared present texture through a per-group `anchor_read_fbo` and
  blitting it onto the visible window.
- The anchor shares the group's first context attributes. Context deletion
  and `wglShareLists` migration refcount the group. When the last member
  disappears, the anchor and its hidden drawable are destroyed on the main
  thread.
- Creation releases the new context from the main thread (`SDL_GL_CreateContext`
  makes it current there) so the guest thread can own it.
- A lazy creation first releases the calling thread's current context. SDL
  creates the new context on the main thread, on a new private drawable (see
  below), so it never touches the visible window. If creation or the final bind
  fails, the calling thread is left without a current context, as WGL
  specifies for any failed `wglMakeCurrent`. The release lives in
  `wglMakeCurrent` in `src/win32/opengl32.cpp`.
- Each `WglContext` records its owning guest thread and current window. The
  same context cannot be current on two threads (`ERROR_BUSY`), while
  different contexts render concurrently from different threads because each
  one has its own private drawable. `wglDeleteContext` fails with `ERROR_BUSY`
  when another live thread owns the context or its lazy creation is in flight.
  The calling thread's binding is dropped on a failed make-current, matching
  WGL.
- A guest thread that exits with a context current releases it in
  `opengl32_thread_detach`, called from the shared thread-exit path. This keeps
  ownership records and EGL bindings from outliving the thread.
- `g_context_lock` protects the handle/group tables but is never held across
  `ui_bridge_call`. A context being lazily created is marked `creating`, and
  the first member of a group marks the group `creating` while it builds the
  anchor. Other threads wait on `g_context_cond` instead of racing the
  creation, and the target window is reserved before the lock is released.

### Private drawables and presentation

SDL's EGL backend creates one `EGLSurface` per `SDL_Window`, and EGL allows a
surface to be current on only one thread at a time. WGL has no equivalent
surface object: contexts are made current against a DC, and WineD3D uses a
separate GL context per guest thread on the game window. Binding that window on
two threads therefore fails with `EGL_BAD_ACCESS` under EGL (GLX permits it,
which is why the X11 path used to get away with it).

The runtime removes the shared surface instead of arbitrating it:

- Every `WglContext` gets a private hidden drawable
  (`SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN`, sized to the visible window's pixel
  size). The real GL context is created against it, sharing with the group
  anchor, and `wglMakeCurrent` binds this drawable, not the window behind the
  HDC. `hdc` is retained only for `wglGetCurrentDC` and for routing presents.
  The group anchor lives on its own hidden drawable too.
- Because each context has a distinct surface, contexts can be current on
  different guest threads at the same time. The same context still cannot be
  current on two threads (`wglMakeCurrent` returns `ERROR_BUSY`), and
  `wglDeleteContext` still refuses a context owned by another live thread or
  being lazily created. A thread that exits with a context current releases it.
- Private drawables are plain SDL windows without a presentation state; they
  never enter the fixed per-window table that tracks visible/software windows.
  Wiring them through that table let a long-lived game exhaust it (splash,
  replaced fullscreen window, one set per device rebuild) so that creating the
  next drawable failed. A failed creation must also not leave the share group's
  anchor pointing at a destroyed context: that makes every following
  `wglMakeCurrent` in the group fail with `GLXBadContext`.
- `wglSwapBuffers` presents without moving the guest context off its private
  drawable:
  1. On the guest thread, `wgl_present` blits the private drawable's `GL_BACK`
     buffer into a per-context snapshot FBO/texture (`present_fbo`/`present_tex`,
     shared with the group anchor), inserts a `GLsync` fence (`glFenceSync` +
     `glFlush`, or `glFinish` if fences are unavailable), and restores all
     modified guest GL state (FBOs, read/draw buffers, 2D texture and PBO
     bindings, color mask, clear colour, scissor, sRGB, rasterizer discard).
  2. It then marshals `present_on_main` to the SDL main thread via
     `ui_bridge_call`. `ui_bridge_pump` polls SDL events before draining a
     bounded batch of queued calls so window visibility/occlusion/focus flags
     are up to date before presentation runs and steady guest traffic cannot
     starve compositor events.
  3. On the main thread, `present_on_main` first checks
     `ui_bridge_window_presentable`. If the visible window is minimized,
     occluded, or guest-hidden (except on the first swap of a window with
     `pending_visible`), it deletes any pending `GLsync` fence on the anchor
     drawable and returns early without calling `SDL_GL_SwapWindow`, preventing
     Wayland frame-callback waits from stalling the main thread; the guest
     thread sleeps briefly (~16 ms) instead of busy-spinning.
  4. Otherwise `present_on_main` binds the share group's anchor context to the
     visible window, applies `g_swap_interval` per visible `SDL_WindowID`
     (including the default interval so SDL's Wayland backend sets
     `eglSwapInterval(0)` on the visible `EGLSurface`), waits on and deletes
     the `GLsync` fence (`glWaitSync` + `glDeleteSync`), attaches `present_tex`
     to the group's `anchor_read_fbo`, clears letterbox bars if needed, blits
     onto FBO 0 with the configured letterbox/stretch rect, detaches
     `present_tex`, calls `gl_context_swap` (`SDL_GL_SwapWindow`), and releases
     the main-thread context (`gl_context_make_current(nullptr, nullptr)`).
     `frame_limit_wait()` runs on the guest thread after `ui_bridge_call`
     returns.
  5. `wglSwapIntervalEXT` stores the requested interval and marshals
     `set_swap_interval_main` to the main thread against `(visible, anchor)`.
  Because the visible window's surface is only ever bound by the SDL main
  thread, EGL single-thread surface ownership is preserved automatically while
  guest contexts render concurrently from any thread.
- The private drawable is grown on the main thread when the guest client size
  exceeds it; because the guest context no longer swaps or re-binds on every
  present, `wgl_present` re-binds `gl_context_make_current(drawable, sdl_context)`
  after growing the drawable so EGL/Wayland updates its default framebuffer
  dimensions. The sampled region is clamped to the drawable size.
- Every `SDL_WINDOW_OPENGL` window - the visible game window as well as the
  hidden drawables - is created after `gl_context_prepare_window()` applies
  the RGBA/depth/stencil attributes. SDL selects a window's EGL/GLX surface
  config at window creation, and a context created later uses that same
  global config, so all windows must be created with identical format
  attributes. Otherwise making a context current on a window created under
  other attributes fails with `EGL_BAD_MATCH`.
- `MEW4G_WGL_POOLED_DRAWABLES` in `src/config.h` replaces the
  one-drawable-per-context rule with a small pool. Hidden drawables are still
  created on demand on the SDL main thread, but each one has
  `MEW4G_WGL_POOL_SEATS` seats and is only replaced by a new window when every
  existing seat is taken. A seat is held from the context's first
  `wglMakeCurrent` until `wglDeleteContext`; a window whose seats are all
  released stays hidden and is reused. One seat per drawable is the only value
  that is safe on EGL, where a window surface can be current on one thread
  only; GLX/WGL may raise it. The pool is off by default.

The generated dispatch table used to store `&ent_<name>` (the address of the
per-function descriptor) instead of the wrapper's code address, which made
every exported GL 1.1 function and every `wglGetProcAddress` result jump into
data. It now stores `my_<name>`; `tests/fixtures/wglshare.exe` exercises two
contexts in one group, the second made current on a worker thread, and checks
that a texture created by the first is visible. It also overlaps make-current
calls (accepted on GLX, `ERROR_BUSY` on EGL) while checking the main thread's
binding survives, holds a context current on a worker while the main thread
attempts deletion, and lets a worker exit with a context current to check
thread-exit release.

## Audio and DirectSound / EAX

**Single audio output device:** mew4g deliberately exposes only one default
playback device across every audio API (`src/bridge/audio_out.cpp`,
`src/win32/mmdevice.cpp`, `src/win32/openal_driver.cpp`, `src/win32/wasapi.cpp`,
`src/win32/xaudio.cpp`, and `src/win32/waveout.cpp`). Do not re-introduce host
multi-device enumeration (`SDL_GetAudioPlaybackDevices`) or per-device routing:

- `audio_out.cpp` always opens `SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK` (falling back
  to a silent stereo pull loop when no physical host playback device exists) and
  reports `audio_out_device_count() == 1`.
- `openal_driver.cpp` wraps `alcOpenDevice` so any requested device name maps to
  the bridge default (`alcOpenDevice(nullptr)`).
- `mmdevice.cpp`, WASAPI, FAudio/XAudio2, and `waveOut` all present that same
  single default render endpoint. Output-sink selection belongs to the host
  audio server (PipeWire/PulseAudio), not per-game device lists.

**Audio bridge threading (`src/bridge/audio_out.cpp`):** Audio subsystem and
device lifecycle calls (`SDL_InitSubSystem(SDL_INIT_AUDIO)`,
`SDL_OpenAudioDeviceStream`, `SDL_DestroyAudioStream`,
`SDL_GetAudioDeviceFormat`, `SDL_PauseAudioStreamDevice`,
`SDL_ResumeAudioStreamDevice`) and guest-thread push calls (`AudioOut`) are
marshaled onto the SDL main thread through `ui_bridge_call()`. For pull-based
mixers (`AudioOutStream`, used by OpenAL Soft / DSOAL and FAudio), the
dedicated `mew4g-audio-mix` host thread (`mew4g_thread_create`) calls SDL3's
thread-safe `SDL_GetAudioStreamQueued` and `SDL_PutAudioStreamData` directly
(bracketed with `HostCallFp`; the generated SDL wrappers handle musl/glibc TLS
switching automatically under `MEW4G_STATIC_MUSL`). Keeping those stream-queue
calls off the main thread prevents UI/Wayland stalls from causing audio
underruns, while strict 1-period-per-tick `CLOCK_MONOTONIC` pacing (~10 ms mix
quantum, prefills before resuming the device) prevents mixer bursts from
overtaking DirectSound/XAudio2 streaming write cursors. Guest threads never
call SDL audio functions directly.

`dsound.dll` is a built-in module backed by the vendored `kcat/dsoal` sources.
Unlike the Windows build, dsoal is not turned into a PE DLL: its C files are
compiled straight into the runtime against `src/win32/dsound/compat`, a small Windows
SDK surface (mmreg/ks/ksmedia/dsound/mmdevice/devpropdef, plus Win32, COM, and
CRT declarations) so it can be linked with the Linux toolchain.

A few details make that work:

- `-fshort-wchar` gives dsoal real 16-bit `WCHAR`, matching the guest ABI for
  GUID strings, `_wfopen`, and `PROPVARIANT`s.
- The compat `WINAPI`/`STDMETHODCALLTYPE` macros add
  `force_align_arg_pointer`, because guests and the host OpenAL build disagree
  about stack alignment; without it dsoal's `movaps`-using prologues fault.
- `_wfopen`/`_wgetenv` shims convert UTF-16 arguments and resolve paths through
  the VFS.

Device enumeration goes through `ole32`'s `CoCreateInstance` for
`CLSID_MMDeviceEnumerator`, which `src/win32/mmdevice.cpp` implements as a
single virtual render endpoint whose `PKEY_AudioEndpoint_GUID` is passed to
`alcOpenDevice`. dsoal then loads its `dsoal-aldrv.dll` backend, which
`src/win32/openal_driver.cpp` registers as a built-in module. Its `alc*`/`al*`
exports (95 of them, including `EAXSet`/`EAXGet`) are the OpenAL Soft symbols
themselves: CMake builds the vendored OpenAL with `ALSOFT_EAX=ON` as a static
library and links it into the runtime, so nothing is `dlopen`ed and the entry
points a guest resolves cannot disagree with the mixer that is actually running.
Only OpenAL's SDL3 backend is enabled; playback renders through
`src/bridge/audio_out.cpp`, the same SDL3 audio bridge used by WASAPI. OpenAL's
Null backend remains compiled as a fallback but is not selected by default.
For the same reason the EAX property-set GUIDs, which dsoal and OpenAL each
define, are emitted weak and collapse to a single copy at link time.

WASAPI uses the same MMDevice endpoint. `src/win32/wasapi.cpp` implements
`IAudioClient` and `IAudioRenderClient` in shared push mode, while
`src/bridge/audio_out.cpp` owns the SDL audio device, queue, and optional
`SDL_AudioStream` conversion. Event-callback mode signals the guest event from
a pthread at the buffer cadence. `IAudioClock`/`IAudioClock2`,
`ISimpleAudioVolume`, and `IAudioSessionControl`/`2` provide position, volume,
and session stubs. Loopback, capture, and exclusive mode are not implemented.

XAudio2 is implemented by the vendored FAudio library, built statically with
its SDL3 platform and routed through `src/bridge/audio_out.cpp` for playback
and device enumeration. `src/win32/xaudio.cpp` supplies the legacy `IXAudio2` COM
wrapper and the modern `XAudio2Create` entry point, plus mastering/source/submix
voices and the X3DAudio/XAPOFX exports. The legacy COM wrapper handles
XAudio2.2, 2.3 and 2.7 class IDs; `xaudio2_3.dll` and `xaudio2_7.dll` expose
legacy interfaces, while `xaudio2_8.dll`/`2_9.dll`, `x3daudio1_*`, and
`xapofx1_*` get the matching built-in export tables.

## Redbook CD audio

`winmm` exposes MCI CD-audio through `mciSendCommandA` and a small
`mciSendStringA/W` parser, plus `aux*` CD volume controls. CD tracks are
looked up as `MUSIC/trackNN.flac` next to the guest executable, in the host
working directory, or through the VFS (`C:\gamedir` and the current directory).

Playback is handled by the vendored SDL3_mixer built with only the dr_flac
decoder. It is compiled in only when `MEW4G_ENABLE_REDBOOK=ON` (the default is
off); otherwise the `winmm` MCI entry points report that no disc is playing. `src/bridge/redbook.cpp` owns the `MIX_Mixer`/`MIX_Track`/`MIX_Audio`
objects, and every SDL3_mixer call is marshalled to the SDL/main thread with
`ui_bridge_call`, matching the runtime's main-thread constraint. The winmm
module only manipulates its MCI device table and calls the thread-safe bridge
entry points.

`winmm` also exposes `joyGetPos`/`joyGetPosEx`, `joyGetDevCapsA/W`,
`joySetCapture`, `joyReleaseCapture`, and the threshold calls. They read the
mutex-protected `GamepadSnapshot` published by `src/bridge/gamepad.cpp`, so no
SDL calls happen on the guest thread.

Hotplug is event driven. The SDL event pump forwards `SDL_EVENT_GAMEPAD_ADDED`/
`SDL_EVENT_GAMEPAD_REMOVED` (and the joystick variants) to the bridge, which
closes and re-opens the controller and publishes a zeroed snapshot in the same
frame; the one-second periodic scan remains only as a fallback for events the
backend does not deliver. Every API that can report a device reflects the real
state: XInput reports only slot 0 and only while a controller is open,
DirectInput enumerates a joystick only when one is present, `GetDeviceStatus`
returns `DI_NOTATTACHED` and `CreateDevice` returns `DIERR_DEVICENOTREG` for a
missing joystick, `joyGetDevCapsA/W` return `JOYERR_UNPLUGGED`, and joystick
`Poll`/`GetDeviceState`/`Acquire` return `DIERR_UNPLUGGED` after an unplug.
Otherwise a game keeps showing gamepad prompts with no controller attached,
and the prompt style is what players actually see.

SDL gamepads are exposed through **XInput by default**. DirectInput gamepad
enumeration is opt-in with `MEW4G_DINPUT_GAMEPAD` in `src/config.h`, because UE3 happily
creates a DirectInput device when one is enumerated, puts it in its joystick
table, and then never polls it; with the DInput device present it also stops
using the XInput path, so controller input dies (menus may still work, since
they use XInput directly). XInput is the path that reaches both menus and
gameplay. The DirectInput device remains available for older titles that use
DInput exclusively, and its description now matches the Xbox 360 controller
(5 axes X/Y/Z/Rx/Ry, 10 buttons, 1 POV, `DIDC_ATTACHED`) so engines that
whitelist known layouts accept it. The `DIJOYSTATE` layout includes the two
slider axes that precede the POV/buttons, so GetDeviceState writes the standard
offsets.

## Video for Windows

`src/win32/vfw.cpp` provides `avifil32.dll` and `msvfw32.dll`. The AVI reader
path is intentionally empty: titles such as Call of Juarez: Gunslinger open
their intro movies through the VFW splitter, and a hard error aborted startup,
so a read-mode file exposes one zero-length video stream and `AVIStreamRead`
reports end of stream. The engine then treats the cutscene as finished.

The writer path is real. With `MEW4G_ENABLE_AVIFILE=ON` the vendored FFmpeg
muxes `AVIFileOpenW`/`AVIFileCreateStreamW`/`AVIMakeCompressedStream`/
`AVIStreamWrite` output as an AVI file. `AVISaveOptions` cannot show the
compressor dialog, so it hands back a valid `AVICOMPRESSOPTIONS` selecting
MJPEG at high quality with a keyframe every 12 frames; `AVIStreamSetFormat`
accepts BGRA/BGR `BITMAPINFOHEADER`s and picks MJPEG for `MJPG`, or the raw
video encoder for `DIB`/`RGB`/`BI_RGB`. Other fourcc handlers fall back to
MJPEG. Turning the option off keeps the exports (no unresolved imports) but
returns `AVIERR_UNSUPPORTED` for write-mode opens.

## Steamworks

`steam_api.dll` is a built-in bridge to a 32-bit `libsteam_api.so`, loaded with
`dlopen` from `MEW4G_STEAM_API_PATH` (`src/config.h`), the executable
directory, the game directory, or the usual system/Steam locations. It is
opt-in with `MEW4G_ENABLE_STEAM=ON` (default off), so by default games that
ship their own `steam_api.dll` load it from disk.

The host shim is a SysV/i386 library while the guest uses the Win32 ABI, so
`tools/gen_steam_bridge.py` parses `third_party/steamworks/steam_api_flat.h`
and generates assembly thunks for every `SteamAPI_ISteam*` method. Two ABI
paths are covered:

- The flat C API (`SteamAPI_*`) rewrites the guest interface pointer to the real
  host pointer and calls the host function with a 16-byte-aligned stack.
- Interface accessors return a small guest wrapper object whose vtable entries
  enter with MSVC `thiscall` and forward to the host flat method. This keeps
  the guest's ECX-`this`/callee-cleanup vtable ABI intact.

All interface accessors (`SteamApps()`, `SteamUser()`, ...), modern
`SteamInternal_FindOrCreate*Interface`/`CreateInterface` calls, and the flat
method exports are registered. Symbols missing from the host shim resolve to
failure stubs instead of aborting the guest.

## Fullscreen and presentation: hard constraint

Exclusive fullscreen and host display-mode switches are forbidden in every
renderer and WSI path. Guest fullscreen is desktop fullscreen; the requested
resolution is only the guest render/client resolution, never a host mode.
Do not call `SDL_SetWindowFullscreenMode` or request Vulkan exclusive
fullscreen. On every presentation WGL and DXVK must use the current window
pixel size and scale the guest framebuffer into it, respecting the configured
stretch or letterbox policy. Pointer events, cursor warps and clipping must
use the inverse or forward presentation transform, including DPI and bars.

Because desktop fullscreen never takes exclusive display ownership, `user32`
delivers `WM_KILLFOCUS` and `WM_ACTIVATE(WA_INACTIVE)` on focus loss while
fullscreen, but omits `WM_ACTIVATEAPP(0)` (see `src/win32/user32/input_events.cpp`).
This avoids triggering D3D9 exclusive-fullscreen device-loss / minimize /
mode-restore sequences on Alt-Tab (which otherwise freeze cinematics that do
not call `IDirect3DDevice9::Reset()` mid-playback), while still letting
engines release input and viewport focus. On the OpenGL path, `SwapBuffers`
always runs on the SDL main thread (`present_on_main`), skips swapping when
the window is minimized, occluded, or guest-hidden so Wayland frame-callback
waits cannot stall event pumping, and applies the swap interval per visible
window so SDL's Wayland backend sets `eglSwapInterval(0)` on the surface.

## DXVK integration

D3D11/DXGI/D3D9 are not PE DLLs and are not loaded with `dlopen`.
`src/win32/d3d_bridge.cpp` registers exports from DXVK-Sarek static archives
that are linked directly into the `mew4g` executable, like the dsoal/OpenAL
backend. DXVK's Vulkan loader uses `dlopen` rather than a link-time libvulkan
dependency. The SDL3 WSI is adapted so VkSurfaceKHR
creation is marshalled to the main thread; HWND values are resolved to
SDL_Window pointers through `mew4g_sdl_window_from_hwnd`. Windows are
created with `SDL_WINDOW_HIGH_PIXEL_DENSITY`; Win32 callers keep logical window
coordinates while DXVK reads the drawable size via `SDL_GetWindowSizeInPixels`,
and `SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED` is distinct from logical resize. The
source tree is the result of merging DXVK-Sarek v1.14.1 onto the DXVK Native platform layer. DXVK-Sarek's D3D9/D3D11/DXGI/D3D8/DDRAW code, timeline fences,
frame pacer, and shader compiler are built as native ELF modules.

All runtime configuration handed to DXVK goes through
`mew4g_dxvk_configure()` from `include/mew4g_dxvk.h`: the userfiles prefix
paths, `MEW4G_DXVK_CONFIG` options, shader compilation method, guest executable
name, and PSO data are passed in one `Mew4gDxvkConfig` before any DXVK object
is created. **Do not use `setenv()` or host environment variables to pass
flags to DXVK** (or other embedded libraries); configuration must be plumbed
explicitly through runtime hooks/structs. DXVK does not read its options from
the host environment. **Do not probe the host executable** (`/proc/self/exe`,
host `GetModuleFileNameW(NULL)`, etc.) to derive a game name or config path:
the runtime supplies the guest executable identity explicitly. Log files
(`<api>.log`), the Vulkan state cache (`dxvk-cache`), the PSO warm marker
(`mew4g-warm`) and the dxgl program cache (`dxgl_cache/`) do not include an
executable name in their file names.

DXVK-Sarek's OpenGL backend is enabled by `MEW4G_ENABLE_DXGL` (default `ON`)
and built as additional static archives (`libdxgl.a`, `libdxbc_gl.a`,
`libdxso_gl.a`, `libdxvk_dxgi_gl_static.a`, `libdxvk_d3d9_gl_static.a` and
`libdxvk_d3d11_gl_static.a`). Those targets disable LTO so
`tools/prefix_dxgl_symbols.py` can rename every defined symbol and COMDAT
signature with a `dxgl_` prefix into `dxgl-static/`; this lets the GL and
Vulkan backends carry separate `DxvkInstance`/`DxvkDevice` implementations in
one executable. Upstream's `LoaderBackendSelector` consults weak mew4g hooks:
`mew4g_dxvk_backend_hint()` selects OpenGL when the runtime chose that backend,
and `mew4g_dxgl_get_proc()` / `mew4g_dxgl_get_proc_ordinal()` resolve the
renamed `dxgl_*` exports from `src/win32/d3d_bridge.cpp` instead of loading a
`*_gl.dll`. The built-in dxgi module exports `SarekGetLoaderBackend` so D3D11
selects the same backend as DXGI. dxgl calls GL through the hidden real-name
symbols exported by mew4g's `opengl32` wrappers, using
`src/dxgl/dxgl_native_gl.h` and the vendored `include/native/GL/wglext.h`
declarations, so it never calls host WGL/libGL directly. Host threads that
enter the runtime through dxgl receive distinct thread ids from
`GetCurrentThreadId()`.

DDRAW's D7VK proxy layer loads `ddraw_.dll` and delegates the actual surface
operations to it. `src/win32/ddraw_native.cpp` registers that built-in module:
it implements DirectDraw 1/2/4/7 surfaces, palettes, clippers, GDI DC
round-trips and the minimal Direct3D 3/5/6/7 entry objects D7VK needs, while
D7VK reimplements the D3D renderer itself on DXVK's D3D9 backend.

The DXVK native build uses `-fshort-wchar` so `WCHAR` is 2 bytes, matching the
Windows ABI: structures such as `DXGI_ADAPTER_DESC` contain `WCHAR[128]` and
would otherwise overflow caller buffers. DXVK's Linux string conversion
(`util/platform/util_string_linux.cpp`) therefore implements UTF-8/UTF-16
conversion itself rather than calling libc's 4-byte-`wchar_t` functions.

D3D10 is exposed through DXVK's d3d10 layer (`src/d3d10/d3d10_main.cpp` and
`d3d10_core.cpp`, linked into the d3d11 static archive). That layer does not
compile HLSL or parse reflection data itself: it calls the external
`d3dcompiler` DLL. `src/win32/d3dcompiler_stub.cpp` loads a native 32-bit
Microsoft `d3dcompiler_47.dll` from `C:\windows\system32` (or the game
directory) and forwards `D3DCompile`, `D3DReflect`, `D3DCreateBlob`, the
signature-blob helpers, `D3DDisassemble` and `D3DPreprocess` to it. Wine's
builtin d3dcompiler cannot be used because it imports wined3d/vkd3d-shader and
Wine's ucrtbase internals. Native Microsoft DLLs import only
`kernel32`/`msvcrt`/`advapi32`/`rpcrt4`, which mew4g provides; the old
`msvcrt.dll` from the game is missing secure-CRT, `_ftol2` and C++ runtime
helpers, so `src/win32/crt_extras.cpp` installs those into the loaded msvcrt
module before the compiler is loaded. D3DReflect is requested with the
SDK `ID3D11ShaderReflection` IID, falling back to the d3dcompiler_43 IID.

d3dcompiler releases are interchangeable for import resolution.
`src/pe/loader.cpp` treats `d3dcompiler_<ver>.dll` as a versioned family: it loads the exact
requested version when present, otherwise the newest available build from 47
down to 33, and records a module alias so `GetModuleHandleA` and later
`LoadLibraryA` calls for the requested name resolve to the same image. Games
that ship their own compiler DLL still win, because the game directory is
searched first.

The forwarding stubs use an exact-name loader path that bypasses family aliases
and fallback, and accept only a PE module. They return `E_NOTIMPL` unless the
actual `d3dcompiler_47.dll` is available. Import resolution for other callers
still gets the family fallback.

## Deliberate omissions

- D3D12: not registered. D3D9/11/DXGI/D3D8/DDRAW are registered through the
  merged DXVK-Sarek native backend; XAudio2 is registered through FAudio;
  Steam is registered through the `steam_api.dll` bridge.
- Full SEH unwinding: not yet; top-level exception filters are supported.
- Full Wine-style COM/registry/security semantics: on-demand only.
- Multi-device audio enumeration: mew4g exposes a single default playback device
  across all audio APIs (`SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK`, with a silent
  fallback); output routing is handled by the host audio server.
- Full common-control widget rendering/GUI toolkit: not a goal; control window
  classes are placeholders.
- Full UCRT (`ucrtbase.dll` / `api-ms-win-crt-*`) coverage: support in
  `src/win32/ucrt.cpp` is intentionally loose and on-demand because relatively
  few 32-bit Windows games target the Universal CRT (most link against
  `msvcrt.dll` or versioned `msvcr*.dll` runtimes).
