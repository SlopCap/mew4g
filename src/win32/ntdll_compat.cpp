#include "win32/ntdll_compat.h"
#include "win32/thread.h"
#include "win32/win32.h"
#include "core/log.h"
#include "core/strings.h"
#include "core/time.h"
#include "core/teb.h"
#include "core/handles.h"
#include "core/sync.h"
#include "core/fp_state.h"
#include "module/module.h"
#include "pe/loader.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

extern "C" void MEW4GAPI RtlUnwind(void* target_frame, void* target_ip,
                                 void* exception_record, void* return_value);
extern "C" void MEW4GAPI GetSystemInfo(SYSTEM_INFO* info);
extern "C" i32 MEW4GAPI MultiByteToWideChar(u32, u32, const char*, i32, u16*, i32);
extern "C" i32 MEW4GAPI WideCharToMultiByte(u32, u32, const u16*, i32, char*, i32, const char*, BOOL*);
extern "C" u32 MEW4GAPI GetFileType(u32 hFile);
extern "C" u32 MEW4GAPI GetModuleFileNameW(u32 hModule, u16* buf, u32 size);

#define CDECLAPI __attribute__((cdecl, force_align_arg_pointer))

extern "C" {

i32 CDECLAPI wine_dbg_header(const char* channel, const char* file, i32 line) {
    (void)channel; (void)file; (void)line;
    return -1;
}

i32 CDECLAPI wine_dbg_output(const char* str) {
    (void)str;
    return 0;
}

u32 CDECLAPI wine_dbg_get_channel_flags(const char* channel) {
    (void)channel;
    return 0;
}

char* CDECLAPI wine_dbg_strdup(const char* str) {
    return str ? strdup(str) : nullptr;
}

i32 CDECLAPI ntdll_vsnprintf(char* buf, u32 size, const char* fmt, void* ap) {
    if (!fmt)
        return -1;
    char stack_fmt[512];
    char* heap_fmt = nullptr;
    const char* use_fmt = fmt;
    if (strstr(fmt, "I64")) {
        usize len = strlen(fmt);
        char* out = (len + 1 <= sizeof(stack_fmt)) ? stack_fmt : (heap_fmt = (char*)malloc(len + 1));
        if (out) {
            usize j = 0;
            bool in_spec = false;
            for (usize i = 0; i < len; ++i) {
                char c = fmt[i];
                if (!in_spec) {
                    if (c == '%') {
                        if (fmt[i + 1] == '%') {
                            out[j++] = '%';
                            out[j++] = '%';
                            ++i;
                            continue;
                        }
                        in_spec = true;
                    }
                    out[j++] = c;
                } else {
                    if (c == 'I' && fmt[i + 1] == '6' && fmt[i + 2] == '4') {
                        out[j++] = 'l';
                        out[j++] = 'l';
                        i += 2;
                        continue;
                    }
                    out[j++] = c;
                    if ((c >= 'a' && c <= 'z' && c != 'h' && c != 'l' && c != 'j' && c != 'z' && c != 't') ||
                        (c >= 'A' && c <= 'Z' && c != 'L' && c != 'I') || c == '%') {
                        in_spec = false;
                    }
                }
            }
            out[j] = 0;
            use_fmt = out;
        }
    }
    va_list ap_copy;
    va_copy(ap_copy, (va_list)ap);
    int ret = vsnprintf(buf, size, use_fmt, (va_list)ap);
    if (ret >= 0 && buf && (u32)ret == size && size > 0) {
        // Windows ntdll!_vsnprintf writes all `size` bytes (unterminated) and
        // returns `size` on an exact fit.
        char* tmp = (char*)malloc(size + 1);
        if (tmp) {
            vsnprintf(tmp, size + 1, use_fmt, ap_copy);
            memcpy(buf, tmp, size);
            free(tmp);
        }
        va_end(ap_copy);
        free(heap_fmt);
        return ret;
    }
    va_end(ap_copy);
    free(heap_fmt);
    if (ret < 0)
        return -1;
    if (size == 0 && !buf)
        return ret;
    if ((u32)ret > size)
        return -1;
    return ret;
}

u32 MEW4GAPI LdrAddRefDll(u32 flags, u32 module) {
    constexpr u32 kLdrAddRefDllPin = 0x00000001u;
    Module* m = module_find_by_base(module);
    if (!m)
        return 0xC0000008u; // STATUS_INVALID_HANDLE
    module_addref(m);
    if (flags & kLdrAddRefDllPin)
        m->pinned = true;
    return 0;
}

u32 MEW4GAPI NtQuerySystemTime(FILETIME* ft) {
    if (ft) {
        u64 ns = time_epoch_ns();
        u64 ticks = ns / 100 + 116444736000000000ull;
        ft->dwLowDateTime = (u32)ticks;
        ft->dwHighDateTime = (u32)(ticks >> 32);
    }
    return 0;
}

u32 MEW4GAPI NtQueryInformationFile(u32 file, void* io_status, void* info, u32 len,
                                  u32 info_class) {
    (void)file; (void)io_status; (void)info; (void)len; (void)info_class;
    // Do not claim success while leaving the caller's information untouched.
    return 0xc0000002u; // STATUS_NOT_IMPLEMENTED
}

// ANSI/UNICODE_STRING as laid out in a 32-bit process.
struct NtAnsiString {
    u16 Length;
    u16 MaximumLength;
    char* Buffer;
};
struct NtUnicodeString {
    u16 Length;
    u16 MaximumLength;
    u16* Buffer;
};

constexpr u32 STATUS_SUCCESS_ = 0;
constexpr u32 STATUS_INVALID_INFO_CLASS_ = 0xc0000003u;
constexpr u32 STATUS_NOT_IMPLEMENTED_ = 0xc0000002u;
constexpr u32 STATUS_BUFFER_TOO_SMALL_ = 0xc0000023u;
constexpr u32 STATUS_BUFFER_OVERFLOW_ = 0x80000005u;
constexpr u32 STATUS_INFO_LENGTH_MISMATCH_ = 0xc0000004u;
constexpr u32 STATUS_INVALID_PARAMETER_ = 0xc000000du;

void MEW4GAPI RtlInitAnsiString(NtAnsiString* str, const char* src) {
    if (!str)
        return;
    str->Buffer = (char*)src;
    if (src) {
        usize n = strlen(src);
        if (n > 0xfffeu) n = 0xfffeu;
        str->Length = (u16)n;
        str->MaximumLength = (u16)(n + 1);
    } else {
        str->Length = 0;
        str->MaximumLength = 0;
    }
}

void MEW4GAPI RtlFreeAnsiString(NtAnsiString* str) {
    if (str && str->Buffer)
        free(str->Buffer);
    if (str) {
        str->Buffer = nullptr;
        str->Length = str->MaximumLength = 0;
    }
}

void MEW4GAPI RtlInitUnicodeString(NtUnicodeString* str, const u16* src) {
    if (!str)
        return;
    str->Buffer = (u16*)src;
    if (src) {
        usize n = 0;
        while (src[n] && n < 0x7ffeu)
            n++;
        str->Length = (u16)(n * 2);
        str->MaximumLength = (u16)(n * 2 + 2);
    } else {
        str->Length = 0;
        str->MaximumLength = 0;
    }
}

void MEW4GAPI RtlFreeUnicodeString(NtUnicodeString* str) {
    if (str && str->Buffer)
        free(str->Buffer);
    if (str) {
        str->Buffer = nullptr;
        str->Length = str->MaximumLength = 0;
    }
}

u32 MEW4GAPI RtlUnicodeStringToAnsiString(NtAnsiString* dst, const NtUnicodeString* src,
                                         u8 alloc) {
    if (!dst || !src || (src->Length && !src->Buffer) || (src->Length & 1))
        return STATUS_INVALID_PARAMETER_;
    i32 units = src->Length / 2;
    i32 n = units ? WideCharToMultiByte(0, 0, src->Buffer, units, nullptr, 0, nullptr, nullptr) : 0;
    if (units && !n) return STATUS_INVALID_PARAMETER_;
    if ((u32)n + 1 > 0xffffu) return 0xc00000f0u; // STATUS_INVALID_PARAMETER_2
    if (alloc) {
        dst->Buffer = (char*)malloc((usize)n + 1);
        if (!dst->Buffer) return 0xc0000017u;
        dst->MaximumLength = (u16)(n + 1);
    } else if (!dst->Buffer || dst->MaximumLength < (u32)n + 1) {
        // Windows copies the prefix that fits and reports its length on
        // overflow instead of leaving the destination untouched.
        dst->Length = 0;
        if (dst->Buffer && dst->MaximumLength > 1) {
            i32 cap = (i32)dst->MaximumLength - 1;
            i32 got = 0;
            // WideCharToMultiByte fails instead of truncating, so shorten the
            // source until the converted prefix fits the destination.
            for (i32 fit = units; fit > 0 && got <= 0; --fit)
                got = WideCharToMultiByte(0, 0, src->Buffer, fit, dst->Buffer, cap,
                                          nullptr, nullptr);
            if (got > 0) {
                dst->Length = (u16)got;
                dst->Buffer[got] = 0;
            } else {
                dst->Buffer[0] = 0;
            }
        }
        return STATUS_BUFFER_OVERFLOW_;
    }
    dst->Length = (u16)n;
    if (n) WideCharToMultiByte(0, 0, src->Buffer, units, dst->Buffer, n, nullptr, nullptr);
    dst->Buffer[n] = 0;
    return STATUS_SUCCESS_;
}

u32 MEW4GAPI RtlAnsiStringToUnicodeString(NtUnicodeString* dst, const NtAnsiString* src,
                                         u8 alloc) {
    if (!dst || !src || (src->Length && !src->Buffer)) return STATUS_INVALID_PARAMETER_;
    i32 n = src->Length ? MultiByteToWideChar(0, 0, src->Buffer, src->Length, nullptr, 0) : 0;
    if (src->Length && !n) return STATUS_INVALID_PARAMETER_;
    u32 bytes = ((u32)n + 1) * 2;
    if (bytes > 0xffffu) return 0xc00000f0u;
    if (alloc) {
        dst->Buffer = (u16*)malloc(bytes);
        if (!dst->Buffer) return 0xc0000017u;
        dst->MaximumLength = (u16)bytes;
    } else if (!dst->Buffer || dst->MaximumLength < bytes) {
        dst->Length = 0;
        if (dst->Buffer && dst->MaximumLength > 2) {
            i32 cap = (i32)(dst->MaximumLength / 2) - 1;
            i32 got = 0;
            for (i32 fit = (i32)src->Length; fit > 0 && got <= 0; --fit)
                got = MultiByteToWideChar(0, 0, src->Buffer, fit, dst->Buffer, cap);
            if (got > 0) {
                dst->Length = (u16)(got * 2);
                dst->Buffer[got] = 0;
            } else {
                dst->Buffer[0] = 0;
            }
        }
        return STATUS_BUFFER_OVERFLOW_;
    }
    dst->Length = (u16)(n * 2);
    if (n) MultiByteToWideChar(0, 0, src->Buffer, src->Length, dst->Buffer, n);
    dst->Buffer[n] = 0;
    return STATUS_SUCCESS_;
}

static thread_local u32 g_ldr_lock_depth;

u32 MEW4GAPI LdrLockLoaderLock(u32 flags, u32* disposition, u32* cookie) {
    (void)flags;
    loader_api_lock();
    g_ldr_lock_depth++;
    if (disposition)
        *disposition = 1; // LDR_LOCK_LOADER_LOCK_DISPOSITION_LOCK_ACQUIRED
    if (cookie)
        *cookie = 1;
    return STATUS_SUCCESS_;
}

u32 MEW4GAPI LdrUnlockLoaderLock(u32 flags, u32 cookie) {
    (void)flags;
    (void)cookie;
    if (g_ldr_lock_depth) {
        g_ldr_lock_depth--;
        loader_api_unlock();
    }
    return STATUS_SUCCESS_;
}

u16 MEW4GAPI RtlCaptureStackBackTrace(u32 frames_to_skip, u32 frames_to_capture,
                                      void** back_trace, u32* back_trace_hash) {
    if (back_trace_hash)
        *back_trace_hash = 0;
    if (!back_trace || !frames_to_capture)
        return 0;
    u16 captured = 0;
    u32 hash = 0;
    // Walk the frame chain explicitly: __builtin_return_address needs a
    // constant depth, and the skip count is a runtime value.
    u32* ebp = (u32*)__builtin_frame_address(0);
    u64 limit = (u64)frames_to_skip + (u64)frames_to_capture;
    if (limit > 64)
        limit = 64;
    u32 depth = 0;
    while (ebp && depth < limit) {
        if (!is_guest_range(ebp, 8))
            break;
        u32 next = ebp[0];
        u32 ret = ebp[1];
        if (depth >= frames_to_skip && ret && captured < frames_to_capture) {
            back_trace[captured++] = (void*)(uptr)ret;
            hash += ret;
        }
        if (next <= (u32)(uptr)ebp)
            break;
        ebp = (u32*)(uptr)next;
        depth++;
    }
    if (back_trace_hash)
        *back_trace_hash = hash;
    return captured;
}

u32 MEW4GAPI NtQueryInformationProcess(u32 process, u32 info_class, void* info, u32 length,
                                    u32* returned) {
    if (returned)
        *returned = 0;
    if (!handle_is_current_process(process)) return 0xc0000008u; // STATUS_INVALID_HANDLE
    switch (info_class) {
    case 0: { // ProcessBasicInformation
        if (returned) *returned = 24;
        if (!info || length != 24)
            return STATUS_INFO_LENGTH_MISMATCH_;
        u32* out = (u32*)info;
        out[0] = 0;               // ExitStatus
        SYSTEM_INFO si = {};
        GetSystemInfo(&si);
        out[1] = (u32)(uptr)teb_peb();
        out[2] = si.dwActiveProcessorMask;
        out[3] = 8;               // BasePriority
        out[4] = 1;               // guest process ID
        out[5] = 0;               // InheritedFromUniqueProcessId
        if (returned)
            *returned = 24;
        return STATUS_SUCCESS_;
    }
    case 7: // ProcessDebugPort
        if (returned) *returned = 4;
        if (!info || length != 4) return STATUS_INFO_LENGTH_MISMATCH_;
        *(u32*)info = 0;
        return STATUS_SUCCESS_;
    case 26: // ProcessWow64Information
        if (returned) *returned = 4;
        if (!info || length != 4)
            return STATUS_INFO_LENGTH_MISMATCH_;
        *(u32*)info = 0;
        if (returned)
            *returned = 4;
        return STATUS_SUCCESS_;
    case 30: // ProcessDebugObjectHandle
        if (returned) *returned = 4;
        if (!info || length != 4) return STATUS_INFO_LENGTH_MISMATCH_;
        *(u32*)info = 0;
        return 0xc0000353u; // STATUS_PORT_NOT_SET
    default:
        return STATUS_INVALID_INFO_CLASS_;
    }
}

u32 MEW4GAPI NtQuerySystemInformation(u32 info_class, void* info, u32 length, u32* returned) {
    if (returned)
        *returned = 0;
    switch (info_class) {
    case 0: { // SYSTEM_BASIC_INFORMATION, x86
        constexpr u32 size = 44;
        if (returned) *returned = size;
        if (!info || length != size) return STATUS_INFO_LENGTH_MISMATCH_;
        SYSTEM_INFO si = {};
        GetSystemInfo(&si);
        u32* out = (u32*)info;
        memset(info, 0, size);
        out[1] = 156250; // timer resolution in 100 ns units
        out[2] = si.dwPageSize;
        out[3] = 0x200000; // nominal physical pages
        out[5] = out[3] - 1;
        out[6] = si.dwAllocationGranularity;
        out[7] = (u32)(uptr)si.lpMinimumApplicationAddress;
        out[8] = (u32)(uptr)si.lpMaximumApplicationAddress;
        out[9] = si.dwActiveProcessorMask;
        ((u8*)info)[40] = (u8)si.dwNumberOfProcessors;
        return STATUS_SUCCESS_;
    }
    default:
        return STATUS_INVALID_INFO_CLASS_;
    }
}

struct RtlBitmap32 { u32 size; u32* buffer; };

static bool bitmap_valid(const RtlBitmap32* bitmap, u32 start, u32 len) {
    return bitmap && (bitmap->buffer || !len) && start <= bitmap->size && len <= bitmap->size - start;
}

BOOL MEW4GAPI RtlAreBitsClear(const void* bitmap, u32 start, u32 len) {
    const RtlBitmap32* b = (const RtlBitmap32*)bitmap;
    if (!len || !bitmap_valid(b, start, len)) return FALSE_;
    for (u32 i = 0; i < len; ++i)
        if (b->buffer[(start + i) / 32] & (1u << ((start + i) % 32))) return FALSE_;
    return TRUE_;
}

BOOL MEW4GAPI RtlAreBitsSet(const void* bitmap, u32 start, u32 len) {
    const RtlBitmap32* b = (const RtlBitmap32*)bitmap;
    if (!len || !bitmap_valid(b, start, len)) return FALSE_;
    for (u32 i = 0; i < len; ++i)
        if (!(b->buffer[(start + i) / 32] & (1u << ((start + i) % 32)))) return FALSE_;
    return TRUE_;
}

void MEW4GAPI RtlInitializeBitMap(void* bitmap, void* buffer, u32 size) {
    if (!bitmap) return;
    RtlBitmap32* b = (RtlBitmap32*)bitmap;
    b->size = size;
    b->buffer = (u32*)buffer;
}

void MEW4GAPI RtlSetBits(void* bitmap, u32 start, u32 len) {
    RtlBitmap32* b = (RtlBitmap32*)bitmap;
    if (!bitmap_valid(b, start, len)) return;
    for (u32 i = 0; i < len; ++i)
        b->buffer[(start + i) / 32] |= 1u << ((start + i) % 32);
}

BOOL MEW4GAPI RtlTimeToSecondsSince1970(const FILETIME* ft, u32* seconds) {
    if (!ft || !seconds)
        return FALSE_;
    u64 ticks = ((u64)ft->dwHighDateTime << 32) | ft->dwLowDateTime;
    i64 s = (i64)(ticks / 10000000ull) - 11644473600ll;
    if (s < 0 || (u64)s > 0xffffffffu)
        return FALSE_;
    *seconds = (u32)s;
    return TRUE_;
}

// The VC2010+ CRT (and msvcrt.dll from Vista on) query the NT version during
// its DllMain. An unimplemented stub leaves the pointers untouched and the
// CRT aborts its initialisation.
//
// This deliberately reports Windows 7 rather than the Windows 10 version that
// GetVersionExW returns: the Windows 7-era msvcrt.dll shipped with several
// games (a Wine builtin, subsystem 6.1) compares these numbers exactly and
// returns FALSE from its DllMain for anything else, which makes the loader
// discard it and every import of the CRT fail. Newer CRTs accept these
// Vista-or-later numbers as well.
void MEW4GAPI RtlGetNtVersionNumbers(u32* major, u32* minor, u32* build) {
    if (major)
        *major = 6;
    if (minor)
        *minor = 1;
    if (build)
        *build = 0xf0000000u | 7601u; // retail build marker
}

u32 MEW4GAPI DelayLoadFailureHook(u32 dll, u32 proc) {
    (void)dll; (void)proc;
    return 0;
}

u32 MEW4GAPI ResolveDelayLoadedAPI(void* parent, void* desc, void* failure,
                                   void* system_failure, void* thunk, u32 flags) {
    (void)parent; (void)desc; (void)failure; (void)system_failure; (void)thunk; (void)flags;
    return 0;
}

BOOL MEW4GAPI VerifyConsoleIoHandle(u32 handle) {
    if (!handle || handle == kInvalidHandleValue)
        return FALSE_;
    if ((i32)handle == -10 || (i32)handle == -11 || (i32)handle == -12)
        return TRUE_;
    u32 saved = teb_get_last_error();
    u32 type = GetFileType(handle);
    teb_set_last_error(saved);
    return type == 2 ? TRUE_ : FALSE_; // FILE_TYPE_CHAR
}

struct LdrUnicodeString_ {
    u16 Length;
    u16 MaximumLength;
    u16* Buffer;
};

struct LdrDllNotificationData_ {
    u32 Flags;
    const LdrUnicodeString_* FullDllName;
    const LdrUnicodeString_* BaseDllName;
    void* DllBase;
    u32 SizeOfImage;
};

typedef void (MEW4GAPI *LdrDllNotificationFn)(u32 reason,
                                             const LdrDllNotificationData_* data,
                                             void* context);

struct DllNotifyEntry_ {
    LdrDllNotificationFn fn;
    void* context;
    DllNotifyEntry_* next;
};

static mew4g_mutex_t g_dll_notify_lock = MEW4G_MUTEX_INITIALIZER;
static DllNotifyEntry_* g_dll_notify_head = nullptr;

i32 MEW4GAPI LdrRegisterDllNotification(u32 flags, LdrDllNotificationFn fn,
                                        void* context, void** cookie) {
    if (flags != 0 || !fn || !cookie)
        return (i32)0xC000000Du; // STATUS_INVALID_PARAMETER
    DllNotifyEntry_* e = (DllNotifyEntry_*)malloc(sizeof(*e));
    if (!e)
        return (i32)0xC0000017u; // STATUS_NO_MEMORY
    e->fn = fn;
    e->context = context;
    mew4g_mutex_lock(&g_dll_notify_lock);
    e->next = g_dll_notify_head;
    g_dll_notify_head = e;
    mew4g_mutex_unlock(&g_dll_notify_lock);
    *cookie = e;
    return 0; // STATUS_SUCCESS
}

i32 MEW4GAPI LdrUnregisterDllNotification(void* cookie) {
    if (!cookie)
        return (i32)0xC000000Du; // STATUS_INVALID_PARAMETER
    mew4g_mutex_lock(&g_dll_notify_lock);
    DllNotifyEntry_** p = &g_dll_notify_head;
    while (*p) {
        if (*p == cookie) {
            DllNotifyEntry_* found = *p;
            *p = found->next;
            mew4g_mutex_unlock(&g_dll_notify_lock);
            free(found);
            return 0;
        }
        p = &(*p)->next;
    }
    mew4g_mutex_unlock(&g_dll_notify_lock);
    return (i32)0xC0000225u; // STATUS_NOT_FOUND
}

void MEW4GAPI LdrSetDllManifestProber(void* prober, void* create_actctx,
                                      void* release_actctx) {
    (void)prober;
    (void)create_actctx;
    (void)release_actctx;
}

} // extern "C"

