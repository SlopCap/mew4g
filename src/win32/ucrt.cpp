#include "win32/ucrt.h"
#include "config.h"
#include "core/common.h"
#include "core/fp_state.h"
#include "core/log.h"
#include "core/strings.h"
#include "core/sync.h"
#include "core/time.h"
#include "module/module.h"
#include "vfs/vfs.h"
#include "win32/crt_extras.h"
#include "win32/win32.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <sched.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

extern "C" {
u32 MEW4GAPI GetProcessHeap(void);
void* MEW4GAPI HeapAlloc(u32 heap, u32 flags, u32 size);
BOOL MEW4GAPI HeapFree(u32 heap, u32 flags, void* mem);
void* MEW4GAPI HeapReAlloc(u32 heap, u32 flags, void* mem, u32 size);
void MEW4GAPI ExitProcess(u32 code);
void MEW4GAPI ExitThread(u32 code);
void user32_note_d3d12_init_failed(void);
u32 MEW4GAPI CreateThread(void* sa, u32 stack, void* start, void* param, u32 flags, u32* tid);
u32 MEW4GAPI GetCurrentProcessId(void);
char* MEW4GAPI GetCommandLineA(void);
BOOL MEW4GAPI InitializeCriticalSectionEx(void* cs, u32 spin, u32 flags);

// Shared EH / math helpers already linked in msvcrt_eh.cpp, msvcrt_ci.S, crt_extras.cpp.
i32 MEW4GCDECL __CxxFrameHandler3(void*, void*, void*, void*);
void msvcrt_eh_throw(void* obj, void* info);
i32 MEW4GCDECL crt_except_handler4_common(void*, void*, void*, void*, void*, void*);
i32 MEW4GCDECL msvcrt_setjmp3_asm(void*, i32, ...);
void MEW4GCDECL msvcrt_longjmp_asm(void*, i32);
void mew4g_ftol2(void);
void msvcrt_CIatan2(void);
void msvcrt_CIpow(void);
void msvcrt_CIfmod(void);
void msvcrt_CIacos(void);
void ucrt_sse2_cos(void);
void ucrt_sse2_sin(void);
void ucrt_sse2_tan(void);
void ucrt_sse2_acos(void);
void ucrt_sse2_asin(void);
void ucrt_sse2_atan(void);
void ucrt_sse2_exp(void);
void ucrt_sse2_log(void);
void ucrt_sse2_log10(void);
void ucrt_sse2_sqrt(void);
void ucrt_sse2_pow(void);

double ucrt_ci_log10(double x) {
    HostFpCwGuard fp;
    return log10(x);
}
} // extern "C"

