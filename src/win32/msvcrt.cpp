#include "config.h"
#include "core/common.h"
#include "module/module.h"
#include "pe/pe_path.h"
#include "win32/guest_env.h"
#include "win32/win32.h"

#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <wctype.h>
#include <ctype.h>
#include <time.h>
#include <locale.h>
#include <errno.h>
#include <sys/stat.h>
#include <unistd.h>

#include "core/log.h"
#include "core/fp_state.h"
#include "win32/crt_extras.h"
#include "core/heap.h"
#include "core/strings.h"
#include "core/sync.h"
#include "core/teb.h"
#include "vfs/vfs.h"

extern "C" void MEW4GAPI RtlUnwind(void*, void*, void*, void*);
extern "C" i32 MEW4GCDECL msvcrt_setjmp3_asm(void*, i32, ...);
extern "C" void MEW4GCDECL msvcrt_longjmp_asm(void*, i32);

struct CrtJumpBuffer {
    u32 ebp, ebx, edi, esi, esp, eip, registration, trylevel;
    u32 cookie, unwind, data[6];
};
extern "C" MEW4GALIGN i32 msvcrt_setjmp3_init(CrtJumpBuffer* b, i32 count, const u32* args) {
    TEB* teb = teb_current();
    b->registration = teb ? teb->exception_list : 0xffffffffu;
    b->trylevel = 0xfffffffeu;
    b->cookie = 0x56433230u;
    b->unwind = 0;
    memset(b->data, 0, sizeof(b->data));
    if (b->registration != 0xffffffffu) {
        if (count > 0) b->unwind = args[0];
        if (count > 1) b->trylevel = args[1];
        else if (is_guest_range((void*)(uptr)b->registration, 16))
            b->trylevel = *(u32*)(uptr)(b->registration + 12);
        for (i32 i = 0; i < 6 && i + 2 < count; ++i) b->data[i] = args[i + 2];
    }
    return 0;
}
extern "C" MEW4GALIGN void msvcrt_longjmp_unwind(CrtJumpBuffer* b) {
    TEB* teb = teb_current();
    if (teb && teb->exception_list != b->registration)
        RtlUnwind((void*)(uptr)b->registration, nullptr, nullptr, nullptr);
    if (b->registration != 0xffffffffu && b->cookie == 0x56433230u && b->unwind) {
        GuestCallFp fp;
        ((void (MEW4GAPI*)(CrtJumpBuffer*))(uptr)b->unwind)(b);
    }
}

extern "C" u32 MEW4GAPI GetProcessHeap(void);
extern "C" void* MEW4GAPI HeapAlloc(u32 heap, u32 flags, u32 size);
extern "C" BOOL MEW4GAPI HeapFree(u32 heap, u32 flags, void* mem);
extern "C" void* MEW4GAPI HeapReAlloc(u32 heap, u32 flags, void* mem, u32 size);
extern "C" u32 MEW4GAPI GetStdHandle(u32 which);
extern "C" u32 MEW4GAPI GetFileType(u32 handle);
extern "C" u32 MEW4GAPI CreateFileW(const u16* name, u32 access, u32 share, void* sa,
                                   u32 creation, u32 flags, u32 templ);
extern "C" BOOL MEW4GAPI CloseHandle(u32 handle);
extern "C" BOOL MEW4GAPI ReadFile(u32 hFile, void* buffer, u32 bytes, u32* read,
                                  void* overlapped);
extern "C" BOOL MEW4GAPI WriteFile(u32 hFile, const void* buffer, u32 bytes,
                                   u32* written, void* overlapped);
extern "C" BOOL MEW4GAPI SetFilePointerEx(u32 hFile, i64 dist, i64* newpos, u32 method);
extern "C" BOOL MEW4GAPI SetEndOfFile(u32 hFile);
extern "C" u32 MEW4GAPI GetFullPathNameW(const u16* name, u32 buf_len, u16* buf, u16** file_part);

// Exported as __iob_func (VC2005+ stdio macros use it to reach _iob).
u8* MEW4GCDECL msvcrt_iob_func(void);

namespace {

static __thread i32 g_crt_errno;
static void crt_set_win_error(u32 error) {
    switch (error) {
    case 2: case 3: g_crt_errno = ENOENT; break;
    case 5: case 32: g_crt_errno = EACCES; break;
    case 6: g_crt_errno = EBADF; break;
    case 8: case 14: g_crt_errno = ENOMEM; break;
    case 80: case 183: g_crt_errno = EEXIST; break;
    case 112: g_crt_errno = ENOSPC; break;
    default: g_crt_errno = EINVAL; break;
    }
}

u32 MEW4GCDECL _getdrives(void) {
    return 1u << 2; // C:
}

void* MEW4GCDECL msvcrt_malloc(u32 size) {
    return HeapAlloc(GetProcessHeap(), 0, size ? size : 1);
}

void MEW4GCDECL msvcrt_free(void* ptr) {
    HeapFree(GetProcessHeap(), 0, ptr);
}

// operator new[]/delete[] live in the CRT heap, like malloc/free.
void* MEW4GCDECL msvcrt_new_array(u32 size) {
    return HeapAlloc(GetProcessHeap(), 0, size ? size : 1);
}

void MEW4GCDECL msvcrt_delete_array(void* ptr) {
    HeapFree(GetProcessHeap(), 0, ptr);
}

void* MEW4GCDECL msvcrt_realloc(void* ptr, u32 size) {
    if (!ptr)
        return msvcrt_malloc(size);
    // C89/C99 realloc(p, 0) frees the block and returns NULL.
    if (!size) {
        HeapFree(GetProcessHeap(), 0, ptr);
        return nullptr;
    }
    return HeapReAlloc(GetProcessHeap(), 0, ptr, size);
}

void* MEW4GCDECL msvcrt_calloc(u32 count, u32 size) {
    // calloc() must fail cleanly instead of wrapping when a caller (zlib and
    // libpng both do this) multiplies user-controlled counts.
    if (size && count > 0xffffffffu / size)
        return nullptr;
    u32 total = count * size;
    return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, total ? total : 1);
}

void* MEW4GCDECL msvcrt_aligned_malloc(u32 size, u32 alignment) {
    return heap_aligned_alloc(alignment, size ? size : 1);
}

void MEW4GCDECL msvcrt_aligned_free(void* ptr) {
    heap_aligned_free(ptr);
}

void* MEW4GCDECL msvcrt_aligned_realloc(void* ptr, u32 size, u32 alignment) {
    if (!ptr)
        return msvcrt_aligned_malloc(size, alignment);
    if (!size) {
        msvcrt_aligned_free(ptr);
        return nullptr;
    }
    // The block keeps the alignment it was created with, like the CRT.
    return heap_aligned_realloc(alignment, ptr, size);
}

u32 MEW4GCDECL msvcrt_aligned_msize(void* ptr, u32 alignment, u32 offset) {
    (void)alignment;
    (void)offset;
    return (u32)heap_aligned_size(ptr);
}

void* MEW4GCDECL msvcrt_memcpy(void* dst, const void* src, u32 size) {
    return memcpy(dst, src, size);
}

void* MEW4GCDECL msvcrt_memmove(void* dst, const void* src, u32 size) {
    return memmove(dst, src, size);
}

void* MEW4GCDECL msvcrt_memset(void* dst, i32 value, u32 size) {
    return memset(dst, value, size);
}

i32 MEW4GCDECL msvcrt_memcmp(const void* a, const void* b, u32 size) {
    return memcmp(a, b, size);
}

void MEW4GCDECL msvcrt_qsort(void* base, u32 count, u32 size,
                         int (MEW4GCDECL* compare)(const void*, const void*)) {
    qsort(base, count, size, (int (*)(const void*, const void*))compare);
}

i32 MEW4GCDECL msvcrt_tolower(i32 ch) {
    return tolower(ch);
}

i32 MEW4GCDECL msvcrt_toupper(i32 ch) {
    return toupper(ch);
}

i32 MEW4GCDECL msvcrt_stricmp(const char* a, const char* b) {
    while (*a && *b) {
        i32 ca = tolower((unsigned char)*a);
        i32 cb = tolower((unsigned char)*b);
        if (ca != cb)
            return ca - cb;
        a++;
        b++;
    }
    return tolower((unsigned char)*a) - tolower((unsigned char)*b);
}

i32 MEW4GCDECL msvcrt_iswspace(u32 ch) { return iswspace(ch) != 0; }
i32 MEW4GCDECL msvcrt_iswalpha(u32 ch) { return iswalpha(ch) != 0; }
i32 MEW4GCDECL msvcrt_iswdigit(u32 ch) { return iswdigit(ch) != 0; }
i32 MEW4GCDECL msvcrt_iswpunct(u32 ch) { return iswpunct(ch) != 0; }

