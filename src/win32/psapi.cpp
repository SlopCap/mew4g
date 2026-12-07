#include "win32/psapi.h"
#include "win32/win32.h"
#include "core/log.h"
#include "core/strings.h"
#include "core/teb.h"
#include "core/handles.h"
#include "module/module.h"

extern "C" u32 MEW4GAPI GetModuleFileNameA(u32 hModule, char* buf, u32 size);
extern "C" u32 MEW4GAPI GetModuleFileNameW(u32 hModule, u16* buf, u32 size);
extern "C" u32 MEW4GAPI GetModuleHandleA(const char* name);

namespace {

// PSAPI exposes only this guest process, including real duplicates of its
// pseudo-handle.
bool is_self_process(u32 process) {
    return handle_is_current_process(process);
}

} // namespace

extern "C" {

BOOL MEW4GAPI EnumProcessModules(u32 process, u32* modules, u32 cb, u32* needed) {
    if (!is_self_process(process)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    if (!needed || (!modules && cb >= sizeof(u32))) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    u32 total = 0;
    for (u32 i = 0; i < module_count(); i++) {
        Module* m = module_at(i);
        if (m && m->base)
            total++;
    }
    *needed = total * 4;
    u32 capacity = cb / sizeof(u32);
    u32 written = 0;
    for (u32 i = 0; i < module_count() && written < capacity; i++) {
        Module* m = module_at(i);
        if (m && m->base)
            modules[written++] = m->base;
    }
    return TRUE_;
}

BOOL MEW4GAPI EnumProcesses(u32* pids, u32 cb, u32* needed) {
    // EnumProcesses reports bytes actually returned, not the required size.
    if (!needed || (!pids && cb >= sizeof(u32))) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    *needed = cb >= sizeof(u32) ? sizeof(u32) : 0;
    if (*needed)
        pids[0] = 1;
    return TRUE_;
}

u32 MEW4GAPI GetModuleFileNameExA(u32 process, u32 module, char* buf, u32 size) {
    if (!is_self_process(process)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return 0;
    }
    return GetModuleFileNameA(module, buf, size);
}

u32 MEW4GAPI GetModuleFileNameExW(u32 process, u32 module, u16* buf, u32 size) {
    if (!is_self_process(process)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return 0;
    }
    return GetModuleFileNameW(module, buf, size);
}

u32 MEW4GAPI GetModuleBaseNameA(u32 process, u32 module, char* buf, u32 size) {
    if (!is_self_process(process)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return 0;
    }
    Module* m = module ? module_find_by_base(module) : module_main();
    if (!m) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return 0;
    }
    if (!buf || size == 0) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    usize n = strlen(m->name);
    if (n >= size)
        n = size - 1;
    memcpy(buf, m->name, n);
    buf[n] = 0;
    return (u32)n;
}

u32 MEW4GAPI GetModuleBaseNameW(u32 process, u32 module, u16* buf, u32 size) {
    if (!is_self_process(process)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return 0;
    }
    Module* m = module ? module_find_by_base(module) : module_main();
    if (!m) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return 0;
    }
    if (!buf || !size) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    i32 n = utf8_to_utf16(m->name, -1, buf, (i32)size);
    return n >= (i32)size ? size - 1 : (u32)n;
}

