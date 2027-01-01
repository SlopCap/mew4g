#include "win32/kernel32/internal.h"

extern "C" {

u32 MEW4GAPI GetLastError(void) {
    return teb_get_last_error();
}

void MEW4GAPI SetLastError(u32 err) {
    teb_set_last_error(err);
}

// Used by SEH cleanup paths to reinstate the saved error code. Same effect as
// SetLastError for this runtime.
void MEW4GAPI RestoreLastError(u32 err) {
    teb_set_last_error(err);
}

BOOL MEW4GAPI TerminateProcess(u32 process, u32 code) {
    // OpenProcess currently supports only the current process pseudo-handle.
    if (!handle_is_current_process(process)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    LOG_INFO("guest: TerminateProcess(%u)", code);
    // Windows TerminateProcess terminates immediately without running
    // DLL_PROCESS_DETACH notifications.
    fflush(NULL);
    _exit((int)code);
    return TRUE_;
}

void MEW4GAPI ExitProcess(u32 code) {
    LOG_INFO("guest: ExitProcess(%u)", code);
    guest_thread_arm_exit_watchdog(code, 2);
    fibers_thread_detach();
    // Terminate like main() does after a guest that returns from its entry
    // point: no host C++ static destructors. exit() runs every atexit handler,
    // including DXVK's static Logger, whose ofstream destructor crashed inside
    // the allocator (free -> get_meta, eip inside this binary) after the game
    // had already exited cleanly. The guest's own buffered file writes are
    // still flushed first.
    fflush(NULL);
    // ExitProcess does not return through the guest entry frame, so deliver
    // DLL_PROCESS_DETACH here while this thread still has its TEB and TLS.
    loader_process_detach();
    fflush(NULL);
    _exit((int)code);
}

u32 MEW4GAPI GetCurrentProcessId(void) {
    return 1;
}

// FatalAppExit is the CRT's last-resort error path: show the message, then
// end the process with a failure code. The action argument is reserved.
void MEW4GAPI FatalAppExitA(u32 action, const char* message) {
    (void)action;
    LOG_ERROR("guest: FatalAppExitA(%s)", message ? message : "");
    MessageBoxA(0, message ? message : "", "Fatal Application Exit",
                0x10 /* MB_ICONERROR */);
    ExitProcess(1);
}

void MEW4GAPI FatalAppExitW(u32 action, const u16* message) {
    char text[1024];
    text[0] = 0;
    if (message)
        utf16_to_utf8(message, -1, text, sizeof(text));
    FatalAppExitA(action, text);
}

BOOL MEW4GAPI GetDiskFreeSpaceExA(const char* directory, u64* free_to_caller,
                                   u64* total_bytes, u64* total_free) {
    const char* host = "/";
    char resolved[1024];
    if (directory) {
        struct stat dir_st;
        if (!*directory || !vfs_resolve(directory, resolved, sizeof(resolved), false) ||
            stat(resolved, &dir_st) != 0 || !S_ISDIR(dir_st.st_mode)) {
            teb_set_last_error(ERROR_PATH_NOT_FOUND);
            return FALSE_;
        }
        host = resolved;
    }
    struct statvfs st;
    if (statvfs(host, &st) != 0 || !st.f_frsize) {
        teb_set_last_error(ERROR_ACCESS_DENIED);
        return FALSE_;
    }
    u64 total = (u64)st.f_blocks * st.f_frsize;
    u64 avail = (u64)st.f_bavail * st.f_frsize;
    u64 free_bytes = (u64)st.f_bfree * st.f_frsize;
    if (free_to_caller)
        *free_to_caller = avail;
    if (total_bytes)
        *total_bytes = total;
    if (total_free)
        *total_free = free_bytes;
    return TRUE_;
}

BOOL MEW4GAPI GetDiskFreeSpaceExW(const u16* directory, u64* free_to_caller,
                                   u64* total_bytes, u64* total_free) {
    char tmp[1024];
    if (directory)
        utf16_to_utf8(directory, -1, tmp, sizeof(tmp));
    return GetDiskFreeSpaceExA(directory ? tmp : nullptr, free_to_caller,
                               total_bytes, total_free);
}

BOOL MEW4GAPI GetDiskFreeSpaceA(const char* directory, u32* sectors_per_cluster,
                                 u32* bytes_per_sector, u32* free_clusters,
                                 u32* total_clusters) {
    u64 free_bytes = 0, total = 0, avail = 0;
    if (!GetDiskFreeSpaceExA(directory, &free_bytes, &total, &avail))
        return FALSE_;
    const u32 bps = 512;
    const u32 spc = 8;
    const u64 cluster = (u64)bps * spc;
    if (sectors_per_cluster)
        *sectors_per_cluster = spc;
    if (bytes_per_sector)
        *bytes_per_sector = bps;
    if (free_clusters)
        *free_clusters = (u32)(avail / cluster);
    if (total_clusters)
        *total_clusters = (u32)(total / cluster);
    return TRUE_;
}


BOOL MEW4GAPI DuplicateHandle(u32 source_process, u32 source_handle,
                              u32 target_process, u32* target_handle, u32 access,
                              BOOL inherit, u32 options) {
    (void)access;
    if (options & ~3u) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    if (!handle_is_current_process(source_process)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    if (!target_process) {
        if ((options & 1u) && !target_handle)
            return CloseHandle(source_handle);
        if (options & 1u)
            CloseHandle(source_handle);
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    if (!handle_is_current_process(target_process)) {
        if (options & 1u)
            CloseHandle(source_handle);
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    if (!target_handle) {
        if (options & 1u) // DUPLICATE_CLOSE_SOURCE
            return CloseHandle(source_handle);
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    // Shared tail: apply inheritance on success, and honor
    // DUPLICATE_CLOSE_SOURCE regardless of whether duplication succeeded.
    auto finish = [&](bool ok) -> BOOL {
        if (ok)
            handle_flags_set(*target_handle, 1u, inherit ? 1u : 0u);
        if (options & 1u) {
            u32 saved = teb_get_last_error();
            CloseHandle(source_handle);
            if (!ok)
                teb_set_last_error(saved);
        }
        return ok ? TRUE_ : FALSE_;
    };
    // A duplicated thread pseudo-handle must keep naming the calling thread
    // when another thread uses it.
    if (source_handle == 0xfffffffeu) {
        if (!thread_duplicate_current(target_handle)) {
            teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
            return finish(false);
        }
        return finish(true);
    }
    if (handle_is_current_process(source_handle)) {
        *target_handle = handle_current_process_duplicate();
        if (!*target_handle) { teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY); return finish(false); }
        return finish(true);
    }
    if (handle_get(source_handle, HANDLE_REGKEY))
        return finish(advapi32_duplicate_registry_handle(source_handle, target_handle));
    // Tokens own their state, so they are copied rather than shared.
    if (handle_get(source_handle, HANDLE_TOKEN))
        return finish(token_duplicate_handle(source_handle, target_handle));
    HandleType sync_type = HANDLE_NONE;
    if (handle_get_any(source_handle, &sync_type) &&
        (sync_type == HANDLE_EVENT || sync_type == HANDLE_MUTEX ||
         sync_type == HANDLE_SEMAPHORE || sync_type == HANDLE_TIMER))
        return finish(thread_duplicate_sync_handle(source_handle, target_handle));
    // File objects and their share reservations survive until the last handle.
    {
        FileRef fref(source_handle);
        FileObject* file = fref.ptr;
        if (file) {
            mew4g_mutex_lock(&g_file_share_lock);
            ++file->duplicate_refs;
            __atomic_add_fetch(&file->extra_refs, 1, __ATOMIC_RELAXED);
            u32 dup = handle_alloc(HANDLE_FILE, file);
            if (!dup) {
                --file->duplicate_refs;
                __atomic_sub_fetch(&file->extra_refs, 1, __ATOMIC_RELAXED);
                mew4g_mutex_unlock(&g_file_share_lock);
                teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
                return finish(false);
            }
            mew4g_mutex_unlock(&g_file_share_lock);
            *target_handle = dup;
            return finish(true);
        }
    }
    // A completion port owns one reference per handle, so the plain duplicate
    // (which shares the object pointer) would free it while one handle lives.
    mew4g_mutex_lock(&g_port_lock);
    if (CompletionPort* p = (CompletionPort*)handle_get(source_handle, HANDLE_COMPLETION)) {
        if (p->closed) {
            mew4g_mutex_unlock(&g_port_lock);
            teb_set_last_error(ERROR_INVALID_HANDLE);
            return finish(false);
        }
        p->refs++;
        p->handle_refs++;
        mew4g_mutex_unlock(&g_port_lock);
        u32 dup = handle_alloc(HANDLE_COMPLETION, p);
        if (!dup) {
            mew4g_mutex_lock(&g_port_lock);
            if (p->handle_refs)
                p->handle_refs--;
            port_release_locked(p);
            mew4g_mutex_unlock(&g_port_lock);
            teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
            return finish(false);
        }
        *target_handle = dup;
        return finish(true);
    }
    mew4g_mutex_unlock(&g_port_lock);
    {
        MappingRef ref(source_handle);
        if (ref.ptr) {
            u32 dup = handle_alloc(HANDLE_MAPPING, ref.ptr);
            if (!dup) {
                teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
                return finish(false);
            }
            ref.release(); // the new handle owns this reference
            *target_handle = dup;
            return finish(true);
        }
    }
    if (handle_get(source_handle, HANDLE_THREAD))
        return finish(thread_duplicate_handle(source_handle, target_handle));
    HandleType type = HANDLE_NONE;
    if (!handle_get_any(source_handle, &type))
        teb_set_last_error(ERROR_INVALID_HANDLE);
    else
        teb_set_last_error(ERROR_CALL_NOT_IMPLEMENTED);
    return finish(false);
}

BOOL MEW4GAPI InitOnceExecuteOnce(void* once, InitOnceFn fn, void* param,
                                  void** context) {
    if (!once || !fn) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    // The low two bits encode the state; an aligned context occupies the rest.
    u32* state = (u32*)once;
    for (;;) {
        u32 current = __atomic_load_n(state, __ATOMIC_ACQUIRE);
        if ((current & 3u) == 2u) {
            if (context) *context = (void*)(uptr)(current & ~3u);
            return TRUE_;
        }
        if (!current) {
            u32 expected = 0;
            if (__atomic_compare_exchange_n(state, &expected, 1u, false,
                                            __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
                void* value = nullptr;
                BOOL ok = fn(once, param, &value);
                if (ok && ((uptr)value & 3u)) {
                    teb_set_last_error(ERROR_INVALID_PARAMETER);
                    ok = FALSE_;
                }
                __atomic_store_n(state, ok ? ((u32)(uptr)value | 2u) : 0u, __ATOMIC_RELEASE);
                if (ok && context) *context = value;
                return ok;
            }
        } else if (current != 1u) {
            teb_set_last_error(ERROR_INVALID_PARAMETER);
            return FALSE_;
        }
        sched_yield();
    }
}

BOOL MEW4GAPI InitOnceBeginInitialize(void* once, u32 flags, BOOL* pending,
                                      void** context) {
    if (!once || !pending) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    u32* state = (u32*)once;
    for (;;) {
        u32 current = __atomic_load_n(state, __ATOMIC_ACQUIRE);
        if ((current & 3u) == 2u) {
            *pending = FALSE_;
            if (context) *context = (void*)(uptr)(current & ~3u);
            return TRUE_;
        }
        if (flags & 1u) { // INIT_ONCE_CHECK_ONLY
            *pending = FALSE_;
            teb_set_last_error(31); // ERROR_GEN_FAILURE
            return FALSE_;
        }
        if (flags & 2u) { // INIT_ONCE_ASYNC
            *pending = TRUE_;
            return TRUE_;
        }
        if (!current) {
            u32 expected = 0;
            if (__atomic_compare_exchange_n(state, &expected, 1u, false,
                                            __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
                *pending = TRUE_;
                return TRUE_;
            }
        } else if (current != 1u) {
            teb_set_last_error(ERROR_INVALID_PARAMETER);
            return FALSE_;
        }
        sched_yield();
    }
}

BOOL MEW4GAPI InitOnceComplete(void* once, u32 flags, void* context) {
    if (!once || ((uptr)context & 3u)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    u32* state = (u32*)once;
    if (flags & 4u) { // INIT_ONCE_INIT_FAILED
        if (!(flags & 2u))
            __atomic_store_n(state, 0u, __ATOMIC_RELEASE);
        return TRUE_;
    }
    u32 done = (u32)(uptr)context | 2u;
    if (flags & 2u) { // INIT_ONCE_ASYNC
        u32 expected = 0;
        if (!__atomic_compare_exchange_n(state, &expected, done, false,
                                         __ATOMIC_RELEASE, __ATOMIC_ACQUIRE)) {
            teb_set_last_error(31); // ERROR_GEN_FAILURE
            return FALSE_;
        }
        return TRUE_;
    }
    __atomic_store_n(state, done, __ATOMIC_RELEASE);
    return TRUE_;
}

u32 MEW4GAPI GetCurrentThreadId(void) {
    u32 id = guest_thread_current_id();
    if (id)
        return id;
    // Host threads that enter the runtime directly (DXVK's device threads)
    // have no guest thread id. Give each one a distinct id so callers such
    // as dxgl's GL-thread check can tell themselves apart from guest threads.
    static __thread u32 host_thread_id = 0;
    if (!host_thread_id) {
        static u32 next_host_thread_id = 0x70000000u;
        host_thread_id = __atomic_fetch_add(&next_host_thread_id, 4u,
                                            __ATOMIC_RELAXED);
    }
    return host_thread_id;
}

u32 MEW4GAPI GetCurrentProcess(void) {
    return 0xffffffffu;
}

u32 MEW4GAPI OpenProcess(u32 access, BOOL inherit, u32 pid) {
    (void)access;
    (void)inherit;
    if (pid == GetCurrentProcessId()) {
        u32 h = handle_current_process_duplicate();
        if (!h)
            teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return h;
    }
    teb_set_last_error(ERROR_ACCESS_DENIED);
    return 0;
}

u32 MEW4GAPI GetCurrentThread(void) {
    return 0xfffffffeu;
}


u32 MEW4GAPI GetModuleHandleA(const char* name) {
    if (!name) {
        Module* m = module_main();
        return m ? m->base : 0;
    }
    name = (const char*)loader_rebase_image_pointer(name);
    Module* m = module_find(name);
    if (!m) {
        teb_set_last_error(ERROR_MOD_NOT_FOUND);
        return 0;
    }
    return m->base;
}

u32 MEW4GAPI GetModuleHandleW(const u16* name) {
    if (!name)
        return GetModuleHandleA(nullptr);
    name = (const u16*)loader_rebase_image_pointer(name);
    char buf[512];
    i32 n = utf16_to_utf8(name, -1, buf, sizeof(buf));
    if (n < 0 || (usize)n >= sizeof(buf)) {
        // Do not let a truncated name resolve a different module.
        teb_set_last_error(ERROR_MOD_NOT_FOUND);
        return 0;
    }
    return GetModuleHandleA(buf);
}

u32 MEW4GAPI LoadLibraryA(const char* name) {
    if (!name) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    name = (const char*)loader_rebase_image_pointer(name);
    Module* m = loader_load_library(name);
    if (!m) {
        teb_set_last_error(ERROR_MOD_NOT_FOUND);
        return 0;
    }
    return m->base;
}

u32 MEW4GAPI LoadLibraryW(const u16* name) {
    if (!name) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    name = (const u16*)loader_rebase_image_pointer(name);
    char buf[1024];
    i32 n = utf16_to_utf8(name, -1, buf, sizeof(buf));
    if (n < 0 || (usize)n >= sizeof(buf)) {
        teb_set_last_error(ERROR_MOD_NOT_FOUND);
        return 0;
    }
    return LoadLibraryA(buf);
}

u32 MEW4GAPI LoadLibraryExA(const char* name, u32 file, u32 flags) {
    (void)file;
    if (!name) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    name = (const char*)loader_rebase_image_pointer(name);
    Module* m = loader_load_library_ex(name, flags);
    if (!m) {
        teb_set_last_error(ERROR_MOD_NOT_FOUND);
        return 0;
    }
    return m->base;
}

u32 MEW4GAPI LoadLibraryExW(const u16* name, u32 file, u32 flags) {
    if (!name) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    name = (const u16*)loader_rebase_image_pointer(name);
    char buf[1024];
    i32 n = utf16_to_utf8(name, -1, buf, sizeof(buf));
    if (n < 0 || (usize)n >= sizeof(buf)) {
        teb_set_last_error(ERROR_MOD_NOT_FOUND);
        return 0;
    }
    return LoadLibraryExA(buf, file, flags);
}

BOOL MEW4GAPI GetModuleHandleExA(u32 flags, const char* name, u32* out) {
    if (!out) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    name = (const char*)loader_rebase_image_pointer(name);
    // PIN and UNCHANGED_REFCOUNT are mutually exclusive on Windows.
    if ((flags & GET_MODULE_HANDLE_EX_FLAG_PIN) &&
        (flags & GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    Module* m = nullptr;
    if (flags & GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS) {
        m = module_find_containing((u32)(uptr)name);
    } else {
        u32 h = GetModuleHandleA(name);
        m = module_find_by_base(h);
    }
    if (!m) {
        *out = 0;
        teb_set_last_error(ERROR_MOD_NOT_FOUND);
        return FALSE_;
    }
    // A plain GetModuleHandleEx takes a reference the caller owns; the
    // UNCHANGED_REFCOUNT form is a lookup only, and PIN makes the module
    // permanent (its reference is never released).
    if (flags & GET_MODULE_HANDLE_EX_FLAG_PIN)
        module_pin(m);
    else if (!(flags & GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT))
        module_addref(m);
    *out = m->base;
    return TRUE_;
}

BOOL MEW4GAPI GetModuleHandleExW(u32 flags, const u16* name, u32* out) {
    name = (const u16*)loader_rebase_image_pointer(name);
    if (flags & GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS)
        return GetModuleHandleExA(flags, (const char*)(uptr)name, out);
    if (!name)
        return GetModuleHandleExA(flags, nullptr, out);
    char buf[1024];
    utf16_to_utf8(name, -1, buf, sizeof(buf));
    return GetModuleHandleExA(flags, buf, out);
}

// Implemented in src/win32/opengl32.cpp: resolves the real host entry point
// for a GL wrapper at lookup time.
extern "C" void mew4g_gl_prepare_symbol(const char* name);

FARPROC MEW4GAPI GetProcAddress(u32 hModule, const char* name) {
    if (!name) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return nullptr;
    }
    Module* m = module_find_by_base(hModule);
    if (!m) {
        LOG_WARN("GetProcAddress: invalid module handle %08x", hModule);
        teb_set_last_error(ERROR_MOD_NOT_FOUND);
        return nullptr;
    }
    u16 ordinal = 0;
    if ((u32)(uptr)name > 0xffffu)
        name = (const char*)loader_rebase_image_pointer(name);
    const char* proc = name;
    if ((u32)(uptr)name <= 0xffffu) {
        ordinal = (u16)(uptr)name;
        proc = nullptr;
    }
    ModuleExport* e = module_find_export(m, proc, ordinal);
    if (!e || (!e->fn && !e->forwarder)) {
        if (proc)
            LOG_WARN("GetProcAddress: unresolved export %s!%s", m->name, proc);
        else
            LOG_WARN("GetProcAddress: unresolved export %s!#%u", m->name, ordinal);
        teb_set_last_error(ERROR_PROC_NOT_FOUND);
        return nullptr;
    }
    if (e->forwarder) {
        FARPROC target = (FARPROC)loader_get_proc(m->name, proc, ordinal);
        if (!target || module_is_placeholder(target)) {
            teb_set_last_error(ERROR_PROC_NOT_FOUND);
            return nullptr;
        }
        return target;
    }
    if (module_is_placeholder(e->fn)) {
        teb_set_last_error(ERROR_PROC_NOT_FOUND);
        return nullptr;
    }
    if (proc && !strcmp(m->name, "opengl32.dll"))
        mew4g_gl_prepare_symbol(proc);
    return (FARPROC)e->fn;
}

BOOL MEW4GAPI FreeLibrary(u32 hModule) {
    Module* m = module_find_by_base(hModule);
    if (!m || !loader_free_library(m)) {
        teb_set_last_error(ERROR_MOD_NOT_FOUND);
        return FALSE_;
    }
    return TRUE_;
}

NORETURN void MEW4GAPI FreeLibraryAndExitThread(u32 hModule, u32 exit_code) {
    FreeLibrary(hModule);
    ExitThread(exit_code);
}

u32 MEW4GAPI GetModuleFileNameA(u32 hModule, char* buf, u32 size) {
    Module* m = nullptr;
    if (!hModule)
        m = module_main();
    else
        m = module_find_by_base(hModule);
    if (!m) {
        teb_set_last_error(ERROR_MOD_NOT_FOUND);
        return 0;
    }
    char win[1024];
    const char* src = m->path[0] ? m->path : m->name;
    // Windows returns the fully qualified module path. Modules loaded from
    // relative paths (the command line exe, searched DLLs) must be resolved
    // through the VFS first; guests derive their base directory by stripping
    // the file name, which yields "" for a bare relative name.
    if (m->path[0]) {
        if (vfs_guest_path(m->path, win, sizeof(win))) {
            src = win;
        } else {
            char host[1024];
            if (vfs_resolve(m->path, host, sizeof(host), false) &&
                vfs_guest_path(host, win, sizeof(win)))
                src = win;
        }
    } else if (!strchr(m->name, '\\') && !strchr(m->name, '/')) {
        snprintf(win, sizeof(win), "C:\\Windows\\System32\\%s", m->name);
        src = win;
    }
    u32 n = (u32)strlen(src);
    if (size == 0) {
        // No room at all: Windows reports the buffer as too small rather than
        // leaving a stale LastError.
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return 0;
    }
    if (!buf) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    if (n >= size) {
        // Windows truncates, returns nSize and reports why.
        memcpy(buf, src, size - 1);
        buf[size - 1] = 0;
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return size;
    }
    memcpy(buf, src, n + 1);
    return n;
}

u32 MEW4GAPI GetModuleFileNameW(u32 hModule, u16* buf, u32 size) {
    char tmp[1024];
    u32 n = GetModuleFileNameA(hModule, tmp, sizeof(tmp));
    if (n == 0)
        return 0;
    if (size == 0) {
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return 0;
    }
    if (!buf) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    if (n == sizeof(tmp) || tmp[n - 1] != 0)
        n = (u32)strlen(tmp);
    i32 wn = utf8_to_utf16(tmp, (i32)n, nullptr, 0);
    if (wn < 0)
        return 0;
    if ((u32)wn >= size) {
        utf8_to_utf16(tmp, (i32)n, buf, (i32)size);
        buf[size - 1] = 0;
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return size;
    }
    utf8_to_utf16(tmp, (i32)n, buf, (i32)size);
    return (u32)wn;
}

u32 MEW4GAPI GetCurrentDirectoryA(u32 size, char* buf) {
    const char* cwd = vfs_cwd();
    u32 n = (u32)strlen(cwd);
    if (size <= n) return n + 1;
    if (!buf) { teb_set_last_error(ERROR_INVALID_PARAMETER); return 0; }
    memcpy(buf, cwd, n + 1);
    return n;
}

u32 MEW4GAPI GetCurrentDirectoryW(u32 size, u16* buf) {
    const char* cwd = vfs_cwd();
    u32 n = (u32)utf8_to_utf16(cwd, -1, nullptr, 0);
    if (size <= n) return n + 1;
    if (!buf) { teb_set_last_error(ERROR_INVALID_PARAMETER); return 0; }
    utf8_to_utf16(cwd, -1, buf, (i32)size);
    return n;
}

BOOL MEW4GAPI SetCurrentDirectoryA(const char* path) {
    if (!path || !vfs_set_cwd(path)) {
        teb_set_last_error(ERROR_PATH_NOT_FOUND);
        return FALSE_;
    }
    return TRUE_;
}

BOOL MEW4GAPI SetCurrentDirectoryW(const u16* path) {
    if (!path) {
        teb_set_last_error(ERROR_PATH_NOT_FOUND);
        return FALSE_;
    }
    char tmp[1024] = {};
    utf16_to_utf8(path, -1, tmp, sizeof(tmp));
    return SetCurrentDirectoryA(tmp);
}

// Collapse "." and ".." the way Windows' GetFullPathName does, preserving a
// drive prefix ("C:\\") or a UNC share root. The VFS keeps the caller's
// spelling otherwise, so without this a path like "C:\\a\\..\\b" comes back
// unnormalised.
static void win_path_canonicalize(const char* in, char* out, usize cap) {
    if (!cap)
        return;
    char tmp[1024];
    usize n = strlen(in);
    if (n >= sizeof(tmp))
        n = sizeof(tmp) - 1;
    memcpy(tmp, in, n);
    tmp[n] = 0;
    for (usize i = 0; i < n; i++) {
        if (tmp[i] == '/')
            tmp[i] = '\\';
    }

    char prefix[260];
    usize plen = 0;
    const char* rest = tmp;
    if (n >= 2 && tmp[0] == '\\' && tmp[1] == '\\') {
        // \\server\share: copy up to and including the third separator.
        u32 seps = 0;
        usize i = 0;
        for (; i < n; i++) {
            if (tmp[i] == '\\' && ++seps == 3) {
                i++;
                break;
            }
        }
        plen = i < sizeof(prefix) ? i : sizeof(prefix) - 1;
        memcpy(prefix, tmp, plen);
        rest = tmp + i;
    } else if (n >= 2 && tmp[1] == ':') {
        prefix[0] = tmp[0];
        prefix[1] = ':';
        prefix[2] = '\\';
        plen = 3;
        rest = tmp + 2;
    }

    struct {
        const char* s;
        usize len;
    } comps[128];
    u32 nc = 0;
    const char* p = rest;
    while (*p) {
        while (*p == '\\')
            p++;
        if (!*p)
            break;
        const char* s = p;
        while (*p && *p != '\\')
            p++;
        usize len = (usize)(p - s);
        if (len == 1 && s[0] == '.')
            continue;
        if (len == 2 && s[0] == '.' && s[1] == '.') {
            if (nc)
                nc--;
            continue;
        }
        if (nc < ARRAY_SIZE(comps)) {
            comps[nc].s = s;
            comps[nc].len = len;
            nc++;
        }
    }

    usize o = 0;
    for (usize i = 0; i < plen && o + 1 < cap; i++)
        out[o++] = prefix[i];
    for (u32 i = 0; i < nc; i++) {
        if (o > 0 && out[o - 1] != '\\' && o + 1 < cap)
            out[o++] = '\\';
        for (usize j = 0; j < comps[i].len && o + 1 < cap; j++)
            out[o++] = comps[i].s[j];
    }
    if (o == 0) {
        if (cap < 3) {
            out[0] = 0;
            return;
        }
        out[0] = '.';
        out[1] = '\\';
        o = 2;
    }
    if (o < cap)
        out[o] = 0;
    else
        out[cap - 1] = 0;
}

u32 MEW4GAPI GetFullPathNameA(const char* name, u32 size, char* buf, char** file_part) {
    if (!name) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    char host[1024];
    if (!resolve_path(name, host, sizeof(host), false)) {
        teb_set_last_error(ERROR_PATH_NOT_FOUND);
        return 0;
    }
    char win[1024];
    const char* src = name;
    if (vfs_guest_path(host, win, sizeof(win)))
        src = win;
    char full[1024];
    win_path_canonicalize(src, full, sizeof(full));
    u32 n = (u32)strlen(full);
    // A NULL buffer is the documented way to ask for the required size.
    if (!buf)
        return n + 1;
    if (size <= n) {
        if (size) {
            memcpy(buf, full, size - 1);
            buf[size - 1] = 0;
        }
        return n + 1;
    }
    memcpy(buf, full, n + 1);
    if (file_part) {
        char* slash = strrchr(buf, '\\');
        if (slash)
            *file_part = slash[1] ? slash + 1 : nullptr;
        else
            *file_part = buf[0] ? buf : nullptr;
    }
    return n;
}

u32 MEW4GAPI GetFullPathNameW(const u16* name, u32 size, u16* buf, u16** file_part) {
    if (!name) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    char tmp[1024];
    if (utf16_to_utf8(name, -1, tmp, sizeof(tmp)) >= (i32)sizeof(tmp)) {
        teb_set_last_error(ERROR_FILENAME_EXCED_RANGE);
        return 0;
    }
    char out[1024];
    char* fp = nullptr;
    u32 n = GetFullPathNameA(tmp, sizeof(out), out, &fp);
    if (n == 0)
        return 0;
    i32 need = utf8_to_utf16(out, (i32)strlen(out), nullptr, 0);
    if (need < 0)
        return 0;
    if (!buf)
        return (u32)need + 1;
    if (size <= (u32)need) {
        utf8_to_utf16(out, -1, buf, (i32)size);
        return (u32)need + 1;
    }
    utf8_to_utf16(out, -1, buf, (i32)size);
    if (file_part) {
        if (!fp) {
            *file_part = nullptr;
        } else {
            i32 off = utf8_to_utf16(out, (i32)(fp - out), nullptr, 0);
            *file_part = buf + (off > 0 ? off : 0);
        }
    }
    return (u32)need;
}

// Win16-style file structure filled in by OpenFile. 136 bytes on Windows.
static u16 dos_error_from_win32(u32 err) {
    switch (err) {
    case ERROR_FILE_NOT_FOUND: return 2;  // ENOENT
    case ERROR_PATH_NOT_FOUND: return 3;  // ENOENT
    case ERROR_ACCESS_DENIED: return 5;   // EACCES
    case ERROR_NOT_ENOUGH_MEMORY: return 8;
    case 32: return 32;                   // ERROR_SHARING_VIOLATION
    default: return 1;                    // EINVAL
    }
}

i32 MEW4GAPI OpenFile(const char* name, OFSTRUCT_* of, u32 style) {
    char saved_path[128];
    const char* path = name;
    if (of) {
        if ((style & 0x8000u) && of->szPathName[0]) {
            strncpy(saved_path, of->szPathName, sizeof(saved_path) - 1);
            saved_path[sizeof(saved_path) - 1] = 0;
            path = saved_path;
        }
        memset(of, 0, sizeof(*of));
        of->cBytes = sizeof(OFSTRUCT_);
        of->fFixedDisk = 1;
        if (path && !GetFullPathNameA(path, sizeof(of->szPathName), of->szPathName, nullptr)) {
            strncpy(of->szPathName, path, sizeof(of->szPathName) - 1);
            of->szPathName[sizeof(of->szPathName) - 1] = 0;
        }
    }
    if (!path || !*path) {
        if (of)
            of->nErrCode = 3;
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return -1;
    }
    if (style & 0x0100u) // OF_PARSE
        return 0;
    if (style & 0x4000u) // OF_EXIST
        return GetFileAttributesA(path) == INVALID_FILE_ATTRIBUTES ? -1 : 0;
    if (style & 0x0200u) { // OF_DELETE
        if (!DeleteFileA(path)) {
            if (of)
                of->nErrCode = dos_error_from_win32(teb_get_last_error());
            return -1;
        }
        return 0;
    }

    u32 access;
    switch (style & 3u) {
    case 1: access = GENERIC_WRITE; break;
    case 2: access = GENERIC_READ | GENERIC_WRITE; break;
    default: access = GENERIC_READ; break;
    }
    if (style & 0x1000u) // OF_CREATE implies write access
        access |= GENERIC_WRITE;
    u32 share;
    switch (style & 0x70u) {
    case 0x10: share = 0; break;              // OF_SHARE_EXCLUSIVE
    case 0x20: share = 1; break;              // OF_SHARE_DENY_WRITE
    case 0x30: share = 2; break;              // OF_SHARE_DENY_READ
    case 0x40: share = 1 | 2; break;          // OF_SHARE_DENY_NONE
    default: share = 1 | 2 | 4; break;        // OF_SHARE_COMPAT
    }
    u32 creation = (style & 0x1000u) ? CREATE_ALWAYS : OPEN_EXISTING;
    u32 h = CreateFileA(path, access, share, nullptr, creation, FILE_ATTRIBUTE_NORMAL, 0);
    if (h == kInvalidHandleValue || h == 0) {
        if (of)
            of->nErrCode = dos_error_from_win32(teb_get_last_error());
        return -1;
    }
    return (i32)h;
}

static char g_cmdline[2048] = "";
static u16 g_cmdline_w[2048] = {};
static bool g_cmdline_w_ready = false;

void kernel32_ensure_process_params(void) {
    PEB* peb = teb_peb();
    if (!peb || peb->process_parameters)
        return;
    u8* pp = (u8*)arena_alloc(&g_arena, 0x800, 0x10, 0,
                              PROT_READ | PROT_WRITE);
    if (!pp)
        return;
    memset(pp, 0, 0x800);
    // Minimal RTL_USER_PROCESS_PARAMETERS so VS2015+ CRT startup
    // (which reads PEB->ProcessParameters->Flags during DllMain)
    // does not dereference null. Filled with the current g_cmdline
    // (empty before kernel32_set_command_line runs).
    i32 clen = utf8_to_utf16(g_cmdline, -1, (u16*)(pp + 0x100), 0x200);
    if (clen >= 0x200)
        clen = 0x1ff;
    u16 cbytes = (u16)((clen > 0 ? clen : 0) * 2);
    *(u16*)(pp + 0x40) = cbytes;
    *(u16*)(pp + 0x42) = (u16)(cbytes + 2);
    *(u32*)(pp + 0x44) = (u32)(uptr)(pp + 0x100);
    const char* cur = vfs_cwd();
    i32 dlen = utf8_to_utf16(cur, -1, (u16*)(pp + 0x500), 0x100);
    if (dlen >= 0x100)
        dlen = 0xff;
    u16 dbytes = (u16)((dlen > 0 ? dlen : 0) * 2);
    *(u16*)(pp + 0x24) = dbytes;
    *(u16*)(pp + 0x26) = (u16)(dbytes + 2);
    *(u32*)(pp + 0x28) = (u32)(uptr)(pp + 0x500);
    peb->process_parameters = (u32)(uptr)pp;
}

void kernel32_set_command_line(const char* cmdline) {
    if (!cmdline)
        cmdline = "";
    usize n = strlen(cmdline);
    if (n >= sizeof(g_cmdline))
        n = sizeof(g_cmdline) - 1;
    memcpy(g_cmdline, cmdline, n + 1);
    g_cmdline_w_ready = false;

    // The Windows CRT/UE3 startup code reads the command line from the PEB.
    // Keep RTL_USER_PROCESS_PARAMETERS populated so -game/-windowed are seen.
    kernel32_ensure_process_params();
    PEB* peb = teb_peb();
    if (peb && peb->process_parameters) {
        u8* pp = (u8*)(uptr)peb->process_parameters;
        i32 clen = utf8_to_utf16(cmdline, -1, (u16*)(pp + 0x100), 0x200);
        if (clen >= 0x200)
            clen = 0x1ff;
        u16 cbytes = (u16)((clen > 0 ? clen : 0) * 2);
        *(u16*)(pp + 0x40) = cbytes;                 // CommandLine.Length
        *(u16*)(pp + 0x42) = (u16)(cbytes + 2);      // MaximumLength
        *(u32*)(pp + 0x44) = (u32)(uptr)(pp + 0x100); // Buffer
    }
}

static mew4g_mutex_t g_cmdline_lock = MEW4G_MUTEX_INITIALIZER;

char* MEW4GAPI GetCommandLineA(void) {
    return g_cmdline;
}

u16* MEW4GAPI GetCommandLineW(void) {
    if (!__atomic_load_n(&g_cmdline_w_ready, __ATOMIC_ACQUIRE)) {
        mew4g_mutex_lock(&g_cmdline_lock);
        if (!g_cmdline_w_ready) {
            utf8_to_utf16(g_cmdline, -1, g_cmdline_w, (i32)ARRAY_SIZE(g_cmdline_w));
            __atomic_store_n(&g_cmdline_w_ready, true, __ATOMIC_RELEASE);
        }
        mew4g_mutex_unlock(&g_cmdline_lock);
    }
    return g_cmdline_w;
}

struct STARTUPINFOW_ {
    u32 cb;
};

BOOL MEW4GAPI CreateProcessA(const char* app, char* cmdline, void* pa, void* ta,
                             BOOL inherit, u32 flags, void* env, const char* cwd,
                             const void* si, void* pi) {
    (void)app; (void)cmdline; (void)pa; (void)ta; (void)inherit; (void)flags; (void)env;
    (void)cwd; (void)si;
    if (pi)
        memset(pi, 0, 16);
    teb_set_last_error(ERROR_CALL_NOT_IMPLEMENTED);
    return FALSE_;
}

BOOL MEW4GAPI CreateProcessW(const u16* app, u16* cmdline, void* pa, void* ta,
                             BOOL inherit, u32 flags, void* env, const u16* cwd,
                             const void* si, void* pi) {
    (void)app; (void)cmdline; (void)pa; (void)ta; (void)inherit; (void)flags; (void)env;
    (void)cwd; (void)si;
    if (pi)
        memset(pi, 0, 16);
    teb_set_last_error(ERROR_CALL_NOT_IMPLEMENTED);
    return FALSE_;
}

BOOL MEW4GAPI GetExitCodeProcess(u32 process, u32* code) {
    if (!handle_is_current_process(process)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    if (!code) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    *code = 259; // STILL_ACTIVE
    return TRUE_;
}

BOOL MEW4GAPI DeviceIoControl(u32 dev, u32 code, void* in, u32 in_size, void* out,
                              u32 out_size, u32* returned, void* overlapped) {
    (void)dev; (void)code; (void)in; (void)in_size; (void)out; (void)out_size;
    (void)overlapped;
    if (returned)
        *returned = 0;
    teb_set_last_error(ERROR_INVALID_FUNCTION);
    return FALSE_;
}

BOOL MEW4GAPI IsBadReadPtr(const void* ptr, u32 size) {
    return is_guest_range(ptr, size) ? FALSE_ : TRUE_;
}

BOOL MEW4GAPI IsBadWritePtr(const void* ptr, u32 size) {
    return is_guest_range(ptr, size) ? FALSE_ : TRUE_;
}

BOOL MEW4GAPI IsBadCodePtr(u32 ptr) {
    return is_guest_range((const void*)(uptr)ptr, 1) ? FALSE_ : TRUE_;
}

i32 MEW4GAPI MulDiv(i32 number, i32 numerator, i32 denominator) {
    if (!denominator) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return -1;
    }
    i64 v = (i64)number * (i64)numerator;
    i64 d = denominator;
    i64 q = v / d;
    i64 rem = v % d;
    i64 magnitude = rem < 0 ? -rem : rem;
    i64 divisor = d < 0 ? -d : d;
    if (magnitude * 2 >= divisor)
        q += (v < 0) == (d < 0) ? 1 : -1;
    if (q > 0x7fffffffll || q < -0x80000000ll)
        return -1;
    return (i32)q;
}

u32 MEW4GAPI OpenEventW(u32 access, BOOL inherit, const u16* name) {
    (void)access; (void)inherit;
    char buf[1024];
    if (name) {
        i32 n = utf16_to_utf8(name, -1, buf, sizeof(buf));
        if (n < 0 || n >= (i32)sizeof(buf)) {
            teb_set_last_error(ERROR_INVALID_PARAMETER);
            return 0;
        }
    }
    return thread_open_named_sync(name ? buf : nullptr, HANDLE_EVENT);
}

BOOL MEW4GAPI EnumResourceLanguagesW(u32 module, const u16* type, const u16* name,
                                     u32 proc, i32 lparam) {
    Module* m = module ? module_find_by_base(module) : module_main();
    if (!m || !proc) return FALSE_;
    char type_a[256] = {}, name_a[512] = {};
    u32 type_id = (u32)(uptr)type, name_id = (u32)(uptr)name;
    if (type_id > 0xffff) utf16_to_utf8(type, -1, type_a, sizeof(type_a));
    if (name_id > 0xffff) utf16_to_utf8(name, -1, name_a, sizeof(name_a));
    u32 root = 0, type_dir = 0, lang_dir = 0;
    if (!resource_root_dir(m, &root) ||
        !resource_find_dir(m, root, type_id, type_id > 0xffff ? type_a : nullptr, &type_dir) ||
        !resource_find_dir(m, type_dir, name_id, name_id > 0xffff ? name_a : nullptr, &lang_dir))
        return FALSE_;
    typedef BOOL(MEW4GAPI* EnumLangFn)(u32, const u16*, const u16*, u16, i32);
    for (u32 i = 0;; i++) {
        u32 lang = 0, child = 0; bool is_dir = false;
        if (!resource_enum_entry(m, lang_dir, i, &lang, nullptr, 0, &child, &is_dir)) break;
        if (!((EnumLangFn)(uptr)proc)(module, type, name, (u16)lang, lparam)) return FALSE_;
    }
    return TRUE_;
}

} // extern "C"