i32 MEW4GCDECL msvcrt_isnan(double value) { return isnan(value) != 0; }
i32 MEW4GCDECL msvcrt_finite(double value) { return isfinite(value) != 0; }
double MEW4GCDECL msvcrt_floor(double value) { HostFpCwGuard fp; return floor(value); }
// The _CI* entry points use the MSVC inline floating-point ABI (argument in
// x87 st(0), result in st(0)). Their stubs live in msvcrt_ci.S and call these
// ordinary cdecl helpers.
extern "C" {
__attribute__((used, noinline)) MEW4GALIGN double msvcrt_ci_atan(double v) { HostFpCwGuard fp; return atan(v); }
__attribute__((used, noinline)) MEW4GALIGN double msvcrt_ci_cos(double v) { HostFpCwGuard fp; return cos(v); }
__attribute__((used, noinline)) MEW4GALIGN double msvcrt_ci_asin(double v) { HostFpCwGuard fp; return asin(v); }
__attribute__((used, noinline)) MEW4GALIGN double msvcrt_ci_sin(double v) { HostFpCwGuard fp; return sin(v); }
__attribute__((used, noinline)) MEW4GALIGN double msvcrt_ci_atan2(double y, double x) { HostFpCwGuard fp; return atan2(y, x); }
__attribute__((used, noinline)) MEW4GALIGN double msvcrt_ci_acos(double v) { HostFpCwGuard fp; return acos(v); }
__attribute__((used, noinline)) MEW4GALIGN double msvcrt_ci_sqrt(double v) { HostFpCwGuard fp; return sqrt(v); }
__attribute__((used, noinline)) MEW4GALIGN double msvcrt_ci_cosh(double v) { HostFpCwGuard fp; return cosh(v); }
__attribute__((used, noinline)) MEW4GALIGN double msvcrt_ci_exp(double v) { HostFpCwGuard fp; return exp(v); }
__attribute__((used, noinline)) MEW4GALIGN double msvcrt_ci_sinh(double v) { HostFpCwGuard fp; return sinh(v); }
__attribute__((used, noinline)) MEW4GALIGN double msvcrt_ci_tan(double v) { HostFpCwGuard fp; return tan(v); }
__attribute__((used, noinline)) MEW4GALIGN double msvcrt_ci_tanh(double v) { HostFpCwGuard fp; return tanh(v); }
__attribute__((used, noinline)) MEW4GALIGN double msvcrt_ci_log(double v) { HostFpCwGuard fp; return log(v); }
__attribute__((used, noinline)) MEW4GALIGN double msvcrt_ci_fmod(double a, double b) { HostFpCwGuard fp; return fmod(a, b); }
__attribute__((used, noinline)) MEW4GALIGN double msvcrt_ci_pow(double a, double b) { HostFpCwGuard fp; return pow(a, b); }

void msvcrt_CIatan();
void msvcrt_CIcos();
void msvcrt_CIasin();
void msvcrt_CIsin();
void msvcrt_CIatan2();
void msvcrt_CIacos();
void msvcrt_CIsqrt();
void msvcrt_CIcosh();
void msvcrt_CIexp();
void msvcrt_CIsinh();
void msvcrt_CItan();
void msvcrt_CItanh();
void msvcrt_CIlog();
void msvcrt_CIfmod();
void msvcrt_CIpow();
}

// MSVCRT's public stdio table. Native CRT DLLs (d3dx9, the VC2010 runtime)
// import `_iob` directly, so it must exist as writable data at a guest-visible
// address. Each FILE entry is 32 bytes on the classic msvcrt ABI. The table is
// empty; it only has to be a valid range.
u8 g_msvcrt_iob[20 * 32];

// msvcrt's per-handle ioinfo tables, referenced by inlined CRT code. Nothing
// reads them here, but the symbols must resolve to writable memory.
u32 g_msvcrt_pioinfo[64];
u8 g_msvcrt_badioinfo[64];

// Narrow and wide printf share one MSVC-format engine in crt_extras.cpp: it
// converts %ls/%S/%lc (UTF-16) to UTF-8 for the host, honours width/precision
// for every conversion, and translates %I64/%I32. Host vsnprintf/vswprintf
// cannot take the guest's 16-bit wchar_t arguments directly.
static i32 MEW4GCDECL msvcrt_vsnwprintf(u16* buffer, u32 count, const u16* format,
                                        va_list args) {
    return crt_vsnwprintf_msvc(buffer, count, format, args);
}

i32 MEW4GCDECL msvcrt_vsnprintf(char* buffer, u32 size, const char* format,
                                va_list args) {
    // MSVC semantics, unlike C99's vsnprintf: (NULL, 0) queries length; exact
    // fit writes `size` chars with no NUL and returns `size`; overflow fills
    // `size` chars without NUL and returns -1.
    if (!format || (!buffer && size > 0))
        return -1;
    i32 needed = crt_narrow_vformat(buffer, size, format, args);
    if ((u32)needed < size)
        return needed;
    return (u32)needed == size ? (i32)size : -1;
}

void MEW4GCDECL msvcrt_lock(i32 lock) { (void)lock; }
void MEW4GCDECL msvcrt_unlock(i32 lock) { (void)lock; }
struct CrtExitNode { void* fn; CrtExitNode* next; };
static CrtExitNode* g_crt_exit_callbacks;
static mew4g_mutex_t g_crt_exit_lock = MEW4G_MUTEX_INITIALIZER;
void* MEW4GCDECL msvcrt_onexit(void* fn) {
    if (!fn) return nullptr;
    CrtExitNode* node = (CrtExitNode*)malloc(sizeof(*node));
    if (!node) { g_crt_errno = ENOMEM; return nullptr; }
    node->fn = fn;
    mew4g_mutex_lock(&g_crt_exit_lock);
    node->next = g_crt_exit_callbacks;
    g_crt_exit_callbacks = node;
    mew4g_mutex_unlock(&g_crt_exit_lock);
    return fn;
}
void* MEW4GCDECL msvcrt_dllonexit(void* fn, void* start, void* end) {
    if (!fn || !start || !end) { g_crt_errno = EINVAL; return nullptr; }
    void*** first = (void***)start;
    void*** last = (void***)end;
    if (!*first || !*last || *last < *first) { g_crt_errno = EINVAL; return nullptr; }
    usize count = (usize)(*last - *first);
    if (count >= 0xffffffffu / sizeof(void*) - 1) { g_crt_errno = ENOMEM; return nullptr; }
    void** table = (void**)HeapReAlloc(GetProcessHeap(), 0, *first,
                                       (u32)((count + 1) * sizeof(void*)));
    if (!table) { g_crt_errno = ENOMEM; return nullptr; }
    table[count] = fn;
    *first = table;
    *last = table + count + 1;
    return fn;
}

typedef void (MEW4GCDECL* InitTermFn)(void);
void MEW4GCDECL msvcrt_initterm(InitTermFn* start, InitTermFn* end) {
    for (InitTermFn* fn = start; fn < end; fn++) {
        if (*fn) {
            (*fn)();
        }
    }
}

void MEW4GCDECL msvcrt_amsg_exit(i32 code) { (void)code; }
i32 MEW4GCDECL msvcrt_XcptFilter(u32 code, void* info) { (void)code; (void)info; return 0; }
u32 MEW4GCDECL msvcrt_controlfp(u32 new_value, u32 mask) {
    // MS CRT control bits are not laid out like the x87 control word.
    // _controlfp deliberately does not modify the denormal exception mask.
    u16 cw;
    u32 mxcsr;
    __asm__ volatile("fnstcw %0" : "=m"(cw));
    __asm__ volatile("stmxcsr %0" : "=m"(mxcsr));
    const u32 em_bits[] = {0x10, 0x80000, 0x08, 0x04, 0x02, 0x01};
    u32 current = 0;
    for (u32 i = 0; i < 6; i++)
        if (cw & (1u << i)) current |= em_bits[i];
    current |= ((u32)(cw >> 10) & 3u) << 8;
    u32 precision = (cw >> 8) & 3u;
    current |= precision == 0 ? 0x20000u : precision == 2 ? 0x10000u : 0;
    if (cw & 0x1000u) current |= 0x40000u;
    u32 denormal = mxcsr & 0x8040u;
    current |= denormal == 0x8040u ? 0x1000000u :
               denormal == 0x0040u ? 0x2000000u :
               denormal == 0x8000u ? 0x3000000u : 0;
    mask &= 0x0307031fu; // exclude _EM_DENORMAL
    u32 desired = (current & ~mask) | (new_value & mask);
    for (u32 i = 0; i < 6; i++) {
        if (!(mask & em_bits[i])) continue;
        if (desired & em_bits[i]) { cw |= (u16)(1u << i); mxcsr |= 1u << (i + 7); }
        else { cw &= (u16)~(1u << i); mxcsr &= ~(1u << (i + 7)); }
    }
    if (mask & 0x300u) {
        u32 rounding = (desired >> 8) & 3u;
        cw = (u16)((cw & ~0xc00u) | (rounding << 10));
        mxcsr = (mxcsr & ~0x6000u) | (rounding << 13);
    }
    if (mask & 0x30000u) {
        u32 p = desired & 0x30000u;
        u32 hw = p == 0x20000u ? 0 : p == 0x10000u ? 2 : 3;
        cw = (u16)((cw & ~0x300u) | (hw << 8));
    }
    if (mask & 0x40000u) cw = (u16)((cw & ~0x1000u) | ((desired & 0x40000u) ? 0x1000u : 0));
    if (mask & 0x3000000u) {
        u32 mode = desired & 0x3000000u;
        mxcsr = (mxcsr & ~0x8040u) |
                (mode == 0x1000000u ? 0x8040u : mode == 0x2000000u ? 0x0040u :
                 mode == 0x3000000u ? 0x8000u : 0);
    }
    __asm__ volatile("fldcw %0" : : "m"(cw));
    __asm__ volatile("ldmxcsr %0" : : "m"(mxcsr));
    return desired;
}
void MEW4GCDECL msvcrt_type_info_dtor(void* self) { (void)self; }
void MEW4GCDECL msvcrt_terminate(void) { abort(); }
void MEW4GCDECL msvcrt_purecall(void) { abort(); }
extern "C" void msvcrt_eh_throw(void* object, void* info);
extern "C" i32 __CxxFrameHandler();
extern "C" i32 __CxxFrameHandler2();
extern "C" i32 __CxxFrameHandler3();
extern "C" i32 _except_handler2();
extern "C" i32 _except_handler3();
extern "C" void _local_unwind2();
extern "C" void _global_unwind2();

