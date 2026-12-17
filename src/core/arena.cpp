#include "core/arena.h"
#include "core/profiler.h"
#include "core/time.h"
#include "core/log.h"

#include <sys/mman.h>
#include <errno.h>
#include "core/sync.h"

#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000
#endif
#ifndef MAP_NORESERVE
#define MAP_NORESERVE 0x4000
#endif

Arena g_arena = {};

// Values kept in Arena::used. Only kPageInUse may be dereferenced by the host:
// a page the guest reserved (MEM_RESERVE without MEM_COMMIT) or decommitted is
// still owned by the arena but mapped PROT_NONE.
constexpr u8 kPageFree = 0;
constexpr u8 kPageInUse = 1;
constexpr u8 kPageNoAccess = 2;

// Address range taken by arena_reserve(), in pages still owned by nobody.
// Cleared once arena_init() adopts it.
static uptr g_reserved_base;
static usize g_reserved_size;

static bool reservation_covers(uptr base, usize size) {
    return g_reserved_size && base >= g_reserved_base &&
           size <= g_reserved_size - (base - g_reserved_base);
}

// musl's mmap() answers ENOMEM without entering the kernel for any request of
// PTRDIFF_MAX bytes or more (src/mman/mmap.c). A 2 GiB arena hits that
// boundary on a 32-bit build, so reserve it as contiguous pieces the wrapper
// accepts; the result is one unbroken PROT_NONE range.
constexpr usize kMaxMapChunk = 0x40000000;

static bool map_range(uptr base, usize size) {
    uptr addr = base;
    usize left = size;
    while (left) {
        usize chunk = left < kMaxMapChunk ? left : kMaxMapChunk;
        void* p = mmap((void*)addr, chunk, PROT_NONE,
                       MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE,
                       -1, 0);
        if (p == MAP_FAILED || (uptr)p != addr) {
            if (p != MAP_FAILED)
                munmap(p, chunk);
            LOG_WARN("arena: reservation of 0x%08x-0x%08x failed: %s", (u32)addr,
                     (u32)(addr + chunk - 1),
                     p == MAP_FAILED ? strerror(errno) : "wrong address");
            // Leave the address space as it was found: a half-taken range would
            // collide with the next attempt.
            if (addr != base)
                munmap((void*)base, addr - base);
            return false;
        }
        addr += chunk;
        left -= chunk;
    }
    return true;
}

bool arena_reserve(uptr base, usize size) {
    if (reservation_covers(base, size))
        return true;
    if (!map_range(base, size))
        return false;
    g_reserved_base = base;
    g_reserved_size = size;
    return true;
}

bool arena_init(Arena* a, uptr base, usize size) {
    memset(a, 0, sizeof(*a));
    if (!size || (size & (kPageSize - 1)) || (base & (kPageSize - 1))) {
        LOG_ERROR("arena: invalid range 0x%08x+0x%zx", (u32)base, size);
        return false;
    }
    a->base = (u8*)base;
    a->size = size;
    a->page_count = size / kPageSize;
    a->last_free = a->page_count;
    a->used = (u8*)calloc(a->page_count, 1);
    if (!a->used) {
        LOG_ERROR("arena: failed to allocate page bitmap");
        return false;
    }
    a->committed = (u8*)calloc(a->page_count, 1);
    a->protection = (u8*)calloc(a->page_count, 1);
    a->allocation_protection = (u8*)calloc(a->page_count, 1);
    if (!a->committed || !a->protection || !a->allocation_protection) {
        free(a->used); free(a->committed); free(a->protection); free(a->allocation_protection);
        memset(a, 0, sizeof(*a));
        return false;
    }
    a->alloc_size = (u32*)calloc(a->page_count, sizeof(u32));
    if (!a->alloc_size) {
        LOG_ERROR("arena: failed to allocate record table");
        free(a->used); free(a->committed); free(a->protection); free(a->allocation_protection);
        memset(a, 0, sizeof(*a));
        return false;
    }
    mew4g_mutex_init(&a->lock, 0);

    bool mapped;
    if (reservation_covers(base, size)) {
        // Adopt the range early_init already reserved. The unused tail, if any,
        // stays PROT_NONE and simply never gets committed.
        g_reserved_base = 0;
        g_reserved_size = 0;
        mapped = true;
    } else {
        mapped = map_range(base, size);
    }
    if (!mapped) {
        LOG_ERROR("arena: could not reserve 0x%08x-0x%08x", base,
                  (u32)(base + size - 1));
        free(a->used);
        free(a->committed);
        free(a->protection);
        free(a->allocation_protection);
        free(a->alloc_size);
        mew4g_mutex_destroy(&a->lock);
        memset(a, 0, sizeof(*a));
        return false;
    }
    a->initialized = true;
    LOG_DEBUG("arena: reserved 0x%08x-0x%08x (%zu MiB)", base, (u32)(base + size - 1),
             size / (1024 * 1024));
    return true;
}