BOOL MEW4GAPI GetModuleInformation(u32 process, u32 module, MODULEINFO* info, u32 size) {
    if (!is_self_process(process)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    if (!info || size < sizeof(MODULEINFO)) {
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return FALSE_;
    }
    Module* m = module ? module_find_by_base(module) : module_main();
    if (!m) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    info->lpBaseOfDll = (void*)(uptr)m->base;
    info->SizeOfImage = m->size;
    info->EntryPoint = (void*)(uptr)(m->base + m->entry_rva);
    return TRUE_;
}

BOOL MEW4GAPI GetProcessMemoryInfo(u32 process, PROCESS_MEMORY_COUNTERS* info, u32 size) {
    if (!is_self_process(process)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    if (!info || size < 40) {
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return FALSE_;
    }
    memset(info, 0, size);
    info->cb = size;
    info->WorkingSetSize = 16 * 1024 * 1024;
    info->PeakWorkingSetSize = 16 * 1024 * 1024;
    info->PagefileUsage = 8 * 1024 * 1024;
    if (size >= 44)
        info->PrivateUsage = 8 * 1024 * 1024;
    return TRUE_;
}

BOOL MEW4GAPI EmptyWorkingSet(u32 process) {
    if (!is_self_process(process)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    return TRUE_;
}

BOOL MEW4GAPI QueryWorkingSet(u32 process, void* buffer, u32 size) {
    (void)process;
    (void)buffer;
    (void)size;
    // Working-set enumeration is not implemented, for self or anyone else.
    teb_set_last_error(ERROR_INVALID_HANDLE);
    return FALSE_;
}

BOOL MEW4GAPI InitializeProcessForWsWatch(u32 process) {
    if (!is_self_process(process)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    return TRUE_;
}

u32 MEW4GAPI GetMappedFileNameA(u32 process, void* address, char* buf, u32 size) {
    (void)address;
    if (!is_self_process(process)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return 0;
    }
    if (buf && size)
        buf[0] = 0;
    return 0;
}

u32 MEW4GAPI GetMappedFileNameW(u32 process, void* address, u16* buf, u32 size) {
    (void)address;
    if (!is_self_process(process)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return 0;
    }
    if (buf && size)
        buf[0] = 0;
    return 0;
}

u32 MEW4GAPI GetDeviceDriverBaseNameA(void* image, char* buf, u32 size) {
    (void)image;
    if (buf && size)
        buf[0] = 0;
    return 0;
}

u32 MEW4GAPI GetDeviceDriverBaseNameW(void* image, u16* buf, u32 size) {
    (void)image;
    if (buf && size)
        buf[0] = 0;
    return 0;
}

u32 MEW4GAPI GetDeviceDriverFileNameA(void* image, char* buf, u32 size) {
    (void)image;
    if (buf && size)
        buf[0] = 0;
    return 0;
}

u32 MEW4GAPI GetDeviceDriverFileNameW(void* image, u16* buf, u32 size) {
    (void)image;
    if (buf && size)
        buf[0] = 0;
    return 0;
}

BOOL MEW4GAPI EnumDeviceDrivers(void** drivers, u32 cb, u32* needed) {
    if (needed)
        *needed = 0;
    (void)drivers;
    (void)cb;
    return TRUE_;
}

BOOL MEW4GAPI GetPerformanceInfo(void* info, u32 size) {
    // Synthetic counters, consistent with the runtime's memory status values.
    struct PerformanceInfo {
        u32 cb, commit_total, commit_limit, commit_peak;
        u32 physical_total, physical_available, system_cache;
        u32 kernel_total, kernel_paged, kernel_nonpaged, page_size;
        u32 handle_count, process_count, thread_count;
    };
    if (!info || size < sizeof(PerformanceInfo)) {
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return FALSE_;
    }
    PerformanceInfo result = {};
    result.cb = sizeof(result);
    result.page_size = 4096;
    result.physical_total = 0x200000;
    result.physical_available = 0x140000;
    result.commit_limit = 0x400000;
    result.commit_total = 0x100000;
    result.commit_peak = result.commit_total;
    result.process_count = 1;
    result.thread_count = 1;
    memcpy(info, &result, sizeof(result));
    return TRUE_;
}

} // extern "C"

static const ModuleExport g_psapi_exports[] = {
    {"EnumProcessModules", 0, (void*)(uptr)&EnumProcessModules, nullptr},
    {"EnumProcesses", 0, (void*)(uptr)&EnumProcesses, nullptr},
    {"GetModuleFileNameExA", 0, (void*)(uptr)&GetModuleFileNameExA, nullptr},
    {"GetModuleFileNameExW", 0, (void*)(uptr)&GetModuleFileNameExW, nullptr},
    {"GetModuleBaseNameA", 0, (void*)(uptr)&GetModuleBaseNameA, nullptr},
    {"GetModuleBaseNameW", 0, (void*)(uptr)&GetModuleBaseNameW, nullptr},
    {"GetModuleInformation", 0, (void*)(uptr)&GetModuleInformation, nullptr},
    {"GetProcessMemoryInfo", 0, (void*)(uptr)&GetProcessMemoryInfo, nullptr},
    {"EmptyWorkingSet", 0, (void*)(uptr)&EmptyWorkingSet, nullptr},
    {"QueryWorkingSet", 0, (void*)(uptr)&QueryWorkingSet, nullptr},
    {"InitializeProcessForWsWatch", 0, (void*)(uptr)&InitializeProcessForWsWatch, nullptr},
    {"GetMappedFileNameA", 0, (void*)(uptr)&GetMappedFileNameA, nullptr},
    {"GetMappedFileNameW", 0, (void*)(uptr)&GetMappedFileNameW, nullptr},
    {"GetDeviceDriverBaseNameA", 0, (void*)(uptr)&GetDeviceDriverBaseNameA, nullptr},
    {"GetDeviceDriverBaseNameW", 0, (void*)(uptr)&GetDeviceDriverBaseNameW, nullptr},
    {"GetDeviceDriverFileNameA", 0, (void*)(uptr)&GetDeviceDriverFileNameA, nullptr},
    {"GetDeviceDriverFileNameW", 0, (void*)(uptr)&GetDeviceDriverFileNameW, nullptr},
    {"EnumDeviceDrivers", 0, (void*)(uptr)&EnumDeviceDrivers, nullptr},
    {"GetPerformanceInfo", 0, (void*)(uptr)&GetPerformanceInfo, nullptr},
};

void psapi_init(void) {
    Module* m = module_find("psapi.dll");
    if (!m)
        return;
    u32 installed = 0;
    for (u32 i = 0; i < ARRAY_SIZE(g_psapi_exports); i++)
        installed += module_set_export_fn(m, g_psapi_exports[i].name,
                                          g_psapi_exports[i].fn);
    // psapi keeps these low ordinals in every Windows version checked.
    static const ModuleOrdinal ordinals[] = {
        {1, "EmptyWorkingSet"},
        {2, "EnumDeviceDrivers"},
        {5, "EnumProcessModules"},
    };
    module_install_ordinals(m, ordinals, (u32)ARRAY_SIZE(ordinals));
    Module* k32 = module_find("kernel32.dll");
    if (k32) {
        for (u32 i = 0; i < ARRAY_SIZE(g_psapi_exports); i++) {
            char kname[128];
            snprintf(kname, sizeof(kname), "K32%s", g_psapi_exports[i].name);
            module_add_export(k32, kname, g_psapi_exports[i].fn);
        }
    }
    LOG_DEBUG("psapi: installed %u exports (+K32 aliases)", installed);
}
