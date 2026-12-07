#include "win32/kernel32/internal.h"

extern "C" {


// Report the machine's real memory instead of a hard-coded 8 GiB/2 GiB split.
// /proc/meminfo is Linux-specific, so keep a sane fallback for other hosts.
HostMemoryInfo host_memory_info(void) {
    HostMemoryInfo m = {8ull << 30, 6ull << 30, 0, 0};
    FILE* f = fopen("/proc/meminfo", "r");
    if (!f)
        return m;
    u64 total = 0, avail = 0, swap_total = 0, swap_free = 0;
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        unsigned long long kb = 0;
        if (sscanf(line, "MemTotal: %llu", &kb) == 1)
            total = kb * 1024ull;
        else if (sscanf(line, "MemAvailable: %llu", &kb) == 1)
            avail = kb * 1024ull;
        else if (sscanf(line, "SwapTotal: %llu", &kb) == 1)
            swap_total = kb * 1024ull;
        else if (sscanf(line, "SwapFree: %llu", &kb) == 1)
            swap_free = kb * 1024ull;
    }
    fclose(f);
    if (total) {
        m.total_phys = total;
        m.avail_phys = avail ? avail : total / 4;
    }
    m.total_swap = swap_total;
    m.avail_swap = swap_free;
    return m;
}

static u32 memory_load_percent(const HostMemoryInfo& m) {
    if (!m.total_phys)
        return 0;
    u64 used = m.total_phys > m.avail_phys ? m.total_phys - m.avail_phys : 0;
    return (u32)(used * 100 / m.total_phys);
}

void MEW4GAPI GlobalMemoryStatus(MEMORYSTATUS_* status) {
    if (!status)
        return;
    HostMemoryInfo m = host_memory_info();
    u64 page_total = m.total_phys + m.total_swap;
    u64 page_avail = m.avail_phys + m.avail_swap;
    status->dwLength = sizeof(*status);
    status->dwMemoryLoad = memory_load_percent(m);
    status->dwTotalPhys = (u32)(m.total_phys > 0x7fffffffull ? 0x7fffffffull : m.total_phys);
    status->dwAvailPhys = (u32)(m.avail_phys > 0x7fffffffull ? 0x7fffffffull : m.avail_phys);
    status->dwTotalPageFile =
        (u32)(page_total > 0xffffffffull ? 0xffffffffull : page_total);
    status->dwAvailPageFile =
        (u32)(page_avail > 0xffffffffull ? 0xffffffffull : page_avail);
    status->dwTotalVirtual = 0x7fffffffu;
    status->dwAvailVirtual = 0x7ff00000u;
}