void MEW4GAPI msvcrt_throw(void* object, void* info) {
    msvcrt_eh_throw(object, info);
}

void* MEW4GCDECL msvcrt_new(u32 size) { return HeapAlloc(GetProcessHeap(), 0, size ? size : 1); }
void MEW4GCDECL msvcrt_delete(void* ptr) { HeapFree(GetProcessHeap(), 0, ptr); }


// Environment: the guest only ever sees values it set itself through
// SetEnvironmentVariable*. Host variables stay invisible. getenv() is probed
// by the native shader compiler and must not report unrelated host state.
char* MEW4GCDECL msvcrt_getenv(const char* name) {
    return (char*)guest_env_get(name);
}
u16* MEW4GCDECL msvcrt_wgetenv(const u16* name) {
    return (u16*)guest_env_get_w(name);
}

i32 MEW4GCDECL msvcrt_time(i32* out) {
    i32 t = (i32)::time(nullptr);
    if (out)
        *out = t;
    return t;
}

i64 MEW4GCDECL msvcrt_time64(i64* out) {
    i64 t = (i64)::time(nullptr);
    if (out)
        *out = t;
    return t;
}

i32 MEW4GCDECL msvcrt_wcsncmp(const u16* a, const u16* b, u32 n) {
    for (u32 i = 0; i < n; i++) {
        if (a[i] != b[i])
            return a[i] < b[i] ? -1 : 1;
        if (!a[i])
            break;
    }
    return 0;
}

u16* MEW4GCDECL msvcrt_wcsrchr(const u16* str, u16 ch) {
    const u16* last = nullptr;
    if (!str)
        return nullptr;
    for (; *str; str++)
        if (*str == ch)
            last = str;
    if (ch == 0)
        last = str;
    return (u16*)last;
}

u16* MEW4GCDECL msvcrt_wcsdup(const u16* str) {
    if (!str)
        return nullptr;
    u32 len = 0;
    while (str[len])
        len++;
    u16* out = (u16*)HeapAlloc(GetProcessHeap(), 0, (len + 1) * sizeof(u16));
    if (!out)
        return nullptr;
    memcpy(out, str, (len + 1) * sizeof(u16));
    return out;
}

i32 MEW4GCDECL msvcrt_mbscmp(const char* a, const char* b) {
    return strcmp(a, b);
}

i32 MEW4GCDECL msvcrt_memicmp(const void* a, const void* b, u32 n) {
    const u8* x = (const u8*)a;
    const u8* y = (const u8*)b;
    for (u32 i = 0; i < n; i++) {
        i32 cx = tolower(x[i]);
        i32 cy = tolower(y[i]);
        if (cx != cy)
            return cx - cy;
    }
    return 0;
}

u16* MEW4GCDECL msvcrt_wfullpath(u16* abs_path, const u16* rel_path, u32 max_len) {
    const u16* src = (rel_path && rel_path[0]) ? rel_path : (const u16*)u".";
    u32 needed = GetFullPathNameW(src, 0, nullptr, nullptr);
    if (!needed)
        return nullptr;
    if (!abs_path) {
        u32 alloc_chars = needed > max_len ? needed : max_len;
        if (!alloc_chars)
            alloc_chars = needed;
        abs_path = (u16*)msvcrt_malloc(alloc_chars * sizeof(u16));
        if (!abs_path)
            return nullptr;
        u32 written = GetFullPathNameW(src, alloc_chars, abs_path, nullptr);
        if (!written || written >= alloc_chars) {
            msvcrt_free(abs_path);
            return nullptr;
        }
        return abs_path;
    }
    if (max_len == 0 || needed > max_len)
        return nullptr;
    u32 written = GetFullPathNameW(src, max_len, abs_path, nullptr);
    if (!written || written >= max_len)
        return nullptr;
    return abs_path;
}

// --- CRT file descriptors --------------------------------------------------
//
// MSVC's CRT keeps its own descriptor table, separate from the Win32 handles:
// _open_osfhandle wraps a HANDLE into a descriptor, _get_osfhandle recovers it,
// and _read/_write/_lseeki64/_close/_chsize operate on the descriptor.
// Native libraries (FMOD, Bink, SDL's stdio layer) open files this way, so the
// descriptors are tracked here instead of failing with -1.

namespace {

constexpr u32 kCrtInvalidHandle = 0xffffffffu;
constexpr u32 kCrtFileBegin = 0;
constexpr u32 kCrtFileCurrent = 1;
constexpr u32 kCrtFileEnd = 2;
constexpr u32 kCrtFileTypeChar = 2;
constexpr u32 kCrtFileTypeUnknown = 0;
constexpr u32 kCrtShareRead = 1;
constexpr u32 kCrtShareWrite = 2;
constexpr u32 kCrtCreateNew = 1;
constexpr u32 kCrtCreateAlways = 2;
constexpr u32 kCrtOpenExisting = 3;
constexpr u32 kCrtOpenAlways = 4;
constexpr u32 kCrtTruncateExisting = 5;
constexpr u32 kCrtGenericRead = 0x80000000u;
constexpr u32 kCrtGenericWrite = 0x40000000u;
constexpr u32 kCrtFileAttributeNormal = 0x80;

// _O_* flags accepted by _open_osfhandle and _wsopen.
constexpr u32 kOAppend = 0x0008;
constexpr u32 kOCreat = 0x0100;
constexpr u32 kOTrunc = 0x0200;
constexpr u32 kOExcl = 0x0400;
constexpr u32 kOText = 0x4000;
constexpr u32 kOBinary = 0x8000;

constexpr u32 kCrtFdMax = 1024;

struct CrtFd {
    u32 handle;
    u32 flags;
    bool used;
    bool append;
    bool has_lookahead;
    u8 lookahead;
};

CrtFd g_crt_fds[kCrtFdMax];
mew4g_mutex_t g_crt_fd_lock = MEW4G_MUTEX_INITIALIZER;

// Descriptors 0..2 are the standard streams; the rest come from the table.
// Returns false for a free or out-of-range descriptor.
bool crt_fd_lookup(i32 fd, u32* handle, u32* flags) {
    if (fd >= 0 && fd <= 2) {
        if (handle)
            *handle = GetStdHandle(fd == 0 ? STD_INPUT_HANDLE :
                                   fd == 1 ? STD_OUTPUT_HANDLE : STD_ERROR_HANDLE);
        if (flags)
            *flags = kOText;
        return true;
    }
    if (fd < 0 || (u32)fd >= kCrtFdMax) {
        g_crt_errno = EBADF;
        return false;
    }
    mew4g_mutex_lock(&g_crt_fd_lock);
    bool used = g_crt_fds[fd].used;
    if (used) {
        if (handle)
            *handle = g_crt_fds[fd].handle;
        if (flags)
            *flags = g_crt_fds[fd].flags;
    }
    mew4g_mutex_unlock(&g_crt_fd_lock);
    if (!used) g_crt_errno = EBADF;
    return used;
}

bool crt_fd_append(i32 fd) {
    if (fd < 3 || (u32)fd >= kCrtFdMax)
        return false;
    mew4g_mutex_lock(&g_crt_fd_lock);
    bool append = g_crt_fds[fd].used && g_crt_fds[fd].append;
    mew4g_mutex_unlock(&g_crt_fd_lock);
    return append;
}

i32 crt_fd_alloc(u32 handle, u32 flags) {
    mew4g_mutex_lock(&g_crt_fd_lock);
    for (u32 i = 3; i < kCrtFdMax; i++) {
        if (g_crt_fds[i].used)
            continue;
        g_crt_fds[i].handle = handle;
        g_crt_fds[i].flags = flags;
        g_crt_fds[i].used = true;
        g_crt_fds[i].append = (flags & kOAppend) != 0;
        g_crt_fds[i].has_lookahead = false;
        mew4g_mutex_unlock(&g_crt_fd_lock);
        return (i32)i;
    }
    mew4g_mutex_unlock(&g_crt_fd_lock);
    return -1;
}

// _open_osfhandle takes any kernel handle, including the std pseudo handles
// and the console handles that GetFileType reports as character devices.
bool crt_handle_is_valid(u32 handle) {
    if ((i32)handle == -10 || (i32)handle == -11 || (i32)handle == -12)
        return true;
    if (handle == 0 || handle == kCrtInvalidHandle)
        return false;
    teb_set_last_error(0);
    u32 type = GetFileType(handle);
    return type != kCrtFileTypeUnknown || teb_get_last_error() == 0;
}

bool crt_is_text(i32 fd) {
    u32 flags = 0;
    if (!crt_fd_lookup(fd, nullptr, &flags))
        return false;
    return (flags & kOText) != 0 && !(flags & kOBinary);
}

} // namespace

