#include "win32/kernel32/toolhelp.h"
#include "win32/thread.h"
#include "win32/win32.h"
#include "core/handles.h"
#include "core/log.h"
#include "core/strings.h"
#include "core/teb.h"
#include "module/module.h"

#include <string.h>

// Toolhelp snapshots expose the single emulated process, its live guest
// threads and the modules the loader has mapped. The snapshot is a plain
// object with one cursor per entry type.

constexpr u32 TH32CS_SNAPHEAPLIST = 0x00000001;
constexpr u32 TH32CS_SNAPPROCESS  = 0x00000002;
constexpr u32 TH32CS_SNAPTHREAD   = 0x00000004;
constexpr u32 TH32CS_SNAPMODULE   = 0x00000008;
constexpr u32 TH32CS_SNAPMODULE32 = 0x00000010;
constexpr u32 TH32CS_SNAPALL      = TH32CS_SNAPHEAPLIST | TH32CS_SNAPPROCESS |
                                    TH32CS_SNAPTHREAD | TH32CS_SNAPMODULE;
constexpr u32 TH32CS_SNAPVALID    = TH32CS_SNAPALL | TH32CS_SNAPMODULE32;
constexpr u32 TH32CS_SNAPINHERIT  = 0x80000000;

constexpr u32 ERROR_NO_MORE_FILES_LOCAL = 18;
constexpr u32 ERROR_BAD_LENGTH_LOCAL = 24;
constexpr u32 ERROR_PARTIAL_COPY_LOCAL = 299;

struct ToolProcessEntry {
    u32 dwSize;
    u32 cntUsage;
    u32 th32ProcessID;
    u32 th32DefaultHeapID;
    u32 th32ModuleID;
    u32 cntThreads;
    u32 th32ParentProcessID;
    i32 pcPriClassBase;
    u32 dwFlags;
    char szExeFile[260];
};

struct ToolProcessEntryW {
    u32 dwSize;
    u32 cntUsage;
    u32 th32ProcessID;
    u32 th32DefaultHeapID;
    u32 th32ModuleID;
    u32 cntThreads;
    u32 th32ParentProcessID;
    i32 pcPriClassBase;
    u32 dwFlags;
    u16 szExeFile[260];
};

struct ToolThreadEntry {
    u32 dwSize;
    u32 cntUsage;
    u32 th32ThreadID;
    u32 th32OwnerProcessID;
    i32 tpBasePri;
    i32 tpDeltaPri;
    u32 dwFlags;
};

struct ToolModuleEntry {
    u32 dwSize;
    u32 th32ModuleID;
    u32 th32ProcessID;
    u32 GlblcntUsage;
    u32 ProccntUsage;
    u32 modBaseAddr;
    u32 modBaseSize;
    u32 hModule;
    char szModule[256];
    char szExePath[260];
};

struct ToolModuleEntryW {
    u32 dwSize;
    u32 th32ModuleID;
    u32 th32ProcessID;
    u32 GlblcntUsage;
    u32 ProccntUsage;
    u32 modBaseAddr;
    u32 modBaseSize;
    u32 hModule;
    u16 szModule[256];
    u16 szExePath[260];
};

struct ToolHeapList {
    u32 dwSize;
    u32 th32ProcessID;
    u32 th32HeapID;
    u32 dwFlags;
};

struct ToolHeapEntry {
    u32 dwSize;
    u32 hHandle;
    u32 dwAddress;
    u32 dwBlockSize;
    u32 dwFlags;
    u32 dwLockCount;
    u32 dwReserved;
    u32 th32ProcessID;
    u32 th32HeapID;
};

struct SnapModuleEntry {
    u32 base;
    u32 size;
    char name[256];
    char path[260];
};

constexpr u32 kSnapMaxThreads = 128;
constexpr u32 kSnapMaxModules = 256;

struct SnapshotObj {
    u32 mask;
    u32 process_index;
    u32 thread_index;
    u32 module_index;
    u32 heap_index;
    u32 process_thread_count;
    u32 thread_count;
    u32 thread_ids[kSnapMaxThreads];
    u32 module_count;
    SnapModuleEntry modules[kSnapMaxModules];
};

static SnapshotObj* snapshot_from(u32 handle) {
    return (SnapshotObj*)handle_get(handle, HANDLE_SNAPSHOT);
}