BOOL MEW4GAPI GlobalMemoryStatusEx(MEMORYSTATUSEX_* status) {
    if (!status || status->dwLength != sizeof(*status)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    HostMemoryInfo m = host_memory_info();
    status->dwMemoryLoad = memory_load_percent(m);
    status->ullTotalPhys = m.total_phys;
    status->ullAvailPhys = m.avail_phys;
    status->ullTotalPageFile = m.total_phys + m.total_swap;
    status->ullAvailPageFile = m.avail_phys + m.avail_swap;
    status->ullTotalVirtual = 0x7fffffffull;
    status->ullAvailVirtual = 0x7ff00000ull;
    status->ullAvailExtendedVirtual = 0;
    return TRUE_;
}

BOOL MEW4GAPI GetPhysicallyInstalledSystemMemory(u64* memory) {
    if (!memory)
        return FALSE_;
    *memory = host_memory_info().total_phys / 1024ull; // KB, as documented
    return TRUE_;
}

void host_processor_info(u32* count, u32* mask);

// SYSTEM_LOGICAL_PROCESSOR_INFORMATION is 24 bytes on x86 (two dwords and a
// 16-byte union). Bink asks for one RelationProcessorCore entry per core when
// sizing its worker pool.
BOOL MEW4GAPI GetLogicalProcessorInformation(void* buffer, u32* returned) {
    u32 count = 1;
    u32 mask = 1;
    host_processor_info(&count, &mask);
    const u32 entry_size = 24;
    u32 need = count * entry_size;
    u32 cap = returned ? *returned : 0;
    if (returned)
        *returned = need;
    if (!buffer || cap < need) {
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return FALSE_;
    }
    u8* out = (u8*)buffer;
    for (u32 i = 0; i < count; i++) {
        u8* e = out + i * entry_size;
        memset(e, 0, entry_size);
        *(u32*)(e + 0) = 1u << i; // ProcessorMask
        *(u32*)(e + 4) = 0;       // RelationProcessorCore
        // ProcessorCore.Flags = 0: one logical processor per core entry.
    }
    return TRUE_;
}

// Windows reports the CPUs the process may run on, not a hardcoded 1.
// Reporting one processor is not cosmetic: UE3 (and other engines) take
// entirely different code paths on a uniprocessor machine, e.g.
// UGameEngine::LoadMap only starts the loading movie early when more than one
// processor is available, and otherwise defers it to the end of the load. The
// result is a multi-second freeze with no loading screen on a fast host.
static cpu_set_t g_host_cpu_set;
static u32 g_host_cpu_count;
static mew4g_mutex_t g_host_cpu_lock = MEW4G_MUTEX_INITIALIZER;

void host_processor_info(u32* count, u32* mask) {
    mew4g_mutex_lock(&g_host_cpu_lock);
    if (!g_host_cpu_count) {
        u32 n = 0;
        CPU_ZERO(&g_host_cpu_set);
        if (syscall(SYS_sched_getaffinity, 0, sizeof(g_host_cpu_set), &g_host_cpu_set) > 0) {
            for (int i = 0; i < CPU_SETSIZE && n < 32; i++)
                if (CPU_ISSET(i, &g_host_cpu_set))
                    n++;
        }
        if (!n) {
            long online = sysconf(_SC_NPROCESSORS_ONLN);
            n = online > 0 ? (u32)online : 1;
            if (n > 32) n = 32;
            CPU_ZERO(&g_host_cpu_set);
            for (u32 i = 0; i < n; i++) CPU_SET(i, &g_host_cpu_set);
        }
        g_host_cpu_count = n;
    }
    u32 n = g_host_cpu_count;
    mew4g_mutex_unlock(&g_host_cpu_lock);
    *count = n;
    *mask = n >= 32 ? 0xffffffffu : ((1u << n) - 1u);
}

void mew4g_host_cpu_info(u32* count, u32* mask) {
    host_processor_info(count, mask);
}

// Translate a compacted guest mask back to the host CPU set: guest bit i is
// the i-th CPU in the initial allowed set. tid 0 means the
// calling thread; any other value is a Linux tid (sched_setaffinity accepts
// both).
static bool apply_affinity_to_tid(u32 mask, int tid) {
    if (!mask)
        return false;
    u32 count, system;
    host_processor_info(&count, &system);
    const cpu_set_t& host = g_host_cpu_set;
    cpu_set_t wanted;
    CPU_ZERO(&wanted);
    u32 index = 0;
    for (int i = 0; i < CPU_SETSIZE; i++) {
        if (!CPU_ISSET(i, &host))
            continue;
        if (index >= 32)
            break;
        if (mask & (1u << index))
            CPU_SET(i, &wanted);
        index++;
    }
    if (!index || mask & ~((index >= 32) ? 0xffffffffu : ((1u << index) - 1u)))
        return false;
    // Raw syscall: the static-musl build rejects libc pthread affinity
    // symbols, and musl implements sched_setaffinity through them.
    return syscall(SYS_sched_setaffinity, tid, sizeof(wanted), &wanted) == 0;
}

bool mew4g_host_apply_affinity(u32 mask) {
    return apply_affinity_to_tid(mask, 0);
}

bool mew4g_host_apply_affinity_tid(u32 mask, u32 tid) {
    return tid ? apply_affinity_to_tid(mask, (int)tid) : false;
}

u32 mew4g_host_current_cpu_index(void) {
    unsigned cpu = 0;
    if (syscall(SYS_getcpu, &cpu, nullptr, nullptr) != 0)
        return 0;
    u32 count, system;
    host_processor_info(&count, &system);
    const cpu_set_t& host = g_host_cpu_set;
    u32 index = 0;
    for (int i = 0; i < CPU_SETSIZE; i++) {
        if (!CPU_ISSET(i, &host))
            continue;
        if ((unsigned)i == cpu)
            return index;
        index++;
    }
    return 0;
}

void MEW4GAPI GetSystemInfo(SYSTEM_INFO* si) {
    if (!si)
        return;
    u32 count = 1;
    u32 mask = 1;
    host_processor_info(&count, &mask);
    memset(si, 0, sizeof(*si));
    si->wProcessorArchitecture = 0; // x86
    si->dwPageSize = kPageSize;
    si->lpMinimumApplicationAddress = (void*)(uptr)kArenaBase;
    si->lpMaximumApplicationAddress = (void*)(uptr)(arena_end() - 1);
    si->dwActiveProcessorMask = mask;
    si->dwNumberOfProcessors = count;
    si->dwProcessorType = 586;
    si->dwAllocationGranularity = 0x10000;
    si->wProcessorLevel = 6;
    si->wProcessorRevision = 0;
}

BOOL MEW4GAPI IsWow64Process(u32 process, BOOL* wow64) {
    if (!handle_is_current_process(process)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    if (!wow64) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    // mew4g executes 32-bit images directly on a 32-bit guest address space;
    // there is no WOW64 thunk layer above the process.
    *wow64 = FALSE_;
    return TRUE_;
}

void* MEW4GAPI VirtualAlloc(void* lpAddress, SIZE_T dwSize, u32 flAllocationType, u32 flProtect) {
    if (!dwSize) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return nullptr;
    }
    constexpr u32 kAllocFlags = MEM_COMMIT | MEM_RESERVE | MEM_RESET;
    // Windows rejects a request that names no operation, a MEM_RELEASE here,
    // or a commit without a protection value.
    if (!(flAllocationType & kAllocFlags) || (flAllocationType & MEM_RELEASE) ||
        ((flAllocationType & MEM_COMMIT) && flProtect == 0)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return nullptr;
    }
    u32 preferred = 0;
    if (lpAddress) {
        uptr a = (uptr)lpAddress;
        if (a < kArenaBase || a >= arena_end()) {
            teb_set_last_error(ERROR_INVALID_PARAMETER);
            return nullptr;
        }
        preferred = (u32)a;
    }

    // MEM_RESET marks an existing range as discardable without reallocating.
    if ((flAllocationType & MEM_RESET) && !(flAllocationType & (MEM_RESERVE | MEM_COMMIT))) {
        if (!lpAddress || !arena_owned(&g_arena, lpAddress, dwSize)) {
            teb_set_last_error(ERROR_INVALID_PARAMETER);
            return nullptr;
        }
        return (void*)((uptr)lpAddress & ~(uptr)(kPageSize - 1));
    }

    // Commit an existing reservation in place.
    if (lpAddress && (flAllocationType & MEM_COMMIT) && !(flAllocationType & MEM_RESERVE)) {
        if (!arena_owned(&g_arena, lpAddress, dwSize) ||
            !arena_protect(&g_arena, lpAddress, dwSize, prot_from_win32(flProtect))) {
            teb_set_last_error(ERROR_INVALID_PARAMETER);
            return nullptr;
        }
        arena_set_committed(&g_arena, lpAddress, dwSize, true);
        return (void*)((uptr)lpAddress & ~(uptr)(kPageSize - 1));
    }

    int prot = PROT_NONE;
    if (flAllocationType & MEM_COMMIT)
        prot = prot_from_win32(flProtect);
    usize allocation_size = dwSize;
    if (preferred) {
        usize adjustment = preferred & 0xffffu;
        if (allocation_size > (usize)-1 - adjustment) {
            teb_set_last_error(ERROR_INVALID_PARAMETER);
            return nullptr;
        }
        allocation_size += adjustment;
    }
    constexpr u32 kMemTopDown = 0x00100000u;
    void* p = (!preferred && (flAllocationType & kMemTopDown))
                  ? arena_alloc_top(&g_arena, allocation_size, 0x10000, prot)
                  : arena_alloc(&g_arena, allocation_size, 0x10000, preferred, prot,
                                preferred != 0);
    if (!p && !preferred && heap_reclaim_empty() > 0) {
        p = (flAllocationType & kMemTopDown)
                ? arena_alloc_top(&g_arena, allocation_size, 0x10000, prot)
                : arena_alloc(&g_arena, allocation_size, 0x10000, 0, prot, false);
    }
    if (!p)
        teb_set_last_error(preferred ? 487 /* ERROR_INVALID_ADDRESS */ : ERROR_NOT_ENOUGH_MEMORY);
    else {
        arena_set_allocation_protection(&g_arena, p, prot_from_win32(flProtect));
        if (flAllocationType & MEM_COMMIT)
            arena_set_committed(&g_arena, p, allocation_size, true);
    }
    return p;
}

BOOL MEW4GAPI VirtualFree(void* lpAddress, SIZE_T dwSize, u32 dwFreeType) {
    if (!lpAddress) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    if (dwFreeType == MEM_RELEASE) {
        // MSDN: MEM_RELEASE requires dwSize to be zero, otherwise the call
        // fails with ERROR_INVALID_PARAMETER.
        if (dwSize) {
            teb_set_last_error(ERROR_INVALID_PARAMETER);
            return FALSE_;
        }
        if (!arena_free(&g_arena, lpAddress, 0)) {
            teb_set_last_error(ERROR_INVALID_PARAMETER);
            return FALSE_;
        }
        return TRUE_;
    }
    if (dwFreeType == MEM_DECOMMIT) {
        if (!dwSize || !arena_owned(&g_arena, lpAddress, dwSize) ||
            !arena_protect(&g_arena, lpAddress, dwSize, PROT_NONE)) {
            teb_set_last_error(ERROR_INVALID_PARAMETER);
            return FALSE_;
        }
        uptr page = (uptr)lpAddress & ~(uptr)(kPageSize - 1);
        uptr end = ((uptr)lpAddress + dwSize + kPageSize - 1) & ~(uptr)(kPageSize - 1);
        madvise((void*)page, end - page, MADV_DONTNEED);
        arena_set_committed(&g_arena, lpAddress, dwSize, false);
        return TRUE_;
    }
    teb_set_last_error(ERROR_INVALID_PARAMETER);
    return FALSE_;
}

static u32 win32_protection_from_host(int prot);

BOOL MEW4GAPI VirtualProtect(void* lpAddress, SIZE_T dwSize, u32 flNewProtect, u32* lpflOldProtect) {
    if (!lpAddress || !dwSize || !lpflOldProtect) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    switch (flNewProtect & 0xffu) {
    case PAGE_NOACCESS: case PAGE_READONLY: case PAGE_READWRITE: case PAGE_WRITECOPY:
    case PAGE_EXECUTE: case PAGE_EXECUTE_READ: case PAGE_EXECUTE_READWRITE:
    case PAGE_EXECUTE_WRITECOPY: break;
    default:
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    if (flNewProtect & ~0x7ffu) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    u64 address = (uptr)lpAddress;
    u64 end64 = (address + (u64)dwSize + kPageSize - 1) & ~(u64)(kPageSize - 1);
    if (end64 > 0xffffffffull) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    int old_prot = 0;
    void* allocation = nullptr;
    bool queried = arena_query(&g_arena, lpAddress, &allocation, nullptr, nullptr,
                               nullptr, &old_prot, nullptr);
    int prot = prot_from_win32(flNewProtect);
    if (!arena_protect(&g_arena, lpAddress, dwSize, prot, true)) {
        // Never make reserved or free arena pages accessible through mprotect:
        // if the range overlaps the arena, only loader-owned images (mapped
        // outside arena_alloc()) may fall back to mprotect. Ranges outside
        // the arena (external images at low bases, or builtin Win32 API
        // exports hot-patched by hook libraries like DFEngine/Detours) may
        // also use mprotect; unmapped pages fail with ENOMEM.
        uptr page = (uptr)lpAddress & ~(uptr)(kPageSize - 1);
        u64 arena_start = (u64)(uptr)g_arena.base;
        u64 arena_limit = arena_start + (u64)g_arena.size;
        bool overlaps_arena = g_arena.initialized &&
                              (u64)page < arena_limit && end64 > arena_start;
        Module* m = module_find_containing((u32)address);
        bool in_module = m && end64 <= (u64)m->base + m->size;
        if (allocation || (overlaps_arena && !in_module) ||
            mprotect((void*)page, (usize)(end64 - page), prot) != 0) {
            teb_set_last_error(487); // ERROR_INVALID_ADDRESS
            return FALSE_;
        }
        queried = false;
    }
    // For arena blocks report the real previous protection; for loader-mapped
    // module pages outside arena_alloc() fall back to EXECUTE_READWRITE so
    // hook patchers (DFEngine/SR2) keep code pages executable when restoring.
    *lpflOldProtect = queried ? win32_protection_from_host(old_prot) : PAGE_EXECUTE_READWRITE;
    return TRUE_;
}

BOOL MEW4GAPI VirtualProtectEx(u32 process, void* lpAddress, SIZE_T dwSize,
                               u32 flNewProtect, u32* lpflOldProtect) {
    if (!handle_is_current_process(process)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    return VirtualProtect(lpAddress, dwSize, flNewProtect, lpflOldProtect);
}

PrivateHeap* g_private_heaps;
mew4g_mutex_t g_private_heaps_lock = MEW4G_MUTEX_INITIALIZER;

// Caller holds g_private_heaps_lock.
PrivateHeap* private_heap_find(u32 handle) {
    for (PrivateHeap* h = g_private_heaps; h; h = h->next)
        if (h->handle == handle)
            return h;
    return nullptr;
}

u32 MEW4GAPI HeapCreate(u32 flOptions, SIZE_T initial, SIZE_T maximum) {
    (void)initial;
    (void)maximum;
    PrivateHeap* h = (PrivateHeap*)calloc(1, sizeof(*h));
    if (!h) {
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return 0;
    }
    h->executable = (flOptions & 0x00040000u) != 0; // HEAP_CREATE_ENABLE_EXECUTE
    mew4g_mutex_lock(&g_private_heaps_lock);
    h->handle = handle_alloc(HANDLE_HEAP, h);
    if (h->handle) {
        h->next = g_private_heaps;
        g_private_heaps = h;
    }
    u32 handle = h->handle;
    mew4g_mutex_unlock(&g_private_heaps_lock);
    if (!handle) {
        free(h);
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return 0;
    }
    return handle;
}

BOOL MEW4GAPI HeapDestroy(u32 heap) {
    mew4g_mutex_lock(&g_private_heaps_lock);
    PrivateHeap** link = &g_private_heaps;
    while (*link && (*link)->handle != heap)
        link = &(*link)->next;
    if (!*link) {
        mew4g_mutex_unlock(&g_private_heaps_lock);
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    PrivateHeap* h = *link;
    *link = h->next;
    handle_close(heap, nullptr, nullptr, HANDLE_NONE, false, HANDLE_HEAP);
    // Windows releases the blocks the guest left allocated on HeapDestroy.
    heap_free_owner_blocks(heap, &h->blocks);
    free(h);
    mew4g_mutex_unlock(&g_private_heaps_lock);
    return TRUE_;
}

u32 MEW4GAPI GetProcessHeap(void) {
    return g_default_heap;
}

void* MEW4GAPI HeapAlloc(u32 heap, u32 flags, SIZE_T size) {
    // HeapAlloc does not set the thread's last error on failure.
    if (heap == g_default_heap)
        return heap_alloc(flags & ~0x00040000u, size);
    mew4g_mutex_lock(&g_private_heaps_lock);
    PrivateHeap* h = private_heap_find(heap);
    u32 alloc_flags = (flags & ~0x00040000u) | (h && h->executable ? 0x00040000u : 0u);
    void* mem = h ? heap_alloc_owned(alloc_flags, size, heap, &h->blocks) : nullptr;
    mew4g_mutex_unlock(&g_private_heaps_lock);
    return mem;
}

BOOL MEW4GAPI HeapFree(u32 heap, u32 flags, void* mem) {
    (void)flags;
    if (heap == g_default_heap) {
        if (!mem || (heap_owned(mem, 0) && heap_free(mem)))
            return TRUE_;
    } else {
        mew4g_mutex_lock(&g_private_heaps_lock);
        PrivateHeap* h = private_heap_find(heap);
        bool ok = h && heap_free_owned(mem, heap, &h->blocks);
        mew4g_mutex_unlock(&g_private_heaps_lock);
        if (ok)
            return TRUE_;
    }
    teb_set_last_error(ERROR_INVALID_PARAMETER);
    return FALSE_;
}

void* MEW4GAPI HeapReAlloc(u32 heap, u32 flags, void* mem, SIZE_T size) {
    // Unlike C realloc, a null input is not an allocation request.
    // HeapReAlloc does not set the thread's last error on failure.
    if (!mem)
        return nullptr;
    if (heap == g_default_heap)
        return heap_owned(mem, 0) ? heap_realloc(flags & ~0x00040000u, mem, size) : nullptr;
    mew4g_mutex_lock(&g_private_heaps_lock);
    PrivateHeap* h = private_heap_find(heap);
    u32 alloc_flags = (flags & ~0x00040000u) | (h && h->executable ? 0x00040000u : 0u);
    void* result = h ? heap_realloc_owned(alloc_flags, mem, size, heap, &h->blocks) : nullptr;
    mew4g_mutex_unlock(&g_private_heaps_lock);
    return result;
}

BOOL MEW4GAPI HeapSetInformation(u32 heap, u32 info_class, const void* info, SIZE_T size) {
    (void)info;
    (void)size;
    // HeapEnableTerminationOnCorruption / HeapCompatibilityInformation: the
    // runtime cannot change its allocator policy, but the call is advisory.
    if (info_class > 2) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    // HeapEnableTerminationOnCorruption is process-wide and accepts NULL.
    mew4g_mutex_lock(&g_private_heaps_lock);
    bool valid = (info_class == 1 && !heap) || heap == g_default_heap || private_heap_find(heap);
    mew4g_mutex_unlock(&g_private_heaps_lock);
    if (!valid) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    return TRUE_;
}

SIZE_T MEW4GAPI HeapSize(u32 heap, u32 flags, const void* mem) {
    (void)flags;
    mew4g_mutex_lock(&g_private_heaps_lock);
    bool valid_heap = heap == g_default_heap || private_heap_find(heap);
    u32 owner = heap == g_default_heap ? 0 : heap;
    SIZE_T size = valid_heap && heap_owned(mem, owner) ? heap_size(mem) : 0xffffffffu;
    mew4g_mutex_unlock(&g_private_heaps_lock);
    if (mem && size == 0xffffffffu)
        teb_set_last_error(ERROR_INVALID_PARAMETER);
    return size;
}


// Global/Local allocations record their requested size so GlobalSize and a
// GMEM_ZEROINIT reallocation use the caller's size, not malloc_usable_size
// (which is larger than the request and left the bytes in between unzeroed).
// LocalFree also accepts pointers from other allocators, so the size lives in
// a side table instead of a header in front of the returned block.
GlobalSizeNode* g_global_sizes;
mew4g_mutex_t g_global_sizes_lock = MEW4G_MUTEX_INITIALIZER;

void global_size_record(void* ptr, usize size, u32 flags) {
    if (!ptr) return;
    mew4g_mutex_lock(&g_global_sizes_lock);
    for (GlobalSizeNode* n = g_global_sizes; n; n = n->next) {
        if (n->ptr == ptr) {
            n->size = size;
            n->flags = flags;
            mew4g_mutex_unlock(&g_global_sizes_lock);
            return;
        }
    }
    GlobalSizeNode* n = (GlobalSizeNode*)malloc(sizeof(*n));
    if (n) {
        n->ptr = ptr;
        n->size = size;
        n->flags = flags;
        n->locks = 0;
        n->next = g_global_sizes;
        g_global_sizes = n;
    }
    mew4g_mutex_unlock(&g_global_sizes_lock);
}

bool global_size_find(void* ptr, usize* size) {
    bool found = false;
    mew4g_mutex_lock(&g_global_sizes_lock);
    for (GlobalSizeNode* n = g_global_sizes; n; n = n->next) {
        if (n->ptr == ptr) {
            if (size) *size = n->size;
            found = true;
            break;
        }
    }
    mew4g_mutex_unlock(&g_global_sizes_lock);
    return found;
}

void global_size_forget(void* ptr) {
    if (!ptr) return;
    mew4g_mutex_lock(&g_global_sizes_lock);
    GlobalSizeNode** link = &g_global_sizes;
    while (*link && (*link)->ptr != ptr) link = &(*link)->next;
    GlobalSizeNode* n = *link;
    if (n) *link = n->next;
    mew4g_mutex_unlock(&g_global_sizes_lock);
    free(n);
}

void global_size_replace(void* old_ptr, void* new_ptr, usize size) {
    mew4g_mutex_lock(&g_global_sizes_lock);
    for (GlobalSizeNode* n = g_global_sizes; n; n = n->next) {
        if (n->ptr == old_ptr) {
            n->ptr = new_ptr;
            n->size = size;
            mew4g_mutex_unlock(&g_global_sizes_lock);
            return;
        }
    }
    GlobalSizeNode* n = (GlobalSizeNode*)malloc(sizeof(*n));
    if (n) {
        n->ptr = new_ptr;
        n->size = size;
        n->flags = 0;
        n->locks = 0;
        n->next = g_global_sizes;
        g_global_sizes = n;
    }
    mew4g_mutex_unlock(&g_global_sizes_lock);
}

bool global_lock_count(void* ptr, i32 delta, u32* remaining, u32* flags) {
    bool locked = false;
    mew4g_mutex_lock(&g_global_sizes_lock);
    for (GlobalSizeNode* n = g_global_sizes; n; n = n->next) {
        if (n->ptr != ptr)
            continue;
        if (flags)
            *flags = n->flags;
        // Fixed blocks have no lock count in Win32.
        if (!(n->flags & 0x2)) {
            if (remaining)
                *remaining = 0;
            locked = true;
            break;
        }
        if (delta) {
            if (delta > 0) {
                if (n->locks == 0xffffffffu) {
                    mew4g_mutex_unlock(&g_global_sizes_lock);
                    return false;
                }
                n->locks++;
            } else if (n->locks == 0) {
                mew4g_mutex_unlock(&g_global_sizes_lock);
                return false;
            } else {
                n->locks--;
            }
        }
        if (remaining)
            *remaining = n->locks;
        locked = true;
        break;
    }
    mew4g_mutex_unlock(&g_global_sizes_lock);
    return locked;
}

void* MEW4GAPI LocalAlloc(u32 flags, SIZE_T bytes) {
    void* p = (flags & 0x40) ? calloc(1, bytes ? bytes : 1) : malloc(bytes ? bytes : 1);
    if (p)
        global_size_record(p, (usize)bytes, flags);
    return p;
}

u32 MEW4GAPI LocalFree(void* mem) {
    if (mem) {
        global_size_forget(mem);
        free(mem);
    }
    return 0;
}

void* MEW4GAPI GlobalAlloc(u32 flags, SIZE_T bytes) {
    return LocalAlloc(flags, bytes);
}

u32 MEW4GAPI GlobalFree(void* mem) {
    return LocalFree(mem);
}

void* MEW4GAPI GlobalLock(void* mem) {
    // Single atomic lookup+increment under g_global_sizes_lock (no-op for fixed blocks).
    u32 flags = 0, locks = 0;
    global_lock_count(mem, 1, &locks, &flags);
    return mem;
}

BOOL MEW4GAPI GlobalUnlock(void* mem) {
    u32 flags = 0, remaining = 0;
    if (!global_lock_count(mem, -1, &remaining, &flags)) {
        // Distinguish "not moveable / unknown" from "moveable with lock count 0".
        teb_set_last_error((flags & 0x2) ? 158u /* ERROR_NOT_LOCKED */ : 0u);
        return FALSE_;
    }
    if (!(flags & 0x2)) {
        teb_set_last_error(0);
        return FALSE_;
    }
    // The final unlock returns FALSE as well, but without an error.
    teb_set_last_error(0);
    return remaining != 0 ? TRUE_ : FALSE_;
}

static u32 copy_system_directory_a(char* buf, u32 size, const char* path) {
    u32 len = (u32)strlen(path);
    if (size <= len) return len + 1;
    if (!buf) { teb_set_last_error(ERROR_INVALID_PARAMETER); return 0; }
    memcpy(buf, path, len + 1);
    return len;
}

static u32 copy_system_directory_w(u16* buf, u32 size, const char* path) {
    u32 len = (u32)utf8_to_utf16(path, -1, nullptr, 0);
    if (size <= len) return len + 1;
    if (!buf) { teb_set_last_error(ERROR_INVALID_PARAMETER); return 0; }
    utf8_to_utf16(path, -1, buf, (i32)size);
    return len;
}

u32 MEW4GAPI GetWindowsDirectoryA(char* buf, u32 size) {
    return copy_system_directory_a(buf, size, "C:\\Windows");
}

u32 MEW4GAPI GetSystemDirectoryA(char* buf, u32 size) {
    return copy_system_directory_a(buf, size, "C:\\Windows\\System32");
}

u32 MEW4GAPI GetWindowsDirectoryW(u16* buf, u32 size) {
    return copy_system_directory_w(buf, size, "C:\\Windows");
}

u32 MEW4GAPI GetSystemDirectoryW(u16* buf, u32 size) {
    return copy_system_directory_w(buf, size, "C:\\Windows\\System32");
}

u32 MEW4GAPI GetSystemWindowsDirectoryA(char* buf, u32 size) {
    return GetWindowsDirectoryA(buf, size);
}

u32 MEW4GAPI GetSystemWindowsDirectoryW(u16* buf, u32 size) {
    // The VC8/VC9 CRTs probe this API in their DllMain to decide whether they
    // were loaded from WinSxS. mew4g has no SxS store, and a real path makes
    // them raise R6034 for private-deployment CRTs next to the executable.
    // A zero result makes the CRT skip that check. Keep the real path for
    // every other caller.
    Module* caller = module_find_containing((u32)(uptr)__builtin_return_address(0));
    if (caller && (strcasecmp(caller->name, "msvcr80.dll") == 0 ||
                   strcasecmp(caller->name, "msvcr90.dll") == 0)) {
        teb_set_last_error(0);
        return 0;
    }
    return GetWindowsDirectoryW(buf, size);
}

u32 MEW4GAPI GetTempPathA(u32 size, char* buf) {
    const char* s = "C:\\users\\user\\Temp\\";
    u32 n = (u32)strlen(s);
    if (size) {
        if (!buf) {
            teb_set_last_error(ERROR_INVALID_PARAMETER);
            return 0;
        }
        if (n < size) {
            memcpy(buf, s, n + 1);
            return n;
        }
        // Windows reports the required size and leaves the buffer untouched.
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return n + 1;
    }
    teb_set_last_error(ERROR_INSUFFICIENT_BUFFER);
    return n + 1;
}

u32 MEW4GAPI GetEnvironmentVariableA(const char* name, char* buf, u32 size) {
    // The guest environment starts with synthetic Windows defaults; host
    // environment variables are never exposed to the guest.
    const char* value = guest_env_get(name);
    if (!value) {
        teb_set_last_error(203 /* ERROR_ENVVAR_NOT_FOUND */);
        return 0;
    }
    u32 n = (u32)strlen(value);
    if (size <= n || !buf) {
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return n + 1;
    }
    if (!n) teb_set_last_error(0);
    memcpy(buf, value, n + 1);
    return n;
}

static u32 win32_protection_from_host(int prot) {
    if (prot & PROT_EXEC)
        return (prot & PROT_WRITE) ? PAGE_EXECUTE_READWRITE :
               (prot & PROT_READ) ? PAGE_EXECUTE_READ : PAGE_EXECUTE;
    return (prot & PROT_WRITE) ? PAGE_READWRITE : (prot & PROT_READ) ? PAGE_READONLY : PAGE_NOACCESS;
}

SIZE_T MEW4GAPI VirtualQuery(const void* address, MEMORY_BASIC_INFORMATION* info, SIZE_T length) {
    if (!info || length < sizeof(MEMORY_BASIC_INFORMATION)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    uptr addr = (uptr)address;
    if (addr >= kArenaBase && addr < arena_end()) {
        void* allocation = nullptr;
        void* region = nullptr;
        usize region_size = 0;
        bool committed = false;
        int prot = 0, allocation_prot = 0;
        if (!arena_query(&g_arena, address, &allocation, &region, &region_size,
                         &committed, &prot, &allocation_prot)) {
            teb_set_last_error(ERROR_INVALID_PARAMETER);
            return 0;
        }
        u32 win_prot = win32_protection_from_host(prot);
        bool mapped_view = false;
        if (allocation) {
            mew4g_mutex_lock(&g_views_lock);
            for (u32 i = 0; i < ARRAY_SIZE(g_views); ++i) {
                const MappingView* v = &g_views[i];
                if (v->used && addr >= (uptr)v->ptr && addr - (uptr)v->ptr < v->size) {
                    mapped_view = true;
                    break;
                }
            }
            mew4g_mutex_unlock(&g_views_lock);
        }
        memset(info, 0, sizeof(*info));
        info->BaseAddress = region;
        info->AllocationBase = allocation;
        info->AllocationProtect = allocation ? win32_protection_from_host(allocation_prot) : 0;
        info->RegionSize = (u32)region_size;
        info->State = !allocation ? MEM_FREE : committed ? MEM_COMMIT : MEM_RESERVE;
        info->Protect = committed ? win_prot : 0;
        info->Type = !allocation ? 0 : mapped_view ? 0x00040000u : MEM_PRIVATE; // MEM_MAPPED
        return sizeof(MEMORY_BASIC_INFORMATION);
    }
    // PE images mapped outside the arena (exe at 0x400000, DFEngine at
    // 0x10000000, system DLLs) via MAP_FIXED_NOREPLACE. Juiced PatchIat
    // does VirtualQuery(IAT) then VirtualProtect(Base, RegionSize).
    // Returning RegionSize=0 made VirtualProtect fail (size 0) and
    // PatchIat("Kernel32.GetVersionExA") fail.
    if (Module* m = module_find_containing((u32)addr)) {
        uptr base = addr & ~(uptr)(kPageSize - 1);
        uptr mod_end = (uptr)m->base + m->size;
        memset(info, 0, sizeof(*info));
        info->BaseAddress = (void*)base;
        info->AllocationBase = (void*)(uptr)m->base;
        info->AllocationProtect = PAGE_EXECUTE_READWRITE;
        info->RegionSize = (u32)(mod_end > base ? mod_end - base : kPageSize);
        info->State = MEM_COMMIT;
        info->Protect = PAGE_EXECUTE_READWRITE;
        info->Type = 0x01000000u; // MEM_IMAGE
        return sizeof(MEMORY_BASIC_INFORMATION);
    }
    // Unknown address (host libs like DXVK at 0x8410000, vsyscall, etc.).
    // A typical scanner loops `addr = BaseAddress + RegionSize`; returning
    // RegionSize=0 wedges it on the same address forever (100% CPU, no
    // window — the SR2 hang). Report the whole gap as one FREE region so
    // the scan advances: below the arena, up to the arena base; above it,
    // a single page (host mappings are sparse there).
    // Unknown address (host libs like DXVK at 0x8410000, gaps between the
    // external PEs, vsyscall, etc.). Report one page as FREE so scanners of
    // the form `addr = BaseAddress + RegionSize` advance. A whole-gap jump
    // (e.g. straight to the arena) would skip SR2/DFEngine/binkw32 and make
    // DFEngine's startup scanner miss its patterns and assert (0x100E4D3B).
    memset(info, 0, sizeof(*info));
    uptr base = addr & ~(uptr)(kPageSize - 1);
    info->BaseAddress = (void*)base;
    info->RegionSize = (u32)kPageSize;
    info->State = MEM_FREE;
    return sizeof(MEMORY_BASIC_INFORMATION);
}

// VirtualQueryEx only exposes this process; there is no other address space
// to inspect.
SIZE_T MEW4GAPI VirtualQueryEx(u32 process, const void* address,
                               MEMORY_BASIC_INFORMATION* info, SIZE_T length) {
    if (!handle_is_current_process(process)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return 0;
    }
    return VirtualQuery(address, info, length);
}

} // extern "C"