i32 MEW4GCDECL msvcrt_fileno(void* stream) {
    if (!stream)
        return -1;
    // Classic 32-byte msvcrt FILE: _ptr, _cnt, _base, _flag, _file.
    return *(i32*)((u8*)stream + 16);
}

i32 MEW4GCDECL msvcrt_get_osfhandle(i32 fd) {
    u32 handle = 0;
    if (!crt_fd_lookup(fd, &handle, nullptr))
        return -1;
    return (i32)handle;
}

i32 MEW4GCDECL msvcrt_open_osfhandle(i32 os, i32 flags) {
    if (!crt_handle_is_valid((u32)os)) {
        g_crt_errno = EBADF;
        return -1;
    }
    i32 fd = crt_fd_alloc((u32)os, (u32)flags);
    if (fd < 0) { g_crt_errno = EMFILE; return -1; }
    if ((flags & (i32)kOAppend) && (flags & 3) != 0)
        SetFilePointerEx((u32)os, 0, nullptr, kCrtFileEnd);
    return fd;
}

i32 MEW4GCDECL msvcrt_close(i32 fd) {
    u32 handle = 0;
    if (fd >= 0 && fd <= 2) {
        if (!crt_fd_lookup(fd, &handle, nullptr))
            return -1;
        if (!CloseHandle(handle)) {
            crt_set_win_error(teb_get_last_error());
            return -1;
        }
        return 0;
    }
    // Invalidate the descriptor under the table lock before closing the OS
    // handle: closing first let a concurrent _read/_write pick up the same
    // (possibly recycled) handle after the slot was still looked up as open.
    if (fd < 0 || (u32)fd >= kCrtFdMax) {
        g_crt_errno = EBADF;
        return -1;
    }
    mew4g_mutex_lock(&g_crt_fd_lock);
    if (!g_crt_fds[fd].used) {
        mew4g_mutex_unlock(&g_crt_fd_lock);
        g_crt_errno = EBADF;
        return -1;
    }
    handle = g_crt_fds[fd].handle;
    g_crt_fds[fd] = {};
    mew4g_mutex_unlock(&g_crt_fd_lock);
    if (!CloseHandle(handle)) {
        crt_set_win_error(teb_get_last_error());
        return -1;
    }
    return 0;
}

i32 MEW4GCDECL msvcrt_read(i32 fd, void* buf, u32 len) {
    u32 handle = 0;
    if (!buf && len) {
        g_crt_errno = EINVAL;
        return -1;
    }
    if (!crt_fd_lookup(fd, &handle, nullptr))
        return -1;
    if (!len)
        return 0;
    u8* p = (u8*)buf;
    bool text = crt_is_text(fd) && GetFileType(handle) != kCrtFileTypeChar;
    u32 read = 0;
    if (text && fd >= 0 && (u32)fd < kCrtFdMax) {
        mew4g_mutex_lock(&g_crt_fd_lock);
        if (g_crt_fds[fd].has_lookahead) {
            p[read++] = g_crt_fds[fd].lookahead;
            g_crt_fds[fd].has_lookahead = false;
        }
        mew4g_mutex_unlock(&g_crt_fd_lock);
    }
    // A buffered byte is already a valid short read; don't wait for more
    // pipe data before returning it.
    if (!read) {
        u32 got = 0;
        if (!ReadFile(handle, p + read, len - read, &got, nullptr)) {
            u32 error = teb_get_last_error();
            if (!read && error != ERROR_BROKEN_PIPE) {
                crt_set_win_error(error);
                return -1;
            }
        }
        read += got;
    }
    if (read && text) {
        // Look ahead at a trailing CR. Disk files can rewind; pipes retain a
        // non-LF byte in the descriptor so the next read cannot lose it.
        bool trailing_crlf = false;
        if (p[read - 1] == '\r') {
            u8 next = 0;
            u32 got = 0;
            if (ReadFile(handle, &next, 1, &got, nullptr) && got) {
                if (next == '\n') trailing_crlf = true;
                else if (GetFileType(handle) == 1) {
                    if (!SetFilePointerEx(handle, -1, nullptr, kCrtFileCurrent)) {
                        crt_set_win_error(teb_get_last_error());
                        return -1;
                    }
                } else if (fd >= 0 && (u32)fd < kCrtFdMax) {
                    mew4g_mutex_lock(&g_crt_fd_lock);
                    g_crt_fds[fd].lookahead = next;
                    g_crt_fds[fd].has_lookahead = true;
                    mew4g_mutex_unlock(&g_crt_fd_lock);
                }
            }
        }
        u32 out = 0;
        for (u32 i = 0; i < read; i++) {
            if (p[i] == '\r' && i + 1 < read && p[i + 1] == '\n')
                continue;
            p[out++] = (trailing_crlf && i + 1 == read) ? '\n' : p[i];
        }
        read = out;
    }
    return (i32)read;
}

i32 MEW4GCDECL msvcrt_write(i32 fd, const void* buf, u32 len) {
    u32 handle = 0;
    if (!buf && len) {
        g_crt_errno = EINVAL;
        return -1;
    }
    if (!crt_fd_lookup(fd, &handle, nullptr))
        return -1;
    if (!len)
        return 0;
    if (crt_fd_append(fd))
        SetFilePointerEx(handle, 0, nullptr, kCrtFileEnd);
    if (!crt_is_text(fd) || GetFileType(handle) == kCrtFileTypeChar) {
        u32 written = 0;
        if (!WriteFile(handle, buf, len, &written, nullptr)) {
            crt_set_win_error(teb_get_last_error());
            return -1;
        }
        return (i32)written;
    }
    // Text mode expands LF to CRLF in bounded chunks.
    u8 scratch[512];
    const u8* p = (const u8*)buf;
    u32 left = len;
    while (left) {
        u32 n = 0;
        while (left && n + 2 <= sizeof(scratch)) {
            u8 c = *p++;
            left--;
            if (c == '\n')
                scratch[n++] = '\r';
            scratch[n++] = c;
        }
        u32 written = 0;
        if (!WriteFile(handle, scratch, n, &written, nullptr)) {
            crt_set_win_error(teb_get_last_error());
            return -1;
        }
        if (written != n) { g_crt_errno = ENOSPC; return -1; }
    }
    return (i32)len;
}

i64 MEW4GCDECL msvcrt_lseeki64(i32 fd, i64 offset, i32 origin) {
    u32 handle = 0;
    if (!crt_fd_lookup(fd, &handle, nullptr))
        return -1;
    u32 method;
    switch (origin) {
    case 0: method = kCrtFileBegin; break;
    case 1: method = kCrtFileCurrent; break;
    case 2: method = kCrtFileEnd; break;
    default: g_crt_errno = EINVAL; return -1;
    }
    i64 pos = 0;
    if (!SetFilePointerEx(handle, offset, &pos, method)) {
        crt_set_win_error(teb_get_last_error());
        return -1;
    }
    // A successful seek discards the text-mode read-ahead byte, like the CRT.
    if (fd >= 0 && (u32)fd < kCrtFdMax) {
        mew4g_mutex_lock(&g_crt_fd_lock);
        g_crt_fds[fd].has_lookahead = false;
        mew4g_mutex_unlock(&g_crt_fd_lock);
    }
    return pos;
}

i32 MEW4GCDECL msvcrt_chsize(i32 fd, i32 size) {
    u32 handle = 0;
    if (size < 0) { g_crt_errno = EINVAL; return -1; }
    if (!crt_fd_lookup(fd, &handle, nullptr))
        return -1;
    i64 current = 0;
    if (!SetFilePointerEx(handle, 0, &current, kCrtFileCurrent)) {
        crt_set_win_error(teb_get_last_error());
        return -1;
    }
    if (!SetFilePointerEx(handle, (i64)size, nullptr, kCrtFileBegin) ||
        !SetEndOfFile(handle)) {
        u32 error = teb_get_last_error();
        SetFilePointerEx(handle, current, nullptr, kCrtFileBegin);
        crt_set_win_error(error);
        return -1;
    }
    if (!SetFilePointerEx(handle, current, nullptr, kCrtFileBegin)) {
        crt_set_win_error(teb_get_last_error());
        return -1;
    }
    return 0;
}

i32 MEW4GCDECL msvcrt_isatty(i32 fd) {
    u32 handle = 0;
    if (!crt_fd_lookup(fd, &handle, nullptr))
        return 0;
    return GetFileType(handle) == kCrtFileTypeChar ? 1 : 0;
}

i32 MEW4GCDECL msvcrt_ftell(void* stream) {
    i32 fd = msvcrt_fileno(stream);
    if (fd < 0)
        return -1;
    i64 pos = msvcrt_lseeki64(fd, 0, 1);
    return (pos < 0 || pos > 0x7fffffffll) ? -1 : (i32)pos;
}

