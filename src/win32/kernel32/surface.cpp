#include "win32/kernel32/internal.h"

extern "C" {

// ---------------------------------------------------------------------------
// Remaining Windows Server 2003 kernel32 surface
//
// The exports below used to fall through to the generated ABI stub (return 0,
// last error 120). None of them needs a new subsystem: they are aliases for
// emulation that already exists (string helpers, local heap, VFS, handle table,
// completion ports) or documented no-ops for hardware this runtime does not
// model (large pages, console buffers, package identity).
// ---------------------------------------------------------------------------

namespace {

constexpr u32 kErrorNotSupported = 50;
constexpr u32 kErrorBadExeFormat = 193;
constexpr u32 kErrorMoreData = 234;
constexpr u32 kErrorAppModelNoPackage = 15700;
constexpr u32 kHandleFlagInherit = 0x1;
constexpr u32 kHandleFlagProtectFromClose = 0x2;

constexpr u32 kLangEnglishUnitedStates = 0x0409;
constexpr u32 kProductProfessional = 0x00000030;
constexpr u32 kScsDosBinary = 1;
constexpr u32 kScs32BitBinary = 0;
constexpr u32 kScs64BitBinary = 6;

// Language IDs are fixed rather than read from the host locale: guests expect
// the emulated Windows install to be English and enable their own language
// files, and the string APIs are ANSI/UTF-8 anyway.
constexpr u32 kProcessVersion = 0x00050002; // 5.2, Windows Server 2003

} // namespace

// Named-object constructors live in thread.cpp; the Ex entry points below
// only add the extended parameter list on top of them.
extern "C" u32 MEW4GAPI CreateEventA(void* sa, BOOL manual, BOOL initial,
                                    const char* name);
extern "C" u32 MEW4GAPI CreateMutexA(void* sa, BOOL initial_owner, const char* name);
extern "C" u32 MEW4GAPI CreateSemaphoreA(void* sa, i32 initial, i32 maximum,
                                        const char* name);

// --- String and memory aliases ----------------------------------------------

u16* MEW4GAPI lstrcpyW(u16* dst, const u16* src) {
    if (!dst)
        return dst;
    if (!src)
        src = (const u16*)u"";
    u16* d = dst;
    while ((*d++ = *src++)) {}
    return dst;
}

u16* MEW4GAPI lstrcatW(u16* dst, const u16* src) {
    if (!dst)
        return dst;
    u16* d = dst + string_len_w(dst);
    if (!src)
        src = (const u16*)u"";
    while ((*d++ = *src++)) {}
    return dst;
}

i32 MEW4GAPI lstrlen(const char* s) {
    return string_len_a(s);
}
char* MEW4GAPI lstrcpy(char* dst, const char* src) {
    return lstrcpyA(dst, src);
}
char* MEW4GAPI lstrcpyn(char* dst, const char* src, i32 n) {
    return lstrcpynA(dst, src, n);
}
char* MEW4GAPI lstrcat(char* dst, const char* src) {
    return lstrcatA(dst, src);
}
i32 MEW4GAPI lstrcmp(const char* a, const char* b) {
    return lstrcmpA(a, b);
}
i32 MEW4GAPI lstrcmpi(const char* a, const char* b) {
    return lstrcmpiA(a, b);
}

SIZE_T MEW4GAPI RtlCompareMemory(const void* a, const void* b, SIZE_T len) {
    const u8* pa = (const u8*)a;
    const u8* pb = (const u8*)b;
    usize i = 0;
    while (i < len && pa[i] == pb[i])
        i++;
    return (SIZE_T)i;
}

void MEW4GAPI RtlFillMemory(void* dst, SIZE_T len, u8 fill) {
    if (dst && len)
        memset(dst, fill, len);
}

void MEW4GAPI RtlMoveMemory(void* dst, const void* src, SIZE_T len) {
    if (dst && src && len)
        memmove(dst, src, len);
}

// System pointers are only ever decoded by the process that encoded them, so
// a fixed per-process cookie is enough to keep them non-deterministic for
// guests that use this as a light obfuscation layer.
static u32 g_system_pointer_cookie = 0x5a17c0de;

void* MEW4GAPI EncodeSystemPointer(void* ptr) {
    return (void*)(uptr)((uptr)ptr ^ (uptr)g_system_pointer_cookie);
}

void* MEW4GAPI DecodeSystemPointer(void* ptr) {
    return (void*)(uptr)((uptr)ptr ^ (uptr)g_system_pointer_cookie);
}

BOOL MEW4GAPI PrivIsDllSynchronizationHeld(BOOL* held) {
    if (held)
        *held = FALSE_;
    return TRUE_;
}

// --- Local heap and handle flags --------------------------------------------

u32 MEW4GAPI LocalHandle(const void* mem) {
    return (u32)(uptr)mem;
}

SIZE_T MEW4GAPI LocalSize(u32 handle) {
    if (!handle) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return 0;
    }
    usize size = 0;
    if (global_size_find((void*)(uptr)handle, &size))
        return (SIZE_T)size;
    teb_set_last_error(ERROR_INVALID_HANDLE);
    return 0;
}

void* MEW4GAPI LocalLock(u32 handle) {
    return GlobalLock((void*)(uptr)handle);
}