// Word-wise scan: the bitmap is one byte per page and the arena holds hundreds
// of thousands of pages, so the naive per-byte loop dominated startup
// (the engine performs hundreds of thousands of allocations while loading).
static bool range_is_free(Arena* a, usize first, usize count) {
    if (first + count > a->page_count)
        return false;
    const u8* p = a->used + first;
    usize n = count;
    while (n >= 8) {
        u64 word;
        memcpy(&word, p, sizeof(word));
        if (word != 0)
            return false;
        p += 8;
        n -= 8;
    }
    while (n--) {
        if (*p++)
            return false;
    }
    return true;
}

// Pages below first_free are known to be used, so a first-fit search can start
// there instead of at page 0. Allocation is the hot path while the engine
// loads a map (hundreds of thousands of small VirtualAlloc calls), and
// rescanning the used prefix every time dominated startup.
static void advance_first_free(Arena* a) {
    while (a->first_free < a->page_count && a->used[a->first_free])
        a->first_free++;
}

static void retreat_last_free(Arena* a) {
    while (a->last_free > 0 && a->used[a->last_free - 1])
        a->last_free--;
}

static void* arena_alloc_impl(Arena* a, usize size, usize align, u32 preferred, int prot,
                              bool require_preferred, bool top_down) {
    u64 prof_start = profiler_active() ? time_monotonic_ns() : 0;
    struct ProfExit {
        u64 t;
        ~ProfExit() {
            if (t)
                prof_note("arena_alloc", time_monotonic_ns() - t);
        }
    } prof_exit{prof_start};
    if (!a->initialized || size == 0)
        return nullptr;

    if (align < kPageSize)
        align = kPageSize;
    if (align & (align - 1)) {
        LOG_ERROR("arena: alignment 0x%zx is not a power of two", align);
        return nullptr;
    }

    // Round up without wrapping. A guest SIZE_T close to 4 GiB would otherwise
    // round down to zero pages, and the "allocation" returned would alias the
    // live blocks at the start of the arena instead of failing.
    if (size > a->size || size > (usize)-1 - (kPageSize - 1)) {
        LOG_WARN("arena: 0x%zx bytes do not fit in the arena", size);
        return nullptr;
    }
    usize rounded = (size + kPageSize - 1) & ~(usize)(kPageSize - 1);
    // Committed allocations keep one extra mapped page past the requested
    // size. On Windows a guest write that runs a few dozen bytes past a big
    // buffer (SR2's texture loader copies 0x6002c bytes into a 0x60000-byte
    // arena block) lands in adjacent committed memory and does not fault;
    // here the next page is PROT_NONE, so the same slop is a SIGSEGV. The
    // slack page is owned by this block (counted in `pages` and the
    // alloc_size record below), so no neighbouring allocation can land on
    // it. Small blocks are packed densely enough that their next page is
    // usually another live block anyway, so the slack is only kept for
    // larger ones; PROT_NONE reserves get none (they are not readable).
    if (prot != PROT_NONE && !require_preferred && rounded >= 0x10000 &&
        rounded <= a->size - kPageSize)
        rounded += kPageSize;
    usize pages = rounded / kPageSize;

    mew4g_mutex_lock(&a->lock);

    usize first = (usize)-1;
    if (preferred) {
        uptr base = (uptr)a->base;
        uptr arena_end = base + a->size;
        bool ok = true;
        uptr start;
        if (require_preferred) {
            start = (uptr)preferred & ~(uptr)(align - 1);
        } else {
            start = ((uptr)preferred + align - 1) & ~(uptr)(align - 1);
            if (start < (uptr)preferred)
                ok = false;
        }
        // Compare without forming start + rounded, which can wrap around the
        // 32-bit guest address space.
        if (ok && start >= base && start <= arena_end && rounded <= arena_end - start) {
            usize idx = (start - base) / kPageSize;
            if (range_is_free(a, idx, pages))
                first = idx;
        }
    }

    if (first == (usize)-1 && !require_preferred) {
        usize align_pages = align / kPageSize;
        if (align_pages == 0)
            align_pages = 1;
        if (top_down) {
            if (a->last_free >= pages) {
                usize max_start = a->last_free - pages;
                usize i = (max_start / align_pages) * align_pages;
                for (;;) {
                    if (range_is_free(a, i, pages)) {
                        first = i;
                        break;
                    }
                    if (i < align_pages)
                        break;
                    i -= align_pages;
                }
            }
        } else {
            // First fit from the beginning of the arena, honoring the requested
            // alignment. VirtualAlloc callers rely on 64 KiB allocation
            // granularity, not just page alignment.
            usize rem = a->first_free % align_pages;
            usize i = rem ? (a->first_free + (align_pages - rem)) : a->first_free;
            if (i >= a->first_free) {
                for (; i + pages <= a->page_count; i += align_pages) {
                    if (range_is_free(a, i, pages)) {
                        first = i;
                        break;
                    }
                }
            }
        }
    }

    if (first == (usize)-1) {
        if (require_preferred) {
            mew4g_mutex_unlock(&a->lock);
            LOG_DEBUG("arena: preferred address 0x%08x unavailable for 0x%zx bytes",
                      preferred, size);
            return nullptr;
        }
        usize used_pages = 0;
        usize max_free = 0, cur_free = 0;
        for (usize j = 0; j < a->page_count; j++) {
            if (a->used[j] != kPageFree) {
                used_pages++;
                cur_free = 0;
            } else {
                cur_free++;
                if (cur_free > max_free)
                    max_free = cur_free;
            }
        }
        mew4g_mutex_unlock(&a->lock);
        LOG_WARN("arena: out of memory allocating 0x%zx bytes (%zu/%zu pages used, max_free=%zu)",
                 size, used_pages, a->page_count, max_free);
        return nullptr;
    }

    uptr addr = (uptr)a->base + first * kPageSize;
    // Claim the pages as kPageNoAccess first so lockless arena_readable()
    // cannot observe them as readable before mprotect() commits them.
    for (usize i = 0; i < pages; i++) {
        a->committed[first + i] = prot != PROT_NONE;
        a->protection[first + i] = (u8)prot;
        __atomic_store_n(&a->used[first + i], kPageNoAccess, __ATOMIC_RELEASE);
    }
    if (first <= a->first_free)
        advance_first_free(a);
    if (first + pages >= a->last_free)
        retreat_last_free(a);

    __atomic_store_n(&a->alloc_size[first], (u32)rounded, __ATOMIC_RELEASE);
    a->allocation_protection[first] = (u8)prot;
    mew4g_mutex_unlock(&a->lock);

    // Commit outside the arena lock: the range is already reserved in the
    // bitmap, and mprotect() is a syscall that must not serialize every guest
    // thread (the engine allocates heavily while loading a map).
    if (mprotect((void*)addr, rounded, prot) != 0) {
        LOG_ERROR("arena: mprotect(%p, 0x%zx, %d) failed: %s", (void*)addr, rounded, prot,
                  strerror(errno));
        mew4g_mutex_lock(&a->lock);
        for (usize i = 0; i < pages; i++) {
            a->committed[first + i] = 0;
            a->protection[first + i] = 0;
            __atomic_store_n(&a->used[first + i], kPageFree, __ATOMIC_RELEASE);
        }
        __atomic_store_n(&a->alloc_size[first], 0u, __ATOMIC_RELEASE);
        a->allocation_protection[first] = 0;
        if (first < a->first_free)
            a->first_free = first;
        if (first + pages > a->last_free)
            a->last_free = first + pages;
        mew4g_mutex_unlock(&a->lock);
        return nullptr;
    }
    if (prot != PROT_NONE) {
        mew4g_mutex_lock(&a->lock);
        if (a->alloc_size[first] == (u32)rounded) {
            for (usize i = 0; i < pages; i++) {
                if (a->used[first + i] == kPageNoAccess && a->protection[first + i] != PROT_NONE)
                    __atomic_store_n(&a->used[first + i], kPageInUse, __ATOMIC_RELEASE);
            }
        }
        mew4g_mutex_unlock(&a->lock);
    }
    LOG_TRACE("arena: alloc %p size=0x%zx prot=%d preferred=%08x", (void*)addr, rounded, prot,
              preferred);
    return (void*)addr;
}

