#include "core/teb.h"
#include "core/common.h"
#include "core/arena.h"
#include "core/heap.h"
#include "core/strings.h"

#include <sys/mman.h>
#include <stdlib.h>
#include "core/log.h"
#include "core/sync.h"

struct user_desc {
    u32 entry_number;
    u32 base_addr;
    u32 limit;
    u32 seg_32bit : 1;
    u32 contents : 2;
    u32 read_exec_only : 1;
    u32 limit_in_pages : 1;
    u32 seg_not_present : 1;
    u32 useable : 1;
    u32 lm : 1;
};

static __thread TEB* g_current_teb = nullptr;
static __thread u32 g_fs_entry = 0xffffffffu;
static __thread bool g_fs_ldt = false;
// LDT slot 0 is reserved by musl's set_thread_area fallback.
static u8 g_ldt_used[2048];
static PEB* g_peb = nullptr;
static mew4g_mutex_t g_tls_lock = MEW4G_MUTEX_INITIALIZER;
static mew4g_mutex_t g_ldr_lock = MEW4G_MUTEX_INITIALIZER;
static constexpr u32 kTlsInlineSlots = 64;
static constexpr u32 kTlsExpansionSlots = 1024;
static constexpr u32 kTlsTotalSlots = kTlsInlineSlots + kTlsExpansionSlots;
static bool g_tls_used[kTlsTotalSlots] = {};
static bool g_static_tls_used[64] = {};

static int sys_set_thread_area(user_desc* desc) {
    int ret;
    __asm__ volatile("int $0x80"
                     : "=a"(ret)
                     : "a"(243), "b"(desc)
                     : "memory", "cc");
    return ret;
}

static int sys_modify_ldt(int func, void* ptr, unsigned long count) {
    int ret;
    __asm__ volatile("int $0x80"
                     : "=a"(ret)
                     : "a"(123), "b"(func), "c"(ptr), "d"(count)
                     : "memory", "cc");
    return ret;
}

static u32 host_gettid(void) {
    u32 tid;
    __asm__ __volatile__("int $0x80" : "=a"(tid) : "0"(224) : "memory");
    return tid;
}