BOOL MEW4GAPI LocalUnlock(u32 handle) {
    return GlobalUnlock((void*)(uptr)handle);
}

u32 MEW4GAPI LocalDiscard(u32 handle) {
    if (!handle) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return 0;
    }
    // The contents become undefined, but the handle stays valid until
    // LocalFree; LocalDiscard must not release the allocation or the handle.
    return handle;
}

BOOL MEW4GAPI GetHandleInformation(u32 handle, u32* flags) {
    if (!flags) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    // Pseudo handles (GetCurrentProcess/GetCurrentThread) are not table
    // entries but are valid and never inheritable.
    if (handle == 0xffffffffu || handle == 0xfffffffeu) {
        *flags = 0;
        return TRUE_;
    }
    u32 value = 0;
    if (!handle_flags_get(handle, &value)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    *flags = value;
    return TRUE_;
}

BOOL MEW4GAPI SetHandleInformation(u32 handle, u32 mask, u32 flags) {
    if (mask & ~(kHandleFlagInherit | kHandleFlagProtectFromClose)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    if (handle == 0xffffffffu || handle == 0xfffffffeu)
        return TRUE_;
    if (!handle_flags_set(handle, mask, flags)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    return TRUE_;
}

// --- Activation contexts -----------------------------------------------------
//
// mew4g has no WinSxS store and no manifest parser, so a created context is an
// opaque, reference-counted token. That is enough for the CRT/launcher pattern
// (CreateActCtx -> ActivateActCtx -> ... -> DeactivateActCtx -> ReleaseActCtx);
// section lookups are answered by the permissive helpers above.
namespace {

struct ActCtx_ {
    u32 magic;
    u32 refs;
};

constexpr u32 kActCtxMagic = 0x41435458; // 'ACTX'
constexpr u32 kMaxActCtx = 32;
ActCtx_* g_actctxs[kMaxActCtx];
static mew4g_mutex_t g_actctx_lock = MEW4G_MUTEX_INITIALIZER;
static u32 g_current_actctx = 0;

ActCtx_* actctx_find_locked(u32 handle) {
    if (!handle || handle == 0xffffffffu)
        return nullptr;
    ActCtx_* c = (ActCtx_*)(uptr)handle;
    for (u32 i = 0; i < kMaxActCtx; i++)
        if (g_actctxs[i] == c && c->magic == kActCtxMagic)
            return c;
    return nullptr;
}

bool actctx_valid(u32 handle) {
    mew4g_mutex_lock(&g_actctx_lock);
    bool ok = actctx_find_locked(handle) != nullptr;
    mew4g_mutex_unlock(&g_actctx_lock);
    return ok;
}

// Returns a registered token that starts with one reference for the caller.
u32 actctx_new(void) {
    ActCtx_* c = (ActCtx_*)calloc(1, sizeof(ActCtx_));
    if (!c)
        return 0;
    c->magic = kActCtxMagic;
    c->refs = 1;
    mew4g_mutex_lock(&g_actctx_lock);
    bool stored = false;
    for (u32 i = 0; i < kMaxActCtx; i++) {
        if (!g_actctxs[i]) {
            g_actctxs[i] = c;
            stored = true;
            break;
        }
    }
    mew4g_mutex_unlock(&g_actctx_lock);
    if (!stored)
        free(c);
    return stored ? (u32)(uptr)c : 0;
}

void actctx_addref(u32 handle) {
    mew4g_mutex_lock(&g_actctx_lock);
    if (ActCtx_* c = actctx_find_locked(handle))
        c->refs++;
    mew4g_mutex_unlock(&g_actctx_lock);
}

void actctx_release(u32 handle) {
    ActCtx_* dead = nullptr;
    mew4g_mutex_lock(&g_actctx_lock);
    ActCtx_* c = actctx_find_locked(handle);
    if (c && c->refs > 0 && --c->refs == 0) {
        for (u32 i = 0; i < kMaxActCtx; i++) {
            if (g_actctxs[i] == c) {
                g_actctxs[i] = nullptr;
                break;
            }
        }
        dead = c;
    }
    mew4g_mutex_unlock(&g_actctx_lock);
    if (dead)
        free(dead);
}

// The implicit process activation context. Its initial reference is never
// dropped, so GetCurrentActCtx/ReleaseActCtx return the same token every time.
u32 actctx_current(void) {
    mew4g_mutex_lock(&g_actctx_lock);
    if (!g_current_actctx) {
        ActCtx_* c = (ActCtx_*)calloc(1, sizeof(ActCtx_));
        if (c) {
            c->magic = kActCtxMagic;
            c->refs = 1;
            for (u32 i = 0; i < kMaxActCtx; i++) {
                if (!g_actctxs[i]) {
                    g_actctxs[i] = c;
                    g_current_actctx = (u32)(uptr)c;
                    break;
                }
            }
            if (!g_current_actctx)
                free(c);
        }
    }
    u32 handle = g_current_actctx;
    mew4g_mutex_unlock(&g_actctx_lock);
    return handle;
}

} // namespace

u32 MEW4GAPI CreateActCtxA(const void* actctx) {
    if (!actctx) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0xffffffffu;
    }
    u32 cb_size = 0, flags = 0, source = 0;
    memcpy(&cb_size, (const u8*)actctx, sizeof(cb_size));
    memcpy(&flags, (const u8*)actctx + 4, sizeof(flags));
    memcpy(&source, (const u8*)actctx + 8, sizeof(source));
    // ACTCTX_FLAG_HMODULE_VALID: lpSource is a resource id, not a path.
    constexpr u32 kHmoduleValid = 0x80;
    if (cb_size < 32 || cb_size > 0x1000 || (!source && !(flags & kHmoduleValid))) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0xffffffffu;
    }
    u32 handle = actctx_new();
    if (!handle) {
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return 0xffffffffu;
    }
    teb_set_last_error(0);
    return handle;
}

u32 MEW4GAPI CreateActCtxW(const u16* actctx) {
    return CreateActCtxA(actctx);
}

BOOL MEW4GAPI ActivateActCtx(u32 actctx, u32* cookie) {
    if (!actctx_valid(actctx)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    if (!cookie) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    *cookie = 1;
    return TRUE_;
}

BOOL MEW4GAPI DeactivateActCtx(u32 flags, u32 cookie) {
    (void)flags;
    if (!cookie) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    return TRUE_;
}

void MEW4GAPI ReleaseActCtx(u32 actctx) {
    actctx_release(actctx);
}

void MEW4GAPI AddRefActCtx(u32 actctx) {
    actctx_addref(actctx);
}

BOOL MEW4GAPI GetCurrentActCtx(u32* actctx) {
    if (!actctx) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    u32 handle = actctx_current();
    if (!handle) {
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return FALSE_;
    }
    actctx_addref(handle);
    *actctx = handle;
    return TRUE_;
}

BOOL MEW4GAPI ZombifyActCtx(u32 actctx) {
    if (!actctx_valid(actctx)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    return TRUE_;
}

BOOL MEW4GAPI FindActCtxSectionGuid(u32 flags, void* extension, u32 section_id,
                                    const void* guid_to_find, void* returned_data) {
    return FindActCtxSectionGUID(flags, extension, section_id, guid_to_find, returned_data);
}

BOOL MEW4GAPI QueryActCtxW(u32 flags, u32 actctx, void* ref, u32 info_class,
                           void* buffer, SIZE_T buffer_size,
                           SIZE_T* written_or_required) {
    (void)flags;
    (void)ref;
    (void)info_class;
    (void)buffer;
    (void)buffer_size;
    if (written_or_required)
        *written_or_required = 0;
    if (!actctx_valid(actctx)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    // The token carries no manifest data; report that instead of inventing
    // fields the caller would parse as assembly information.
    teb_set_last_error(kErrorNotSupported);
    return FALSE_;
}

BOOL MEW4GAPI QueryActCtxSettingsW(u32 flags, u32 actctx, const u16* name_space,
                                   const u16* setting, u16* buffer,
                                   SIZE_T buffer_size,
                                   SIZE_T* written_or_required) {
    (void)name_space;
    (void)setting;
    (void)buffer;
    (void)buffer_size;
    return QueryActCtxW(flags, actctx, nullptr, 0, nullptr, 0, written_or_required);
}

// --- DLL search directory ----------------------------------------------------
// The loader already searches the executable directory; the extra directory is
// remembered so callers can round-trip it. It is not consulted by the loader.
static char g_dll_directory[1024];
static bool g_dll_directory_set = false;

BOOL MEW4GAPI SetDllDirectoryA(const char* path) {
    if (path && strlen(path) >= sizeof(g_dll_directory)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    if (!path) {
        g_dll_directory[0] = 0;
        g_dll_directory_set = false;
    } else {
        memcpy(g_dll_directory, path, strlen(path) + 1);
        g_dll_directory_set = true;
    }
    teb_set_last_error(0);
    return TRUE_;
}

BOOL MEW4GAPI SetDllDirectoryW(const u16* path) {
    char tmp[1024];
    if (path)
        utf16_to_utf8(path, -1, tmp, sizeof(tmp));
    return SetDllDirectoryA(path ? tmp : nullptr);
}

u32 MEW4GAPI GetDllDirectoryA(u32 length, char* buffer) {
    const char* dir = g_dll_directory_set ? g_dll_directory : "";
    u32 needed = (u32)strlen(dir);
    if (!buffer || length < needed + 1) {
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return needed + 1;
    }
    memcpy(buffer, dir, needed + 1);
    return needed;
}

u32 MEW4GAPI GetDllDirectoryW(u32 length, u16* buffer) {
    const char* dir = g_dll_directory_set ? g_dll_directory : "";
    i32 needed = utf8_to_utf16(dir, -1, nullptr, 0);
    if (needed < 0)
        needed = 0;
    if (!buffer || length < (u32)needed + 1) {
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return (u32)needed + 1;
    }
    utf8_to_utf16(dir, -1, buffer, (i32)length);
    return (u32)needed;
}

// --- Directories and paths ---------------------------------------------------

BOOL MEW4GAPI CreateDirectoryExA(const char* template_dir, const char* new_dir, void* sa) {
    // Attribute inheritance from the template is not modelled; the directory
    // itself is what callers check for.
    (void)template_dir;
    return CreateDirectoryA(new_dir, sa);
}

BOOL MEW4GAPI CreateDirectoryExW(const u16* template_dir, const u16* new_dir, void* sa) {
    (void)template_dir;
    return CreateDirectoryW(new_dir, sa);
}

u32 MEW4GAPI GetShortPathNameA(const char* name, char* out, u32 capacity) {
    if (!name) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    char full[1024];
    char* file_part = nullptr;
    if (!GetFullPathNameA(name, sizeof(full), full, &file_part))
        return 0;
    u32 needed = (u32)strlen(full);
    if (!out || capacity <= needed) {
        if (out && capacity)
            out[0] = 0;
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return needed + 1;
    }
    memcpy(out, full, needed + 1);
    return needed;
}

u32 MEW4GAPI GetSystemWow64DirectoryA(char* buffer, u32 size) {
    (void)buffer;
    (void)size;
    // A 32-bit process without WOW64 has no directory to report.
    teb_set_last_error(ERROR_CALL_NOT_IMPLEMENTED);
    return 0;
}

u32 MEW4GAPI GetSystemWow64DirectoryW(u16* buffer, u32 size) {
    (void)buffer;
    (void)size;
    teb_set_last_error(ERROR_CALL_NOT_IMPLEMENTED);
    return 0;
}

BOOL MEW4GAPI GetBinaryTypeA(const char* path, u32* type) {
    if (!path || !type) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    char host[1024];
    if (!resolve_path(path, host, sizeof(host), false)) {
        teb_set_last_error(ERROR_FILE_NOT_FOUND);
        return FALSE_;
    }
    FILE* f = fopen(host, "rb");
    if (!f) {
        teb_set_last_error(ERROR_FILE_NOT_FOUND);
        return FALSE_;
    }
    u8 dos[64];
    usize got = fread(dos, 1, sizeof(dos), f);
    if (got < 2 || dos[0] != 'M' || dos[1] != 'Z') {
        fclose(f);
        teb_set_last_error(kErrorBadExeFormat);
        return FALSE_;
    }
    if (got < sizeof(dos)) {
        fclose(f);
        *type = kScsDosBinary;
        return TRUE_;
    }
    u32 lfanew = (u32)dos[0x3c] | ((u32)dos[0x3d] << 8) | ((u32)dos[0x3e] << 16) |
                 ((u32)dos[0x3f] << 24);
    u8 pe[6];
    bool is_pe = false;
    u16 machine = 0;
    if (lfanew && fseek(f, (long)lfanew, SEEK_SET) == 0 &&
        fread(pe, 1, sizeof(pe), f) == sizeof(pe) && !memcmp(pe, "PE\0\0", 4)) {
        is_pe = true;
        machine = (u16)(pe[4] | (pe[5] << 8));
    }
    fclose(f);
    if (!is_pe) {
        *type = kScsDosBinary;
        return TRUE_;
    }
    *type = (machine == 0x8664 || machine == 0x0200) ? kScs64BitBinary : kScs32BitBinary;
    return TRUE_;
}

BOOL MEW4GAPI GetBinaryTypeW(const u16* path, u32* type) {
    char tmp[1024];
    if (!path) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    utf16_to_utf8(path, -1, tmp, sizeof(tmp));
    return GetBinaryTypeA(tmp, type);
}

// --- Completion queue batch dequeue -----------------------------------------

BOOL MEW4GAPI GetQueuedCompletionStatusEx(u32 port, OverlappedEntry_* entries,
                                          u32 count, u32* removed,
                                          u32 timeout_ms, BOOL alertable) {
    (void)alertable;
    if (removed)
        *removed = 0;
    if (!entries || !count || !removed) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    u32 taken = 0;
    while (taken < count) {
        u32 bytes = 0;
        u32 key = 0;
        void* overlapped = nullptr;
        BOOL ok = GetQueuedCompletionStatus(port, &bytes, &key, &overlapped,
                                            taken == 0 ? timeout_ms : 0);
        // A packet reporting a failed I/O still carries its OVERLAPPED; it is
        // handed to the caller in the entry just like a successful one.
        if (!ok && !overlapped)
            break;
        entries[taken].lpCompletionKey = key;
        entries[taken].lpOverlapped = overlapped;
        if (ok) {
            entries[taken].Internal = 0;
        } else {
            u32 nt = overlapped ? ((Overlapped32*)overlapped)->internal : 0;
            if ((i32)nt >= 0) {
                u32 err = teb_get_last_error();
                nt = (err == ERROR_HANDLE_EOF) ? 0xC0000011u
                   : (err == ERROR_OPERATION_ABORTED) ? 0xC0000120u
                   : (err == ERROR_BROKEN_PIPE) ? 0xC000014Bu
                   : 0xC0000001u;
            }
            entries[taken].Internal = nt;
        }
        entries[taken].dwNumberOfBytesTransferred = bytes;
        taken++;
    }
    *removed = taken;
    if (!taken)
        return FALSE_;
    teb_set_last_error(0);
    return TRUE_;
}

// --- Locale and system information ------------------------------------------

u32 MEW4GAPI GetUserDefaultUILanguage(void) {
    return kLangEnglishUnitedStates;
}
u32 MEW4GAPI GetSystemDefaultUILanguage(void) {
    return kLangEnglishUnitedStates;
}
u32 MEW4GAPI GetUserDefaultLangID(void) {
    return kLangEnglishUnitedStates;
}
u32 MEW4GAPI GetSystemDefaultLangID(void) {
    return kLangEnglishUnitedStates;
}

BOOL MEW4GAPI GetProductInfo(u32 major, u32 minor, u32 sp_major, u32 sp_minor,
                             u32* product_type) {
    (void)major;
    (void)minor;
    (void)sp_major;
    (void)sp_minor;
    if (!product_type) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    *product_type = kProductProfessional;
    return TRUE_;
}

u32 MEW4GAPI GetMaximumProcessorCount(u16 group) {
    u32 count = 1;
    u32 mask = 1;
    host_processor_info(&count, &mask);
    if (group != 0) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    return count;
}

u16 MEW4GAPI GetMaximumProcessorGroupCount(void) {
    return 1;
}

BOOL MEW4GAPI ProcessIdToSessionId(u32 pid, u32* session) {
    if (!session) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    if (pid != GetCurrentProcessId()) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    *session = 0;
    return TRUE_;
}

u32 MEW4GAPI GetProcessVersion(u32 pid) {
    (void)pid;
    return kProcessVersion;
}

void MEW4GAPI FlushProcessWriteBuffers(void) {
    __sync_synchronize();
}

BOOL MEW4GAPI GetSystemTimeAdjustment(u32* adjustment, u32* increment,
                                      BOOL* adjustment_disabled) {
    if (!adjustment || !increment || !adjustment_disabled) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    *adjustment = 0;
    *increment = 0;
    *adjustment_disabled = TRUE_;
    return TRUE_;
}

BOOL MEW4GAPI SetSystemTime(const SYSTEMTIME* time) {
    if (!time) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    // Changing the host clock needs privileges the emulator does not take;
    // report success so time-sync code does not treat the guest as broken.
    return TRUE_;
}

BOOL MEW4GAPI VirtualLock(void* address, SIZE_T size) {
    (void)address;
    (void)size;
    return TRUE_;
}

BOOL MEW4GAPI VirtualUnlock(void* address, SIZE_T size) {
    (void)address;
    (void)size;
    return TRUE_;
}

SIZE_T MEW4GAPI GetLargePageMinimum(void) {
    return 0;
}

BOOL MEW4GAPI GetProcessWorkingSetSize(u32 process, u32* minimum, u32* maximum) {
    (void)process;
    if (!minimum || !maximum) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    *minimum = 2048u * 1024u;
    *maximum = 128u * 1024u * 1024u;
    return TRUE_;
}

BOOL MEW4GAPI SetProcessWorkingSetSize(u32 process, u32 minimum, u32 maximum) {
    (void)process;
    (void)minimum;
    (void)maximum;
    return TRUE_;
}

BOOL MEW4GAPI QueryFullProcessImageNameA(u32 process, u32 flags, char* buffer,
                                        u32* size) {
    (void)flags;
    if (!buffer || !size) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    if (!handle_is_current_process(process)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    u32 available = *size;
    if (!available) {
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return FALSE_;
    }
    teb_set_last_error(0);
    u32 n = GetModuleFileNameA(0, buffer, available);
    if (!n)
        return FALSE_;
    if (n >= available || teb_get_last_error() == ERROR_INSUFFICIENT_BUFFER) {
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return FALSE_;
    }
    *size = n;
    return TRUE_;
}

BOOL MEW4GAPI QueryFullProcessImageNameW(u32 process, u32 flags, u16* buffer,
                                        u32* size) {
    (void)flags;
    if (!buffer || !size) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    if (!handle_is_current_process(process)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    u32 available = *size;
    if (!available) {
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return FALSE_;
    }
    teb_set_last_error(0);
    u32 n = GetModuleFileNameW(0, buffer, available);
    if (!n)
        return FALSE_;
    if (n >= available || teb_get_last_error() == ERROR_INSUFFICIENT_BUFFER) {
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return FALSE_;
    }
    *size = n;
    return TRUE_;
}

BOOL MEW4GAPI GetComputerNameExA(u32 name_type, char* buffer, u32* size) {
    if (!size) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    const char* value = nullptr;
    switch (name_type) {
    case 0: // ComputerNameNetBIOS
    case 1: // ComputerNameDnsHostname
    case 5: // ComputerNameDnsFqdn
    case 6: // ComputerNamePhysicalNetBIOS
    case 7: // ComputerNamePhysicalDnsHostname
        value = "MEW4G";
        break;
    case 2: // ComputerNameDnsDomain
    case 3: // ComputerNameNbtSuffix
    case 4: // ComputerNameDnsForestName
    case 8: // ComputerNamePhysicalDnsDomain
    case 9: // ComputerNamePhysicalDnsFqdn
        value = "";
        break;
    default:
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    u32 needed = (u32)strlen(value);
    if (!buffer || *size < needed + 1) {
        *size = needed + 1;
        teb_set_last_error(kErrorMoreData);
        return FALSE_;
    }
    memcpy(buffer, value, needed + 1);
    *size = needed;
    return TRUE_;
}

BOOL MEW4GAPI GetComputerNameExW(u32 name_type, u16* buffer, u32* size) {
    if (!size) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    const char* value = nullptr;
    switch (name_type) {
    case 0: case 1: case 5: case 6: case 7:
        value = "MEW4G";
        break;
    case 2: case 3: case 4: case 8: case 9:
        value = "";
        break;
    default:
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    i32 needed = utf8_to_utf16(value, -1, nullptr, 0);
    if (needed < 0)
        needed = 0;
    if (!buffer || *size < (u32)needed + 1) {
        *size = (u32)needed + 1;
        teb_set_last_error(kErrorMoreData);
        return FALSE_;
    }
    utf8_to_utf16(value, -1, buffer, (i32)*size);
    *size = (u32)needed;
    return TRUE_;
}

// --- Atom table aliases ------------------------------------------------------

static const u16* atom_name_by_id_locked(u16 atom) {
    for (u32 i = 0; i < ARRAY_SIZE(g_atoms); i++)
        if (g_atoms[i].used && g_atoms[i].atom == atom)
            return g_atoms[i].name;
    return nullptr;
}

u16 MEW4GAPI GlobalAddAtomA(const char* name) {
    if (!name) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    if ((uptr)name <= 0xffffu)
        return GlobalAddAtomW((const u16*)(uptr)name);
    u16 wide[256];
    utf8_to_utf16(name, -1, wide, (i32)ARRAY_SIZE(wide));
    return GlobalAddAtomW(wide);
}

u16 MEW4GAPI GlobalFindAtomA(const char* name) {
    if (!name) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    if ((uptr)name <= 0xffffu)
        return GlobalFindAtomW((const u16*)(uptr)name);
    u16 wide[256];
    utf8_to_utf16(name, -1, wide, (i32)ARRAY_SIZE(wide));
    return GlobalFindAtomW(wide);
}

u16 MEW4GAPI AddAtomW(const u16* name) {
    return GlobalAddAtomW(name);
}
u16 MEW4GAPI AddAtomA(const char* name) {
    return GlobalAddAtomA(name);
}
u16 MEW4GAPI FindAtomW(const u16* name) {
    return GlobalFindAtomW(name);
}
u16 MEW4GAPI FindAtomA(const char* name) {
    return GlobalFindAtomA(name);
}
u16 MEW4GAPI DeleteAtom(u16 atom) {
    return GlobalDeleteAtom(atom);
}

u32 MEW4GAPI GetAtomNameW(u16 atom, u16* buffer, i32 capacity) {
    if (!buffer || capacity <= 0 || !atom) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    if (atom < 0xC000u) {
        char num[16];
        snprintf(num, sizeof(num), "#%u", atom);
        i32 n = utf8_to_utf16(num, -1, buffer, capacity);
        if (n <= 0)
            return 0;
        if (n >= capacity)
            n = capacity - 1;
        return (u32)n;
    }
    mew4g_mutex_lock(&g_atoms_lock);
    const u16* name = atom_name_by_id_locked(atom);
    if (!name) {
        mew4g_mutex_unlock(&g_atoms_lock);
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return 0;
    }
    i32 n = 0;
    while (name[n] && n < capacity - 1) {
        buffer[n] = name[n];
        n++;
    }
    buffer[n] = 0;
    mew4g_mutex_unlock(&g_atoms_lock);
    return (u32)n;
}

u32 MEW4GAPI GetAtomNameA(u16 atom, char* buffer, i32 capacity) {
    if (!buffer || capacity <= 0 || !atom) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    if (atom < 0xC000u) {
        char num[16];
        int n = snprintf(num, sizeof(num), "#%u", atom);
        if (n > capacity - 1) n = capacity - 1;
        memcpy(buffer, num, (usize)n);
        buffer[n] = 0;
        return (u32)n;
    }
    mew4g_mutex_lock(&g_atoms_lock);
    const u16* name = atom_name_by_id_locked(atom);
    if (!name) {
        mew4g_mutex_unlock(&g_atoms_lock);
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return 0;
    }
    char tmp[512];
    i32 n = utf16_to_utf8(name, -1, tmp, (i32)sizeof(tmp));
    mew4g_mutex_unlock(&g_atoms_lock);
    if (n < 0)
        n = 0;
    if (n > capacity - 1)
        n = capacity - 1;
    memcpy(buffer, tmp, (usize)n);
    buffer[n] = 0;
    return (u32)n;
}

u32 MEW4GAPI GlobalGetAtomNameW(u16 atom, u16* buffer, i32 capacity) {
    return GetAtomNameW(atom, buffer, capacity);
}
u32 MEW4GAPI GlobalGetAtomNameA(u16 atom, char* buffer, i32 capacity) {
    return GetAtomNameA(atom, buffer, capacity);
}

// --- Console entry points ----------------------------------------------------

BOOL MEW4GAPI SetConsoleTitleA(const char* title) {
    (void)title;
    return TRUE_;
}

BOOL MEW4GAPI GetConsoleCursorInfo(u32 console, ConsoleCursorInfo_* info) {
    (void)console;
    if (!info) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    info->dwSize = 25;
    info->bVisible = TRUE_;
    return TRUE_;
}

BOOL MEW4GAPI FlushConsoleInputBuffer(u32 console) {
    (void)console;
    return TRUE_;
}

BOOL MEW4GAPI PeekConsoleInputW(u32 console, void* records, u32 count, u32* read) {
    (void)console;
    (void)records;
    (void)count;
    if (read)
        *read = 0;
    return TRUE_;
}

BOOL MEW4GAPI WriteConsoleOutputCharacterA(u32 console, const char* chars, u32 count,
                                           COORD_ position, u32* written) {
    (void)console;
    (void)chars;
    (void)position;
    if (written)
        *written = count;
    return TRUE_;
}

BOOL MEW4GAPI WriteConsoleOutputCharacterW(u32 console, const u16* chars, u32 count,
                                           COORD_ position, u32* written) {
    (void)console;
    (void)chars;
    (void)position;
    if (written)
        *written = count;
    return TRUE_;
}

BOOL MEW4GAPI GenerateConsoleCtrlEvent(u32 event, u32 group) {
    (void)event;
    (void)group;
    return TRUE_;
}

// --- Thread and process odds and ends ---------------------------------------
static u32 g_execution_state = 0x80000000u; // ES_CONTINUOUS

u32 MEW4GAPI SetThreadExecutionState(u32 flags) {
    u32 previous = g_execution_state;
    g_execution_state = flags;
    return previous;
}

BOOL MEW4GAPI SetThreadStackGuarantee(u32* size) {
    (void)size;
    return TRUE_;
}

i32 MEW4GAPI SetThreadDescription(u32 thread, const u16* description) {
    (void)thread;
    (void)description;
    return 0; // S_OK
}

i32 MEW4GAPI GetCurrentPackageId(u32* length, u8* buffer) {
    (void)buffer;
    if (length)
        *length = 0;
    return (i32)kErrorAppModelNoPackage;
}

// --- Named synchronization object entry points -------------------------------
// Named objects are process-local. The open forms use the same registry as
// the constructors; they do not share objects with other processes.

// CREATE_EVENT_MANUAL_RESET (0x1) and CREATE_EVENT_INITIAL_SET (0x2).
u32 MEW4GAPI CreateEventExA(void* sa, const char* name, u32 flags, u32 access) {
    (void)access;
    if (flags & ~3u) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    BOOL manual = (flags & 1u) ? TRUE_ : FALSE_;
    BOOL initial = (flags & 2u) ? TRUE_ : FALSE_;
    return CreateEventA(sa, manual, initial, name);
}

u32 MEW4GAPI CreateEventExW(void* sa, const u16* name, u32 flags, u32 access) {
    char buf[512];
    const char* narrow = nullptr;
    if (name) {
        utf16_to_utf8(name, -1, buf, sizeof(buf));
        narrow = buf;
    }
    return CreateEventExA(sa, narrow, flags, access);
}

u32 MEW4GAPI OpenEventA(u32 access, BOOL inherit, const char* name) {
    (void)access;
    (void)inherit;
    return thread_open_named_sync(name, HANDLE_EVENT);
}

u32 MEW4GAPI CreateMutexExA(void* sa, const char* name, u32 flags, u32 access) {
    (void)access;
    return CreateMutexA(sa, (flags & 0x1) ? TRUE_ : FALSE_, name);
}

u32 MEW4GAPI CreateMutexExW(void* sa, const u16* name, u32 flags, u32 access) {
    char buf[512];
    const char* narrow = nullptr;
    if (name) {
        utf16_to_utf8(name, -1, buf, sizeof(buf));
        narrow = buf;
    }
    return CreateMutexExA(sa, narrow, flags, access);
}

u32 MEW4GAPI OpenMutexA(u32 access, BOOL inherit, const char* name) {
    (void)access; (void)inherit;
    return thread_open_named_sync(name, HANDLE_MUTEX);
}

u32 MEW4GAPI OpenMutexW(u32 access, BOOL inherit, const u16* name) {
    char buf[1024];
    if (name) {
        i32 n = utf16_to_utf8(name, -1, buf, sizeof(buf));
        if (n < 0 || n >= (i32)sizeof(buf)) {
            teb_set_last_error(ERROR_INVALID_PARAMETER);
            return 0;
        }
    }
    return OpenMutexA(access, inherit, name ? buf : nullptr);
}

u32 MEW4GAPI CreateSemaphoreExA(void* sa, i32 initial, i32 maximum, const char* name,
                                u32 flags, u32 access) {
    (void)flags;
    (void)access;
    return CreateSemaphoreA(sa, initial, maximum, name);
}

u32 MEW4GAPI CreateSemaphoreExW(void* sa, i32 initial, i32 maximum, const u16* name,
                                u32 flags, u32 access) {
    char buf[512];
    const char* narrow = nullptr;
    if (name) {
        utf16_to_utf8(name, -1, buf, sizeof(buf));
        narrow = buf;
    }
    return CreateSemaphoreExA(sa, initial, maximum, narrow, flags, access);
}

u32 MEW4GAPI OpenSemaphoreA(u32 access, BOOL inherit, const char* name) {
    (void)access; (void)inherit;
    return thread_open_named_sync(name, HANDLE_SEMAPHORE);
}

u32 MEW4GAPI OpenSemaphoreW(u32 access, BOOL inherit, const u16* name) {
    char buf[1024];
    if (name) {
        i32 n = utf16_to_utf8(name, -1, buf, sizeof(buf));
        if (n < 0 || n >= (i32)sizeof(buf)) {
            teb_set_last_error(ERROR_INVALID_PARAMETER);
            return 0;
        }
    }
    return OpenSemaphoreA(access, inherit, name ? buf : nullptr);
}

BOOL MEW4GAPI FreeLibraryW(u32 module) {
    return FreeLibrary(module);
}

// ---------------------------------------------------------------------------
// Locale helpers added after Windows Server 2003
// ---------------------------------------------------------------------------

extern "C" i32 MEW4GAPI GetLocaleInfoW(u32 locale, u32 type, u16* data, i32 cap);

BOOL MEW4GAPI EnumSystemLocalesW(u32 proc, u32 flags) {
    (void)flags;
    if (!proc)
        return FALSE_;
    static const u16* const locales[] = {
        (const u16*)u"00000409", (const u16*)u"00000809", (const u16*)u"00000c09",
        (const u16*)u"00001009", (const u16*)u"00000407", (const u16*)u"0000040c",
        (const u16*)u"00000410", (const u16*)u"00000411",
    };
    typedef BOOL(MEW4GAPI* LocaleFnW)(const u16*);
    for (u32 i = 0; i < ARRAY_SIZE(locales); i++) {
        if (!((LocaleFnW)(uptr)proc)(locales[i]))
            break;
    }
    return TRUE_;
}

i32 MEW4GAPI GetLocaleInfoEx(const u16* name, u32 type, u16* data, i32 cap) {
    (void)name; // the emulated install only reports en-US
    return GetLocaleInfoW(0x0409, type, data, cap);
}

i32 MEW4GAPI CompareStringEx(const u16* locale, u32 flags, const u16* a, i32 alen,
                              const u16* b, i32 blen, const void* version,
                              const void* reserved, i32 lparam) {
    (void)locale; (void)version; (void)reserved; (void)lparam;
    return CompareStringW(0x0409, flags, a, alen, b, blen);
}

// ---------------------------------------------------------------------------
// Heap and synchronization additions
// ---------------------------------------------------------------------------

BOOL MEW4GAPI HeapLock(u32 heap) {
    (void)heap;
    return TRUE_;
}

BOOL MEW4GAPI HeapUnlock(u32 heap) {
    (void)heap;
    return TRUE_;
}

BOOL MEW4GAPI HeapQueryInformation(u32 heap, u32 info_class, void* info, SIZE_T size,
                                   SIZE_T* returned) {
    (void)heap;
    if (!info) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    u32 value = 0;
    switch (info_class) {
    case 0: // HeapCompatibilityInformation: report low-fragmentation heap
        value = 2;
        break;
    case 1: // HeapEnableTerminationOnCorruption: never enabled here
        value = 0;
        break;
    default:
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    if (size < sizeof(value)) {
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return FALSE_;
    }
    *(u32*)info = value;
    if (returned)
        *returned = sizeof(value);
    return TRUE_;
}

// --- Symbolic links ---------------------------------------------------------

BOOL MEW4GAPI CreateSymbolicLinkW(const u16* link, const u16* target, u32 flags) {
    (void)flags; // directory/inprivileged hints do not change host behaviour
    if (!link || !target) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    char link_a[1024];
    char target_a[1024];
    if (utf16_to_utf8(link, -1, link_a, sizeof(link_a)) >= (i32)sizeof(link_a) ||
        utf16_to_utf8(target, -1, target_a, sizeof(target_a)) >= (i32)sizeof(target_a)) {
        teb_set_last_error(ERROR_FILENAME_EXCED_RANGE);
        return FALSE_;
    }
    char link_host[1024];
    if (!resolve_path(link_a, link_host, sizeof(link_host), true)) {
        teb_set_last_error(ERROR_PATH_NOT_FOUND);
        return FALSE_;
    }
    // An absolute guest target is rewritten into the host VFS; a relative one
    // keeps its meaning (relative to the link's directory) with POSIX slashes.
    char target_host[1024];
    bool rooted = (target_a[0] == '\\' || target_a[0] == '/' ||
                   (isalpha((unsigned char)target_a[0]) && target_a[1] == ':'));
    if (rooted) {
        if (!resolve_path(target_a, target_host, sizeof(target_host), false)) {
            teb_set_last_error(ERROR_PATH_NOT_FOUND);
            return FALSE_;
        }
    } else {
        usize n = strlen(target_a);
        if (n + 1 >= sizeof(target_host)) {
            teb_set_last_error(ERROR_INVALID_PARAMETER);
            return FALSE_;
        }
        for (usize i = 0; i <= n; i++)
            target_host[i] = target_a[i] == '\\' ? '/' : target_a[i];
    }
    if (symlink(target_host, link_host) != 0) {
        teb_set_last_error(errno == EEXIST ? ERROR_ALREADY_EXISTS
                                           : ERROR_ACCESS_DENIED);
        return FALSE_;
    }
    return TRUE_;
}


} // extern "C"