void* arena_alloc(Arena* a, usize size, usize align, u32 preferred, int prot,
                  bool require_preferred) {
    return arena_alloc_impl(a, size, align, preferred, prot, require_preferred, false);
}

void* arena_alloc_top(Arena* a, usize size, usize align, int prot) {
    return arena_alloc_impl(a, size, align, 0, prot, false, true);
}

bool arena_free(Arena* a, void* ptr, usize size) {
    u64 prof_start = profiler_active() ? time_monotonic_ns() : 0;
    struct ProfExit {
        u64 t;
        ~ProfExit() {
            if (t)
                prof_note("arena_free", time_monotonic_ns() - t);
        }
    } prof_exit{prof_start};
    if (!a->initialized || !ptr)
        return false;

    uptr addr = (uptr)ptr;
    uptr base = (uptr)a->base;
    (void)size; // the allocation record below is authoritative
    if (addr < base || addr - base >= a->size) {
        LOG_ERROR("arena: free of %p outside arena", ptr);
        return false;
    }
    // Records are only kept for the first page of a block, so a misaligned or
    // interior pointer would free whichever live block starts at the truncated
    // page. Reject anything that is not page-aligned instead.
    if (addr & (kPageSize - 1)) {
        LOG_ERROR("arena: free of misaligned pointer %p", ptr);
        return false;
    }

    mew4g_mutex_lock(&a->lock);

    usize first = (addr - base) / kPageSize;
    usize actual = a->alloc_size[first];
    if (!actual || (actual & (kPageSize - 1)) ||
        actual > a->size - (addr - base) ||
        __atomic_load_n(&a->used[first], __ATOMIC_RELAXED) == kPageFree) {
        mew4g_mutex_unlock(&a->lock);
        LOG_ERROR("arena: free of %p is not an allocation start (record 0x%zx)", ptr,
                  actual);
        return false;
    }

    usize pages = actual / kPageSize;
    // Mark pages inaccessible before removing kernel permissions so lockless
    // arena_readable() cannot observe them as readable during mmap(PROT_NONE).
    for (usize i = 0; i < pages; i++)
        __atomic_store_n(&a->used[first + i], kPageNoAccess, __ATOMIC_RELEASE);
    // Keep the pages mapped but unreadable until they are reused: the guest
    // may still hold stale pointers into them.
    // Replace any mapped-file backing as well as discarding anonymous pages;
    // future allocations must not inherit a previous view or stale contents.
    if (mmap(ptr, actual, PROT_NONE,
             MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED,
             -1, 0) == MAP_FAILED) {
        for (usize i = 0; i < pages; i++) {
            u8 prev = a->protection[first + i] == PROT_NONE ? kPageNoAccess : kPageInUse;
            __atomic_store_n(&a->used[first + i], prev, __ATOMIC_RELEASE);
        }
        mew4g_mutex_unlock(&a->lock);
        return false;
    }
    for (usize i = 0; i < pages; i++) {
        a->committed[first + i] = 0;
        a->protection[first + i] = 0;
        __atomic_store_n(&a->used[first + i], kPageFree, __ATOMIC_RELEASE);
    }
    if (first < a->first_free)
        a->first_free = first;
    if (first + pages > a->last_free)
        a->last_free = first + pages;

    __atomic_store_n(&a->alloc_size[first], 0u, __ATOMIC_RELEASE);
    a->allocation_protection[first] = 0;

    mew4g_mutex_unlock(&a->lock);
    LOG_TRACE("arena: free %p size=0x%zx", ptr, actual);
    return true;
}