i32 MEW4GCDECL msvcrt_wsopen(const u16* name, i32 oflag, i32 shflag, i32 pmode) {
    (void)pmode;
    if (!name) { g_crt_errno = EINVAL; return -1; }
    u32 access;
    switch (oflag & 3) {
    case 0: access = kCrtGenericRead; break;
    case 1: access = kCrtGenericWrite; break;
    case 2: access = kCrtGenericRead | kCrtGenericWrite; break;
    default: g_crt_errno = EINVAL; return -1;
    }
    u32 share;
    switch (shflag & 0xf0) {
    case 0x10: share = 0; break;                              // _SH_DENYRW
    case 0x20: share = kCrtShareRead; break;                   // _SH_DENYWR
    case 0x30: share = kCrtShareWrite; break;                  // _SH_DENYRD
    default: share = kCrtShareRead | kCrtShareWrite; break;     // _SH_DENYNO
    }
    u32 creation;
    if (oflag & kOCreat) {
        if (oflag & kOExcl)
            creation = kCrtCreateNew;
        else if (oflag & kOTrunc)
            creation = kCrtCreateAlways;
        else
            creation = kCrtOpenAlways;
    } else if (oflag & kOTrunc) {
        creation = kCrtTruncateExisting;
    } else {
        creation = kCrtOpenExisting;
    }
    u32 handle = CreateFileW(name, access, share, nullptr, creation,
                             kCrtFileAttributeNormal, 0);
    if (handle == kCrtInvalidHandle) {
        crt_set_win_error(teb_get_last_error());
        return -1;
    }
    // _sopen/_wsopen default to text mode when neither _O_TEXT nor _O_BINARY
    // is passed.
    u32 open_flags = (u32)oflag;
    if (!(open_flags & (kOText | kOBinary)))
        open_flags |= kOText;
    i32 fd = crt_fd_alloc(handle, open_flags);
    if (fd < 0) {
        CloseHandle(handle);
        g_crt_errno = EMFILE;
        return -1;
    }
    return fd;
}
i32 MEW4GCDECL msvcrt_wctomb(char* dst, u16 wc) {
    if (!dst) return 0;
    // setlocale currently only supports the C locale, whose multibyte encoding
    // is ASCII; reject unrepresentable characters rather than truncate them.
    if (wc > 0x7f) { g_crt_errno = 42; return -1; } // MSVCRT EILSEQ
    *dst = (char)wc;
    return 1;
}
u32 MEW4GCDECL msvcrt_wcstombs(char* dst, const u16* src, u32 len) {
    if (!src) { g_crt_errno = EINVAL; return (u32)-1; }
    u32 n = 0;
    while ((!dst || n < len) && src[n]) {
        if (src[n] > 0x7f) { g_crt_errno = 42; return (u32)-1; } // MSVCRT EILSEQ
        if (dst) dst[n] = (char)src[n];
        ++n;
    }
    if (dst && n < len) dst[n] = 0;
    return n;
}
i32 MEW4GCDECL msvcrt_isleadbyte(i32 ch) { return 0; }
void MEW4GCDECL msvcrt_srand(u32 seed) { srand(seed); }
i32 MEW4GCDECL msvcrt_rand(void) { return rand() & 0x7fff; }
double MEW4GCDECL msvcrt_strtod(const char* s, char** end) { return strtod(s, end); }
i32 MEW4GCDECL msvcrt_atoi(const char* s) { return atoi(s); }
i64 MEW4GCDECL msvcrt_atol(const char* s) { return atol(s); }
double MEW4GCDECL msvcrt_atof(const char* s) { return atof(s); }
i32 MEW4GCDECL msvcrt_strncmp(const char* a, const char* b, u32 n) { return strncmp(a,b,n); }
i32 MEW4GCDECL msvcrt_strnicmp(const char* a, const char* b, u32 n) {
    while (n--) { i32 ca=tolower((unsigned char)*a++), cb=tolower((unsigned char)*b++); if (ca!=cb) return ca-cb; if (!ca) break; }
    return 0;
}
char* MEW4GCDECL msvcrt_strchr(const char* s, i32 ch) { return (char*)strchr(s, ch); }
char* MEW4GCDECL msvcrt_strdup(const char* s) {
    u32 len = (u32)strlen(s) + 1;
    char* copy = (char*)HeapAlloc(GetProcessHeap(), 0, len);
    if (copy) memcpy(copy, s, len);
    return copy;
}
i32 MEW4GCDECL msvcrt_isalnum(i32 ch) { return isalnum(ch)!=0; }
i32 MEW4GCDECL msvcrt_isalpha(i32 ch) { return isalpha(ch)!=0; }
i32 MEW4GCDECL msvcrt_isspace(i32 ch) { return isspace(ch)!=0; }
i32 MEW4GCDECL msvcrt_isdigit(i32 ch) { return isdigit(ch)!=0; }
i32 MEW4GCDECL msvcrt_isxdigit(i32 ch) { return isxdigit(ch)!=0; }
// --- sscanf -----------------------------------------------------------------
//
// The same ABI mismatch as printf forbids delegating to the host: %ls/%S would
// store 32-bit wchar_t units into a guest buffer sized for 16-bit ones (a 2x
// overflow), and MSVC's %I64/%I32 length modifiers do not exist in host libc.
// This parser writes every destination at the width the guest declared.
enum ScanLen : u8 {
    SL_NONE, SL_HH, SL_H, SL_L, SL_LL, SL_W, SL_I32, SL_I64, SL_J, SL_Z, SL_T,
    SL_BIG_L,
};

static i32 scanf_fail(i32 assigned, const char* p) {
    return assigned ? assigned : (*p ? 0 : -1);
}

static void scanf_skip_space(const char** pp) {
    while (**pp && isspace((unsigned char)**pp))
        ++(*pp);
}

// Collects a whitespace-delimited token, bounded by the conversion's width.
static usize scanf_span(const char** pp, i32 width, const char** start) {
    const char* p = *pp;
    usize n = 0;
    while (p[n] && (width < 0 || n < (usize)width) && !isspace((unsigned char)p[n]))
        ++n;
    *start = p;
    *pp = p + n;
    return n;
}

static char* scanf_copy(const char* src, usize len) {
    char* out = (char*)malloc(len + 1);
    if (!out)
        return nullptr;
    memcpy(out, src, len);
    out[len] = 0;
    return out;
}

static void scanf_store_int(void* dst, ScanLen len, bool is_signed, i64 sv, u64 uv) {
    if (!dst)
        return;
    if (is_signed) {
        switch (len) {
        case SL_HH: *(i8*)dst = (i8)sv; break;
        case SL_H: *(i16*)dst = (i16)sv; break;
        case SL_LL: case SL_I64: case SL_J: *(i64*)dst = sv; break;
        default: *(i32*)dst = (i32)sv; break;
        }
    } else {
        switch (len) {
        case SL_HH: *(u8*)dst = (u8)uv; break;
        case SL_H: *(u16*)dst = (u16)uv; break;
        case SL_LL: case SL_I64: case SL_J: *(u64*)dst = uv; break;
        default: *(u32*)dst = (u32)uv; break;
        }
    }
}

static void scanf_store_string(void* dst, bool wide, const char* text, usize len) {
    if (!dst)
        return;
    if (wide) {
        i32 need = utf8_to_utf16(text, (i32)len, nullptr, 0);
        if (need >= 0)
            utf8_to_utf16(text, (i32)len, (u16*)dst, need + 1);
    } else {
        memcpy(dst, text, len);
        ((char*)dst)[len] = 0;
    }
}

