#pragma once

#include "core/common.h"
#include "core/sync.h"

struct Arena {
    u8* base;
    usize size;
    usize page_count;
    // One byte per page: 0 = free, 1 = allocated and host-accessible,
    // 2 = allocated but mapped PROT_NONE (MEM_RESERVE-only or MEM_DECOMMIT).
    // See arena_readable().
    u8* used;
    u8* committed;           // page commitment, distinct from PROT_NONE
    u8* protection;          // POSIX protection bits
    u8* allocation_protection; // protection requested at reservation
    usize first_free;         // lowest page index that may be free
    usize last_free;          // exclusive upper page index that may be free
    u32* alloc_size;          // bytes per allocation, indexed by its first page
    mew4g_mutex_t lock;
    bool initialized;
};

// Reserve the guest range early, before anything else maps memory into it. The
// static-musl build loads the host dynamic linker, glibc and SDL before main()
// (src/core/early_init.cpp); their mappings otherwise land inside the range and
// arena_init() has to fall back to the smaller size. arena_init() adopts a
// matching (or enclosing) reservation instead of mapping the range again.
bool arena_reserve(uptr base, usize size);
bool arena_init(Arena* a, uptr base, usize size);
// Exclusive end of the reserved guest range. The size depends on how much of
// the 32-bit address space the host left free, so callers cannot use a
// compile-time constant.
uptr arena_end(void);
void* arena_alloc(Arena* a, usize size, usize align, u32 preferred, int prot,
                  bool require_preferred = false);
void* arena_alloc_top(Arena* a, usize size, usize align, int prot);
bool arena_owned(Arena* a, const void* ptr, usize size);
void arena_set_committed(Arena* a, const void* ptr, usize size, bool committed);
void arena_set_allocation_protection(Arena* a, const void* ptr, int prot);
bool arena_query(Arena* a, const void* ptr, void** allocation, void** region,
                 usize* size, bool* committed, int* protection, int* allocation_protection);
// `size` is advisory: the page bitmap's allocation record is authoritative,
// and `ptr` must be the start of an allocation (as arena_alloc returned it).
bool arena_free(Arena* a, void* ptr, usize size);
bool arena_protect(Arena* a, void* ptr, usize size, int prot, bool require_committed = false);
bool arena_contains(const Arena* a, const void* ptr, usize size);
// Find the arena allocation block that contains `addr`, or whose end is
// exactly `addr` (the first page past the block, where an overrun faults).
// Returns the block base and its recorded size, or 0 when `addr` is not
// associated with an arena block. Diagnostic use in the crash handler.
uptr arena_block_for(const Arena* a, uptr addr, u32* size_out);
// True when [ptr, ptr+size) lies inside the arena and every page it touches
// is allocated *and* host-readable. Used by the heap before dereferencing a
// guest-supplied block header: a stale pointer into a freed block, or into a
// reserved/decommitted (PROT_NONE) page, must be rejected, not fault.
bool arena_readable(const Arena* a, const void* ptr, usize size);
void arena_dump(const Arena* a);

extern Arena g_arena;