bool arena_protect(Arena* a, void* ptr, usize size, int prot, bool require_committed) {
    u64 prof_start = profiler_active() ? time_monotonic_ns() : 0;
    struct ProfExit {
        u64 t;
        ~ProfExit() {
            if (t)
                prof_note("arena_protect", time_monotonic_ns() - t);
        }
    } prof_exit{prof_start};
    if (!a->initialized || !ptr || size == 0)
        return false;
    uptr addr = (uptr)ptr;
    uptr base = (uptr)a->base;
    // Containment is tested by subtraction: `addr + size` wraps for a guest
    // SIZE_T near the top of the address space, which used to let an
    // out-of-range request through to mprotect().
    if (addr < base || addr - base >= a->size || size > a->size - (addr - base))
        return false;
    usize start = addr & ~(uptr)(kPageSize - 1);
    usize end = addr + size;
    if (end > base + a->size)
        end = base + a->size;
    end = (end + kPageSize - 1) & ~(uptr)(kPageSize - 1);
    usize first = (start - base) / kPageSize;
    usize last = (end - base) / kPageSize;

    mew4g_mutex_lock(&a->lock);
    for (usize i = first; i < last; i++) {
        if (a->used[i] == kPageFree || (require_committed && !a->committed[i])) {
            mew4g_mutex_unlock(&a->lock);
            return false;
        }
    }
    // Track host accessibility so arena_readable() never vouches for a page
    // the guest reserved, decommitted or protected with PAGE_NOACCESS.
    if (prot == PROT_NONE) {
        for (usize i = first; i < last; i++)
            __atomic_store_n(&a->used[i], kPageNoAccess, __ATOMIC_RELEASE);
    }
    if (mprotect((void*)start, end - start, prot) != 0) {
        if (prot == PROT_NONE) {
            for (usize i = first; i < last; i++) {
                u8 prev = a->protection[i] == PROT_NONE ? kPageNoAccess : kPageInUse;
                __atomic_store_n(&a->used[i], prev, __ATOMIC_RELEASE);
            }
        }
        mew4g_mutex_unlock(&a->lock);
        return false;
    }
    u8 state = prot == PROT_NONE ? kPageNoAccess : kPageInUse;
    for (usize i = first; i < last; i++) {
        a->protection[i] = (u8)prot;
        __atomic_store_n(&a->used[i], state, __ATOMIC_RELEASE);
    }
    mew4g_mutex_unlock(&a->lock);
    return true;
}