static i32 MEW4GCDECL msvcrt_vsscanf(const char* s, const char* fmt, va_list ap) {
    if (!s || !fmt)
        return -1;
    const char* p = s;
    usize fi = 0;
    i32 assigned = 0;
    for (;;) {
        char fc = fmt[fi];
        if (!fc)
            break;
        if (fc == '%') {
            ++fi;
            if (fmt[fi] == '%') {
                if (*p != '%')
                    return scanf_fail(assigned, p);
                ++p;
                ++fi;
                continue;
            }
            bool suppress = false;
            if (fmt[fi] == '*') {
                suppress = true;
                ++fi;
            }
            i32 width = -1;
            if (fmt[fi] >= '0' && fmt[fi] <= '9') {
                width = 0;
                while (fmt[fi] >= '0' && fmt[fi] <= '9')
                    width = width * 10 + (fmt[fi++] - '0');
            }
            ScanLen len = SL_NONE;
            if (fmt[fi] == 'h') {
                ++fi;
                if (fmt[fi] == 'h') { ++fi; len = SL_HH; } else len = SL_H;
            } else if (fmt[fi] == 'l') {
                ++fi;
                if (fmt[fi] == 'l') { ++fi; len = SL_LL; } else len = SL_L;
            } else if (fmt[fi] == 'I') {
                ++fi;
                if (fmt[fi] == '6' && fmt[fi + 1] == '4') { fi += 2; len = SL_I64; }
                else if (fmt[fi] == '3' && fmt[fi + 1] == '2') { fi += 2; len = SL_I32; }
                else len = SL_I32;
            } else if (fmt[fi] == 'w') { ++fi; len = SL_W; }
            else if (fmt[fi] == 'j') { ++fi; len = SL_J; }
            else if (fmt[fi] == 'z') { ++fi; len = SL_Z; }
            else if (fmt[fi] == 't') { ++fi; len = SL_T; }
            else if (fmt[fi] == 'L') { ++fi; len = SL_BIG_L; }

            char conv = fmt[fi];
            if (!conv)
                return scanf_fail(assigned, p);
            ++fi;

            // In scanf %s/%c are narrow and %S/%C wide; %ls/%lc are wide,
            // %hs/%hc narrow.
            bool wide = (conv == 'S' || conv == 'C') ||
                        ((conv == 's' || conv == 'c') && (len == SL_L || len == SL_W));

            if (conv != 'n' && conv != 'c' && conv != 'C' && conv != '[')
                scanf_skip_space(&p);

            if (conv == 'n') {
                void* dst = suppress ? nullptr : va_arg(ap, void*);
                if (dst) {
                    i32 off = (i32)(p - s);
                    switch (len) {
                    case SL_HH: *(i8*)dst = (i8)off; break;
                    case SL_H: *(i16*)dst = (i16)off; break;
                    case SL_LL: case SL_I64: case SL_J: *(i64*)dst = off; break;
                    default: *(i32*)dst = off; break;
                    }
                }
                continue;
            }

            if (conv == 'd' || conv == 'i' || conv == 'o' || conv == 'u' ||
                conv == 'x' || conv == 'X' || conv == 'p') {
                const char* tok = nullptr;
                usize tn = scanf_span(&p, width, &tok);
                if (!tn)
                    return scanf_fail(assigned, p);
                char* tmp = scanf_copy(tok, tn);
                if (!tmp)
                    return assigned;
                char* end = nullptr;
                int base = conv == 'i' ? 0
                           : conv == 'o' ? 8
                           : (conv == 'x' || conv == 'X' || conv == 'p') ? 16
                           : 10;
                bool is_unsigned = conv == 'o' || conv == 'u' || conv == 'x' ||
                                   conv == 'X' || conv == 'p';
                errno = 0;
                i64 sv = 0;
                u64 uv = 0;
                if (is_unsigned)
                    uv = strtoull(tmp, &end, base);
                else
                    sv = strtoll(tmp, &end, base);
                usize used = end ? (usize)(end - tmp) : 0;
                p = tok + used;
                free(tmp);
                if (!used)
                    return scanf_fail(assigned, p);
                if (!suppress) {
                    if (conv == 'p') {
                        void** dst = va_arg(ap, void**);
                        if (dst)
                            *dst = (void*)(uptr)uv;
                    } else {
                        scanf_store_int(va_arg(ap, void*), len, !is_unsigned, sv, uv);
                    }
                    ++assigned;
                }
                continue;
            }

            if (conv == 'f' || conv == 'F' || conv == 'e' || conv == 'E' ||
                conv == 'g' || conv == 'G' || conv == 'a' || conv == 'A') {
                const char* tok = nullptr;
                usize tn = scanf_span(&p, width, &tok);
                if (!tn)
                    return scanf_fail(assigned, p);
                char* tmp = scanf_copy(tok, tn);
                if (!tmp)
                    return assigned;
                char* end = nullptr;
                double d = strtod(tmp, &end);
                usize used = end ? (usize)(end - tmp) : 0;
                p = tok + used;
                free(tmp);
                if (!used)
                    return scanf_fail(assigned, p);
                if (!suppress) {
                    double* dst = va_arg(ap, double*);
                    if (dst)
                        *dst = d;
                    ++assigned;
                }
                continue;
            }

            if (conv == 's' || conv == 'S') {
                const char* tok = nullptr;
                usize tn = scanf_span(&p, width, &tok);
                if (!tn)
                    return scanf_fail(assigned, p);
                if (!suppress) {
                    scanf_store_string(va_arg(ap, void*), wide, tok, tn);
                    ++assigned;
                }
                continue;
            }

            if (conv == 'c' || conv == 'C') {
                usize want = width > 0 ? (usize)width : 1;
                usize avail = 0;
                while (p[avail] && avail < want)
                    ++avail;
                if (avail < want)
                    return scanf_fail(assigned, p);
                if (!suppress) {
                    void* dst = va_arg(ap, void*);
                    if (wide) {
                        i32 need = utf8_to_utf16(p, (i32)avail, nullptr, 0);
                        if (need >= 0)
                            utf8_to_utf16(p, (i32)avail, (u16*)dst, need);
                    } else {
                        memcpy(dst, p, avail);
                    }
                    ++assigned;
                }
                p += avail;
                continue;
            }

            if (conv == '[') {
                bool set[256] = {};
                bool negate = false;
                if (fmt[fi] == '^') {
                    negate = true;
                    ++fi;
                }
                if (fmt[fi] == ']') {
                    set[(u8)']'] = true;
                    ++fi;
                }
                while (fmt[fi] && fmt[fi] != ']') {
                    u8 lo = (u8)fmt[fi++];
                    if (fmt[fi] == '-' && fmt[fi + 1] && fmt[fi + 1] != ']') {
                        ++fi;
                        u8 hi = (u8)fmt[fi++];
                        for (u32 c = lo; c <= hi && c < 256; ++c)
                            set[c] = true;
                    } else {
                        set[lo] = true;
                    }
                }
                if (fmt[fi] != ']')
                    return scanf_fail(assigned, p);
                ++fi;
                const char* start = p;
                usize n = 0;
                while (*p && (width < 0 || n < (usize)width) && (set[(u8)*p] != negate)) {
                    ++p;
                    ++n;
                }
                if (!n)
                    return scanf_fail(assigned, p);
                if (!suppress) {
                    scanf_store_string(va_arg(ap, void*), wide, start, n);
                    ++assigned;
                }
                continue;
            }
            return assigned;
        }
        if (isspace((unsigned char)fc)) {
            while (*p && isspace((unsigned char)*p))
                ++p;
            ++fi;
            continue;
        }
        if (*p != fc)
            return scanf_fail(assigned, p);
        ++p;
        ++fi;
    }
    return assigned;
}

i32 MEW4GCDECL msvcrt_sscanf(const char* s, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    i32 r = msvcrt_vsscanf(s, fmt, ap);
    va_end(ap);
    return r;
}
i32 MEW4GCDECL msvcrt_snprintf(char* buf, u32 size, const char* fmt, ...) {
    va_list ap; va_start(ap, fmt); int r=msvcrt_vsnprintf(buf, size, fmt, ap); va_end(ap); return r;
}
void MEW4GCDECL msvcrt_abort(void) { abort(); }
void MEW4GCDECL msvcrt_exit(i32 code) {
    // A guest exit terminates the process, so it must not run the host's C++
    // static destructors (DXVK's static Logger crashes in the allocator while
    // destroying its ofstream). See ExitProcess.
    for (;;) {
        mew4g_mutex_lock(&g_crt_exit_lock);
        CrtExitNode* node = g_crt_exit_callbacks;
        if (node) g_crt_exit_callbacks = node->next;
        mew4g_mutex_unlock(&g_crt_exit_lock);
        if (!node) break;
        void* fn = node->fn;
        free(node);
        GuestCallFp fp;
        ((void (MEW4GCDECL*)(void))fn)();
    }
    fflush(NULL);
    _exit(code);
}
u32 MEW4GCDECL msvcrt_clearfp(void) {
    // Returns the previous status word, then clears the x87 and SSE exception
    // flags (the CRT's _clearfp has a return value callers use).
    u16 status = 0;
    // fstsw waits for pending x87 exceptions; fnstsw could read the status
    // before the trap is reported.
    __asm__ __volatile__("fstsw %0" : "=m"(status));
    __asm__ __volatile__("fnclex");
    u32 mxcsr = 0;
    __asm__ __volatile__("stmxcsr %0" : "=m"(mxcsr));
    mxcsr &= ~0x3fu;
    __asm__ __volatile__("ldmxcsr %0" : : "m"(mxcsr));
    return (u32)status;
}
i32 MEW4GCDECL msvcrt_fpclass(double v) {
    int neg = signbit(v);
    switch (fpclassify(v)) {
    case FP_NAN:       return 0x0002; // _FPCLASS_QNAN
    case FP_INFINITE:  return neg ? 0x0004 : 0x0200; // _FPCLASS_NINF / _FPCLASS_PINF
    case FP_ZERO:      return neg ? 0x0020 : 0x0040; // _FPCLASS_NZ / _FPCLASS_PZ
    case FP_SUBNORMAL: return neg ? 0x0010 : 0x0080; // _FPCLASS_ND / _FPCLASS_PD
    default:           return neg ? 0x0008 : 0x0100; // _FPCLASS_NN / _FPCLASS_PN
    }
}
double MEW4GCDECL msvcrt_ceil(double v) { HostFpCwGuard fp; return ceil(v); }
double MEW4GCDECL msvcrt_ldexp(double v, i32 e) { HostFpCwGuard fp; return ldexp(v,e); }
double MEW4GCDECL msvcrt_frexp(double v, i32* e) { HostFpCwGuard fp; return frexp(v,e); }
double MEW4GCDECL msvcrt_modf(double v, double* ip) { HostFpCwGuard fp; return modf(v,ip); }
char* MEW4GCDECL msvcrt_setlocale(i32 category, const char* locale) {
    (void)category;
    (void)locale;
    static char c_loc[] = "C";
    return c_loc;
}
char* MEW4GCDECL msvcrt_tempnam(const char* dir, const char* prefix) { (void)dir; (void)prefix; return nullptr; }