static bool process_fill(ToolProcessEntry* e, const SnapshotObj* s) {
    Module* m = module_main();
    const char* name = m && m->name[0] ? m->name : "game.exe";
    memset(e, 0, sizeof(*e));
    e->cntUsage = 1;
    e->th32ProcessID = 1;
    e->th32DefaultHeapID = 1;
    e->th32ModuleID = 1;
    e->cntThreads = s->process_thread_count;
    e->pcPriClassBase = 8; // NORMAL_PRIORITY_CLASS
    strncpy(e->szExeFile, name, sizeof(e->szExeFile) - 1);
    return true;
}

extern "C" {

u32 MEW4GAPI CreateToolhelp32Snapshot(u32 flags, u32 pid) {
    flags &= ~TH32CS_SNAPINHERIT;
    if (!flags || (flags & ~TH32CS_SNAPVALID) || (pid != 0 && pid != 1)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return kInvalidHandleValue;
    }
    SnapshotObj* s = (SnapshotObj*)calloc(1, sizeof(SnapshotObj));
    if (!s) {
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return kInvalidHandleValue;
    }
    s->mask = flags;
    // A toolhelp snapshot is a point-in-time copy. Capture the thread and
    // module lists now instead of walking live state in every *32Next call.
    s->thread_count = thread_snapshot_ids(s->thread_ids, kSnapMaxThreads);
    s->process_thread_count = s->thread_count ? s->thread_count : 1;
    if (flags & (TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32)) {
        u32 count = module_count();
        for (u32 i = 0; i < count && s->module_count < kSnapMaxModules; i++) {
            Module* m = module_at(i);
            if (!m || !m->base)
                continue;
            SnapModuleEntry* e = &s->modules[s->module_count++];
            e->base = m->base;
            e->size = m->size;
            strncpy(e->name, m->name, sizeof(e->name) - 1);
            const char* path = m->path[0] ? m->path : m->name;
            strncpy(e->path, path, sizeof(e->path) - 1);
        }
    }
    u32 h = handle_alloc(HANDLE_SNAPSHOT, s);
    if (!h) {
        free(s);
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return kInvalidHandleValue;
    }
    return h;
}

BOOL MEW4GAPI CloseToolhelp32Snapshot(u32 handle) {
    void* ptr = nullptr;
    if (!handle_close(handle, &ptr, nullptr, HANDLE_NONE, false, HANDLE_SNAPSHOT)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    free(ptr);
    return TRUE_;
}

BOOL MEW4GAPI Process32First(u32 handle, ToolProcessEntry* entry) {
    SnapshotObj* s = snapshot_from(handle);
    if (!s || !entry) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    if (!(s->mask & TH32CS_SNAPPROCESS)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    u32 size = entry->dwSize;
    if (size < sizeof(ToolProcessEntry)) {
        teb_set_last_error(ERROR_BAD_LENGTH_LOCAL);
        return FALSE_;
    }
    s->process_index = 1;
    process_fill(entry, s);
    entry->dwSize = size;
    return TRUE_;
}

BOOL MEW4GAPI Process32Next(u32 handle, ToolProcessEntry* entry) {
    SnapshotObj* s = snapshot_from(handle);
    if (!s || !entry) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    if (!(s->mask & TH32CS_SNAPPROCESS)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    u32 size = entry->dwSize;
    if (size < sizeof(ToolProcessEntry)) {
        teb_set_last_error(ERROR_BAD_LENGTH_LOCAL);
        return FALSE_;
    }
    if (s->process_index >= 1) {
        teb_set_last_error(ERROR_NO_MORE_FILES_LOCAL);
        return FALSE_;
    }
    s->process_index++;
    process_fill(entry, s);
    entry->dwSize = size;
    return TRUE_;
}

BOOL MEW4GAPI Process32FirstW(u32 handle, ToolProcessEntryW* entry) {
    SnapshotObj* s = snapshot_from(handle);
    if (!s || !entry) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    if (!(s->mask & TH32CS_SNAPPROCESS)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    u32 size = entry->dwSize;
    if (size < sizeof(ToolProcessEntryW)) {
        teb_set_last_error(ERROR_BAD_LENGTH_LOCAL);
        return FALSE_;
    }
    s->process_index = 1;
    ToolProcessEntry a;
    process_fill(&a, s);
    memset(entry, 0, sizeof(*entry));
    entry->dwSize = size;
    entry->cntUsage = a.cntUsage;
    entry->th32ProcessID = a.th32ProcessID;
    entry->th32DefaultHeapID = a.th32DefaultHeapID;
    entry->th32ModuleID = a.th32ModuleID;
    entry->cntThreads = a.cntThreads;
    entry->th32ParentProcessID = a.th32ParentProcessID;
    entry->pcPriClassBase = a.pcPriClassBase;
    entry->dwFlags = a.dwFlags;
    utf8_to_utf16(a.szExeFile, -1, entry->szExeFile, 260);
    return TRUE_;
}

BOOL MEW4GAPI Process32NextW(u32 handle, ToolProcessEntryW* entry) {
    SnapshotObj* s = snapshot_from(handle);
    if (!s || !entry) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    if (!(s->mask & TH32CS_SNAPPROCESS)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    u32 size = entry->dwSize;
    if (size < sizeof(ToolProcessEntryW)) {
        teb_set_last_error(ERROR_BAD_LENGTH_LOCAL);
        return FALSE_;
    }
    if (s->process_index >= 1) {
        teb_set_last_error(ERROR_NO_MORE_FILES_LOCAL);
        return FALSE_;
    }
    s->process_index++;
    ToolProcessEntry a;
    process_fill(&a, s);
    memset(entry, 0, sizeof(*entry));
    entry->dwSize = size;
    entry->cntUsage = a.cntUsage;
    entry->th32ProcessID = a.th32ProcessID;
    entry->th32DefaultHeapID = a.th32DefaultHeapID;
    entry->th32ModuleID = a.th32ModuleID;
    entry->cntThreads = a.cntThreads;
    entry->th32ParentProcessID = a.th32ParentProcessID;
    entry->pcPriClassBase = a.pcPriClassBase;
    entry->dwFlags = a.dwFlags;
    utf8_to_utf16(a.szExeFile, -1, entry->szExeFile, 260);
    return TRUE_;
}

static bool thread_fill(const SnapshotObj* s, u32 index, ToolThreadEntry* e) {
    if (index >= s->thread_count)
        return false;
    memset(e, 0, sizeof(*e));
    e->th32ThreadID = s->thread_ids[index];
    e->th32OwnerProcessID = 1;
    e->tpBasePri = 8;
    return true;
}

BOOL MEW4GAPI Thread32First(u32 handle, ToolThreadEntry* entry) {
    SnapshotObj* s = snapshot_from(handle);
    if (!s || !entry) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    if (!(s->mask & TH32CS_SNAPTHREAD)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    u32 size = entry->dwSize;
    if (size < sizeof(ToolThreadEntry)) {
        teb_set_last_error(ERROR_BAD_LENGTH_LOCAL);
        return FALSE_;
    }
    s->thread_index = 0;
    if (!thread_fill(s, 0, entry)) {
        teb_set_last_error(ERROR_NO_MORE_FILES_LOCAL);
        return FALSE_;
    }
    entry->dwSize = size;
    return TRUE_;
}

BOOL MEW4GAPI Thread32Next(u32 handle, ToolThreadEntry* entry) {
    SnapshotObj* s = snapshot_from(handle);
    if (!s || !entry) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    if (!(s->mask & TH32CS_SNAPTHREAD)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    u32 size = entry->dwSize;
    if (size < sizeof(ToolThreadEntry)) {
        teb_set_last_error(ERROR_BAD_LENGTH_LOCAL);
        return FALSE_;
    }
    s->thread_index++;
    if (!thread_fill(s, s->thread_index, entry)) {
        teb_set_last_error(ERROR_NO_MORE_FILES_LOCAL);
        return FALSE_;
    }
    entry->dwSize = size;
    return TRUE_;
}

static bool module_fill(const SnapshotObj* s, u32 index, ToolModuleEntry* e) {
    if (index >= s->module_count)
        return false;
    const SnapModuleEntry* m = &s->modules[index];
    memset(e, 0, sizeof(*e));
    e->th32ModuleID = index + 1;
    e->th32ProcessID = 1;
    e->GlblcntUsage = 0xffff;
    e->ProccntUsage = 0xffff;
    e->modBaseAddr = m->base;
    e->modBaseSize = m->size;
    e->hModule = m->base;
    strncpy(e->szModule, m->name, sizeof(e->szModule) - 1);
    strncpy(e->szExePath, m->path, sizeof(e->szExePath) - 1);
    return true;
}

BOOL MEW4GAPI Module32First(u32 handle, ToolModuleEntry* entry) {
    SnapshotObj* s = snapshot_from(handle);
    if (!s || !entry) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    if (!(s->mask & (TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32))) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    u32 size = entry->dwSize;
    if (size < sizeof(ToolModuleEntry)) {
        teb_set_last_error(ERROR_BAD_LENGTH_LOCAL);
        return FALSE_;
    }
    s->module_index = 0;
    if (!module_fill(s, 0, entry)) {
        teb_set_last_error(ERROR_NO_MORE_FILES_LOCAL);
        return FALSE_;
    }
    entry->dwSize = size;
    return TRUE_;
}

BOOL MEW4GAPI Module32Next(u32 handle, ToolModuleEntry* entry) {
    SnapshotObj* s = snapshot_from(handle);
    if (!s || !entry) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    if (!(s->mask & (TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32))) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    u32 size = entry->dwSize;
    if (size < sizeof(ToolModuleEntry)) {
        teb_set_last_error(ERROR_BAD_LENGTH_LOCAL);
        return FALSE_;
    }
    s->module_index++;
    if (!module_fill(s, s->module_index, entry)) {
        teb_set_last_error(ERROR_NO_MORE_FILES_LOCAL);
        return FALSE_;
    }
    entry->dwSize = size;
    return TRUE_;
}

BOOL MEW4GAPI Module32FirstW(u32 handle, ToolModuleEntryW* entry) {
    SnapshotObj* s = snapshot_from(handle);
    if (!s || !entry) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    if (!(s->mask & (TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32))) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    u32 size = entry->dwSize;
    if (size < sizeof(ToolModuleEntryW)) {
        teb_set_last_error(ERROR_BAD_LENGTH_LOCAL);
        return FALSE_;
    }
    ToolModuleEntry a;
    s->module_index = 0;
    if (!module_fill(s, 0, &a)) {
        teb_set_last_error(ERROR_NO_MORE_FILES_LOCAL);
        return FALSE_;
    }
    memset(entry, 0, sizeof(*entry));
    entry->dwSize = size;
    entry->th32ModuleID = a.th32ModuleID;
    entry->th32ProcessID = a.th32ProcessID;
    entry->GlblcntUsage = a.GlblcntUsage;
    entry->ProccntUsage = a.ProccntUsage;
    entry->modBaseAddr = a.modBaseAddr;
    entry->modBaseSize = a.modBaseSize;
    entry->hModule = a.hModule;
    utf8_to_utf16(a.szModule, -1, entry->szModule, 256);
    utf8_to_utf16(a.szExePath, -1, entry->szExePath, 260);
    return TRUE_;
}

BOOL MEW4GAPI Module32NextW(u32 handle, ToolModuleEntryW* entry) {
    SnapshotObj* s = snapshot_from(handle);
    if (!s || !entry) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    if (!(s->mask & (TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32))) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    u32 size = entry->dwSize;
    if (size < sizeof(ToolModuleEntryW)) {
        teb_set_last_error(ERROR_BAD_LENGTH_LOCAL);
        return FALSE_;
    }
    ToolModuleEntry a;
    s->module_index++;
    if (!module_fill(s, s->module_index, &a)) {
        teb_set_last_error(ERROR_NO_MORE_FILES_LOCAL);
        return FALSE_;
    }
    memset(entry, 0, sizeof(*entry));
    entry->dwSize = size;
    entry->th32ModuleID = a.th32ModuleID;
    entry->th32ProcessID = a.th32ProcessID;
    entry->GlblcntUsage = a.GlblcntUsage;
    entry->ProccntUsage = a.ProccntUsage;
    entry->modBaseAddr = a.modBaseAddr;
    entry->modBaseSize = a.modBaseSize;
    entry->hModule = a.hModule;
    utf8_to_utf16(a.szModule, -1, entry->szModule, 256);
    utf8_to_utf16(a.szExePath, -1, entry->szExePath, 260);
    return TRUE_;
}

BOOL MEW4GAPI Heap32ListFirst(u32 handle, ToolHeapList* entry) {
    SnapshotObj* s = snapshot_from(handle);
    if (!s || !entry) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    if (!(s->mask & TH32CS_SNAPHEAPLIST)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    u32 size = entry->dwSize;
    if (size < sizeof(ToolHeapList)) {
        teb_set_last_error(ERROR_BAD_LENGTH_LOCAL);
        return FALSE_;
    }
    s->heap_index = 0;
    memset(entry, 0, sizeof(*entry));
    entry->dwSize = size;
    entry->th32ProcessID = 1;
    entry->th32HeapID = 1; // the process heap
    return TRUE_;
}

BOOL MEW4GAPI Heap32ListNext(u32 handle, ToolHeapList* entry) {
    SnapshotObj* s = snapshot_from(handle);
    if (!s || !entry) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    if (!(s->mask & TH32CS_SNAPHEAPLIST)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    teb_set_last_error(ERROR_NO_MORE_FILES_LOCAL);
    return FALSE_;
}

BOOL MEW4GAPI Heap32First(ToolHeapEntry* entry, u32 pid, u32 heap_id) {
    (void)pid;
    (void)heap_id;
    if (!entry) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    // The host allocator does not expose individual block records.
    teb_set_last_error(ERROR_NO_MORE_FILES_LOCAL);
    return FALSE_;
}

BOOL MEW4GAPI Heap32Next(ToolHeapEntry* entry) {
    (void)entry;
    teb_set_last_error(ERROR_NO_MORE_FILES_LOCAL);
    return FALSE_;
}

BOOL MEW4GAPI Toolhelp32ReadProcessMemory(u32 pid, const void* base, void* buffer,
                                          u32 size, u32* read) {
    if (read)
        *read = 0;
    if (pid != 0 && pid != 1) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    if (!base || (!buffer && size)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    if (!size)
        return TRUE_;
    if (!is_guest_range(base, size) || !is_guest_range(buffer, size)) {
        teb_set_last_error(ERROR_PARTIAL_COPY_LOCAL);
        return FALSE_;
    }
    memcpy(buffer, base, size);
    if (read)
        *read = size;
    return TRUE_;
}

} // extern "C"

void toolhelp_close_object(void* ptr) {
    free(ptr);
}

static const ModuleExport g_toolhelp_exports[] = {
    {"CreateToolhelp32Snapshot", 0, (void*)(uptr)&CreateToolhelp32Snapshot, nullptr},
    {"CloseToolhelp32Snapshot", 0, (void*)(uptr)&CloseToolhelp32Snapshot, nullptr},
    {"Toolhelp32ReadProcessMemory", 0, (void*)(uptr)&Toolhelp32ReadProcessMemory, nullptr},
    {"Process32First", 0, (void*)(uptr)&Process32First, nullptr},
    {"Process32Next", 0, (void*)(uptr)&Process32Next, nullptr},
    {"Process32FirstW", 0, (void*)(uptr)&Process32FirstW, nullptr},
    {"Process32NextW", 0, (void*)(uptr)&Process32NextW, nullptr},
    {"Thread32First", 0, (void*)(uptr)&Thread32First, nullptr},
    {"Thread32Next", 0, (void*)(uptr)&Thread32Next, nullptr},
    {"Module32First", 0, (void*)(uptr)&Module32First, nullptr},
    {"Module32Next", 0, (void*)(uptr)&Module32Next, nullptr},
    {"Module32FirstW", 0, (void*)(uptr)&Module32FirstW, nullptr},
    {"Module32NextW", 0, (void*)(uptr)&Module32NextW, nullptr},
    {"Heap32ListFirst", 0, (void*)(uptr)&Heap32ListFirst, nullptr},
    {"Heap32ListNext", 0, (void*)(uptr)&Heap32ListNext, nullptr},
    {"Heap32First", 0, (void*)(uptr)&Heap32First, nullptr},
    {"Heap32Next", 0, (void*)(uptr)&Heap32Next, nullptr},
};

void toolhelp_init(void) {
    Module* m = module_find("kernel32.dll");
    if (!m)
        return;
    u32 installed = 0;
    for (u32 i = 0; i < (u32)ARRAY_SIZE(g_toolhelp_exports); i++)
        installed += module_add_export(m, g_toolhelp_exports[i].name,
                                       g_toolhelp_exports[i].fn) ? 1 : 0;
    LOG_DEBUG("kernel32: installed %u toolhelp exports", installed);
}