void arena_set_committed(Arena* a, const void* ptr, usize size, bool committed) {
    if (!arena_contains(a, ptr, size) || !size) return;
    usize first = ((uptr)ptr - (uptr)a->base) / kPageSize;
    usize last = ((uptr)ptr - (uptr)a->base + size - 1) / kPageSize;
    mew4g_mutex_lock(&a->lock);
    for (usize i = first; i <= last; ++i)
        if (a->used[i] != kPageFree) a->committed[i] = committed;
    mew4g_mutex_unlock(&a->lock);
}

void arena_set_allocation_protection(Arena* a, const void* ptr, int prot) {
    if (!arena_contains(a, ptr, 1)) return;
    usize first = ((uptr)ptr - (uptr)a->base) / kPageSize;
    mew4g_mutex_lock(&a->lock);
    if (a->alloc_size[first]) a->allocation_protection[first] = (u8)prot;
    mew4g_mutex_unlock(&a->lock);
}

bool arena_query(Arena* a, const void* ptr, void** allocation, void** region,
                 usize* size, bool* committed, int* protection, int* allocation_protection) {
    if (!arena_contains(a, ptr, 1)) return false;
    usize index = ((uptr)ptr - (uptr)a->base) / kPageSize;
    mew4g_mutex_lock(&a->lock);
    usize first = index, end;
    bool used = a->used[index] != kPageFree;
    if (used) {
        while (first && !a->alloc_size[first]) --first;
        end = first + a->alloc_size[first] / kPageSize;
        if (!a->alloc_size[first] || end <= index) {
            mew4g_mutex_unlock(&a->lock); return false;
        }
        u8* alloc_base = a->base + first * kPageSize;
        if (allocation) *allocation = alloc_base;
        if (allocation_protection) *allocation_protection = a->allocation_protection[first];
        if (committed) *committed = a->committed[index] != 0;
        if (protection) *protection = a->protection[index];
        first = index;
        usize stop = index + 1;
        while (stop < end && a->committed[stop] == a->committed[index] &&
               a->protection[stop] == a->protection[index]) ++stop;
        end = stop;
    } else {
        if (allocation) *allocation = nullptr;
        if (committed) *committed = false;
        if (protection) *protection = 0;
        if (allocation_protection) *allocation_protection = 0;
        end = index + 1;
        while (end < a->page_count && a->used[end] == kPageFree) ++end;
    }
    if (region) *region = a->base + first * kPageSize;
    if (size) *size = (end - first) * kPageSize;
    mew4g_mutex_unlock(&a->lock);
    return true;
}