void ntdll_notify_dll_load(const Module* m, bool loaded) {
    if (!m)
        return;
    LdrDllNotificationFn fns[64];
    void* ctxs[64];
    u32 count = 0;
    mew4g_mutex_lock(&g_dll_notify_lock);
    for (DllNotifyEntry_* e = g_dll_notify_head; e && count < 64; e = e->next) {
        fns[count] = e->fn;
        ctxs[count] = e->context;
        count++;
    }
    mew4g_mutex_unlock(&g_dll_notify_lock);
    if (!count)
        return;

    u16 full_buf[512];
    u32 full_len = GetModuleFileNameW(m->base, full_buf, ARRAY_SIZE(full_buf));
    if (full_len >= ARRAY_SIZE(full_buf))
        full_len = ARRAY_SIZE(full_buf) - 1;
    full_buf[full_len] = 0;

    u16* base_ptr = full_buf;
    for (u32 i = 0; i < full_len; i++) {
        if (full_buf[i] == '\\' || full_buf[i] == '/')
            base_ptr = &full_buf[i + 1];
    }
    u32 base_len = (u32)(full_buf + full_len - base_ptr);

    LdrUnicodeString_ full_us = {
        (u16)(full_len * 2), (u16)((full_len + 1) * 2), full_buf
    };
    LdrUnicodeString_ base_us = {
        (u16)(base_len * 2), (u16)((base_len + 1) * 2), base_ptr
    };
    LdrDllNotificationData_ data = {
        0, &full_us, &base_us, (void*)(uptr)m->base, m->size
    };
    u32 reason = loaded ? 1u : 2u;
    for (u32 i = 0; i < count; i++) {
        GuestCallFp fp;
        fns[i](reason, &data, ctxs[i]);
    }
}