namespace {

// --- Heap ------------------------------------------------------------------

static void* MEW4GCDECL ucrt_malloc(u32 size) {
    return HeapAlloc(GetProcessHeap(), 0, size ? size : 1);
}

static void MEW4GCDECL ucrt_free(void* ptr) {
    if (ptr)
        HeapFree(GetProcessHeap(), 0, ptr);
}

static void* MEW4GCDECL ucrt_realloc(void* ptr, u32 size) {
    if (!ptr)
        return ucrt_malloc(size);
    if (!size) {
        ucrt_free(ptr);
        return nullptr;
    }
    return HeapReAlloc(GetProcessHeap(), 0, ptr, size);
}

static void* MEW4GCDECL ucrt_calloc(u32 count, u32 size) {
    u64 total = (u64)count * (u64)size;
    if (total > 0x7fffffffu)
        return nullptr;
    return HeapAlloc(GetProcessHeap(), 0x00000008u /* HEAP_ZERO_MEMORY */,
                     total ? (u32)total : 1);
}

static i32 g_new_mode = 0;
static i32 MEW4GCDECL ucrt_set_new_mode(i32 mode) {
    i32 prev = g_new_mode;
    g_new_mode = mode;
    return prev;
}

// --- VCRUNTIME140 ----------------------------------------------------------

static void MEW4GCDECL ucrt_purecall(void) {
    LOG_ERROR("vcruntime140: pure virtual call");
    ExitProcess(3);
}

static void MEW4GCDECL ucrt_terminate(void) {
    LOG_ERROR("ucrt: terminate()");
    ExitProcess(3);
}

static void* MEW4GCDECL ucrt_memcpy(void* dst, const void* src, u32 n) {
    return memcpy(dst, src, n);
}

static void* MEW4GCDECL ucrt_memmove(void* dst, const void* src, u32 n) {
    return memmove(dst, src, n);
}

static void* MEW4GCDECL ucrt_memset(void* dst, i32 v, u32 n) {
    return memset(dst, v, n);
}

static const void* MEW4GCDECL ucrt_memchr(const void* ptr, i32 v, u32 n) {
    return memchr(ptr, v, n);
}

static const char* MEW4GCDECL ucrt_strchr(const char* s, i32 c) {
    return s ? strchr(s, c) : nullptr;
}

static const char* MEW4GCDECL ucrt_strrchr(const char* s, i32 c) {
    return s ? strrchr(s, c) : nullptr;
}

static const char* MEW4GCDECL ucrt_strstr(const char* h, const char* n) {
    return (h && n) ? strstr(h, n) : nullptr;
}

static const u16* MEW4GCDECL ucrt_wcsstr(const u16* h, const u16* n) {
    if (!h || !n)
        return nullptr;
    if (!*n)
        return h;
    for (; *h; h++) {
        const u16* a = h;
        const u16* b = n;
        while (*a && *b && *a == *b) {
            a++;
            b++;
        }
        if (!*b)
            return h;
    }
    return nullptr;
}

static __thread void* g_se_translator = nullptr;
static void* MEW4GCDECL ucrt_set_se_translator(void* fn) {
    void* prev = g_se_translator;
    g_se_translator = fn;
    return prev;
}

struct RttiTypeDescriptor {
    u32 pvf_table;
    u32 spare;
    char name[1];
};

struct RttiBaseClassDescriptor {
    u32 type_desc;
    u32 num_contained_bases;
    i32 mdisp;
    i32 pdisp;
    i32 vdisp;
    u32 attributes;
};

struct RttiClassHierarchyDescriptor {
    u32 signature;
    u32 attributes;
    u32 num_base_classes;
    u32 base_class_array;
};

struct RttiCompleteObjectLocator {
    u32 signature;
    u32 offset;
    u32 cd_offset;
    u32 type_desc;
    u32 class_hierarchy;
};

static bool rtti_type_matches(u32 a_addr, u32 b_addr) {
    if (a_addr == b_addr)
        return true;
    if (!a_addr || !b_addr ||
        !is_guest_range((const void*)(uptr)a_addr, sizeof(RttiTypeDescriptor)) ||
        !is_guest_range((const void*)(uptr)b_addr, sizeof(RttiTypeDescriptor)))
        return false;
    const RttiTypeDescriptor* a = (const RttiTypeDescriptor*)(uptr)a_addr;
    const RttiTypeDescriptor* b = (const RttiTypeDescriptor*)(uptr)b_addr;
    return strcmp(a->name, b->name) == 0;
}

static void* MEW4GCDECL ucrt_rtdynamic_cast(void* inptr, i32 vfdelta, void* src_type,
                                            void* target_type, i32 is_ref) {
    (void)vfdelta;
    (void)src_type;
    (void)is_ref;
    if (!inptr || !target_type || !is_guest_range(inptr, 4))
        return nullptr;
    u32 vtable = *(const u32*)inptr;
    if (vtable < 4 || !is_guest_range((const void*)(uptr)(vtable - 4), 4))
        return nullptr;
    u32 loc_addr = *(const u32*)(uptr)(vtable - 4);
    if (!loc_addr || !is_guest_range((const void*)(uptr)loc_addr, sizeof(RttiCompleteObjectLocator)))
        return nullptr;
    const RttiCompleteObjectLocator* loc = (const RttiCompleteObjectLocator*)(uptr)loc_addr;
    u8* complete = (u8*)inptr - loc->offset;
    if (loc->cd_offset && is_guest_range((const u8*)inptr - loc->cd_offset, 4))
        complete -= *(const i32*)((const u8*)inptr - loc->cd_offset);
    if (!loc->class_hierarchy ||
        !is_guest_range((const void*)(uptr)loc->class_hierarchy,
                        sizeof(RttiClassHierarchyDescriptor)))
        return nullptr;
    const RttiClassHierarchyDescriptor* chd =
        (const RttiClassHierarchyDescriptor*)(uptr)loc->class_hierarchy;
    if (!chd->base_class_array || chd->num_base_classes == 0 || chd->num_base_classes > 1024)
        return nullptr;
    if (!is_guest_range((const void*)(uptr)chd->base_class_array,
                        chd->num_base_classes * sizeof(u32)))
        return nullptr;
    const u32* bases = (const u32*)(uptr)chd->base_class_array;
    u32 target_addr = (u32)(uptr)target_type;
    for (u32 i = 0; i < chd->num_base_classes; i++) {
        u32 b_addr = bases[i];
        if (!b_addr || !is_guest_range((const void*)(uptr)b_addr, sizeof(RttiBaseClassDescriptor)))
            continue;
        const RttiBaseClassDescriptor* b = (const RttiBaseClassDescriptor*)(uptr)b_addr;
        if (!rtti_type_matches(b->type_desc, target_addr))
            continue;
        u8* dst = complete + b->mdisp;
        if (b->pdisp >= 0) {
            u8* vbptr_loc = complete + b->pdisp;
            if (!is_guest_range(vbptr_loc, 4))
                return nullptr;
            u32 vbtable = *(const u32*)vbptr_loc;
            if (!is_guest_range((const void*)(uptr)(vbtable + b->vdisp), 4))
                return nullptr;
            dst = vbptr_loc + *(const i32*)(uptr)(vbtable + b->vdisp);
        }
        return dst;
    }
    return nullptr;
}

static void MEW4GAPI ucrt_cxx_throw(void* obj, void* info) {
    msvcrt_eh_throw(obj, info);
}

static BOOL MEW4GCDECL ucrt_vcrt_init_cs_ex(void* cs, u32 spin, u32 flags) {
    return InitializeCriticalSectionEx(cs, spin, flags);
}

// --- Runtime / startup / onexit -------------------------------------------

struct OnExitTable {
    u32 first;
    u32 last;
    u32 end;
};

typedef void(MEW4GCDECL* AtExitFn)(void);
typedef i32(MEW4GCDECL* InitTermEFn)(void);
typedef void(MEW4GCDECL* InitTermFn)(void);

static AtExitFn g_atexit_fns[256];
static u32 g_atexit_count = 0;
static mew4g_mutex_t g_atexit_lock = MEW4G_MUTEX_INITIALIZER;

static void ucrt_run_atexit(void) {
    for (;;) {
        AtExitFn fn = nullptr;
        mew4g_mutex_lock(&g_atexit_lock);
        if (g_atexit_count > 0)
            fn = g_atexit_fns[--g_atexit_count];
        mew4g_mutex_unlock(&g_atexit_lock);
        if (!fn)
            break;
        GuestCallFp fp;
        fn();
    }
}

static i32 MEW4GCDECL ucrt_initialize_onexit_table(OnExitTable* table) {
    if (!table)
        return -1;
    table->first = table->last = table->end = 0xffffffffu;
    return 0;
}

static i32 MEW4GCDECL ucrt_register_onexit_function(OnExitTable* table, void* fn) {
    (void)table;
    if (!fn)
        return 0;
    mew4g_mutex_lock(&g_atexit_lock);
    if (g_atexit_count < ARRAY_SIZE(g_atexit_fns))
        g_atexit_fns[g_atexit_count++] = (AtExitFn)fn;
    mew4g_mutex_unlock(&g_atexit_lock);
    return 0;
}

static i32 MEW4GCDECL ucrt_crt_atexit(void* fn) {
    return ucrt_register_onexit_function(nullptr, fn);
}

static void MEW4GCDECL ucrt_register_tls_atexit(void* fn) {
    (void)fn;
}

static void MEW4GCDECL ucrt_cexit(void) {
    ucrt_run_atexit();
}

static void MEW4GCDECL ucrt_c_exit(void) {}

static void MEW4GCDECL ucrt_exit(i32 code) {
    ucrt_run_atexit();
    ExitProcess((u32)code);
}

static void MEW4GCDECL ucrt__exit(i32 code) {
    ExitProcess((u32)code);
}

static void MEW4GCDECL ucrt_initterm(InitTermFn* start, InitTermFn* end) {
    if (!start || !end)
        return;
    for (InitTermFn* p = start; p < end; ++p) {
        if (*p) {
            GuestCallFp fp;
            (*p)();
        }
    }
}

static i32 MEW4GCDECL ucrt_initterm_e(InitTermEFn* start, InitTermEFn* end) {
    if (!start || !end)
        return 0;
    for (InitTermEFn* p = start; p < end; ++p) {
        if (*p) {
            GuestCallFp fp;
            i32 r = (*p)();
            if (r != 0)
                return r;
        }
    }
    return 0;
}

static i32 MEW4GCDECL ucrt_controlfp_s(u32* current, u32 new_val, u32 mask) {
    (void)new_val;
    (void)mask;
    if (current)
        *current = 0x0009001fu;
    return 0;
}

static char* MEW4GCDECL ucrt_get_narrow_winmain_cmdline(void) {
    char* cmd = GetCommandLineA();
    if (!cmd)
        return (char*)"";
    char* p = cmd;
    if (*p == '"') {
        p++;
        while (*p && *p != '"')
            p++;
        if (*p == '"')
            p++;
    } else {
        while (*p && *p != ' ' && *p != '\t')
            p++;
    }
    while (*p == ' ' || *p == '\t')
        p++;
    return p;
}

static i32 MEW4GCDECL ucrt_init_narrow_env(void) { return 0; }
static i32 MEW4GCDECL ucrt_configure_narrow_argv(i32 mode) {
    (void)mode;
    return 0;
}
static void MEW4GCDECL ucrt_set_app_type(i32 type) { (void)type; }
static i32 MEW4GCDECL ucrt_seh_filter_exe(u32 code, void* ep) {
    (void)code;
    (void)ep;
    return 0; // EXCEPTION_CONTINUE_SEARCH
}

// --- Stdio -----------------------------------------------------------------

struct UcrtFile {
    FILE* fp;
    bool owned;
};

static UcrtFile g_std_files[3];
static bool g_std_files_init = false;
static i32 g_commode = 0;

static UcrtFile* MEW4GCDECL ucrt_acrt_iob_func(u32 index) {
    if (!g_std_files_init) {
        g_std_files[0] = {stdin, false};
#if MEW4G_HIDE_GUEST_STDIO
        FILE* null_fp = fopen("/dev/null", "wb");
        g_std_files[1] = {null_fp ? null_fp : stdout, false};
        g_std_files[2] = {null_fp ? null_fp : stderr, false};
#else
        g_std_files[1] = {stdout, false};
        g_std_files[2] = {stderr, false};
#endif
        g_std_files_init = true;
    }
    return index < 3 ? &g_std_files[index] : &g_std_files[1];
}

static FILE* ucrt_fp(void* stream) {
    if (!stream)
        return nullptr;
    UcrtFile* f = (UcrtFile*)stream;
    return f->fp;
}

static void* MEW4GCDECL ucrt_fopen(const char* path, const char* mode) {
    if (!path || !mode)
        return nullptr;
    bool for_write = strchr(mode, 'w') || strchr(mode, 'a') || strchr(mode, '+');
    char host[1024];
    if (!vfs_resolve(path, host, sizeof(host), for_write))
        return nullptr;
    // Strip Windows-specific 't' / 'b' / 'c' / 'n' / 'S' / 'R' / 'T' / 'D' flags.
    char posix_mode[8];
    usize n = 0;
    for (const char* p = mode; *p && n + 1 < sizeof(posix_mode); p++) {
        if (*p == 'r' || *p == 'w' || *p == 'a' || *p == '+')
            posix_mode[n++] = *p;
    }
    posix_mode[n] = 0;
    if (!posix_mode[0])
        strcpy(posix_mode, "r");
    FILE* fp = fopen(host, posix_mode);
    if (!fp)
        return nullptr;
    UcrtFile* f = (UcrtFile*)calloc(1, sizeof(UcrtFile));
    if (!f) {
        fclose(fp);
        return nullptr;
    }
    f->fp = fp;
    f->owned = true;
    return f;
}

static void* MEW4GCDECL ucrt_tmpfile(void) {
    FILE* fp = tmpfile();
    if (!fp)
        return nullptr;
    UcrtFile* f = (UcrtFile*)calloc(1, sizeof(UcrtFile));
    if (!f) {
        fclose(fp);
        return nullptr;
    }
    f->fp = fp;
    f->owned = true;
    return f;
}

static i64 MEW4GCDECL ucrt_lseeki64(i32 fd, i64 offset, i32 origin) {
    if (fd < 0)
        return -1;
    off_t pos = lseek(fd, (off_t)offset, origin);
    return pos < 0 ? -1 : (i64)pos;
}

static void* MEW4GCDECL ucrt_freopen(const char* path, const char* mode, void* stream) {
    if (!stream || !path || !mode)
        return nullptr;
    UcrtFile* f = (UcrtFile*)stream;
    if (!f->fp)
        return nullptr;
    bool for_write = strchr(mode, 'w') || strchr(mode, 'a') || strchr(mode, '+');
    char host[1024];
    if (!vfs_resolve(path, host, sizeof(host), for_write))
        return nullptr;
    char posix_mode[8];
    usize n = 0;
    for (const char* p = mode; *p && n + 1 < sizeof(posix_mode); p++) {
        if (*p == 'r' || *p == 'w' || *p == 'a' || *p == '+')
            posix_mode[n++] = *p;
    }
    posix_mode[n] = 0;
    if (!posix_mode[0])
        strcpy(posix_mode, "r");
    FILE* reopened = freopen(host, posix_mode, f->fp);
    if (!reopened)
        return nullptr;
    f->fp = reopened;
    return stream;
}

static i32 MEW4GCDECL ucrt_fclose(void* stream) {
    if (!stream)
        return -1;
    UcrtFile* f = (UcrtFile*)stream;
    int r = f->fp ? fclose(f->fp) : 0;
    f->fp = nullptr;
    if (f->owned)
        free(f);
    return r;
}

static u32 MEW4GCDECL ucrt_fread(void* ptr, u32 size, u32 count, void* stream) {
    FILE* fp = ucrt_fp(stream);
    if (!fp || !ptr || !size || !count)
        return 0;
    return (u32)fread(ptr, size, count, fp);
}

static u32 MEW4GCDECL ucrt_fwrite(const void* ptr, u32 size, u32 count, void* stream) {
    FILE* fp = ucrt_fp(stream);
    if (!fp || !ptr || !size || !count)
        return 0;
    return (u32)fwrite(ptr, size, count, fp);
}

static i32 MEW4GCDECL ucrt_fseek(void* stream, i32 offset, i32 origin) {
    FILE* fp = ucrt_fp(stream);
    return fp ? fseek(fp, offset, origin) : -1;
}

static i32 MEW4GCDECL ucrt_ftell(void* stream) {
    FILE* fp = ucrt_fp(stream);
    return fp ? (i32)ftell(fp) : -1;
}

static void MEW4GCDECL ucrt_rewind(void* stream) {
    if (FILE* fp = ucrt_fp(stream))
        rewind(fp);
}

static i32 MEW4GCDECL ucrt_feof(void* stream) {
    FILE* fp = ucrt_fp(stream);
    return fp ? feof(fp) : 0;
}

static i32 MEW4GCDECL ucrt_ferror(void* stream) {
    FILE* fp = ucrt_fp(stream);
    return fp ? ferror(fp) : 0;
}

static i32 MEW4GCDECL ucrt_fflush(void* stream) {
    if (!stream)
        return fflush(nullptr);
    FILE* fp = ucrt_fp(stream);
    return fp ? fflush(fp) : 0;
}

static i32 MEW4GCDECL ucrt_flushall(void) {
    fflush(nullptr);
    return 0;
}

static i32 MEW4GCDECL ucrt_set_fmode(i32 mode) {
    (void)mode;
    return 0;
}

static i32* MEW4GCDECL ucrt_p_commode(void) {
    return &g_commode;
}

static i32 MEW4GCDECL ucrt_stdio_common_vsprintf(u64 options, char* buf, u32 count,
                                                 const char* fmt, void* locale,
                                                 va_list args) {
    (void)locale;
    if (!fmt)
        return -1;
    // _CRT_INTERNAL_PRINTF_STANDARD_SNPRINTF_BEHAVIOR = 0x2
    // _CRT_INTERNAL_PRINTF_LEGACY_VSPRINTF_NULL_TERMINATION = 0x1
    i32 n = crt_narrow_vformat(buf, buf ? count : 0, fmt, args);
    if (!buf || count == 0)
        return n;
    if ((options & 0x2ull) == 0 && (u32)n >= count)
        return -1;
    return n;
}

static i32 MEW4GCDECL ucrt_stdio_common_vsnprintf_s(u64 options, char* buf, u32 buf_count,
                                                    u32 max_count, const char* fmt,
                                                    void* locale, va_list args) {
    (void)options;
    (void)locale;
    if (!fmt)
        return -1;
    u32 limit = buf_count;
    if (max_count != 0xffffffffu && max_count + 1 < limit)
        limit = max_count + 1;
    i32 n = crt_narrow_vformat(buf, buf ? limit : 0, fmt, args);
    if (!buf || limit == 0)
        return n;
    if ((u32)n >= limit)
        return max_count == 0xffffffffu ? -1 : (i32)(limit - 1);
    return n;
}

static i32 MEW4GCDECL ucrt_stdio_common_vfprintf(u64 options, void* stream, const char* fmt,
                                                 void* locale, va_list args) {
    (void)options;
    (void)locale;
    FILE* fp = ucrt_fp(stream);
    if (!fp || !fmt)
        return -1;
    char tmp[4096];
    i32 n = crt_narrow_vformat(tmp, sizeof(tmp), fmt, args);
    if (n < 0)
        return -1;
    usize write_len = (usize)n < sizeof(tmp) ? (usize)n : sizeof(tmp) - 1;
    fwrite(tmp, 1, write_len, fp);
    return (i32)write_len;
}

static i32 MEW4GCDECL ucrt_stdio_common_vsscanf(u64 options, const char* buf, u32 count,
                                                const char* fmt, void* locale,
                                                va_list args) {
    (void)options;
    (void)locale;
    if (!buf || !fmt)
        return -1;
    if (count == 0xffffffffu)
        return vsscanf(buf, fmt, args);
    char* copy = (char*)malloc((usize)count + 1);
    if (!copy)
        return -1;
    memcpy(copy, buf, count);
    copy[count] = 0;
    i32 r = vsscanf(copy, fmt, args);
    free(copy);
    return r;
}

static i32 MEW4GCDECL ucrt_stdio_common_vfscanf(u64 options, void* stream, const char* fmt,
                                                void* locale, va_list args) {
    (void)options;
    (void)locale;
    FILE* fp = ucrt_fp(stream);
    if (!fp || !fmt)
        return -1;
    return vfscanf(fp, fmt, args);
}

static i32 MEW4GCDECL ucrt_stdio_common_vswscanf(u64 options, const u16* buf, u32 count,
                                                 const u16* fmt, void* locale,
                                                 va_list args) {
    (void)options;
    (void)locale;
    if (!buf || !fmt)
        return -1;
    char sbuf[1024], sfmt[256];
    i32 slen = count == 0xffffffffu ? -1 : (i32)count;
    utf16_to_utf8(buf, slen, sbuf, sizeof(sbuf));
    utf16_to_utf8(fmt, -1, sfmt, sizeof(sfmt));
    return vsscanf(sbuf, sfmt, args);
}

// --- Strings & Convert -----------------------------------------------------

static char* MEW4GCDECL ucrt_strncat(char* dst, const char* src, u32 n) {
    return (dst && src) ? strncat(dst, src, n) : dst;
}
static char* MEW4GCDECL ucrt_strncpy(char* dst, const char* src, u32 n) {
    return (dst && src) ? strncpy(dst, src, n) : dst;
}
static char* MEW4GCDECL ucrt_strdup(const char* s) {
    if (!s)
        return nullptr;
    usize len = strlen(s) + 1;
    char* p = (char*)ucrt_malloc((u32)len);
    if (p)
        memcpy(p, s, len);
    return p;
}
static i32 MEW4GCDECL ucrt_strnicmp(const char* a, const char* b, u32 n) {
    return strncasecmp(a ? a : "", b ? b : "", n);
}
static i32 MEW4GCDECL ucrt_stricmp(const char* a, const char* b) {
    return strcasecmp(a ? a : "", b ? b : "");
}
static i32 MEW4GCDECL ucrt_memicmp(const void* a, const void* b, u32 n) {
    const u8* pa = (const u8*)a;
    const u8* pb = (const u8*)b;
    for (u32 i = 0; i < n; i++) {
        int ca = tolower(pa[i]);
        int cb = tolower(pb[i]);
        if (ca != cb)
            return ca - cb;
    }
    return 0;
}
static i32 MEW4GCDECL ucrt_toupper(i32 c) { return toupper(c & 0xff); }
static i32 MEW4GCDECL ucrt_tolower(i32 c) { return tolower(c & 0xff); }
static i32 MEW4GCDECL ucrt_isgraph(i32 c) { return isgraph(c & 0xff); }
static i32 MEW4GCDECL ucrt_isspace(i32 c) { return isspace(c & 0xff); }
static i32 MEW4GCDECL ucrt_islower(i32 c) { return islower(c & 0xff); }
static i32 MEW4GCDECL ucrt_isupper(i32 c) { return isupper(c & 0xff); }
static i32 MEW4GCDECL ucrt_isalpha(i32 c) { return isalpha(c & 0xff); }
static i32 MEW4GCDECL ucrt_isalnum(i32 c) { return isalnum(c & 0xff); }
static i32 MEW4GCDECL ucrt_isdigit(i32 c) { return isdigit(c & 0xff); }
static i32 MEW4GCDECL ucrt_isxdigit(i32 c) { return isxdigit(c & 0xff); }
static i32 MEW4GCDECL ucrt_strcpy_s(char* dst, u32 size, const char* src) {
    if (!dst || !src || size == 0)
        return 22; // EINVAL
    usize len = strlen(src);
    if (len + 1 > size) {
        dst[0] = 0;
        return 34; // ERANGE
    }
    memcpy(dst, src, len + 1);
    return 0;
}
static const char* MEW4GCDECL ucrt_strpbrk(const char* s, const char* acc) {
    return (s && acc) ? strpbrk(s, acc) : nullptr;
}
static i32 MEW4GCDECL ucrt_strncmp(const char* a, const char* b, u32 n) {
    return strncmp(a ? a : "", b ? b : "", n);
}
static char* MEW4GCDECL ucrt_strtok(char* s, const char* delim) {
    return strtok(s, delim);
}
static i32 MEW4GCDECL ucrt_isprint(i32 c) { return isprint(c & 0xff); }

static i32 MEW4GCDECL ucrt_atoi(const char* s) { return s ? atoi(s) : 0; }
static i32 MEW4GCDECL ucrt_atol(const char* s) { return s ? (i32)atol(s) : 0; }
static i32 MEW4GCDECL ucrt_strtol(const char* s, char** endp, i32 base) {
    if (!s)
        return 0;
    return (i32)strtol(s, endp, base);
}
static i64 MEW4GCDECL ucrt_strtoll(const char* s, char** endp, i32 base) {
    if (!s)
        return 0;
    return (i64)strtoll(s, endp, base);
}
static u32 MEW4GCDECL ucrt_strtoul(const char* s, char** endp, i32 base) {
    if (!s)
        return 0;
    return (u32)strtoul(s, endp, base);
}
static double MEW4GCDECL ucrt_atof(const char* s) { return s ? atof(s) : 0.0; }
static u32 MEW4GCDECL ucrt_wcstombs(char* dst, const u16* src, u32 n) {
    if (!src)
        return 0xffffffffu;
    if (!dst) {
        i32 len = utf16_to_utf8(src, -1, nullptr, 0);
        return len < 0 ? 0xffffffffu : (u32)len;
    }
    i32 len = utf16_to_utf8(src, -1, dst, (i32)n);
    return len < 0 ? 0xffffffffu : (u32)len;
}
static char* MEW4GCDECL ucrt_ltoa(i32 value, char* buf, i32 radix) {
    if (!buf || radix < 2 || radix > 36)
        return buf;
    char tmp[36];
    u32 pos = 0;
    bool neg = value < 0 && radix == 10;
    u32 v = neg ? (u32)(-(i64)value) : (u32)value;
    do {
        u32 d = v % (u32)radix;
        tmp[pos++] = (char)(d < 10 ? '0' + d : 'a' + (d - 10));
        v /= (u32)radix;
    } while (v);
    u32 out = 0;
    if (neg)
        buf[out++] = '-';
    while (pos)
        buf[out++] = tmp[--pos];
    buf[out] = 0;
    return buf;
}

// --- Time ------------------------------------------------------------------

static i32 MEW4GCDECL ucrt_time32(i32* out) {
    i32 t = (i32)time(nullptr);
    if (out)
        *out = t;
    return t;
}

static __thread struct tm g_ucrt_tm;
static struct tm* MEW4GCDECL ucrt_localtime32(const i32* t) {
    time_t v = t ? (time_t)*t : time(nullptr);
    localtime_r(&v, &g_ucrt_tm);
    return &g_ucrt_tm;
}

static __thread char g_ucrt_ctime[32];
static char* MEW4GCDECL ucrt_ctime32(const i32* t) {
    time_t v = t ? (time_t)*t : time(nullptr);
    ctime_r(&v, g_ucrt_ctime);
    return g_ucrt_ctime;
}

static i32 MEW4GCDECL ucrt_clock(void) {
    return (i32)time_get_tick_count64();
}

// --- Math ------------------------------------------------------------------

static double MEW4GCDECL ucrt_floor(double x) { HostFpCwGuard fp; return floor(x); }
static double MEW4GCDECL ucrt_ceil(double x) { HostFpCwGuard fp; return ceil(x); }
static double MEW4GCDECL ucrt_ldexp(double x, i32 exp) { HostFpCwGuard fp; return ldexp(x, exp); }
static i32 MEW4GCDECL ucrt_isnan(double x) { return isnan(x) ? 1 : 0; }
static void MEW4GCDECL ucrt_setusermatherr(void* fn) { (void)fn; }
static double MEW4GCDECL ucrt_except1(u32 flags, u32 opcode, double arg, double res,
                                      u32 cw, void* p) {
    (void)flags; (void)opcode; (void)arg; (void)cw; (void)p;
    return res;
}

// --- Utility & Locale ------------------------------------------------------

typedef i32(MEW4GCDECL* CmpFn)(const void*, const void*);
static __thread CmpFn g_ucrt_cmp;
static int ucrt_cmp_trampoline(const void* a, const void* b) {
    GuestCallFp fp;
    return g_ucrt_cmp(a, b);
}

static void MEW4GCDECL ucrt_qsort(void* base, u32 num, u32 size, CmpFn cmp) {
    if (!base || !num || !size || !cmp)
        return;
    CmpFn prev = g_ucrt_cmp;
    g_ucrt_cmp = cmp;
    qsort(base, num, size, ucrt_cmp_trampoline);
    g_ucrt_cmp = prev;
}

static void* MEW4GCDECL ucrt_bsearch(const void* key, const void* base, u32 num,
                                     u32 size, CmpFn cmp) {
    if (!key || !base || !num || !size || !cmp)
        return nullptr;
    CmpFn prev = g_ucrt_cmp;
    g_ucrt_cmp = cmp;
    void* r = bsearch(key, base, num, size, ucrt_cmp_trampoline);
    g_ucrt_cmp = prev;
    return r;
}

static __thread u32 g_ucrt_rand_seed = 1;
static void MEW4GCDECL ucrt_srand(u32 seed) { g_ucrt_rand_seed = seed; }
static i32 MEW4GCDECL ucrt_rand(void) {
    g_ucrt_rand_seed = g_ucrt_rand_seed * 214013u + 2531011u;
    return (i32)((g_ucrt_rand_seed >> 16) & 0x7fffu);
}

static i32 MEW4GCDECL ucrt_configthreadlocale(i32 flag) {
    (void)flag;
    return 2; // _DISABLE_PER_THREAD_LOCALE
}

static u32 MEW4GCDECL ucrt_lc_codepage_func(void) {
    return 0; // CP_ACP
}

// --- Additional VCRUNTIME140 / UCRT helpers --------------------------------

struct StdExceptionData {
    const char* what;
    u8 do_free;
};

static i32 MEW4GCDECL ucrt_memcmp(const void* a, const void* b, u32 n) {
    return memcmp(a, b, n);
}

static void MEW4GCDECL ucrt_std_exception_copy(const StdExceptionData* from,
                                               StdExceptionData* to) {
    if (!to)
        return;
    to->what = nullptr;
    to->do_free = 0;
    if (!from || !from->what)
        return;
    if (from->do_free) {
        usize len = strlen(from->what) + 1;
        char* copy = (char*)ucrt_malloc((u32)len);
        if (copy) {
            memcpy(copy, from->what, len);
            to->what = copy;
            to->do_free = 1;
        }
    } else {
        to->what = from->what;
        to->do_free = 0;
    }
}

static void MEW4GCDECL ucrt_std_exception_destroy(StdExceptionData* data) {
    if (!data)
        return;
    if (data->do_free && data->what)
        ucrt_free((void*)data->what);
    data->what = nullptr;
    data->do_free = 0;
}

static void MEW4GCDECL ucrt_std_type_info_destroy_list(void* root) {
    (void)root;
}

static i32 MEW4GCDECL ucrt_callnewh(u32 size) {
    (void)size;
    return 0;
}

static void MEW4GCDECL ucrt_abort(void) {
    LOG_ERROR("ucrt: abort()");
    ExitProcess(3);
}

static u32 MEW4GCDECL ucrt_beginthreadex(void* security, u32 stack_size,
                                         void* start_address, void* arglist,
                                         u32 initflag, u32* thrdaddr) {
    return CreateThread(security, stack_size, start_address, arglist, initflag, thrdaddr);
}

static void MEW4GCDECL ucrt_endthreadex(u32 retval) {
    ExitThread(retval);
}

static i32 MEW4GCDECL ucrt_getpid(void) {
    return (i32)GetCurrentProcessId();
}

static i32 MEW4GCDECL ucrt_execute_onexit_table(void* table) {
    (void)table;
    return 0;
}

static i32 MEW4GCDECL ucrt_seh_filter_dll(u32 code, void* ep) {
    (void)code;
    (void)ep;
    return 0;
}

static i32 g_ucrt_errno = 0;
static i32* MEW4GCDECL ucrt_errno(void) {
    g_ucrt_errno = errno;
    return &g_ucrt_errno;
}

static void MEW4GCDECL ucrt_invalid_param_noreturn(void) {
    LOG_ERROR("ucrt: _invalid_parameter_noinfo_noreturn");
    ExitProcess(3);
}

static u32 MEW4GCDECL ucrt_set_abort_behavior(u32 flags, u32 mask) {
    (void)flags;
    (void)mask;
    return 0;
}

static void* MEW4GCDECL ucrt_signal(i32 sig, void* func) {
    (void)sig;
    (void)func;
    return nullptr;
}

static u32 MEW4GCDECL ucrt_strlen(const char* s) { return s ? (u32)strlen(s) : 0; }
static u32 MEW4GCDECL ucrt_wcslen(const u16* s) {
    u32 n = 0;
    while (s && s[n])
        n++;
    return n;
}
static u32 MEW4GCDECL ucrt_strspn(const char* s, const char* accept) {
    return (s && accept) ? (u32)strspn(s, accept) : 0;
}
static u32 MEW4GCDECL ucrt_strcspn(const char* s, const char* reject) {
    return (s && reject) ? (u32)strcspn(s, reject) : 0;
}
static char* MEW4GCDECL ucrt_strcat(char* dst, const char* src) {
    return (dst && src) ? strcat(dst, src) : dst;
}
static char* MEW4GCDECL ucrt_strcpy(char* dst, const char* src) {
    return (dst && src) ? strcpy(dst, src) : dst;
}

static i32 MEW4GCDECL ucrt_fputs(const char* s, void* stream) {
    FILE* fp = ucrt_fp(stream);
    return (fp && s) ? fputs(s, fp) : -1;
}
static i32 MEW4GCDECL ucrt_fputc(i32 c, void* stream) {
    FILE* fp = ucrt_fp(stream);
    return fp ? fputc(c, fp) : -1;
}
static i32 MEW4GCDECL ucrt_fgetc(void* stream) {
    FILE* fp = ucrt_fp(stream);
    return fp ? fgetc(fp) : -1;
}
static i32 MEW4GCDECL ucrt_ungetc(i32 c, void* stream) {
    FILE* fp = ucrt_fp(stream);
    return fp ? ungetc(c, fp) : -1;
}
static char* MEW4GCDECL ucrt_fgets(char* buf, i32 n, void* stream) {
    FILE* fp = ucrt_fp(stream);
    return (fp && buf && n > 0) ? fgets(buf, n, fp) : nullptr;
}
static i32 MEW4GCDECL ucrt_fileno(void* stream) {
    FILE* fp = ucrt_fp(stream);
    return fp ? fileno(fp) : -1;
}
static i32 MEW4GCDECL ucrt_read(i32 fd, void* buf, u32 count) {
    if (fd < 0 || !buf)
        return -1;
    ssize_t n = read(fd, buf, count);
    return n < 0 ? -1 : (i32)n;
}
static i32 MEW4GCDECL ucrt_write(i32 fd, const void* buf, u32 count) {
    if (fd < 0 || (!buf && count))
        return -1;
    ssize_t n = write(fd, buf, count);
    return n < 0 ? -1 : (i32)n;
}
static i32 MEW4GCDECL ucrt_close(i32 fd) {
    return fd < 0 ? -1 : close(fd);
}
static i32 MEW4GCDECL ucrt_open(const char* path, i32 flags, ...) {
    if (!path)
        return -1;
    // _O_RDONLY=0, _O_WRONLY=1, _O_RDWR=2, _O_APPEND=8,
    // _O_CREAT=0x100, _O_TRUNC=0x200, _O_EXCL=0x400
    bool for_write = (flags & 3) != 0 || (flags & 0x700) != 0;
    char host[1024];
    if (!vfs_resolve(path, host, sizeof(host), for_write))
        return -1;
    int host_flags = 0;
    switch (flags & 3) {
    case 1: host_flags = O_WRONLY; break;
    case 2: host_flags = O_RDWR; break;
    default: host_flags = O_RDONLY; break;
    }
    if (flags & 0x100) host_flags |= O_CREAT;
    if (flags & 0x200) host_flags |= O_TRUNC;
    if (flags & 0x8) host_flags |= O_APPEND;
    if (flags & 0x400) host_flags |= O_EXCL;
    int posix_mode = 0666;
    if (flags & 0x100) {
        va_list ap;
        va_start(ap, flags);
        int pmode = va_arg(ap, int);
        va_end(ap);
        // Map Windows _S_IREAD (0400) / _S_IWRITE (0200) without creating
        // unreadable write-only files on POSIX.
        posix_mode = (pmode & 0200) ? 0666 : 0444;
    }
    return open(host, host_flags, posix_mode);
}
static i32 MEW4GCDECL ucrt_fseeki64(void* stream, i64 off, i32 origin) {
    FILE* fp = ucrt_fp(stream);
    return fp ? fseeko(fp, (off_t)off, origin) : -1;
}
static i32 MEW4GCDECL ucrt_fgetpos(void* stream, i64* pos) {
    FILE* fp = ucrt_fp(stream);
    if (!fp || !pos)
        return -1;
    off_t cur = ftello(fp);
    if (cur < 0)
        return -1;
    *pos = (i64)cur;
    return 0;
}
static i32 MEW4GCDECL ucrt_fsetpos(void* stream, const i64* pos) {
    FILE* fp = ucrt_fp(stream);
    if (!fp || !pos)
        return -1;
    return fseeko(fp, (off_t)*pos, SEEK_SET);
}
static i32 MEW4GCDECL ucrt_setvbuf(void* stream, char* buf, i32 mode, u32 size) {
    FILE* fp = ucrt_fp(stream);
    return fp ? setvbuf(fp, buf, mode, size) : -1;
}
static i32 MEW4GCDECL ucrt_get_stream_buffer_pointers(void* stream, char*** base,
                                                      char*** ptr, i32** cnt) {
    (void)stream;
    if (base) *base = nullptr;
    if (ptr) *ptr = nullptr;
    if (cnt) *cnt = nullptr;
    return 0;
}
static void* MEW4GCDECL ucrt_popen(const char* cmd, const char* mode) {
    (void)cmd;
    (void)mode;
    return nullptr;
}
static i32 MEW4GCDECL ucrt_pclose(void* stream) {
    return ucrt_fclose(stream);
}

// Win32 _stat64 layout (48 bytes on x86).
struct WinStat64 {
    u32 st_dev;
    u16 st_ino;
    u16 st_mode;
    i16 st_nlink;
    i16 st_uid;
    i16 st_gid;
    u16 pad0;
    u32 st_rdev;
    u32 pad1;
    i64 st_size;
    i64 st_atime_;
    i64 st_mtime_;
    i64 st_ctime_;
};

static void ucrt_fill_stat64(WinStat64* out, const struct stat* st);

static i32 MEW4GCDECL ucrt_wstat64(const u16* wpath, WinStat64* out) {
    if (!wpath || !out)
        return -1;
    char utf8[1024];
    utf16_to_utf8(wpath, -1, utf8, sizeof(utf8));
    char host[1024];
    if (!vfs_resolve(utf8, host, sizeof(host), false))
        return -1;
    struct stat st;
    if (stat(host, &st) != 0)
        return -1;
    ucrt_fill_stat64(out, &st);
    return 0;
}

static i32 MEW4GCDECL ucrt_wmkdir(const u16* wpath) {
    if (!wpath)
        return -1;
    char utf8[1024];
    utf16_to_utf8(wpath, -1, utf8, sizeof(utf8));
    char host[1024];
    if (!vfs_resolve(utf8, host, sizeof(host), true))
        return -1;
    return mkdir(host, 0755) == 0 || errno == EEXIST ? 0 : -1;
}

static void MEW4GCDECL ucrt_lock_file(void* stream) { (void)stream; }
static void MEW4GCDECL ucrt_unlock_file(void* stream) { (void)stream; }

static i64 MEW4GCDECL ucrt_time64(i64* out) {
    i64 now = (i64)time(nullptr);
    if (out)
        *out = now;
    return now;
}

static struct tm g_ucrt_tm64 = {};
static __thread struct tm g_ucrt_gmtime64_tm = {};
static struct tm* MEW4GCDECL ucrt_localtime64(const i64* t) {
    time_t tt = t ? (time_t)*t : time(nullptr);
    localtime_r(&tt, &g_ucrt_tm64);
    return &g_ucrt_tm64;
}
static struct tm* MEW4GCDECL ucrt_gmtime64(const i64* t) {
    time_t tt = t ? (time_t)*t : time(nullptr);
    gmtime_r(&tt, &g_ucrt_gmtime64_tm);
    return &g_ucrt_gmtime64_tm;
}
static i32 MEW4GCDECL ucrt_gmtime64_s(struct tm* out, const i64* t) {
    if (!out || !t)
        return 22; // EINVAL
    time_t tt = (time_t)*t;
    if (!gmtime_r(&tt, out))
        return 22;
    return 0;
}
static i64 MEW4GCDECL ucrt_mktime64(struct tm* t) {
    if (!t)
        return -1;
    return (i64)mktime(t);
}

static u32 MEW4GCDECL ucrt_strftime(char* dst, u32 maxsize, const char* fmt,
                                    const struct tm* tmptr) {
    if (!dst || !maxsize || !fmt || !tmptr)
        return 0;
    return (u32)strftime(dst, maxsize, fmt, tmptr);
}

static u16* ucrt_wide_ascii_alloc(const char* s) {
    if (!s)
        return nullptr;
    usize n = strlen(s) + 1;
    u16* out = (u16*)ucrt_malloc((u32)(n * sizeof(u16)));
    if (!out)
        return nullptr;
    for (usize i = 0; i < n; i++)
        out[i] = (u8)s[i];
    return out;
}

static u16* MEW4GCDECL ucrt_w_getdays(void) {
    return ucrt_wide_ascii_alloc(
        ":Sun:Sunday:Mon:Monday:Tue:Tuesday:Wed:Wednesday"
        ":Thu:Thursday:Fri:Friday:Sat:Saturday");
}

static u16* MEW4GCDECL ucrt_w_getmonths(void) {
    return ucrt_wide_ascii_alloc(
        ":Jan:January:Feb:February:Mar:March:Apr:April:May:May:Jun:June"
        ":Jul:July:Aug:August:Sep:September:Oct:October:Nov:November:Dec:December");
}

static const char* MEW4GCDECL ucrt_getenv(const char* name) {
    return name ? getenv(name) : nullptr;
}

static char* MEW4GCDECL ucrt_strerror(i32 err) {
    const char* s = strerror(err);
    return (char*)(s ? s : "Unknown error");
}
static i32 g_ucrt_sys_nerr = 140;
static i32* MEW4GCDECL ucrt_sys_nerr(void) {
    return &g_ucrt_sys_nerr;
}

static void ucrt_fill_stat64(WinStat64* out, const struct stat* st) {
    memset(out, 0, sizeof(*out));
    out->st_dev = (u32)st->st_dev;
    out->st_ino = (u16)st->st_ino;
    out->st_mode = (u16)(S_ISDIR(st->st_mode) ? 0040777 : 0100666);
    out->st_nlink = (i16)st->st_nlink;
    out->st_uid = (i16)st->st_uid;
    out->st_gid = (i16)st->st_gid;
    out->st_rdev = (u32)st->st_rdev;
    out->st_size = (i64)st->st_size;
    out->st_atime_ = (i64)st->st_atime;
    out->st_mtime_ = (i64)st->st_mtime;
    out->st_ctime_ = (i64)st->st_ctime;
}

static i32 MEW4GCDECL ucrt_stat64(const char* path, WinStat64* out) {
    if (!path || !out)
        return -1;
    char host[1024];
    if (!vfs_resolve(path, host, sizeof(host), false))
        return -1;
    struct stat st;
    if (stat(host, &st) != 0)
        return -1;
    ucrt_fill_stat64(out, &st);
    return 0;
}

static i32 MEW4GCDECL ucrt_fstat64(i32 fd, WinStat64* out) {
    if (fd < 0 || !out)
        return -1;
    struct stat st;
    if (fstat(fd, &st) != 0)
        return -1;
    ucrt_fill_stat64(out, &st);
    return 0;
}

static i32 MEW4GCDECL ucrt_remove(const char* path) {
    if (!path)
        return -1;
    char host[1024];
    if (!vfs_resolve(path, host, sizeof(host), true))
        return -1;
    return remove(host);
}

static i16 MEW4GCDECL ucrt_fdclass(float x) {
    int c = fpclassify(x);
    if (c == FP_INFINITE) return 1;
    if (c == FP_NAN) return 2;
    if (c == FP_ZERO) return 0;
    if (c == FP_SUBNORMAL) return -2;
    return -1;
}
static i16 MEW4GCDECL ucrt_dclass(double x) {
    int c = fpclassify(x);
    if (c == FP_INFINITE) return 1;
    if (c == FP_NAN) return 2;
    if (c == FP_ZERO) return 0;
    if (c == FP_SUBNORMAL) return -2;
    return -1;
}
static i32 MEW4GCDECL ucrt_fdsign(float x) { return signbit(x) ? 1 : 0; }
static i32 MEW4GCDECL ucrt_dsign(double x) { return signbit(x) ? 1 : 0; }

static double MEW4GCDECL ucrt_strtod(const char* s, char** endp) {
    return s ? strtod(s, endp) : 0.0;
}
static float MEW4GCDECL ucrt_strtof(const char* s, char** endp) {
    return s ? strtof(s, endp) : 0.0f;
}

// --- MSVCP140 minimal builtin ----------------------------------------------

static i32 g_msvcp_id_cnt = 3;
static u32 g_msvcp_codecvt_id = 1;
static u32 g_msvcp_codecvt_wchar_id = 2;
static u32 g_msvcp_ctype_id = 3;
static i64 g_msvcp_badoff = -1;
static u32 g_msvcp_dummy_locimp[16] = {};
static u32 g_msvcp_static_locale[2] = {};
static u32 g_msvcp_cout_obj[0x40] = {};
static u32 g_msvcp_cout_vbtable[2] = {0, 0x50};
static u32 g_msvcp_dummy_facet[8] = {};
static bool g_msvcp_globals_ready = false;

static void MEW4GCDECL msvcp_xlength_error(const char* msg) {
    LOG_ERROR("msvcp140: length_error: %s", msg ? msg : "");
    ExitProcess(3);
}
static void MEW4GCDECL msvcp_xout_of_range(const char* msg) {
    LOG_ERROR("msvcp140: out_of_range: %s", msg ? msg : "");
    ExitProcess(3);
}
static void MEW4GCDECL msvcp_xbad_alloc(void) {
    LOG_ERROR("msvcp140: bad_alloc");
    ExitProcess(3);
}
static void MEW4GCDECL msvcp_xbad_function_call(void) {
    LOG_ERROR("msvcp140: bad_function_call");
    ExitProcess(3);
}
static const char* MEW4GCDECL msvcp_syserror_map(i32 err) {
    const char* s = strerror(err);
    return s ? s : "unknown error";
}
static i32 MEW4GCDECL msvcp_winerror_map(i32 err) { return err; }
static u32 MEW4GCDECL msvcp_winerror_message(u32 err, char* buf, u32 cap) {
    if (!buf || !cap)
        return 0;
    int n = snprintf(buf, cap, "winerror %u", err);
    return n > 0 ? (u32)n : 0;
}
static void MEW4GCDECL msvcp_mtx_init_in_situ(void* mtx, i32 type) {
    (void)type;
    if (mtx)
        memset(mtx, 0, 48);
}
static void MEW4GCDECL msvcp_mtx_destroy_in_situ(void* mtx) { (void)mtx; }
static i32 MEW4GCDECL msvcp_execute_once(u32* flag,
                                         BOOL (MEW4GAPI *fn)(void*, void*, void**),
                                         void* arg) {
    if (!flag || !fn)
        return 0;
    if (__atomic_load_n(flag, __ATOMIC_ACQUIRE) == 2)
        return 1;
    u32 expected = 0;
    if (__atomic_compare_exchange_n(flag, &expected, 1, false,
                                    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        void* ctx = nullptr;
        BOOL ok = fn(flag, arg, &ctx);
        __atomic_store_n(flag, ok ? 2u : 0u, __ATOMIC_RELEASE);
        return ok ? 1 : 0;
    }
    while (__atomic_load_n(flag, __ATOMIC_ACQUIRE) == 1)
        sched_yield();
    return __atomic_load_n(flag, __ATOMIC_ACQUIRE) == 2 ? 1 : 0;
}
static void* __attribute__((thiscall, force_align_arg_pointer))
msvcp_lockit_ctor(void* self, i32 kind) {
    (void)kind;
    return self;
}
static void __attribute__((thiscall, force_align_arg_pointer))
msvcp_lockit_dtor(void* self) { (void)self; }

static void* MEW4GCDECL msvcp_fiopen(const char* path, i32 mode, i32 prot) {
    (void)prot;
    if (!path)
        return nullptr;
    bool in = (mode & 1) != 0;
    bool out = (mode & 2) != 0;
    bool app = (mode & 8) != 0;
    bool trunc = (mode & 16) != 0;
    const char* m = "rb";
    if (app) m = in ? "a+b" : "ab";
    else if (out && in) m = trunc ? "w+b" : "r+b";
    else if (out) m = "wb";
    return ucrt_fopen(path, m);
}
static void msvcp_ensure_globals(void);
static void msvcp_init_ios_base_fields(u8* base);

static void* MEW4GCDECL msvcp_getgloballocale(void) {
    msvcp_ensure_globals();
    return g_msvcp_dummy_locimp;
}
static u32 MEW4GCDECL msvcp_codecvt_getcat(void** pfacet, void* ploc) {
    (void)ploc;
    msvcp_ensure_globals();
    if (pfacet)
        *pfacet = g_msvcp_dummy_facet;
    return 2;
}
static void* __attribute__((thiscall, force_align_arg_pointer))
msvcp_ios_base_ctor(void* self) {
    return self;
}
static void __attribute__((thiscall, force_align_arg_pointer))
msvcp_ios_base_dtor(void* self) { (void)self; }
static void __attribute__((thiscall, force_align_arg_pointer))
msvcp_basic_ios_init(void* self, void* sb, u8 isstd) {
    (void)isstd;
    if (!self)
        return;
    msvcp_ensure_globals();
    u8* base = (u8*)self;
    msvcp_init_ios_base_fields(base);
    *(u32*)(base + 0x38) = (u32)(uptr)sb;
    *(u32*)(base + 0x3c) = 0;
    *(u16*)(base + 0x40) = 0x20;
}
static void __attribute__((thiscall, force_align_arg_pointer))
msvcp_basic_ios_clear(void* self, i32 state, u8 reraise) {
    (void)reraise;
    if (!self)
        return;
    *(u32*)((u8*)self + 0x0c) = (u32)state;
}
static void* __attribute__((thiscall, force_align_arg_pointer))
msvcp_streambuf_ctor(void* self) { return self; }
static void __attribute__((thiscall, force_align_arg_pointer))
msvcp_streambuf_dtor(void* self) { (void)self; }
static void* __attribute__((thiscall, force_align_arg_pointer))
msvcp_streambuf_getloc(void* self, void* out_locale) {
    (void)self;
    msvcp_ensure_globals();
    if (out_locale) {
        ((u32*)out_locale)[0] = 0;
        ((u32*)out_locale)[1] = (u32)(uptr)g_msvcp_dummy_locimp;
        __atomic_add_fetch(&g_msvcp_dummy_locimp[1], 1, __ATOMIC_RELAXED);
    }
    return out_locale;
}
static i64 __attribute__((thiscall, force_align_arg_pointer))
msvcp_streambuf_showmanyc(void* self) { (void)self; return 0; }
typedef i64 (__attribute__((thiscall, force_align_arg_pointer)) *MsvcpXsputnFn)(
    void*, const void*, i64);
typedef i32 (__attribute__((thiscall, force_align_arg_pointer)) *MsvcpOverflowCharFn)(
    void*, i32);
typedef u16 (__attribute__((thiscall, force_align_arg_pointer)) *MsvcpOverflowWcharFn)(
    void*, u16);

static i64 __attribute__((thiscall, force_align_arg_pointer))
msvcp_streambuf_xsputn(void* self, const char* s, i64 n) {
    if (!self || !s || n <= 0)
        return 0;
    u8* b = (u8*)self;
    void* const* vt = *(void* const**)self;
    i64 copied = 0;
    while (copied < n) {
        u32* pwpos = *(u32**)(b + 0x20);
        i32* pwsize = *(i32**)(b + 0x30);
        i64 chunk = (pwpos && *pwpos) ? (i64)*pwsize : 0;
        if (chunk > n - copied)
            chunk = n - copied;
        if (chunk > 0) {
            u8* dst = (u8*)(uptr)*pwpos;
            memcpy(dst, s + copied, (usize)chunk);
            *pwpos = (u32)(uptr)(dst + chunk);
            *pwsize -= (i32)chunk;
            copied += chunk;
        } else if (vt && vt[3] && ((MsvcpOverflowCharFn)(uptr)vt[3])(
                                      self, (u8)s[copied]) != -1) {
            copied++;
        } else {
            break;
        }
    }
    return copied;
}
static i64 __attribute__((thiscall, force_align_arg_pointer))
msvcp_streambuf_xsgetn(void* self, char* s, i64 n) {
    (void)self; (void)s; (void)n;
    return 0;
}
static void* __attribute__((thiscall, force_align_arg_pointer))
msvcp_ostream_write(void* self, const char* s, i64 n) {
    (void)s; (void)n;
    return self;
}

// --- MSVCP140 locale / iostream helpers ------------------------------------

static char* msvcp_dup_str(const char* s) {
    if (!s)
        return nullptr;
    usize n = strlen(s) + 1;
    char* p = (char*)malloc(n);
    if (p)
        memcpy(p, s, n);
    return p;
}

static void* __attribute__((thiscall, force_align_arg_pointer))
msvcp_noop_dtor(void* self, u32 flags) {
    (void)flags;
    return self;
}
static void* __attribute__((thiscall, force_align_arg_pointer))
msvcp_facet_dtor(void* self, u32 flags) {
    if (self && (flags & 1))
        free(self);
    return self;
}
static void __attribute__((thiscall, force_align_arg_pointer))
msvcp_facet_incref(void* self) {
    if (self)
        __atomic_add_fetch((u32*)((u8*)self + 4), 1, __ATOMIC_RELAXED);
}
static void* __attribute__((thiscall, force_align_arg_pointer))
msvcp_facet_decref(void* self) {
    if (!self)
        return nullptr;
    u32* refs = (u32*)((u8*)self + 4);
    u32 old = __atomic_load_n(refs, __ATOMIC_RELAXED);
    if (old == 0)
        return self;
    u32 prev = __atomic_fetch_sub(refs, 1, __ATOMIC_ACQ_REL);
    return prev == 1 ? self : nullptr;
}
static void* __attribute__((thiscall, force_align_arg_pointer))
msvcp_locimp_dtor(void* self, u32 flags) {
    if (!self)
        return self;
    if (self == (void*)g_msvcp_dummy_locimp)
        return self;
    u32* d = (u32*)self;
    void** vec = (void**)(uptr)d[2];
    u32 cnt = d[3];
    if (vec) {
        for (u32 i = 0; i < cnt; i++) {
            if (vec[i])
                msvcp_facet_decref(vec[i]);
        }
        free(vec);
    }
    char* name = (char*)(uptr)d[6];
    if (name)
        free(name);
    if (flags & 1)
        free(self);
    return self;
}

static void* const g_msvcp_facet_vtable[3] = {
    (void*)(uptr)&msvcp_facet_dtor,
    (void*)(uptr)&msvcp_facet_incref,
    (void*)(uptr)&msvcp_facet_decref,
};
static void* const g_msvcp_locimp_vtable[3] = {
    (void*)(uptr)&msvcp_locimp_dtor,
    (void*)(uptr)&msvcp_facet_incref,
    (void*)(uptr)&msvcp_facet_decref,
};
static void* const g_msvcp_iosbase_vtable[3] = {
    (void*)(uptr)&msvcp_noop_dtor,
    (void*)(uptr)&msvcp_noop_dtor,
    (void*)(uptr)&msvcp_noop_dtor,
};

static void msvcp_init_ios_base_fields(u8* base) {
    if (!base)
        return;
    memset(base + 4, 0, 0x38 - 4);
    *(u32*)(base + 0x0c) = 0;      // state = goodbit
    *(u32*)(base + 0x10) = 0;      // except
    *(u32*)(base + 0x14) = 0x201;  // skipws | dec
    *(i64*)(base + 0x18) = 6;      // precision
    *(i64*)(base + 0x20) = 0;      // width
    *(u32*)(base + 0x28) = 0;      // iarray
    *(u32*)(base + 0x2c) = 0;      // fnarray
    *(u32*)(base + 0x30) = (u32)(uptr)g_msvcp_static_locale;
}

static void msvcp_ensure_globals(void) {
    if (g_msvcp_globals_ready)
        return;
    g_msvcp_globals_ready = true;
    memset(g_msvcp_dummy_locimp, 0, sizeof(g_msvcp_dummy_locimp));
    g_msvcp_dummy_locimp[0] = (u32)(uptr)g_msvcp_locimp_vtable;
    g_msvcp_dummy_locimp[1] = 1;
    g_msvcp_dummy_locimp[4] = 0x7fff;
    g_msvcp_dummy_locimp[6] = (u32)(uptr)msvcp_dup_str("*");
    g_msvcp_static_locale[0] = 0;
    g_msvcp_static_locale[1] = (u32)(uptr)g_msvcp_dummy_locimp;
    memset(g_msvcp_cout_obj, 0, sizeof(g_msvcp_cout_obj));
    g_msvcp_cout_obj[0] = (u32)(uptr)g_msvcp_cout_vbtable;
    u8* base = (u8*)g_msvcp_cout_obj + 0x50;
    *(u32*)base = (u32)(uptr)g_msvcp_iosbase_vtable;
    msvcp_init_ios_base_fields(base);
    *(u16*)(base + 0x40) = 0x20;
}

static u32 __attribute__((thiscall, force_align_arg_pointer))
msvcp_locale_id_op(u32* self) {
    if (!self)
        return 0;
    if (*self == 0)
        *self = (u32)__atomic_add_fetch(&g_msvcp_id_cnt, 1, __ATOMIC_RELAXED);
    return *self;
}

static void* MEW4GCDECL msvcp_locale_init(u8 inc_ref) {
    msvcp_ensure_globals();
    if (inc_ref)
        __atomic_add_fetch(&g_msvcp_dummy_locimp[1], 1, __ATOMIC_RELAXED);
    return g_msvcp_dummy_locimp;
}

static void* MEW4GCDECL msvcp_new_locimp(const void* copy) {
    msvcp_ensure_globals();
    u32* d = (u32*)calloc(1, 0x20);
    if (!d)
        return nullptr;
    d[0] = (u32)(uptr)g_msvcp_locimp_vtable;
    d[1] = 1;
    if (copy) {
        const u32* c = (const u32*)copy;
        d[4] = c[4];
        ((u8*)d)[0x14] = ((const u8*)c)[0x14];
        u32 cnt = c[3];
        void** src = (void**)(uptr)c[2];
        if (src && cnt && cnt < 0x10000) {
            void** vec = (void**)calloc(cnt, sizeof(void*));
            if (!vec) {
                free(d);
                return nullptr;
            }
            for (u32 i = 0; i < cnt; i++) {
                vec[i] = src[i];
                if (vec[i])
                    msvcp_facet_incref(vec[i]);
            }
            d[2] = (u32)(uptr)vec;
            d[3] = cnt;
        }
        const char* name = (const char*)(uptr)c[6];
        if (name)
            d[6] = (u32)(uptr)msvcp_dup_str(name);
        ((u8*)d)[0x1c] = ((const u8*)c)[0x1c];
    }
    return d;
}

static void __attribute__((thiscall, force_align_arg_pointer))
msvcp_locimp_addfac(void* self, void* facet, u32 id) {
    if (!self || id >= 0x10000)
        return;
    msvcp_ensure_globals();
    u32* d = (u32*)self;
    u32 cnt = d[3];
    void** vec = (void**)(uptr)d[2];
    if (id >= cnt) {
        u32 new_cnt = id + 1;
        if (new_cnt < 40)
            new_cnt = 40;
        void** nv = (void**)calloc(new_cnt, sizeof(void*));
        if (!nv)
            return;
        if (vec && cnt)
            memcpy(nv, vec, (usize)cnt * sizeof(void*));
        free(vec);
        d[2] = (u32)(uptr)nv;
        d[3] = new_cnt;
        vec = nv;
    }
    if (vec[id] && vec[id] != facet)
        msvcp_facet_decref(vec[id]);
    vec[id] = facet;
    if (facet)
        msvcp_facet_incref(facet);
}

static void* __attribute__((thiscall, force_align_arg_pointer))
msvcp_yarn_assign(void* self, const char* str) {
    if (!self)
        return nullptr;
    char* copy = nullptr;
    if (str) {
        copy = msvcp_dup_str(str);
        if (!copy)
            return self;
    }
    char* old = *(char**)self;
    if (old)
        free(old);
    *(char**)self = copy;
    *((u8*)self + 4) = 0;
    return self;
}

static u16* msvcp_dup_wstr(const u16* s) {
    if (!s)
        return nullptr;
    usize n = 0;
    while (s[n])
        n++;
    n++;
    u16* p = (u16*)malloc(n * sizeof(u16));
    if (p)
        memcpy(p, s, n * sizeof(u16));
    return p;
}

static void* __attribute__((thiscall, force_align_arg_pointer))
msvcp_yarn_wchar_assign(void* self, const u16* str) {
    if (!self)
        return nullptr;
    u16* copy = nullptr;
    if (str) {
        copy = msvcp_dup_wstr(str);
        if (!copy)
            return self;
    }
    u16* old = *(u16**)self;
    if (old)
        free(old);
    *(u16**)self = copy;
    *((u8*)self + 4) = 0;
    return self;
}

// _Locinfo::_Getcvt() const returns _Cvtvec by value (hidden return pointer).
// MSVC's 32-bit _Cvtvec is the code page, mb_cur_max, an unknown word and a
// 256-bit lead-byte table; report Windows-1252 with single-byte semantics.
static void* __attribute__((thiscall, force_align_arg_pointer))
msvcp_locinfo_getcvt(void* self, void* ret) {
    (void)self;
    if (ret) {
        memset(ret, 0, 44);
        *(u32*)((u8*)ret + 0) = 1252;
        *(i32*)((u8*)ret + 4) = 1;
    }
    return ret;
}

static void* __attribute__((thiscall, force_align_arg_pointer))
msvcp_ios_base_getloc(void* self, void* ret) {
    (void)self;
    msvcp_ensure_globals();
    if (ret) {
        ((u32*)ret)[0] = 0;
        ((u32*)ret)[1] = (u32)(uptr)g_msvcp_dummy_locimp;
        __atomic_add_fetch(&g_msvcp_dummy_locimp[1], 1, __ATOMIC_RELAXED);
    }
    return ret;
}

static u32 MEW4GCDECL msvcp_ctype_getcat(void** facet_slot, void* loc) {
    (void)loc;
    msvcp_ensure_globals();
    if (facet_slot && !*facet_slot) {
        u8* obj = (u8*)calloc(1, 96);
        if (!obj)
            return 2;
        *(u32*)obj = (u32)(uptr)g_msvcp_facet_vtable;
        *(u32*)(obj + 8) = 1252; // code page
        *facet_slot = obj;
    }
    return 2; // LC_CTYPE
}

static u16 __attribute__((thiscall, force_align_arg_pointer))
msvcp_ctype_wchar_widen(const void* self, i32 ch) {
    (void)self;
    u8 b = (u8)ch;
    if (b < 0x80)
        return b;
    // Windows-1252 high range roughly matches Unicode for the common cases;
    // keep the byte value fallback for unmapped slots.
    return (u16)b;
}

static void* __attribute__((thiscall, force_align_arg_pointer))
msvcp_codecvt_wchar_ctor(void* self, u32 refs) {
    if (!self)
        return nullptr;
    *(u32*)self = (u32)(uptr)g_msvcp_facet_vtable;
    *(u32*)((u8*)self + 4) = refs;
    memset((u8*)self + 8, 0, 0x34 - 8);
    return self;
}

static void __attribute__((thiscall, force_align_arg_pointer))
msvcp_codecvt_wchar_dtor(void* self) { (void)self; }

static i32 __attribute__((thiscall, force_align_arg_pointer))
msvcp_codecvt_wchar_in(const void* self, void* state, const char* from,
                       const char* from_end, const char** from_next,
                       u16* to, u16* to_end, u16** to_next) {
    (void)self; (void)state;
    const char* f = from;
    u16* t = to;
    if (!from_next || !to_next)
        return 2;
    while (f && from_end && f < from_end && t && to_end && t < to_end) {
        u8 b = (u8)*f++;
        *t++ = b < 0x80 ? (u16)b : (u16)b;
    }
    *from_next = f;
    *to_next = t;
    if (f != from_end)
        return 1; // partial
    return 0;     // ok
}

static void* __attribute__((thiscall, force_align_arg_pointer))
msvcp_basic_ios_wchar_ctor(void* self) {
    if (!self)
        return nullptr;
    msvcp_ensure_globals();
    *(u32*)self = (u32)(uptr)g_msvcp_iosbase_vtable;
    msvcp_init_ios_base_fields((u8*)self);
    *(u16*)((u8*)self + 0x40) = 0x20;
    return self;
}
static void __attribute__((thiscall, force_align_arg_pointer))
msvcp_basic_ios_wchar_dtor(void* self) { (void)self; }
static void __attribute__((thiscall, force_align_arg_pointer))
msvcp_basic_ios_setstate(void* self, i32 state, u8 reraise) {
    (void)reraise;
    if (self)
        *(u32*)((u8*)self + 0x0c) |= (u32)state;
}

static u8* msvcp_ostream_basic_ios(void* self) {
    if (!self)
        return nullptr;
    u32* vbt = *(u32**)self;
    if (!vbt)
        return nullptr;
    i32 off = (i32)vbt[1];
    if (off < 0 || off > 0x4000)
        return nullptr;
    return (u8*)self + off;
}

static void* __attribute__((thiscall, force_align_arg_pointer))
msvcp_basic_ostream_wchar_ctor(void* self, void* strbuf, u8 isstd, u8 virt_init) {
    (void)isstd; (void)virt_init;
    if (!self)
        return nullptr;
    msvcp_ensure_globals();
    u8* base = msvcp_ostream_basic_ios(self);
    if (!base)
        base = (u8*)self + 0x50;
    msvcp_init_ios_base_fields(base);
    *(u32*)(base + 0x38) = (u32)(uptr)strbuf;
    *(u32*)(base + 0x3c) = 0;
    *(u16*)(base + 0x40) = 0x20;
    return self;
}
static void __attribute__((thiscall, force_align_arg_pointer))
msvcp_basic_ostream_wchar_dtor(void* self) { (void)self; }

static void* __attribute__((thiscall, force_align_arg_pointer))
msvcp_basic_streambuf_wchar_ctor(void* self) {
    if (!self)
        return nullptr;
    msvcp_ensure_globals();
    u8* b = (u8*)self;
    memset(b, 0, 0x38);
    *(u32*)(b + 0x0c) = (u32)(uptr)(b + 0x04); // prbuf -> &rbuf
    *(u32*)(b + 0x10) = (u32)(uptr)(b + 0x08); // pwbuf -> &wbuf
    *(u32*)(b + 0x1c) = (u32)(uptr)(b + 0x14); // prpos -> &rpos
    *(u32*)(b + 0x20) = (u32)(uptr)(b + 0x18); // pwpos -> &wpos
    *(u32*)(b + 0x2c) = (u32)(uptr)(b + 0x24); // prsize -> &rsize
    *(u32*)(b + 0x30) = (u32)(uptr)(b + 0x28); // pwsize -> &wsize
    *(u32*)(b + 0x34) = (u32)(uptr)g_msvcp_static_locale;
    return self;
}
static void __attribute__((thiscall, force_align_arg_pointer))
msvcp_basic_streambuf_wchar_dtor(void* self) { (void)self; }
static u16 __attribute__((thiscall, force_align_arg_pointer))
msvcp_streambuf_wchar_sputc(void* self, u16 ch) {
    if (!self)
        return 0xffff;
    u8* b = (u8*)self;
    u32* pwpos = *(u32**)(b + 0x20);
    i32* pwsize = *(i32**)(b + 0x30);
    if (pwpos && pwsize && *pwpos && *pwsize > 0) {
        u16* p = (u16*)(uptr)*pwpos;
        *p = ch;
        *pwpos = (u32)(uptr)(p + 1);
        (*pwsize)--;
        return ch;
    }
    void* const* vt = *(void* const**)self;
    if (vt && vt[3])
        return ((MsvcpOverflowWcharFn)(uptr)vt[3])(self, ch);
    return 0xffff;
}
static i64 __attribute__((thiscall, force_align_arg_pointer))
msvcp_streambuf_wchar_xsputn(void* self, const u16* s, i64 n) {
    if (!self || !s || n <= 0)
        return 0;
    i64 copied = 0;
    while (copied < n) {
        u8* b = (u8*)self;
        u32* pwpos = *(u32**)(b + 0x20);
        i32* pwsize = *(i32**)(b + 0x30);
        i64 chunk = (pwpos && *pwpos) ? (i64)*pwsize : 0;
        if (chunk > n - copied)
            chunk = n - copied;
        if (chunk > 0) {
            u16* dst = (u16*)(uptr)*pwpos;
            memcpy(dst, s + copied, (usize)chunk * sizeof(u16));
            *pwpos = (u32)(uptr)(dst + chunk);
            *pwsize -= (i32)chunk;
            copied += chunk;
        } else {
            u16 r = msvcp_streambuf_wchar_sputc(self, s[copied]);
            if (r == 0xffff)
                break;
            copied++;
        }
    }
    return copied;
}
static i64 __attribute__((thiscall, force_align_arg_pointer))
msvcp_streambuf_wchar_sputn(void* self, const u16* s, i64 n) {
    return msvcp_streambuf_wchar_xsputn(self, s, n);
}
static u16 __attribute__((thiscall, force_align_arg_pointer))
msvcp_streambuf_wchar_uflow(void* self) {
    if (!self)
        return 0xffff;
    void* const* vt = *(void* const**)self;
    if (!vt || !vt[6])
        return 0xffff;
    typedef u16 (__attribute__((thiscall, force_align_arg_pointer)) *UnderflowFn)(void*);
    u16 c = ((UnderflowFn)(uptr)vt[6])(self);
    if (c == 0xffff)
        return 0xffff;
    u8* b = (u8*)self;
    u32* prpos = *(u32**)(b + 0x1c);
    i32* prsize = *(i32**)(b + 0x2c);
    if (prpos && prsize && *prpos && *prsize > 0) {
        *prpos = (u32)(uptr)((u16*)(uptr)*prpos + 1);
        (*prsize)--;
    }
    return c;
}
static i64 __attribute__((thiscall, force_align_arg_pointer))
msvcp_streambuf_wchar_xsgetn(void* self, u16* s, i64 n) {
    if (!self || !s || n <= 0)
        return 0;
    i64 copied = 0;
    while (copied < n) {
        u8* b = (u8*)self;
        u32* prpos = *(u32**)(b + 0x1c);
        i32* prsize = *(i32**)(b + 0x2c);
        i64 chunk = (prpos && *prpos) ? (i64)*prsize : 0;
        if (chunk > n - copied)
            chunk = n - copied;
        if (chunk > 0) {
            memcpy(s + copied, (void*)(uptr)*prpos, (usize)chunk * sizeof(u16));
            *prpos = (u32)(uptr)((u16*)(uptr)*prpos + chunk);
            *prsize -= (i32)chunk;
            copied += chunk;
        } else {
            u16 c = msvcp_streambuf_wchar_uflow(self);
            if (c == 0xffff)
                break;
            s[copied++] = c;
        }
    }
    return copied;
}
static void __attribute__((thiscall, force_align_arg_pointer))
msvcp_streambuf_wchar_noop(void* self, const void* arg) { (void)self; (void)arg; }
static void __attribute__((thiscall, force_align_arg_pointer))
msvcp_streambuf_wchar_lock(void* self) { (void)self; }
static i32 __attribute__((thiscall, force_align_arg_pointer))
msvcp_streambuf_wchar_sync(void* self) { (void)self; return 0; }
static void* __attribute__((thiscall, force_align_arg_pointer))
msvcp_streambuf_wchar_setbuf(void* self, u16* buf, i64 n) {
    (void)buf; (void)n;
    return self;
}
static i64 __attribute__((thiscall, force_align_arg_pointer))
msvcp_streambuf_wchar_showmanyc(void* self) { (void)self; return 0; }

static void* __attribute__((thiscall, force_align_arg_pointer))
msvcp_ostream_wchar_print_int(void* self, i32 val) {
    if (!self)
        return self;
    u8* base = msvcp_ostream_basic_ios(self);
    if (!base)
        return self;
    void* sb = (void*)(uptr)*(u32*)(base + 0x38);
    if (!sb)
        return self;
    char tmp[32];
    int n = snprintf(tmp, sizeof(tmp), "%d", val);
    if (n <= 0)
        return self;
    u16 wbuf[32];
    if (n > 31)
        n = 31;
    for (int i = 0; i < n; i++)
        wbuf[i] = (u8)tmp[i];
    msvcp_streambuf_wchar_xsputn(sb, wbuf, n);
    return self;
}
static void* __attribute__((thiscall, force_align_arg_pointer))
msvcp_ostream_wchar_print_ptr(void* self, const void* val) {
    if (!self)
        return self;
    u8* base = msvcp_ostream_basic_ios(self);
    if (!base)
        return self;
    void* sb = (void*)(uptr)*(u32*)(base + 0x38);
    if (!sb)
        return self;
    char tmp[32];
    int n = snprintf(tmp, sizeof(tmp), "%08X", (u32)(uptr)val);
    if (n <= 0)
        return self;
    u16 wbuf[32];
    if (n > 31)
        n = 31;
    for (int i = 0; i < n; i++)
        wbuf[i] = (u8)tmp[i];
    msvcp_streambuf_wchar_xsputn(sb, wbuf, n);
    return self;
}
static void __attribute__((thiscall, force_align_arg_pointer))
msvcp_ostream_wchar_osfx(void* self) { (void)self; }
static void* __attribute__((thiscall, force_align_arg_pointer))
msvcp_ostream_wchar_flush(void* self) { return self; }
static void __attribute__((thiscall, force_align_arg_pointer))
msvcp_ostream_char_osfx(void* self) { (void)self; }
static void* __attribute__((thiscall, force_align_arg_pointer))
msvcp_ostream_char_flush(void* self) { return self; }
static i32 __attribute__((thiscall, force_align_arg_pointer))
msvcp_streambuf_char_sputc(void* self, i32 ch) {
    if (!self)
        return -1;
    u8* b = (u8*)self;
    u32* pwpos = *(u32**)(b + 0x20);
    i32* pwsize = *(i32**)(b + 0x30);
    if (pwpos && pwsize && *pwpos && *pwsize > 0) {
        u8* p = (u8*)(uptr)*pwpos;
        *p = (u8)ch;
        *pwpos = (u32)(uptr)(p + 1);
        (*pwsize)--;
        return (u8)ch;
    }
    void* const* vt = *(void* const**)self;
    if (vt && vt[3])
        return ((MsvcpOverflowCharFn)(uptr)vt[3])(self, (u8)ch);
    return -1;
}
static i64 __attribute__((thiscall, force_align_arg_pointer))
msvcp_streambuf_char_sputn(void* self, const char* s, i64 n) {
    return msvcp_streambuf_xsputn(self, s, n);
}
static bool MEW4GCDECL msvcp_uncaught_exception(void) {
    return false;
}

// --- D3D12 / DComp minimal failure stubs (for overlay/hook DLLs) -----------

static i32 MEW4GAPI stub_d3d12_create_device(void* adapter, u32 level,
                                             const void* riid, void** out) {
    (void)adapter; (void)level; (void)riid;
    if (out) *out = nullptr;
    user32_note_d3d12_init_failed();
    return (i32)0x80004002u; // E_NOINTERFACE
}
static i32 MEW4GAPI stub_d3d12_serialize_root_sig(const void* desc, u32 ver,
                                                  void** blob, void** err) {
    (void)desc; (void)ver;
    if (blob) *blob = nullptr;
    if (err) *err = nullptr;
    return (i32)0x80004002u;
}
static i32 MEW4GAPI stub_d3d12_serialize_versioned_root_sig(const void* desc,
                                                            void** blob, void** err) {
    (void)desc;
    if (blob) *blob = nullptr;
    if (err) *err = nullptr;
    return (i32)0x80004002u;
}
static i32 MEW4GAPI stub_dcomp_create_device(void* dxgi, const void* riid, void** out) {
    (void)dxgi; (void)riid;
    if (out) *out = nullptr;
    return (i32)0x80004002u;
}

} // namespace

static const ModuleExport g_vcruntime140_exports[] = {
    {"_purecall", 0, (void*)(uptr)&ucrt_purecall, nullptr},
    {"__std_terminate", 0, (void*)(uptr)&ucrt_terminate, nullptr},
    {"__std_exception_copy", 0, (void*)(uptr)&ucrt_std_exception_copy, nullptr},
    {"__std_exception_destroy", 0, (void*)(uptr)&ucrt_std_exception_destroy, nullptr},
    {"__std_type_info_destroy_list", 0, (void*)(uptr)&ucrt_std_type_info_destroy_list, nullptr},
    {"memcpy", 0, (void*)(uptr)&ucrt_memcpy, nullptr},
    {"memmove", 0, (void*)(uptr)&ucrt_memmove, nullptr},
    {"memset", 0, (void*)(uptr)&ucrt_memset, nullptr},
    {"memchr", 0, (void*)(uptr)&ucrt_memchr, nullptr},
    {"memcmp", 0, (void*)(uptr)&ucrt_memcmp, nullptr},
    {"strchr", 0, (void*)(uptr)&ucrt_strchr, nullptr},
    {"strrchr", 0, (void*)(uptr)&ucrt_strrchr, nullptr},
    {"strstr", 0, (void*)(uptr)&ucrt_strstr, nullptr},
    {"wcsstr", 0, (void*)(uptr)&ucrt_wcsstr, nullptr},
    {"_setjmp3", 0, (void*)(uptr)&msvcrt_setjmp3_asm, nullptr},
    {"longjmp", 0, (void*)(uptr)&msvcrt_longjmp_asm, nullptr},
    {"_set_se_translator", 0, (void*)(uptr)&ucrt_set_se_translator, nullptr},
    {"__RTDynamicCast", 0, (void*)(uptr)&ucrt_rtdynamic_cast, nullptr},
    {"_CxxThrowException", 0, (void*)(uptr)&ucrt_cxx_throw, nullptr},
    {"_except_handler4_common", 0, (void*)(uptr)&crt_except_handler4_common, nullptr},
    {"__vcrt_InitializeCriticalSectionEx", 0, (void*)(uptr)&ucrt_vcrt_init_cs_ex, nullptr},
    {"__CxxFrameHandler3", 0, (void*)(uptr)&__CxxFrameHandler3, nullptr},
};

static const ModuleExport g_ucrt_runtime_exports[] = {
    {"_exit", 0, (void*)(uptr)&ucrt__exit, nullptr},
    {"exit", 0, (void*)(uptr)&ucrt_exit, nullptr},
    {"abort", 0, (void*)(uptr)&ucrt_abort, nullptr},
    {"_beginthreadex", 0, (void*)(uptr)&ucrt_beginthreadex, nullptr},
    {"_endthreadex", 0, (void*)(uptr)&ucrt_endthreadex, nullptr},
    {"_getpid", 0, (void*)(uptr)&ucrt_getpid, nullptr},
    {"_controlfp_s", 0, (void*)(uptr)&ucrt_controlfp_s, nullptr},
    {"terminate", 0, (void*)(uptr)&ucrt_terminate, nullptr},
    {"_crt_atexit", 0, (void*)(uptr)&ucrt_crt_atexit, nullptr},
    {"_register_onexit_function", 0, (void*)(uptr)&ucrt_register_onexit_function, nullptr},
    {"_initialize_onexit_table", 0, (void*)(uptr)&ucrt_initialize_onexit_table, nullptr},
    {"_execute_onexit_table", 0, (void*)(uptr)&ucrt_execute_onexit_table, nullptr},
    {"_register_thread_local_exe_atexit_callback", 0, (void*)(uptr)&ucrt_register_tls_atexit, nullptr},
    {"_c_exit", 0, (void*)(uptr)&ucrt_c_exit, nullptr},
    {"_cexit", 0, (void*)(uptr)&ucrt_cexit, nullptr},
    {"_initterm_e", 0, (void*)(uptr)&ucrt_initterm_e, nullptr},
    {"_initterm", 0, (void*)(uptr)&ucrt_initterm, nullptr},
    {"_get_narrow_winmain_command_line", 0, (void*)(uptr)&ucrt_get_narrow_winmain_cmdline, nullptr},
    {"_initialize_narrow_environment", 0, (void*)(uptr)&ucrt_init_narrow_env, nullptr},
    {"_configure_narrow_argv", 0, (void*)(uptr)&ucrt_configure_narrow_argv, nullptr},
    {"_set_app_type", 0, (void*)(uptr)&ucrt_set_app_type, nullptr},
    {"_seh_filter_exe", 0, (void*)(uptr)&ucrt_seh_filter_exe, nullptr},
    {"_seh_filter_dll", 0, (void*)(uptr)&ucrt_seh_filter_dll, nullptr},
    {"_errno", 0, (void*)(uptr)&ucrt_errno, nullptr},
    {"_invalid_parameter_noinfo_noreturn", 0, (void*)(uptr)&ucrt_invalid_param_noreturn, nullptr},
    {"_set_abort_behavior", 0, (void*)(uptr)&ucrt_set_abort_behavior, nullptr},
    {"signal", 0, (void*)(uptr)&ucrt_signal, nullptr},
    {"strerror", 0, (void*)(uptr)&ucrt_strerror, nullptr},
    {"__sys_nerr", 0, (void*)(uptr)&ucrt_sys_nerr, nullptr},
};

static const ModuleExport g_ucrt_stdio_exports[] = {
    {"_set_fmode", 0, (void*)(uptr)&ucrt_set_fmode, nullptr},
    {"__stdio_common_vswscanf", 0, (void*)(uptr)&ucrt_stdio_common_vswscanf, nullptr},
    {"__stdio_common_vfprintf", 0, (void*)(uptr)&ucrt_stdio_common_vfprintf, nullptr},
    {"_flushall", 0, (void*)(uptr)&ucrt_flushall, nullptr},
    {"fseek", 0, (void*)(uptr)&ucrt_fseek, nullptr},
    {"_fseeki64", 0, (void*)(uptr)&ucrt_fseeki64, nullptr},
    {"fgetpos", 0, (void*)(uptr)&ucrt_fgetpos, nullptr},
    {"fsetpos", 0, (void*)(uptr)&ucrt_fsetpos, nullptr},
    {"setvbuf", 0, (void*)(uptr)&ucrt_setvbuf, nullptr},
    {"_get_stream_buffer_pointers", 0, (void*)(uptr)&ucrt_get_stream_buffer_pointers, nullptr},
    {"fopen", 0, (void*)(uptr)&ucrt_fopen, nullptr},
    {"_popen", 0, (void*)(uptr)&ucrt_popen, nullptr},
    {"_pclose", 0, (void*)(uptr)&ucrt_pclose, nullptr},
    {"__p__commode", 0, (void*)(uptr)&ucrt_p_commode, nullptr},
    {"fflush", 0, (void*)(uptr)&ucrt_fflush, nullptr},
    {"__stdio_common_vfscanf", 0, (void*)(uptr)&ucrt_stdio_common_vfscanf, nullptr},
    {"__stdio_common_vsprintf", 0, (void*)(uptr)&ucrt_stdio_common_vsprintf, nullptr},
    {"__stdio_common_vsnprintf_s", 0, (void*)(uptr)&ucrt_stdio_common_vsnprintf_s, nullptr},
    {"fwrite", 0, (void*)(uptr)&ucrt_fwrite, nullptr},
    {"fputs", 0, (void*)(uptr)&ucrt_fputs, nullptr},
    {"fputc", 0, (void*)(uptr)&ucrt_fputc, nullptr},
    {"fgetc", 0, (void*)(uptr)&ucrt_fgetc, nullptr},
    {"fgets", 0, (void*)(uptr)&ucrt_fgets, nullptr},
    {"ungetc", 0, (void*)(uptr)&ucrt_ungetc, nullptr},
    {"_fileno", 0, (void*)(uptr)&ucrt_fileno, nullptr},
    {"__acrt_iob_func", 0, (void*)(uptr)&ucrt_acrt_iob_func, nullptr},
    {"ferror", 0, (void*)(uptr)&ucrt_ferror, nullptr},
    {"fclose", 0, (void*)(uptr)&ucrt_fclose, nullptr},
    {"fread", 0, (void*)(uptr)&ucrt_fread, nullptr},
    {"ftell", 0, (void*)(uptr)&ucrt_ftell, nullptr},
    {"__stdio_common_vsscanf", 0, (void*)(uptr)&ucrt_stdio_common_vsscanf, nullptr},
    {"rewind", 0, (void*)(uptr)&ucrt_rewind, nullptr},
    {"feof", 0, (void*)(uptr)&ucrt_feof, nullptr},
    {"tmpfile", 0, (void*)(uptr)&ucrt_tmpfile, nullptr},
    {"_lseeki64", 0, (void*)(uptr)&ucrt_lseeki64, nullptr},
    {"freopen", 0, (void*)(uptr)&ucrt_freopen, nullptr},
    {"_read", 0, (void*)(uptr)&ucrt_read, nullptr},
    {"_write", 0, (void*)(uptr)&ucrt_write, nullptr},
    {"_close", 0, (void*)(uptr)&ucrt_close, nullptr},
    {"_open", 0, (void*)(uptr)&ucrt_open, nullptr},
};

static const ModuleExport g_ucrt_heap_exports[] = {
    {"_set_new_mode", 0, (void*)(uptr)&ucrt_set_new_mode, nullptr},
    {"_callnewh", 0, (void*)(uptr)&ucrt_callnewh, nullptr},
    {"free", 0, (void*)(uptr)&ucrt_free, nullptr},
    {"malloc", 0, (void*)(uptr)&ucrt_malloc, nullptr},
    {"realloc", 0, (void*)(uptr)&ucrt_realloc, nullptr},
    {"calloc", 0, (void*)(uptr)&ucrt_calloc, nullptr},
};

static const ModuleExport g_ucrt_string_exports[] = {
    {"strlen", 0, (void*)(uptr)&ucrt_strlen, nullptr},
    {"wcslen", 0, (void*)(uptr)&ucrt_wcslen, nullptr},
    {"strspn", 0, (void*)(uptr)&ucrt_strspn, nullptr},
    {"strcspn", 0, (void*)(uptr)&ucrt_strcspn, nullptr},
    {"strcat", 0, (void*)(uptr)&ucrt_strcat, nullptr},
    {"strcpy", 0, (void*)(uptr)&ucrt_strcpy, nullptr},
    {"strncat", 0, (void*)(uptr)&ucrt_strncat, nullptr},
    {"strncpy", 0, (void*)(uptr)&ucrt_strncpy, nullptr},
    {"_strdup", 0, (void*)(uptr)&ucrt_strdup, nullptr},
    {"_strnicmp", 0, (void*)(uptr)&ucrt_strnicmp, nullptr},
    {"_memicmp", 0, (void*)(uptr)&ucrt_memicmp, nullptr},
    {"_stricmp", 0, (void*)(uptr)&ucrt_stricmp, nullptr},
    {"toupper", 0, (void*)(uptr)&ucrt_toupper, nullptr},
    {"strpbrk", 0, (void*)(uptr)&ucrt_strpbrk, nullptr},
    {"strncmp", 0, (void*)(uptr)&ucrt_strncmp, nullptr},
    {"strtok", 0, (void*)(uptr)&ucrt_strtok, nullptr},
    {"isprint", 0, (void*)(uptr)&ucrt_isprint, nullptr},
    {"strcpy_s", 0, (void*)(uptr)&ucrt_strcpy_s, nullptr},
    {"isgraph", 0, (void*)(uptr)&ucrt_isgraph, nullptr},
    {"isspace", 0, (void*)(uptr)&ucrt_isspace, nullptr},
    {"tolower", 0, (void*)(uptr)&ucrt_tolower, nullptr},
    {"islower", 0, (void*)(uptr)&ucrt_islower, nullptr},
    {"isupper", 0, (void*)(uptr)&ucrt_isupper, nullptr},
    {"isalpha", 0, (void*)(uptr)&ucrt_isalpha, nullptr},
    {"isalnum", 0, (void*)(uptr)&ucrt_isalnum, nullptr},
    {"isdigit", 0, (void*)(uptr)&ucrt_isdigit, nullptr},
    {"isxdigit", 0, (void*)(uptr)&ucrt_isxdigit, nullptr},
};

static const ModuleExport g_ucrt_convert_exports[] = {
    {"atoi", 0, (void*)(uptr)&ucrt_atoi, nullptr},
    {"wcstombs", 0, (void*)(uptr)&ucrt_wcstombs, nullptr},
    {"atol", 0, (void*)(uptr)&ucrt_atol, nullptr},
    {"_ltoa", 0, (void*)(uptr)&ucrt_ltoa, nullptr},
    {"atof", 0, (void*)(uptr)&ucrt_atof, nullptr},
    {"strtod", 0, (void*)(uptr)&ucrt_strtod, nullptr},
    {"strtof", 0, (void*)(uptr)&ucrt_strtof, nullptr},
    {"strtol", 0, (void*)(uptr)&ucrt_strtol, nullptr},
    {"strtoll", 0, (void*)(uptr)&ucrt_strtoll, nullptr},
    {"strtoul", 0, (void*)(uptr)&ucrt_strtoul, nullptr},
};

static const ModuleExport g_ucrt_time_exports[] = {
    {"_ctime32", 0, (void*)(uptr)&ucrt_ctime32, nullptr},
    {"_time32", 0, (void*)(uptr)&ucrt_time32, nullptr},
    {"_time64", 0, (void*)(uptr)&ucrt_time64, nullptr},
    {"clock", 0, (void*)(uptr)&ucrt_clock, nullptr},
    {"_localtime32", 0, (void*)(uptr)&ucrt_localtime32, nullptr},
    {"_localtime64", 0, (void*)(uptr)&ucrt_localtime64, nullptr},
    {"strftime", 0, (void*)(uptr)&ucrt_strftime, nullptr},
    {"_W_Getdays", 0, (void*)(uptr)&ucrt_w_getdays, nullptr},
    {"_W_Getmonths", 0, (void*)(uptr)&ucrt_w_getmonths, nullptr},
    {"_gmtime64_s", 0, (void*)(uptr)&ucrt_gmtime64_s, nullptr},
    {"_mktime64", 0, (void*)(uptr)&ucrt_mktime64, nullptr},
    {"_gmtime64", 0, (void*)(uptr)&ucrt_gmtime64, nullptr},
};

static const ModuleExport g_ucrt_math_exports[] = {
    {"_libm_sse2_cos_precise", 0, (void*)(uptr)&ucrt_sse2_cos, nullptr},
    {"_libm_sse2_sqrt_precise", 0, (void*)(uptr)&ucrt_sse2_sqrt, nullptr},
    {"_libm_sse2_log_precise", 0, (void*)(uptr)&ucrt_sse2_log, nullptr},
    {"_libm_sse2_atan_precise", 0, (void*)(uptr)&ucrt_sse2_atan, nullptr},
    {"_libm_sse2_asin_precise", 0, (void*)(uptr)&ucrt_sse2_asin, nullptr},
    {"_CIatan2", 0, (void*)(uptr)&msvcrt_CIatan2, nullptr},
    {"_libm_sse2_sin_precise", 0, (void*)(uptr)&ucrt_sse2_sin, nullptr},
    {"_ftol", 0, (void*)(uptr)&mew4g_ftol2, nullptr},
    {"_ftol2", 0, (void*)(uptr)&mew4g_ftol2, nullptr},
    {"_ftol2_sse", 0, (void*)(uptr)&mew4g_ftol2, nullptr},
    {"_except1", 0, (void*)(uptr)&ucrt_except1, nullptr},
    {"__setusermatherr", 0, (void*)(uptr)&ucrt_setusermatherr, nullptr},
    {"ceil", 0, (void*)(uptr)&ucrt_ceil, nullptr},
    {"_CIpow", 0, (void*)(uptr)&msvcrt_CIpow, nullptr},
    {"_libm_sse2_tan_precise", 0, (void*)(uptr)&ucrt_sse2_tan, nullptr},
    {"ldexp", 0, (void*)(uptr)&ucrt_ldexp, nullptr},
    {"_libm_sse2_pow_precise", 0, (void*)(uptr)&ucrt_sse2_pow, nullptr},
    {"_libm_sse2_exp_precise", 0, (void*)(uptr)&ucrt_sse2_exp, nullptr},
    {"_libm_sse2_acos_precise", 0, (void*)(uptr)&ucrt_sse2_acos, nullptr},
    {"_CIfmod", 0, (void*)(uptr)&msvcrt_CIfmod, nullptr},
    {"floor", 0, (void*)(uptr)&ucrt_floor, nullptr},
    {"_CIacos", 0, (void*)(uptr)&msvcrt_CIacos, nullptr},
    {"_libm_sse2_log10_precise", 0, (void*)(uptr)&ucrt_sse2_log10, nullptr},
    {"_isnan", 0, (void*)(uptr)&ucrt_isnan, nullptr},
    {"_fdclass", 0, (void*)(uptr)&ucrt_fdclass, nullptr},
    {"_dclass", 0, (void*)(uptr)&ucrt_dclass, nullptr},
    {"_fdsign", 0, (void*)(uptr)&ucrt_fdsign, nullptr},
    {"_dsign", 0, (void*)(uptr)&ucrt_dsign, nullptr},
};

static const ModuleExport g_ucrt_utility_exports[] = {
    {"qsort", 0, (void*)(uptr)&ucrt_qsort, nullptr},
    {"bsearch", 0, (void*)(uptr)&ucrt_bsearch, nullptr},
    {"srand", 0, (void*)(uptr)&ucrt_srand, nullptr},
    {"rand", 0, (void*)(uptr)&ucrt_rand, nullptr},
};

static const ModuleExport g_ucrt_locale_exports[] = {
    {"_configthreadlocale", 0, (void*)(uptr)&ucrt_configthreadlocale, nullptr},
    {"___lc_codepage_func", 0, (void*)(uptr)&ucrt_lc_codepage_func, nullptr},
};

static const ModuleExport g_ucrt_filesystem_exports[] = {
    {"_wstat64", 0, (void*)(uptr)&ucrt_wstat64, nullptr},
    {"_wmkdir", 0, (void*)(uptr)&ucrt_wmkdir, nullptr},
    {"_lock_file", 0, (void*)(uptr)&ucrt_lock_file, nullptr},
    {"_unlock_file", 0, (void*)(uptr)&ucrt_unlock_file, nullptr},
    {"remove", 0, (void*)(uptr)&ucrt_remove, nullptr},
    {"_stat64", 0, (void*)(uptr)&ucrt_stat64, nullptr},
    {"_fstat64", 0, (void*)(uptr)&ucrt_fstat64, nullptr},
};

static const ModuleExport g_ucrt_environment_exports[] = {
    {"getenv", 0, (void*)(uptr)&ucrt_getenv, nullptr},
};

static const ModuleExport g_msvcp140_exports[] = {
    {"?_Xlength_error@std@@YAXPBD@Z", 0, (void*)(uptr)&msvcp_xlength_error, nullptr},
    {"?_Xout_of_range@std@@YAXPBD@Z", 0, (void*)(uptr)&msvcp_xout_of_range, nullptr},
    {"?_Xbad_alloc@std@@YAXXZ", 0, (void*)(uptr)&msvcp_xbad_alloc, nullptr},
    {"?_Xbad_function_call@std@@YAXXZ", 0, (void*)(uptr)&msvcp_xbad_function_call, nullptr},
    {"?_Syserror_map@std@@YAPBDH@Z", 0, (void*)(uptr)&msvcp_syserror_map, nullptr},
    {"?_Winerror_map@std@@YAHH@Z", 0, (void*)(uptr)&msvcp_winerror_map, nullptr},
    {"?_Winerror_message@std@@YAKKPADK@Z", 0, (void*)(uptr)&msvcp_winerror_message, nullptr},
    {"_Mtx_init_in_situ", 0, (void*)(uptr)&msvcp_mtx_init_in_situ, nullptr},
    {"_Mtx_destroy_in_situ", 0, (void*)(uptr)&msvcp_mtx_destroy_in_situ, nullptr},
    {"?_Execute_once@std@@YAHAAUonce_flag@1@P6GHPAX1PAPAX@Z1@Z", 0, (void*)(uptr)&msvcp_execute_once, nullptr},
    {"??0_Lockit@std@@QAE@H@Z", 0, (void*)(uptr)&msvcp_lockit_ctor, nullptr},
    {"??1_Lockit@std@@QAE@XZ", 0, (void*)(uptr)&msvcp_lockit_dtor, nullptr},
    {"?_Fiopen@std@@YAPAU_iobuf@@PBDHH@Z", 0, (void*)(uptr)&msvcp_fiopen, nullptr},
    {"?_Getgloballocale@locale@std@@CAPAV_Locimp@12@XZ", 0, (void*)(uptr)&msvcp_getgloballocale, nullptr},
    {"?_Getcat@?$codecvt@DDU_Mbstatet@@@std@@SAIPAPBVfacet@locale@2@PBV42@@Z", 0, (void*)(uptr)&msvcp_codecvt_getcat, nullptr},
    {"?_Id_cnt@id@locale@std@@0HA", 0, (void*)(uptr)&g_msvcp_id_cnt, nullptr},
    {"?id@?$codecvt@DDU_Mbstatet@@@std@@2V0locale@2@A", 0, (void*)(uptr)&g_msvcp_codecvt_id, nullptr},
    {"??0ios_base@std@@IAE@XZ", 0, (void*)(uptr)&msvcp_ios_base_ctor, nullptr},
    {"??1ios_base@std@@UAE@XZ", 0, (void*)(uptr)&msvcp_ios_base_dtor, nullptr},
    {"?init@?$basic_ios@DU?$char_traits@D@std@@@std@@IAEXPAV?$basic_streambuf@DU?$char_traits@D@std@@@2@_N@Z", 0, (void*)(uptr)&msvcp_basic_ios_init, nullptr},
    {"?clear@?$basic_ios@DU?$char_traits@D@std@@@std@@QAEXH_N@Z", 0, (void*)(uptr)&msvcp_basic_ios_clear, nullptr},
    {"??0?$basic_streambuf@DU?$char_traits@D@std@@@std@@IAE@XZ", 0, (void*)(uptr)&msvcp_streambuf_ctor, nullptr},
    {"??1?$basic_streambuf@DU?$char_traits@D@std@@@std@@UAE@XZ", 0, (void*)(uptr)&msvcp_streambuf_dtor, nullptr},
    {"?getloc@?$basic_streambuf@DU?$char_traits@D@std@@@std@@QBE?AVlocale@2@XZ", 0, (void*)(uptr)&msvcp_streambuf_getloc, nullptr},
    {"?showmanyc@?$basic_streambuf@DU?$char_traits@D@std@@@std@@MAE_JXZ", 0, (void*)(uptr)&msvcp_streambuf_showmanyc, nullptr},
    {"?xsputn@?$basic_streambuf@DU?$char_traits@D@std@@@std@@MAE_JPBD_J@Z", 0, (void*)(uptr)&msvcp_streambuf_xsputn, nullptr},
    {"?xsgetn@?$basic_streambuf@DU?$char_traits@D@std@@@std@@MAE_JPAD_J@Z", 0, (void*)(uptr)&msvcp_streambuf_xsgetn, nullptr},
    {"?write@?$basic_ostream@DU?$char_traits@D@std@@@std@@QAEAAV12@PBD_J@Z", 0, (void*)(uptr)&msvcp_ostream_write, nullptr},
    {"??Bid@locale@std@@QAEIXZ", 0, (void*)(uptr)&msvcp_locale_id_op, nullptr},
    {"?_Incref@facet@locale@std@@UAEXXZ", 0, (void*)(uptr)&msvcp_facet_incref, nullptr},
    {"?_Decref@facet@locale@std@@UAEPAV_Facet_base@3@XZ", 0, (void*)(uptr)&msvcp_facet_decref, nullptr},
    {"?in@?$codecvt@_WDU_Mbstatet@@@std@@QBEHAAU_Mbstatet@@PBD1AAPBDPA_W3AAPA_W@Z", 0, (void*)(uptr)&msvcp_codecvt_wchar_in, nullptr},
    {"??0?$codecvt@_WDU_Mbstatet@@@std@@QAE@I@Z", 0, (void*)(uptr)&msvcp_codecvt_wchar_ctor, nullptr},
    {"??1?$codecvt@_WDU_Mbstatet@@@std@@MAE@XZ", 0, (void*)(uptr)&msvcp_codecvt_wchar_dtor, nullptr},
    {"?widen@?$ctype@_W@std@@QBE_WD@Z", 0, (void*)(uptr)&msvcp_ctype_wchar_widen, nullptr},
    {"?_Getcat@?$ctype@_W@std@@SAIPAPBVfacet@locale@2@PBV42@@Z", 0, (void*)(uptr)&msvcp_ctype_getcat, nullptr},
    {"?getloc@ios_base@std@@QBE?AVlocale@2@XZ", 0, (void*)(uptr)&msvcp_ios_base_getloc, nullptr},
    {"??4?$_Yarn@D@std@@QAEAAV01@PBD@Z", 0, (void*)(uptr)&msvcp_yarn_assign, nullptr},
    {"??4?$_Yarn@_W@std@@QAEAAV01@PB_W@Z", 0, (void*)(uptr)&msvcp_yarn_wchar_assign, nullptr},
    {"?_Getcvt@_Locinfo@std@@QBE?AU_Cvtvec@@XZ", 0, (void*)(uptr)&msvcp_locinfo_getcvt, nullptr},
    {"??6?$basic_ostream@_WU?$char_traits@_W@std@@@std@@QAEAAV01@H@Z", 0, (void*)(uptr)&msvcp_ostream_wchar_print_int, nullptr},
    {"??1?$basic_ostream@_WU?$char_traits@_W@std@@@std@@UAE@XZ", 0, (void*)(uptr)&msvcp_basic_ostream_wchar_dtor, nullptr},
    {"?imbue@?$basic_streambuf@_WU?$char_traits@_W@std@@@std@@MAEXABVlocale@2@@Z", 0, (void*)(uptr)&msvcp_streambuf_wchar_noop, nullptr},
    {"?sync@?$basic_streambuf@_WU?$char_traits@_W@std@@@std@@MAEHXZ", 0, (void*)(uptr)&msvcp_streambuf_wchar_sync, nullptr},
    {"?setbuf@?$basic_streambuf@_WU?$char_traits@_W@std@@@std@@MAEPAV12@PA_W_J@Z", 0, (void*)(uptr)&msvcp_streambuf_wchar_setbuf, nullptr},
    {"?xsputn@?$basic_streambuf@_WU?$char_traits@_W@std@@@std@@MAE_JPB_W_J@Z", 0, (void*)(uptr)&msvcp_streambuf_wchar_xsputn, nullptr},
    {"?xsgetn@?$basic_streambuf@_WU?$char_traits@_W@std@@@std@@MAE_JPA_W_J@Z", 0, (void*)(uptr)&msvcp_streambuf_wchar_xsgetn, nullptr},
    {"?uflow@?$basic_streambuf@_WU?$char_traits@_W@std@@@std@@MAEGXZ", 0, (void*)(uptr)&msvcp_streambuf_wchar_uflow, nullptr},
    {"?showmanyc@?$basic_streambuf@_WU?$char_traits@_W@std@@@std@@MAE_JXZ", 0, (void*)(uptr)&msvcp_streambuf_wchar_showmanyc, nullptr},
    {"?_Unlock@?$basic_streambuf@_WU?$char_traits@_W@std@@@std@@UAEXXZ", 0, (void*)(uptr)&msvcp_streambuf_wchar_lock, nullptr},
    {"?_Lock@?$basic_streambuf@_WU?$char_traits@_W@std@@@std@@UAEXXZ", 0, (void*)(uptr)&msvcp_streambuf_wchar_lock, nullptr},
    {"??1?$basic_streambuf@_WU?$char_traits@_W@std@@@std@@UAE@XZ", 0, (void*)(uptr)&msvcp_basic_streambuf_wchar_dtor, nullptr},
    {"??1?$basic_ios@_WU?$char_traits@_W@std@@@std@@UAE@XZ", 0, (void*)(uptr)&msvcp_basic_ios_wchar_dtor, nullptr},
    {"??0?$basic_ostream@_WU?$char_traits@_W@std@@@std@@QAE@PAV?$basic_streambuf@_WU?$char_traits@_W@std@@@1@_N@Z", 0, (void*)(uptr)&msvcp_basic_ostream_wchar_ctor, nullptr},
    {"?cout@std@@3V?$basic_ostream@DU?$char_traits@D@std@@@1@A", 0, (void*)&g_msvcp_cout_obj[0], nullptr},
    {"?_Osfx@?$basic_ostream@DU?$char_traits@D@std@@@std@@QAEXXZ", 0, (void*)(uptr)&msvcp_ostream_char_osfx, nullptr},
    {"?flush@?$basic_ostream@DU?$char_traits@D@std@@@std@@QAEAAV12@XZ", 0, (void*)(uptr)&msvcp_ostream_char_flush, nullptr},
    {"?setstate@?$basic_ios@DU?$char_traits@D@std@@@std@@QAEXH_N@Z", 0, (void*)(uptr)&msvcp_basic_ios_setstate, nullptr},
    {"?sputn@?$basic_streambuf@DU?$char_traits@D@std@@@std@@QAE_JPBD_J@Z", 0, (void*)(uptr)&msvcp_streambuf_char_sputn, nullptr},
    {"??0?$basic_ios@_WU?$char_traits@_W@std@@@std@@IAE@XZ", 0, (void*)(uptr)&msvcp_basic_ios_wchar_ctor, nullptr},
    {"?setstate@?$basic_ios@_WU?$char_traits@_W@std@@@std@@QAEXH_N@Z", 0, (void*)(uptr)&msvcp_basic_ios_setstate, nullptr},
    {"?flush@?$basic_ostream@_WU?$char_traits@_W@std@@@std@@QAEAAV12@XZ", 0, (void*)(uptr)&msvcp_ostream_wchar_flush, nullptr},
    {"?_Osfx@?$basic_ostream@_WU?$char_traits@_W@std@@@std@@QAEXXZ", 0, (void*)(uptr)&msvcp_ostream_wchar_osfx, nullptr},
    {"??0?$basic_streambuf@_WU?$char_traits@_W@std@@@std@@IAE@XZ", 0, (void*)(uptr)&msvcp_basic_streambuf_wchar_ctor, nullptr},
    {"?sputc@?$basic_streambuf@_WU?$char_traits@_W@std@@@std@@QAEG_W@Z", 0, (void*)(uptr)&msvcp_streambuf_wchar_sputc, nullptr},
    {"?sputn@?$basic_streambuf@_WU?$char_traits@_W@std@@@std@@QAE_JPB_W_J@Z", 0, (void*)(uptr)&msvcp_streambuf_wchar_sputn, nullptr},
    {"?id@?$codecvt@_WDU_Mbstatet@@@std@@2V0locale@2@A", 0, (void*)&g_msvcp_codecvt_wchar_id, nullptr},
    {"?_BADOFF@std@@3_JB", 0, (void*)&g_msvcp_badoff, nullptr},
    {"?id@?$ctype@_W@std@@2V0locale@2@A", 0, (void*)&g_msvcp_ctype_id, nullptr},
    {"?uncaught_exception@std@@YA_NXZ", 0, (void*)(uptr)&msvcp_uncaught_exception, nullptr},
    {"?_Init@locale@std@@CAPAV_Locimp@12@_N@Z", 0, (void*)(uptr)&msvcp_locale_init, nullptr},
    {"?_New_Locimp@_Locimp@locale@std@@CAPAV123@ABV123@@Z", 0, (void*)(uptr)&msvcp_new_locimp, nullptr},
    {"?sputc@?$basic_streambuf@DU?$char_traits@D@std@@@std@@QAEHD@Z", 0, (void*)(uptr)&msvcp_streambuf_char_sputc, nullptr},
    {"??6?$basic_ostream@_WU?$char_traits@_W@std@@@std@@QAEAAV01@PBX@Z", 0, (void*)(uptr)&msvcp_ostream_wchar_print_ptr, nullptr},
    {"?_Addfac@_Locimp@locale@std@@AAEXPAVfacet@23@I@Z", 0, (void*)(uptr)&msvcp_locimp_addfac, nullptr},
};

static const ModuleExport g_d3d12_exports[] = {
    {"D3D12CreateDevice", 101, (void*)(uptr)&stub_d3d12_create_device, nullptr},
    {"D3D12SerializeRootSignature", 0, (void*)(uptr)&stub_d3d12_serialize_root_sig, nullptr},
    {"D3D12SerializeVersionedRootSignature", 0, (void*)(uptr)&stub_d3d12_serialize_versioned_root_sig, nullptr},
};

static const ModuleExport g_dcomp_exports[] = {
    {"DCompositionCreateDevice", 0, (void*)(uptr)&stub_dcomp_create_device, nullptr},
};

void ucrt_init(void) {
    msvcp_ensure_globals();
    module_register_builtin("vcruntime140.dll", g_vcruntime140_exports,
                            (u32)ARRAY_SIZE(g_vcruntime140_exports), 0, nullptr);
    module_register_builtin("msvcp140.dll", g_msvcp140_exports,
                            (u32)ARRAY_SIZE(g_msvcp140_exports), 0, nullptr);
    if (Module* d12 = module_register_builtin("d3d12.dll", g_d3d12_exports,
                                              (u32)ARRAY_SIZE(g_d3d12_exports), 101, nullptr))
        d12->has_ordinals = true;
    module_register_builtin("dcomp.dll", g_dcomp_exports,
                            (u32)ARRAY_SIZE(g_dcomp_exports), 0, nullptr);
    module_register_builtin("api-ms-win-crt-runtime-l1-1-0.dll", g_ucrt_runtime_exports,
                            (u32)ARRAY_SIZE(g_ucrt_runtime_exports), 0, nullptr);
    module_register_builtin("api-ms-win-crt-stdio-l1-1-0.dll", g_ucrt_stdio_exports,
                            (u32)ARRAY_SIZE(g_ucrt_stdio_exports), 0, nullptr);
    module_register_builtin("api-ms-win-crt-heap-l1-1-0.dll", g_ucrt_heap_exports,
                            (u32)ARRAY_SIZE(g_ucrt_heap_exports), 0, nullptr);
    module_register_builtin("api-ms-win-crt-string-l1-1-0.dll", g_ucrt_string_exports,
                            (u32)ARRAY_SIZE(g_ucrt_string_exports), 0, nullptr);
    module_register_builtin("api-ms-win-crt-convert-l1-1-0.dll", g_ucrt_convert_exports,
                            (u32)ARRAY_SIZE(g_ucrt_convert_exports), 0, nullptr);
    module_register_builtin("api-ms-win-crt-time-l1-1-0.dll", g_ucrt_time_exports,
                            (u32)ARRAY_SIZE(g_ucrt_time_exports), 0, nullptr);
    module_register_builtin("api-ms-win-crt-math-l1-1-0.dll", g_ucrt_math_exports,
                            (u32)ARRAY_SIZE(g_ucrt_math_exports), 0, nullptr);
    module_register_builtin("api-ms-win-crt-utility-l1-1-0.dll", g_ucrt_utility_exports,
                            (u32)ARRAY_SIZE(g_ucrt_utility_exports), 0, nullptr);
    module_register_builtin("api-ms-win-crt-locale-l1-1-0.dll", g_ucrt_locale_exports,
                            (u32)ARRAY_SIZE(g_ucrt_locale_exports), 0, nullptr);
    module_register_builtin("api-ms-win-crt-filesystem-l1-1-0.dll", g_ucrt_filesystem_exports,
                            (u32)ARRAY_SIZE(g_ucrt_filesystem_exports), 0, nullptr);
    module_register_builtin("api-ms-win-crt-environment-l1-1-0.dll", g_ucrt_environment_exports,
                            (u32)ARRAY_SIZE(g_ucrt_environment_exports), 0, nullptr);
}