static bool install_fs(TEB* teb) {
    user_desc desc;
    memset(&desc, 0, sizeof(desc));
    desc.entry_number = 0xffffffffu;
    desc.base_addr = (u32)(uptr)teb;
    desc.limit = 0xfffff;
    desc.seg_32bit = 1;
    desc.contents = 0;
    desc.read_exec_only = 0;
    desc.limit_in_pages = 1;
    desc.seg_not_present = 0;
    desc.useable = 1;

    int rc = sys_set_thread_area(&desc);
    bool ldt = false;
    if (rc < 0) {
        // The compat GDT only has a small number of TLS slots. Fall back to
        // per-thread LDT descriptors, which are effectively unlimited.
        // No SDL lock here: install_fs may run before the thread has bound a
        // TEB, and the SDL wrappers need one.
        u32 index;
        for (index = 1; index < ARRAY_SIZE(g_ldt_used); ++index) {
            u8 expected = 0;
            if (__atomic_compare_exchange_n(&g_ldt_used[index], &expected, 1, false,
                                            __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) break;
        }
        if (index == ARRAY_SIZE(g_ldt_used)) {
            LOG_ERROR("teb: no free LDT descriptors");
            return false;
        }
        desc.entry_number = index;
        int rc2 = sys_modify_ldt(1, &desc, sizeof(desc));
        if (rc2 < 0) {
            __atomic_store_n(&g_ldt_used[index], 0, __ATOMIC_RELEASE);
            LOG_ERROR("teb: set_thread_area failed: %s; modify_ldt[%u] failed: %s",
                      strerror(-rc), index, strerror(-rc2));
            return false;
        }
        ldt = true;
    }

    u16 selector = ldt ? (u16)((desc.entry_number << 3) | 7)
                       : (u16)((desc.entry_number << 3) | 3);
    __asm__ volatile("movw %0, %%fs" : : "r"(selector) : "memory");

    g_fs_entry = desc.entry_number;
    g_fs_ldt = ldt;
    u32 self = 0;
    __asm__ volatile("movl %%fs:0x18, %0" : "=r"(self) : : "memory");
    if (self != (u32)(uptr)teb) {
        LOG_ERROR("teb: FS base check failed (fs:[0x18]=%08x teb=%p)", self, teb);
        __asm__ volatile("xorw %%ax, %%ax\n\tmovw %%ax, %%fs" : : : "eax", "memory");
        if (ldt && desc.entry_number < ARRAY_SIZE(g_ldt_used)) {
            __atomic_store_n(&g_ldt_used[desc.entry_number], 0, __ATOMIC_RELEASE);
        } else if (!ldt) {
            user_desc empty = {};
            empty.entry_number = desc.entry_number;
            empty.read_exec_only = 1;
            empty.seg_not_present = 1;
            sys_set_thread_area(&empty);
        }
        g_fs_entry = 0xffffffffu;
        g_fs_ldt = false;
        return false;
    }
    return true;
}

bool teb_init_process(u32 image_base) {
    if (g_peb)
        return true;
    g_peb = (PEB*)arena_alloc(&g_arena, sizeof(PEB), kPageSize, 0,
                              PROT_READ | PROT_WRITE);
    if (!g_peb) {
        LOG_ERROR("teb: cannot allocate PEB");
        return false;
    }
    memset(g_peb, 0, sizeof(PEB));
    g_peb->being_debugged = 0;
    g_peb->image_base_address = image_base;
    g_peb->process_heap = kProcessHeapHandle;
    if (!teb_ldr_init()) {
        LOG_ERROR("teb: cannot allocate PEB loader data");
        arena_free(&g_arena, g_peb, 0);
        g_peb = nullptr;
        return false;
    }
    LOG_DEBUG("teb: PEB at %p, image base %08x", g_peb, image_base);
    return true;
}

static PEB_LDR_DATA* g_ldr = nullptr;

bool teb_ldr_init(void) {
    if (!g_peb || g_ldr)
        return g_peb != nullptr;
    g_ldr = (PEB_LDR_DATA*)arena_alloc(&g_arena, sizeof(PEB_LDR_DATA), kPageSize, 0,
                                       PROT_READ | PROT_WRITE);
    if (!g_ldr)
        return false;
    memset(g_ldr, 0, sizeof(*g_ldr));
    g_ldr->length = sizeof(PEB_LDR_DATA);
    g_ldr->initialized = 1;
    g_ldr->in_load_order_module_list.flink =
        g_ldr->in_load_order_module_list.blink =
            (u32)(uptr)&g_ldr->in_load_order_module_list;
    g_ldr->in_memory_order_module_list.flink =
        g_ldr->in_memory_order_module_list.blink =
            (u32)(uptr)&g_ldr->in_memory_order_module_list;
    g_ldr->in_initialization_order_module_list.flink =
        g_ldr->in_initialization_order_module_list.blink =
            (u32)(uptr)&g_ldr->in_initialization_order_module_list;
    g_peb->ldr = (u32)(uptr)g_ldr;
    return true;
}

static void ldr_list_append(GuestListEntry* head, GuestListEntry* item) {
    u32 head_addr = (u32)(uptr)head;
    u32 tail_addr = head->blink;
    item->flink = head_addr;
    item->blink = tail_addr;
    ((GuestListEntry*)(uptr)tail_addr)->flink = (u32)(uptr)item;
    head->blink = (u32)(uptr)item;
}

u32 teb_ldr_add(const char* full_name, const char* base_name, u32 base,
                u32 entry_point, u32 size_of_image) {
    if (!g_ldr)
        return 0;
    i32 full_units = utf8_to_utf16(full_name, -1, nullptr, 0);
    i32 base_units = utf8_to_utf16(base_name, -1, nullptr, 0);
    if (full_units < 0)
        full_units = 0;
    if (base_units < 0)
        base_units = 0;
    usize full_bytes = ((usize)full_units + 1) * 2;
    usize base_bytes = ((usize)base_units + 1) * 2;
    usize total = (sizeof(LdrDataTableEntry) + 3) & ~(usize)3;
    total += (full_bytes + 1) & ~(usize)1;
    total += base_bytes;
    u8* block = (u8*)arena_alloc(&g_arena, total, 16, 0,
                                 PROT_READ | PROT_WRITE);
    if (!block) {
        LOG_ERROR("teb: cannot allocate LDR entry for %s", base_name);
        return 0;
    }
    memset(block, 0, total);
    LdrDataTableEntry* e = (LdrDataTableEntry*)block;
    u16* full_buf = (u16*)(block + sizeof(LdrDataTableEntry));
    u16* base_buf = (u16*)(block + sizeof(LdrDataTableEntry) + full_bytes);
    utf8_to_utf16(full_name, -1, full_buf, full_units + 1);
    utf8_to_utf16(base_name, -1, base_buf, base_units + 1);
    e->dll_base = base;
    e->entry_point = entry_point;
    e->size_of_image = size_of_image;
    e->full_dll_name.length = (u16)(full_units * 2);
    e->full_dll_name.maximum_length = (u16)((full_units + 1) * 2);
    e->full_dll_name.buffer = (u32)(uptr)full_buf;
    e->base_dll_name.length = (u16)(base_units * 2);
    e->base_dll_name.maximum_length = (u16)((base_units + 1) * 2);
    e->base_dll_name.buffer = (u32)(uptr)base_buf;
    e->load_count = 0xffff;
    mew4g_mutex_lock(&g_ldr_lock);
    ldr_list_append(&g_ldr->in_load_order_module_list, &e->in_load_order_links);
    ldr_list_append(&g_ldr->in_memory_order_module_list, &e->in_memory_order_links);
    ldr_list_append(&g_ldr->in_initialization_order_module_list,
                    &e->in_initialization_order_links);
    mew4g_mutex_unlock(&g_ldr_lock);
    return (u32)(uptr)e;
}

void teb_ldr_remove(u32 base) {
    if (!g_ldr)
        return;
    LdrDataTableEntry* removed[16];
    u32 removed_count = 0;
    mew4g_mutex_lock(&g_ldr_lock);
    GuestListEntry* head = &g_ldr->in_load_order_module_list;
    u32 p = head->flink;
    while (p && p != (u32)(uptr)head) {
        LdrDataTableEntry* e = (LdrDataTableEntry*)(uptr)p;
        u32 next = e->in_load_order_links.flink;
        if (e->dll_base == base) {
            GuestListEntry* links[3] = {
                &e->in_load_order_links,
                &e->in_memory_order_links,
                &e->in_initialization_order_links,
            };
            for (int i = 0; i < 3; i++) {
                ((GuestListEntry*)(uptr)links[i]->blink)->flink = links[i]->flink;
                ((GuestListEntry*)(uptr)links[i]->flink)->blink = links[i]->blink;
                links[i]->flink = 0;
                links[i]->blink = 0;
            }
            if (removed_count < ARRAY_SIZE(removed))
                removed[removed_count++] = e;
        }
        p = next;
    }
    mew4g_mutex_unlock(&g_ldr_lock);
    for (u32 i = 0; i < removed_count; i++)
        arena_free(&g_arena, removed[i], 0);
}

PEB* teb_peb(void) {
    return g_peb;
}

bool teb_bind_bootstrap(TEB* teb) {
    if (!teb)
        return false;
    memset(teb, 0, sizeof(TEB));
    teb->exception_list = 0xffffffffu;
    teb->self = (u32)(uptr)teb;
    teb->unique_process = 1;
    teb->host_tid = host_gettid();
    if (!install_fs(teb))
        return false;
    g_current_teb = teb;
    return true;
}

static bool tls_init_thread(TEB* teb);
static void tls_destroy_thread(TEB* teb);

bool teb_bind_thread(TEB* teb, PEB* peb, u32 thread_id, u32 stack_base, u32 stack_limit) {
    if (!teb || !peb)
        return false;
    memset(teb, 0, sizeof(TEB));
    teb->exception_list = 0xffffffffu;
    teb->stack_base = stack_base;
    teb->stack_limit = stack_limit;
    teb->self = (u32)(uptr)teb;
    teb->unique_process = 1;
    teb->unique_thread = thread_id;
    teb->peb = (u32)(uptr)peb;
    teb->last_error = 0;
    teb->host_tid = host_gettid();
    // Static TLS (fs:0x2c) uses a dedicated pointer array allocated in
    // tls_init_thread(), kept separate from dynamic TlsSlots[64] (fs:0xE10).
    teb->tls_pointer = 0;
    if (!install_fs(teb))
        return false;
    g_current_teb = teb;
    if (!tls_init_thread(teb)) {
        teb_unbind_current();
        return false;
    }
    return true;
}

TEB* teb_current(void) {
    return g_current_teb;
}

void teb_unbind_current(void) {
    if (g_current_teb)
        tls_destroy_thread(g_current_teb);
    if (g_fs_entry != 0xffffffffu && !g_fs_ldt) {
        user_desc desc;
        memset(&desc, 0, sizeof(desc));
        desc.entry_number = g_fs_entry;
        desc.read_exec_only = 1;
        desc.seg_not_present = 1;
        sys_set_thread_area(&desc);
    }
    __asm__ volatile("xorw %%ax, %%ax\n\tmovw %%ax, %%fs" : : : "eax", "memory");
    if (g_fs_ldt && g_fs_entry < ARRAY_SIZE(g_ldt_used))
        __atomic_store_n(&g_ldt_used[g_fs_entry], 0, __ATOMIC_RELEASE);
    g_current_teb = nullptr;
    g_fs_entry = 0xffffffffu;
    g_fs_ldt = false;
}

PEB* teb_current_peb(void) {
    return g_current_teb ? (PEB*)(uptr)g_current_teb->peb : g_peb;
}

u32 teb_get_last_error(void) {
    return g_current_teb ? g_current_teb->last_error : 0;
}

void teb_set_last_error(u32 err) {
    if (g_current_teb)
        g_current_teb->last_error = err;
}

struct TlsModuleRecord {
    u32 module_base;
    u32 index;
    u8* initial_data; // owned for the lifetime of the process
    u32 raw_size;
    u32 size;   // raw + zero fill, aligned
    u32 align;
};

static u8* alloc_tls_block(u32 size, u32 align) {
    u32 alloc_size = size ? size : 1;
    u32 req_align = align < sizeof(void*) ? (u32)sizeof(void*) : align;
    void* p = nullptr;
    if (posix_memalign(&p, req_align, alloc_size) != 0 || !p)
        return nullptr;
    memset(p, 0, alloc_size);
    return (u8*)p;
}

static TlsModuleRecord g_tls_modules[64];
static u32 g_tls_module_count;
// A raw spinlock, not g_tls_lock: tls_init_thread() runs inside
// teb_bind_thread() before the TEB's host/musl selectors are populated, so it
// must not call into SDL.
static u32 g_tls_modules_lock;

// Threads bound with teb_bind_thread are kept here until they unbind, so a
// failed DLL load can retire its TLS block before the index is reused.
struct TlsThreadRecord {
    TEB* teb;
    TlsThreadRecord* next;
};
static TlsThreadRecord* g_tls_threads;

static void tls_modules_lock(void) {
    for (;;) {
        if (!__atomic_exchange_n(&g_tls_modules_lock, 1u, __ATOMIC_ACQUIRE))
            return;
        while (__atomic_load_n(&g_tls_modules_lock, __ATOMIC_RELAXED))
            __asm__ __volatile__("pause");
    }
}

static void tls_modules_unlock(void) {
    __atomic_store_n(&g_tls_modules_lock, 0u, __ATOMIC_RELEASE);
}

// Free a thread's static TLS blocks and drop its record. Called with the lock
// held.
static void tls_retire_teb_locked(TEB* teb) {
    TlsThreadRecord** link = &g_tls_threads;
    while (*link && (*link)->teb != teb)
        link = &(*link)->next;
    if (*link) {
        TlsThreadRecord* thread = *link;
        *link = thread->next;
        free(thread);
    }
    u32* static_ptrs = (u32*)(uptr)teb->tls_pointer;
    if (static_ptrs) {
        for (u32 i = 0; i < 64; ++i) {
            free((void*)(uptr)static_ptrs[i]);
            static_ptrs[i] = 0;
        }
        free(static_ptrs);
        teb->tls_pointer = 0;
    }
    if (teb->tls_expansion_slots) {
        free((void*)(uptr)teb->tls_expansion_slots);
        teb->tls_expansion_slots = 0;
    }
}

static bool tls_init_thread(TEB* teb) {
    TlsThreadRecord* thread = (TlsThreadRecord*)malloc(sizeof(*thread));
    if (!thread)
        return false;
    u32* static_ptrs = (u32*)calloc(64, sizeof(u32));
    if (!static_ptrs) {
        free(thread);
        return false;
    }
    teb->tls_pointer = (u32)(uptr)static_ptrs;
    thread->teb = teb;
    tls_modules_lock();
    thread->next = g_tls_threads;
    g_tls_threads = thread;
    for (u32 i = 0; i < g_tls_module_count; i++) {
        TlsModuleRecord& m = g_tls_modules[i];
        if (m.index >= 64)
            continue;
        u8* block = alloc_tls_block(m.size, m.align);
        if (!block) {
            tls_retire_teb_locked(teb);
            tls_modules_unlock();
            return false;
        }
        if (m.raw_size)
            memcpy(block, m.initial_data, m.raw_size);
        __atomic_store_n(&static_ptrs[m.index], (u32)(uptr)block, __ATOMIC_RELEASE);
    }
    tls_modules_unlock();
    return true;
}

static void tls_destroy_thread(TEB* teb) {
    tls_modules_lock();
    tls_retire_teb_locked(teb);
    tls_modules_unlock();
}

bool teb_register_tls_module(u32 module_base, u32 start, u32 end, u32 zero_fill,
                             u32 characteristics, u32 address_of_index,
                             bool main_module) {
    mew4g_mutex_lock(&g_tls_lock);
    if (g_tls_module_count >= ARRAY_SIZE(g_tls_modules)) {
        mew4g_mutex_unlock(&g_tls_lock);
        LOG_ERROR("teb: too many static TLS modules");
        return false;
    }
    // The main executable always receives static TLS index 0. MSVC links its
    // accesses against index 0 and reads fs:[0x2c][0] directly. DLL static TLS
    // starts at 1 so a CRT preloaded before the main image cannot take index 0.
    u32 index = 0xffffffffu;
    u32 first = main_module ? 0 : 1;
    for (u32 i = first; i < 64; i++) {
        if (!g_static_tls_used[i]) {
            g_static_tls_used[i] = true;
            index = i;
            break;
        }
    }
    if (index == 0xffffffffu) {
        mew4g_mutex_unlock(&g_tls_lock);
        LOG_ERROR("teb: no free static TLS index");
        return false;
    }

    u32 raw = start && end > start ? end - start : 0;
    u32 align_bits = (characteristics >> 20) & 0xf;
    u32 align = align_bits ? (1u << (align_bits - 1)) : 4;
    if (align < 4)
        align = 4;
    if (align > 4096)
        align = 4096;
    u64 size = (u64)raw + zero_fill;
    size = (size + align - 1) & ~(u64)(align - 1);
    if (size == 0)
        size = 1;
    if (size > 0x1000000u) {
        g_static_tls_used[index] = false;
        mew4g_mutex_unlock(&g_tls_lock);
        LOG_ERROR("teb: static TLS template too large");
        return false;
    }
    // Images that fail to load are unmapped. Own the template rather than
    // retaining a pointer into the image, which later thread creation could
    // otherwise dereference after that mapping has gone away.
    u8* initial_data = raw ? (u8*)malloc(raw) : nullptr;
    if (raw && !initial_data) {
        g_static_tls_used[index] = false;
        mew4g_mutex_unlock(&g_tls_lock);
        return false;
    }
    if (raw) memcpy(initial_data, (const void*)(uptr)start, raw);

    TlsModuleRecord rec = {module_base, index, initial_data, raw, (u32)size, align};
    tls_modules_lock();
    g_tls_modules[g_tls_module_count++] = rec;
    for (TlsThreadRecord* thread = g_tls_threads; thread; thread = thread->next) {
        u32* static_ptrs = (u32*)(uptr)thread->teb->tls_pointer;
        if (!static_ptrs)
            continue;
        u8* block = alloc_tls_block(rec.size, rec.align);
        if (block) {
            if (rec.raw_size)
                memcpy(block, rec.initial_data, rec.raw_size);
            __atomic_store_n(&static_ptrs[index], (u32)(uptr)block, __ATOMIC_RELEASE);
        }
    }
    if (address_of_index)
        __atomic_store_n((u32*)(uptr)address_of_index, index, __ATOMIC_RELEASE);
    tls_modules_unlock();
    mew4g_mutex_unlock(&g_tls_lock);
    LOG_DEBUG("teb: static TLS index %u size %u", index, rec.size);
    return true;
}

void teb_for_each_bound_thread(void (*fn)(TEB*, void*), void* arg) {
    if (!fn)
        return;
    TEB* stack_tebs[64];
    TEB** tebs = stack_tebs;
    u32 cap = ARRAY_SIZE(stack_tebs);
    u32 count = 0;
    tls_modules_lock();
    TEB* self = teb_current();
    for (TlsThreadRecord* record = g_tls_threads; record; record = record->next) {
        TEB* teb = record->teb;
        // A thread with id 0 is the host launcher's bootstrap TEB: it never
        // runs guest code and never received DLL_THREAD_ATTACH.
        if (!teb || teb->host_owned || !teb->unique_thread || teb == self)
            continue;
        count++;
    }
    if (count > cap) {
        TEB** heap_tebs = (TEB**)malloc((usize)count * sizeof(TEB*));
        if (heap_tebs) {
            tebs = heap_tebs;
            cap = count;
        }
    }
    u32 filled = 0;
    for (TlsThreadRecord* record = g_tls_threads;
         record && filled < cap; record = record->next) {
        TEB* teb = record->teb;
        if (!teb || teb->host_owned || !teb->unique_thread || teb == self)
            continue;
        tebs[filled++] = teb;
    }
    tls_modules_unlock();
    for (u32 i = 0; i < filled; ++i)
        fn(tebs[i], arg);
    if (tebs != stack_tebs)
        free(tebs);
}

void teb_unlink_thread(TEB* teb) {
    if (!teb)
        return;
    tls_modules_lock();
    TlsThreadRecord** link = &g_tls_threads;
    while (*link && (*link)->teb != teb)
        link = &(*link)->next;
    if (*link) {
        TlsThreadRecord* record = *link;
        *link = record->next;
        free(record);
    }
    tls_modules_unlock();
}

void teb_unregister_tls_module(u32 module_base) {
    mew4g_mutex_lock(&g_tls_lock);
    tls_modules_lock();
    TEB* self = teb_current();
    for (u32 i = 0; i < g_tls_module_count; ++i) {
        if (g_tls_modules[i].module_base != module_base)
            continue;
        TlsModuleRecord rec = g_tls_modules[i];
        bool other_threads_hold = false;
        for (TlsThreadRecord* thread = g_tls_threads; thread; thread = thread->next) {
            u32* static_ptrs = (u32*)(uptr)thread->teb->tls_pointer;
            if (!static_ptrs || !static_ptrs[rec.index])
                continue;
            if (thread->teb == self || thread->teb->host_owned || !thread->teb->unique_thread) {
                free((void*)(uptr)static_ptrs[rec.index]);
                static_ptrs[rec.index] = 0;
            } else {
                // Other live guest threads may still be executing; leave their
                // block to be reclaimed in tls_retire_teb_locked() on exit.
                other_threads_hold = true;
            }
        }
        free(rec.initial_data);
        g_tls_modules[i] = g_tls_modules[--g_tls_module_count];
        if (!other_threads_hold)
            g_static_tls_used[rec.index] = false;
        break;
    }
    tls_modules_unlock();
    mew4g_mutex_unlock(&g_tls_lock);
}

static void teb_clear_tls_slot(TEB* teb, u32 slot) {
    if (!teb)
        return;
    if (slot < kTlsInlineSlots) {
        __atomic_store_n(&teb->tls_slots[slot], 0u, __ATOMIC_RELAXED);
    } else if (slot < kTlsTotalSlots) {
        u32 exp_addr = __atomic_load_n(&teb->tls_expansion_slots, __ATOMIC_ACQUIRE);
        if (exp_addr) {
            u32* exp = (u32*)(uptr)exp_addr;
            __atomic_store_n(&exp[slot - kTlsInlineSlots], 0u, __ATOMIC_RELAXED);
        }
    }
}

u32 teb_alloc_tls_slot(void) {
    mew4g_mutex_lock(&g_tls_lock);
    for (u32 i = 0; i < kTlsTotalSlots; i++) {
        if (!g_tls_used[i]) {
            g_tls_used[i] = true;
            tls_modules_lock();
            for (TlsThreadRecord* thread = g_tls_threads; thread; thread = thread->next)
                teb_clear_tls_slot(thread->teb, i);
            tls_modules_unlock();
            teb_clear_tls_slot(teb_current(), i);
            mew4g_mutex_unlock(&g_tls_lock);
            return i;
        }
    }
    mew4g_mutex_unlock(&g_tls_lock);
    return 0xffffffffu;
}

bool teb_free_tls_slot(u32 slot) {
    if (slot >= kTlsTotalSlots)
        return false;
    mew4g_mutex_lock(&g_tls_lock);
    if (!g_tls_used[slot]) {
        mew4g_mutex_unlock(&g_tls_lock);
        return false;
    }
    g_tls_used[slot] = false;
    tls_modules_lock();
    for (TlsThreadRecord* thread = g_tls_threads; thread; thread = thread->next)
        teb_clear_tls_slot(thread->teb, slot);
    tls_modules_unlock();
    teb_clear_tls_slot(teb_current(), slot);
    mew4g_mutex_unlock(&g_tls_lock);
    return true;
}

u32 teb_get_tls(u32 slot) {
    TEB* teb = teb_current();
    if (!teb || slot >= kTlsTotalSlots)
        return 0;
    if (slot < kTlsInlineSlots)
        return __atomic_load_n(&teb->tls_slots[slot], __ATOMIC_RELAXED);
    u32 exp_addr = __atomic_load_n(&teb->tls_expansion_slots, __ATOMIC_ACQUIRE);
    if (!exp_addr)
        return 0;
    return __atomic_load_n(&((u32*)(uptr)exp_addr)[slot - kTlsInlineSlots], __ATOMIC_RELAXED);
}

bool teb_set_tls(u32 slot, u32 value) {
    TEB* teb = teb_current();
    if (!teb || slot >= kTlsTotalSlots)
        return false;
    if (slot < kTlsInlineSlots) {
        __atomic_store_n(&teb->tls_slots[slot], value, __ATOMIC_RELAXED);
        return true;
    }
    u32 exp_addr = __atomic_load_n(&teb->tls_expansion_slots, __ATOMIC_ACQUIRE);
    if (!exp_addr) {
        u32* exp = (u32*)calloc(kTlsExpansionSlots, sizeof(u32));
        if (!exp)
            return false;
        exp_addr = (u32)(uptr)exp;
        __atomic_store_n(&teb->tls_expansion_slots, exp_addr, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&((u32*)(uptr)exp_addr)[slot - kTlsInlineSlots], value, __ATOMIC_RELAXED);
    return true;
}