void ntdll_compat_init(void) {
    Module* ntdll = module_find("ntdll.dll");
    Module* kernel = module_find("kernel32.dll");
    if (ntdll) {
        module_add_export(ntdll, "RtlUnwind", (void*)(uptr)&RtlUnwind);
        module_add_export(ntdll, "__wine_dbg_header", (void*)(uptr)&wine_dbg_header);
        module_add_export(ntdll, "__wine_dbg_output", (void*)(uptr)&wine_dbg_output);
        module_add_export(ntdll, "__wine_dbg_get_channel_flags",
                          (void*)(uptr)&wine_dbg_get_channel_flags);
        module_add_export(ntdll, "__wine_dbg_strdup", (void*)(uptr)&wine_dbg_strdup);
        module_add_export(ntdll, "_vsnprintf", (void*)(uptr)&ntdll_vsnprintf);
        module_add_export(ntdll, "LdrAddRefDll", (void*)(uptr)&LdrAddRefDll);
        module_add_export(ntdll, "NtQuerySystemTime", (void*)(uptr)&NtQuerySystemTime);
        module_add_export(ntdll, "NtQueryInformationFile",
                          (void*)(uptr)&NtQueryInformationFile);
        module_add_export(ntdll, "NtQueryInformationThread",
                          (void*)(uptr)&NtQueryInformationThread);
        module_add_export(ntdll, "RtlAreBitsClear", (void*)(uptr)&RtlAreBitsClear);
        module_add_export(ntdll, "RtlAreBitsSet", (void*)(uptr)&RtlAreBitsSet);
        module_add_export(ntdll, "RtlInitializeBitMap",
                          (void*)(uptr)&RtlInitializeBitMap);
        module_add_export(ntdll, "RtlSetBits", (void*)(uptr)&RtlSetBits);
        module_add_export(ntdll, "RtlTimeToSecondsSince1970",
                          (void*)(uptr)&RtlTimeToSecondsSince1970);
        module_add_export(ntdll, "NtQueryInformationProcess",
                          (void*)(uptr)&NtQueryInformationProcess);
        module_add_export(ntdll, "NtQuerySystemInformation",
                          (void*)(uptr)&NtQuerySystemInformation);
        module_add_export(ntdll, "RtlCaptureStackBackTrace",
                          (void*)(uptr)&RtlCaptureStackBackTrace);
        module_add_export(ntdll, "RtlInitAnsiString", (void*)(uptr)&RtlInitAnsiString);
        module_add_export(ntdll, "RtlFreeAnsiString", (void*)(uptr)&RtlFreeAnsiString);
        module_add_export(ntdll, "RtlInitUnicodeString", (void*)(uptr)&RtlInitUnicodeString);
        module_add_export(ntdll, "RtlFreeUnicodeString", (void*)(uptr)&RtlFreeUnicodeString);
        module_add_export(ntdll, "RtlUnicodeStringToAnsiString",
                          (void*)(uptr)&RtlUnicodeStringToAnsiString);
        module_add_export(ntdll, "RtlAnsiStringToUnicodeString",
                          (void*)(uptr)&RtlAnsiStringToUnicodeString);
        module_add_export(ntdll, "LdrLockLoaderLock", (void*)(uptr)&LdrLockLoaderLock);
        module_add_export(ntdll, "LdrUnlockLoaderLock", (void*)(uptr)&LdrUnlockLoaderLock);
        module_add_export(ntdll, "LdrRegisterDllNotification",
                          (void*)(uptr)&LdrRegisterDllNotification);
        module_add_export(ntdll, "LdrUnregisterDllNotification",
                          (void*)(uptr)&LdrUnregisterDllNotification);
        module_add_export(ntdll, "LdrSetDllManifestProber",
                          (void*)(uptr)&LdrSetDllManifestProber);
        module_add_export(ntdll, "RtlGetNtVersionNumbers",
                          (void*)(uptr)&RtlGetNtVersionNumbers);
    }
    if (kernel) {
        module_add_export(kernel, "DelayLoadFailureHook",
                          (void*)(uptr)&DelayLoadFailureHook);
        module_add_export(kernel, "ResolveDelayLoadedAPI",
                          (void*)(uptr)&ResolveDelayLoadedAPI);
        module_add_export(kernel, "VerifyConsoleIoHandle",
                          (void*)(uptr)&VerifyConsoleIoHandle);
    }
    LOG_DEBUG("ntdll: installed compatibility stubs");
}