// _strtime/_strdate return a nine-byte string (eight characters plus NUL).
char* MEW4GCDECL msvcrt_strtime(char* buf) {
    if (!buf)
        return nullptr;
    time_t now = ::time(nullptr);
    struct tm tmv;
    if (!localtime_r(&now, &tmv)) {
        buf[0] = 0;
        return buf;
    }
    snprintf(buf, 9, "%02d:%02d:%02d", tmv.tm_hour, tmv.tm_min, tmv.tm_sec);
    return buf;
}
char* MEW4GCDECL msvcrt_strdate(char* buf) {
    if (!buf)
        return nullptr;
    time_t now = ::time(nullptr);
    struct tm tmv;
    if (!localtime_r(&now, &tmv)) {
        buf[0] = 0;
        return buf;
    }
    snprintf(buf, 9, "%02d/%02d/%02d", tmv.tm_mon + 1, tmv.tm_mday,
             (tmv.tm_year + 1900) % 100);
    return buf;
}
i32* MEW4GCDECL msvcrt_errno(void) { return &g_crt_errno; }

static FILE* resolve_iob_std_stream(void* stream) {
    u8* p = (u8*)stream;
    if (p >= g_msvcrt_iob && p < g_msvcrt_iob + sizeof(g_msvcrt_iob)) {
        usize off = (usize)(p - g_msvcrt_iob);
        if (off == 0) return stdin;
#if MEW4G_HIDE_GUEST_STDIO
        if (off == 32 || off == 64) {
            static FILE* null_fp = nullptr;
            if (!null_fp)
                null_fp = fopen("/dev/null", "wb");
            if (null_fp)
                return null_fp;
        }
#endif
        if (off == 32) return stdout;
        if (off == 64) return stderr;
    }
    return nullptr;
}

u32 MEW4GCDECL msvcrt_fread(void* ptr, u32 size, u32 count, void* stream) {
    if (!ptr || !size || !count || !stream)
        return 0;
    if (FILE* hf = resolve_iob_std_stream(stream))
        return (u32)fread(ptr, size, count, hf);
    i32 fd = msvcrt_fileno(stream);
    if (!crt_fd_lookup(fd, nullptr, nullptr))
        return 0;
    if (count > 0xffffffffu / size)
        return 0;
    // Disk and pipe reads may be short; keep reading until the request is
    // satisfied or the stream ends, like the CRT does.
    u8* p = (u8*)ptr;
    u32 want = size * count;
    u32 got = 0;
    while (got < want) {
        i32 n = msvcrt_read(fd, p + got, want - got);
        if (n <= 0)
            break;
        got += (u32)n;
    }
    return got / size;
}

u32 MEW4GCDECL msvcrt_fwrite(const void* ptr, u32 size, u32 count, void* stream) {
    if (!ptr || !size || !count || !stream)
        return 0;
    if (FILE* hf = resolve_iob_std_stream(stream))
        return (u32)fwrite(ptr, size, count, hf);
    i32 fd = msvcrt_fileno(stream);
    if (!crt_fd_lookup(fd, nullptr, nullptr))
        return 0;
    if (count > 0xffffffffu / size)
        return 0;
    const u8* p = (const u8*)ptr;
    u32 want = size * count;
    u32 put = 0;
    while (put < want) {
        i32 n = msvcrt_write(fd, p + put, want - put);
        if (n <= 0)
            break;
        put += (u32)n;
    }
    return put / size;
}

i32 MEW4GCDECL msvcrt_fflush(void* stream) {
    if (!stream)
        return fflush(nullptr);
    if (FILE* hf = resolve_iob_std_stream(stream))
        return fflush(hf);
    return 0;
}
// _itoa/_ultoa support every radix from 2 to 36, lowercase digits.
static char* crt_radix_string(u32 value, char* buf, i32 radix) {
    static const char kDigits[] = "0123456789abcdefghijklmnopqrstuvwxyz";
    char tmp[33];
    usize n = 0;
    do {
        tmp[n++] = kDigits[value % (u32)radix];
        value /= (u32)radix;
    } while (value);
    usize k = 0;
    while (n)
        buf[k++] = tmp[--n];
    buf[k] = 0;
    return buf;
}

char* MEW4GCDECL msvcrt_itoa(i32 value, char* buf, i32 radix) {
    if (!buf) return nullptr;
    if (radix < 2 || radix > 36) { g_crt_errno = EINVAL; buf[0] = 0; return buf; }
    // Only decimal gets a sign; the other radices use the two's-complement
    // bit pattern, matching MSVC.
    if (value < 0 && radix == 10) {
        buf[0] = '-';
        crt_radix_string((u32)(-(i64)value), buf + 1, radix);
        return buf;
    }
    return crt_radix_string((u32)value, buf, radix);
}
char* MEW4GCDECL msvcrt_ultoa(u32 value, char* buf, i32 radix) {
    if (!buf) return nullptr;
    if (radix < 2 || radix > 36) { g_crt_errno = EINVAL; buf[0] = 0; return buf; }
    return crt_radix_string(value, buf, radix);
}

} // namespace