bool arena_owned(Arena* a, const void* ptr, usize size) {
    if (!arena_contains(a, ptr, size) || !size)
        return false;
    usize first = ((uptr)ptr - (uptr)a->base) / kPageSize;
    usize last = ((uptr)ptr - (uptr)a->base + size - 1) / kPageSize;
    mew4g_mutex_lock(&a->lock);
    bool ok = true;
    for (usize i = first; i <= last; ++i)
        if (a->used[i] == kPageFree) { ok = false; break; }
    mew4g_mutex_unlock(&a->lock);
    return ok;
}

bool arena_contains(const Arena* a, const void* ptr, usize size) {
    uptr v = (uptr)ptr;
    uptr base = (uptr)a->base;
    return a->initialized && v >= base && size <= a->size && v - base <= a->size - size;
}

bool arena_readable(const Arena* a, const void* ptr, usize size) {
    if (!a->initialized || !ptr || !size)
        return false;
    uptr v = (uptr)ptr;
    uptr base = (uptr)a->base;
    if (v < base || size > a->size || v - base > a->size - size)
        return false;
    usize first = (usize)((v - base) / kPageSize);
    usize last = (usize)((v - base + size - 1) / kPageSize);
    if (last >= a->page_count)
        return false;
    for (usize i = first; i <= last; i++) {
        if (__atomic_load_n(&a->used[i], __ATOMIC_ACQUIRE) != kPageInUse)
            return false;
    }
    return true;
}

uptr arena_block_for(const Arena* a, uptr addr, u32* size_out) {
    if (!a->initialized || !size_out)
        return 0;
    uptr base = (uptr)a->base;
    if (addr < base || addr - base >= a->size)
        return 0;
    usize idx = (usize)((addr - base) / kPageSize);
    // Records live only on the first page of a block; walk back to the most
    // recent one. A freed block's record is zeroed, so a stale region finds
    // a live predecessor instead — rejected below unless `addr` still lies
    // inside that block (or exactly at its end, the overrun page).
    for (usize i = idx;; i--) {
        u32 sz = __atomic_load_n(&a->alloc_size[i], __ATOMIC_ACQUIRE);
        if (sz) {
            uptr block_base = base + i * kPageSize;
            if (addr - block_base <= sz) {
                *size_out = sz;
                return block_base;
            }
            return 0;
        }
        if (!i)
            return 0;
    }
}

uptr arena_end(void) {
    return (uptr)g_arena.base + g_arena.size;
}

void arena_dump(const Arena* a) {
    if (!a || !a->initialized)
        return;
    usize used = 0;
    for (usize i = 0; i < a->page_count; i++)
        used += __atomic_load_n(&a->used[i], __ATOMIC_RELAXED) != kPageFree;
    LOG_DEBUG("arena: %zu/%zu pages used (%.1f MiB)", used, a->page_count,
             (double)used * kPageSize / (1024.0 * 1024.0));
}