static const ModuleExport g_msvcrt_exports[] = {
    {"_getdrives", 0, (void*)&_getdrives, nullptr},
    {"malloc", 0, (void*)&msvcrt_malloc, nullptr},
    {"free", 0, (void*)&msvcrt_free, nullptr},
    {"realloc", 0, (void*)&msvcrt_realloc, nullptr},
    {"calloc", 0, (void*)&msvcrt_calloc, nullptr},
    {"_aligned_malloc", 0, (void*)&msvcrt_aligned_malloc, nullptr},
    {"_aligned_free", 0, (void*)&msvcrt_aligned_free, nullptr},
    {"_aligned_realloc", 0, (void*)&msvcrt_aligned_realloc, nullptr},
    {"_aligned_msize", 0, (void*)&msvcrt_aligned_msize, nullptr},
    {"memcpy", 0, (void*)&msvcrt_memcpy, nullptr},
    {"memmove", 0, (void*)&msvcrt_memmove, nullptr},
    {"memset", 0, (void*)&msvcrt_memset, nullptr},
    {"memcmp", 0, (void*)&msvcrt_memcmp, nullptr},
    {"qsort", 0, (void*)&msvcrt_qsort, nullptr},
    {"tolower", 0, (void*)&msvcrt_tolower, nullptr},
    {"toupper", 0, (void*)&msvcrt_toupper, nullptr},
    {"_stricmp", 0, (void*)&msvcrt_stricmp, nullptr},
    {"iswspace", 0, (void*)&msvcrt_iswspace, nullptr},
    {"iswalpha", 0, (void*)&msvcrt_iswalpha, nullptr},
    {"iswdigit", 0, (void*)&msvcrt_iswdigit, nullptr},
    {"iswpunct", 0, (void*)&msvcrt_iswpunct, nullptr},
    {"_isnan", 0, (void*)&msvcrt_isnan, nullptr},
    {"_finite", 0, (void*)&msvcrt_finite, nullptr},
    {"floor", 0, (void*)&msvcrt_floor, nullptr},
    {"_CIatan", 0, (void*)&msvcrt_CIatan, nullptr},
    {"_CIcos", 0, (void*)&msvcrt_CIcos, nullptr},
    {"_CIasin", 0, (void*)&msvcrt_CIasin, nullptr},
    {"_CIsin", 0, (void*)&msvcrt_CIsin, nullptr},
    {"_CIatan2", 0, (void*)&msvcrt_CIatan2, nullptr},
    {"_CIacos", 0, (void*)&msvcrt_CIacos, nullptr},
    {"_CIsqrt", 0, (void*)&msvcrt_CIsqrt, nullptr},
    {"_vsnprintf", 0, (void*)&msvcrt_vsnprintf, nullptr},
    {"_vsnwprintf", 0, (void*)&msvcrt_vsnwprintf, nullptr},
    {"_iob", 0, (void*)&g_msvcrt_iob, nullptr},
    {"__pioinfo", 0, (void*)&g_msvcrt_pioinfo, nullptr},
    {"__badioinfo", 0, (void*)&g_msvcrt_badioinfo, nullptr},
    {"__iob_func", 0, (void*)&msvcrt_iob_func, nullptr},
    {"_lock", 0, (void*)&msvcrt_lock, nullptr},
    {"_unlock", 0, (void*)&msvcrt_unlock, nullptr},
    {"_onexit", 0, (void*)&msvcrt_onexit, nullptr},
    {"__dllonexit", 0, (void*)&msvcrt_dllonexit, nullptr},
    {"_initterm", 0, (void*)&msvcrt_initterm, nullptr},
    {"_amsg_exit", 0, (void*)&msvcrt_amsg_exit, nullptr},
    {"_XcptFilter", 0, (void*)&msvcrt_XcptFilter, nullptr},
    {"_controlfp", 0, (void*)&msvcrt_controlfp, nullptr},
    {"??1type_info@@UAE@XZ", 0, (void*)&msvcrt_type_info_dtor, nullptr},
    {"?terminate@@YAXXZ", 0, (void*)&msvcrt_terminate, nullptr},
    {"_purecall", 0, (void*)&msvcrt_purecall, nullptr},
    {"_CxxThrowException", 0, (void*)&msvcrt_throw, nullptr},
    {"??_U@YAPAXI@Z", 0, (void*)&msvcrt_new_array, nullptr},
    {"??_V@YAXPAX@Z", 0, (void*)&msvcrt_delete_array, nullptr},
    {"__CxxFrameHandler", 0, (void*)&__CxxFrameHandler, nullptr},
    {"__CxxFrameHandler2", 0, (void*)&__CxxFrameHandler2, nullptr},
    {"__CxxFrameHandler3", 0, (void*)&__CxxFrameHandler3, nullptr},
    {"_except_handler2", 0, (void*)&_except_handler2, nullptr},
    {"_except_handler3", 0, (void*)&_except_handler3, nullptr},
    {"_local_unwind2", 0, (void*)&_local_unwind2, nullptr},
    {"_global_unwind2", 0, (void*)&_global_unwind2, nullptr},
    {"??2@YAPAXI@Z", 0, (void*)&msvcrt_new, nullptr},
    {"??3@YAXPAX@Z", 0, (void*)&msvcrt_delete, nullptr},
    {"getenv", 0, (void*)&msvcrt_getenv, nullptr},
    {"_wgetenv", 0, (void*)&msvcrt_wgetenv, nullptr},
    {"time", 0, (void*)&msvcrt_time, nullptr},
    {"_time32", 0, (void*)&msvcrt_time, nullptr},
    {"_time64", 0, (void*)&msvcrt_time64, nullptr},
    {"wcsncmp", 0, (void*)&msvcrt_wcsncmp, nullptr},
    {"wcsrchr", 0, (void*)&msvcrt_wcsrchr, nullptr},
    {"_wcsdup", 0, (void*)&msvcrt_wcsdup, nullptr},
    {"_mbscmp", 0, (void*)&msvcrt_mbscmp, nullptr},
    {"_memicmp", 0, (void*)&msvcrt_memicmp, nullptr},
    {"_wfullpath", 0, (void*)&msvcrt_wfullpath, nullptr},
    {"ftell", 0, (void*)&msvcrt_ftell, nullptr},
    {"_close", 0, (void*)&msvcrt_close, nullptr},
    {"_read", 0, (void*)&msvcrt_read, nullptr},
    {"_chsize", 0, (void*)&msvcrt_chsize, nullptr},
    {"_get_osfhandle", 0, (void*)&msvcrt_get_osfhandle, nullptr},
    {"_open_osfhandle", 0, (void*)&msvcrt_open_osfhandle, nullptr},
    {"_wsopen", 0, (void*)&msvcrt_wsopen, nullptr},
    {"_isatty", 0, (void*)&msvcrt_isatty, nullptr},
    {"_write", 0, (void*)&msvcrt_write, nullptr},
    {"_lseeki64", 0, (void*)&msvcrt_lseeki64, nullptr},
    {"_fileno", 0, (void*)&msvcrt_fileno, nullptr},
    {"wctomb", 0, (void*)&msvcrt_wctomb, nullptr},
    {"wcstombs", 0, (void*)&msvcrt_wcstombs, nullptr},
    {"isleadbyte", 0, (void*)&msvcrt_isleadbyte, nullptr},
    {"srand", 0, (void*)&msvcrt_srand, nullptr},
    {"rand", 0, (void*)&msvcrt_rand, nullptr},
    {"strtod", 0, (void*)&msvcrt_strtod, nullptr},
    {"atoi", 0, (void*)&msvcrt_atoi, nullptr},
    {"atol", 0, (void*)&msvcrt_atol, nullptr},
    {"atof", 0, (void*)&msvcrt_atof, nullptr},
    {"strncmp", 0, (void*)&msvcrt_strncmp, nullptr},
    {"_strnicmp", 0, (void*)&msvcrt_strnicmp, nullptr},
    {"strchr", 0, (void*)&msvcrt_strchr, nullptr},
    {"_strdup", 0, (void*)&msvcrt_strdup, nullptr},
    {"isalnum", 0, (void*)&msvcrt_isalnum, nullptr},
    {"isalpha", 0, (void*)&msvcrt_isalpha, nullptr},
    {"isspace", 0, (void*)&msvcrt_isspace, nullptr},
    {"isdigit", 0, (void*)&msvcrt_isdigit, nullptr},
    {"isxdigit", 0, (void*)&msvcrt_isxdigit, nullptr},
    {"sscanf", 0, (void*)&msvcrt_sscanf, nullptr},
    {"_snprintf", 0, (void*)&msvcrt_snprintf, nullptr},
    {"abort", 0, (void*)&msvcrt_abort, nullptr},
    {"exit", 0, (void*)&msvcrt_exit, nullptr},
    {"_clearfp", 0, (void*)&msvcrt_clearfp, nullptr},
    {"_fpclass", 0, (void*)&msvcrt_fpclass, nullptr},
    {"ceil", 0, (void*)&msvcrt_ceil, nullptr},
    {"ldexp", 0, (void*)&msvcrt_ldexp, nullptr},
    {"frexp", 0, (void*)&msvcrt_frexp, nullptr},
    {"modf", 0, (void*)&msvcrt_modf, nullptr},
    {"_CIcosh", 0, (void*)&msvcrt_CIcosh, nullptr},
    {"_CIexp", 0, (void*)&msvcrt_CIexp, nullptr},
    {"_CIsinh", 0, (void*)&msvcrt_CIsinh, nullptr},
    {"_CItan", 0, (void*)&msvcrt_CItan, nullptr},
    {"_CItanh", 0, (void*)&msvcrt_CItanh, nullptr},
    {"_CIlog", 0, (void*)&msvcrt_CIlog, nullptr},
    {"_CIfmod", 0, (void*)&msvcrt_CIfmod, nullptr},
    {"_CIpow", 0, (void*)&msvcrt_CIpow, nullptr},
    {"setlocale", 0, (void*)&msvcrt_setlocale, nullptr},
    {"_tempnam", 0, (void*)&msvcrt_tempnam, nullptr},
    {"_strtime", 0, (void*)&msvcrt_strtime, nullptr},
    {"_strdate", 0, (void*)&msvcrt_strdate, nullptr},
    {"_errno", 0, (void*)&msvcrt_errno, nullptr},
    {"_setjmp3", 0, (void*)&msvcrt_setjmp3_asm, nullptr},
    {"longjmp", 0, (void*)&msvcrt_longjmp_asm, nullptr},
    {"fread", 0, (void*)&msvcrt_fread, nullptr},
    {"fwrite", 0, (void*)&msvcrt_fwrite, nullptr},
    {"fflush", 0, (void*)&msvcrt_fflush, nullptr},
    {"_itoa", 0, (void*)&msvcrt_itoa, nullptr},
    {"_ultoa", 0, (void*)&msvcrt_ultoa, nullptr},
};

u8* MEW4GCDECL msvcrt_iob_func(void) {
    return g_msvcrt_iob;
}

void msvcrt_init(void) {
    // The standard streams: FILE entries 0..2 of _iob, whose _file field names
    // the descriptor. It sits at offset 16 in the classic 32-byte FILE, and
    // _fileno reads it there, so stdout must not report descriptor 0.
    for (u32 i = 0; i < 3; i++)
        *(i32*)(g_msvcrt_iob + i * 32 + 16) = (i32)i;
    module_register_builtin("msvcrt.dll", g_msvcrt_exports,
                            (u32)ARRAY_SIZE(g_msvcrt_exports), 0, nullptr);
}

static bool host_file(const char* path) {
    if (!path || !*path)
        return false;
    struct stat st;
    if (stat(path, &st) == 0 && S_ISREG(st.st_mode))
        return true;
    char ci[1024];
    if (vfs_case_insensitive_lookup(path, ci, sizeof(ci)) &&
        stat(ci, &st) == 0 && S_ISREG(st.st_mode))
        return true;
    return false;
}

static bool vfs_file(const char* win_path) {
    char host[1024];
    if (!vfs_resolve(win_path, host, sizeof(host), false))
        return false;
    return host_file(host);
}

void msvcrt_init_fallback(const char* exe_dir) {
    if (MEW4G_BUILTIN_MSVCRT) {
        msvcrt_init();
        return;
    }

    auto dir_has_msvcrt = [](const char* dir) -> bool {
        if (!dir || !*dir)
            return false;
        char path[1024];
        snprintf(path, sizeof(path), "%s/msvcrt.dll", dir);
        if (host_file(path))
            return true;
        char ci[1024];
        return vfs_case_insensitive_lookup(path, ci, sizeof(ci)) && host_file(ci);
    };

    char pe_msvcrt[PATH_MAX];
    if (pe_path_lookup("msvcrt.dll", pe_msvcrt, sizeof(pe_msvcrt)) ||
        dir_has_msvcrt(exe_dir) ||
        host_file("msvcrt.dll") ||
        vfs_file("C:\\windows\\system32\\msvcrt.dll") ||
        vfs_file("C:\\gamedir\\msvcrt.dll")) {
        // A real Microsoft msvcrt is in use; native DLLs (d3dx9,
        // d3dcompiler) also expect the secure-CRT helpers.
        crt_extras_install();
        return;
    }

    LOG_DEBUG("msvcrt: no host msvcrt.dll found, installing builtin C++ EH");
    msvcrt_init();
}
