#include "core/heap.h"

#include <stdlib.h>
#include <sys/mman.h>
#include "core/arena.h"
#include "core/log.h"
#include "core/sync.h"

namespace {

// Guest code reads a little before a buffer (UbiArt's animation code even
// evaluates "segment -1" when a timeline reaches its final key). Keep the
// block metadata at the *start* of the block and fill everything between it
// and the user pointer with zeros, so those reads see mapped zeros instead
// of the runtime's bookkeeping.
constexpr u32 kBlockMagic = 0x48454150; // HEAP
constexpr u32 kRedzone = 0x40;
// Extra mapped page kept past the end of every arena-backed heap region.
// On Windows the process heap lives inside a large committed VirtualAlloc
// block, so a guest write that runs a few dozen bytes past a big allocation
// (seen in SR2's texture loader: a 0x6002c-byte copy into a 0x60000-byte
// buffer) lands in adjacent committed heap memory and does not fault.
// The arena commits exactly the requested bytes and leaves the next page
// PROT_NONE, which turns that same slop into a SIGSEGV. One page of mapped
// slack reproduces the Windows behaviour: the write succeeds, and the slack
// page is owned by this block (never handed to a neighbouring allocation),
// so it cannot corrupt anything else.
constexpr u32 kDirect = 0xffffffffu;
constexpr u32 kFreeMagic = 0x48454146; // HEAF: block is on a free list
constexpr u32 kAlignedMagic = 0x414C474E; // ALGN: crt aligned allocation
constexpr u32 kZeroMemory = 0x8;             // HEAP_ZERO_MEMORY
constexpr u32 kReallocInPlaceOnly = 0x10;    // HEAP_REALLOC_IN_PLACE_ONLY
constexpr u32 kCreateEnableExecute = 0x00040000u; // HEAP_CREATE_ENABLE_EXECUTE

struct Slab;

struct BlockHeader {
    u32 magic;
    u32 size;     // requested size, reported by HeapSize
    u32 cls;      // size-class index, or kDirect
    u32 capacity; // available bytes at the user pointer
    u32 owner;    // 0 for the process heap, otherwise a private heap handle
    // Intrusive links into the owning private heap's live-block list, as guest
    // addresses (the arena always lives below 4 GiB). Keeping them in the
    // header makes HeapFree/HeapReAlloc O(1); the list only exists so
    // HeapDestroy can release whatever the guest left allocated.
    u32 owner_next;
    u32 owner_prev;
    Slab* slab;   // owning slab for small-class blocks, null for kDirect
};
static_assert(sizeof(BlockHeader) <= kRedzone, "block header fits the redzone");

constexpr u32 kFirstClass = 0x80;
constexpr u32 kClassCount = 11; // 0x80 .. 0x20000
constexpr u32 kMaxSmall = kFirstClass << (kClassCount - 1);
constexpr u32 kSlack = 0x1000; // one page; see above
constexpr u32 kChunkSize = 0x40000;

struct Slab {
    u8* base;
    u32 cls;
    u32 live_count;
    void* free_list;
    Slab* prev;
    Slab* next;
};

struct SizeClass {
    Slab* partial;     // slabs with live_count > 0 and free_list != nullptr
    Slab* empty;       // slabs with live_count == 0 (at most 1 spare kept)
    u32 empty_count;
};

// Every block in a class has the same size. Deriving it from the index keeps
// header validation lock-free: heap_alloc() used to publish the size lazily
// under the heap lock, so a concurrent check could read 0 and reject a live
// block.
constexpr u32 block_size_for(u32 cls) {
    return kFirstClass << cls;
}

// Stored immediately before the pointer returned by heap_aligned_alloc(),
// exactly like the VC9 CRT's _aligned_malloc. The user pointer is always
// 16-byte aligned, so the header itself is naturally aligned.
struct AlignedHeader {
    u32 magic;
    u32 alignment;
    u32 size;
    u32 base; // guest arena address (the arena lives below 4 GiB)
};
static_assert(sizeof(AlignedHeader) == 16, "aligned header must be 16 bytes");

SizeClass g_classes[kClassCount];
mew4g_mutex_t g_heap_lock = MEW4G_MUTEX_INITIALIZER;

// Headers are only dereferenced after confirming that the page(s) holding
// them are live: a stale pointer to a freed direct block (already PROT_NONE)
// must fail the heap call instead of faulting the runtime.
bool in_arena(const void* ptr, usize size) {
    return ptr && arena_readable(&g_arena, ptr, size);
}

bool power_of_two(usize value) {
    return value && (value & (value - 1)) == 0;
}

u32 class_index_for(usize needed) {
    u32 block = kFirstClass;
    for (u32 i = 0; i < kClassCount; i++) {
        if (block >= needed)
            return i;
        block <<= 1;
    }
    return kDirect;
}

// Validate `mem` as a live heap block before touching its header. Anything
// else (a stale pointer, a pointer from host malloc, a corrupted header) is
// rejected instead of being interpreted as a size-class index.
BlockHeader* header_for(const void* mem) {
    if (!mem)
        return nullptr;
    uptr addr = (uptr)mem;
    if (addr < (uptr)kRedzone)
        return nullptr;
    BlockHeader* h = (BlockHeader*)((const u8*)mem - kRedzone);
    if (!in_arena(h, sizeof(BlockHeader)))
        return nullptr;
    if (h->magic != kBlockMagic)
        return nullptr;
    if (h->cls != kDirect) {
        if (h->cls >= kClassCount || !h->slab)
            return nullptr;
        u32 block_size = block_size_for(h->cls);
        if (block_size <= kRedzone)
            return nullptr;
        if (h->capacity != block_size - kRedzone || h->size > h->capacity)
            return nullptr;
    } else if (h->size > h->capacity) {
        return nullptr;
    }
    return h;
}

AlignedHeader* aligned_header_for(const void* mem) {
    if (!mem)
        return nullptr;
    uptr addr = (uptr)mem;
    if (addr < sizeof(AlignedHeader))
        return nullptr;
    AlignedHeader* h = (AlignedHeader*)((const u8*)mem - sizeof(AlignedHeader));
    if (!in_arena(h, sizeof(AlignedHeader)))
        return nullptr;
    if (h->magic != kAlignedMagic || !power_of_two(h->alignment))
        return nullptr;
    if ((uptr)mem < (uptr)h->base + sizeof(AlignedHeader))
        return nullptr;
    // The named block must be live and the aligned payload must fit inside it:
    // a forged header must not make heap_aligned_free() release an unrelated
    // block, nor heap_aligned_realloc() copy past h->size.
    BlockHeader* base_header = header_for((const void*)(uptr)h->base);
    if (!base_header)
        return nullptr;
    usize offset = (uptr)mem - (uptr)h->base;
    if (offset > base_header->capacity || h->size > base_header->capacity - offset)
        return nullptr;
    return h;
}

// Push/remove a live block on its private heap's list. Both are O(1); the
// caller holds g_heap_lock because blocks of one heap can be allocated and
// freed from several guest threads.
void owner_push(BlockHeader* h, u32 owner, u32* head) {
    h->owner = owner;
    h->owner_prev = 0;
    h->owner_next = *head;
    if (*head)
        ((BlockHeader*)(uptr)*head)->owner_prev = (u32)(uptr)h;
    *head = (u32)(uptr)h;
}

void owner_unlink(BlockHeader* h, u32* head) {
    if (!h->owner_prev && *head != (u32)(uptr)h)
        return;
    if (h->owner_prev)
        ((BlockHeader*)(uptr)h->owner_prev)->owner_next = h->owner_next;
    else
        *head = h->owner_next;
    if (h->owner_next)
        ((BlockHeader*)(uptr)h->owner_next)->owner_prev = h->owner_prev;
    h->owner_next = 0;
    h->owner_prev = 0;
}

void slab_push(Slab** head, Slab* s) {
    s->prev = nullptr;
    s->next = *head;
    if (*head)
        (*head)->prev = s;
    *head = s;
}

void slab_unlink(Slab** head, Slab* s) {
    if (s->prev)
        s->prev->next = s->next;
    else
        *head = s->next;
    if (s->next)
        s->next->prev = s->prev;
    s->prev = nullptr;
    s->next = nullptr;
}

// Release all cached empty slabs across every size class back to the arena.
// Called with g_heap_lock held.
u32 reclaim_empty_slabs_locked(void) {
    u32 reclaimed = 0;
    for (u32 i = 0; i < kClassCount; i++) {
        SizeClass& c = g_classes[i];
        while (c.empty) {
            Slab* s = c.empty;
            slab_unlink(&c.empty, s);
            c.empty_count--;
            arena_free(&g_arena, s->base, 0);
            free(s);
            reclaimed++;
        }
    }
    return reclaimed;
}

// Carve one arena chunk into blocks of `cls` and push the slab on `c.empty`.
// Called with g_heap_lock held.
Slab* grow_class(u32 cls) {
    SizeClass& c = g_classes[cls];
    u32 block_size = block_size_for(cls);
    // Small-block slabs grow top-down so they do not fragment freed
    // VirtualAlloc / large-block regions at the bottom of the arena.
    u8* chunk = (u8*)arena_alloc_top(&g_arena, kChunkSize, kPageSize,
                                     PROT_READ | PROT_WRITE);
    if (!chunk && reclaim_empty_slabs_locked() > 0) {
        chunk = (u8*)arena_alloc_top(&g_arena, kChunkSize, kPageSize,
                                     PROT_READ | PROT_WRITE);
    }
    if (!chunk) {
        LOG_WARN("heap: failed to allocate %u-byte chunk for class %u", kChunkSize, cls);
        return nullptr;
    }
    Slab* slab = (Slab*)malloc(sizeof(Slab));
    if (!slab) {
        arena_free(&g_arena, chunk, 0);
        return nullptr;
    }
    memset(chunk, 0, kChunkSize);
    slab->base = chunk;
    slab->cls = cls;
    slab->live_count = 0;
    slab->free_list = nullptr;
    slab->prev = nullptr;
    slab->next = nullptr;
    u32 count = kChunkSize / block_size;
    for (u32 i = 0; i < count; i++) {
        u8* block = chunk + (usize)i * block_size;
        BlockHeader* h = (BlockHeader*)block;
        h->magic = kFreeMagic;
        h->cls = cls;
        h->capacity = block_size - kRedzone;
        h->slab = slab;
        void** slot = (void**)(block + kRedzone);
        *slot = slab->free_list;
        slab->free_list = block;
    }
    slab_push(&c.empty, slab);
    c.empty_count++;
    return slab;
}

} // namespace

u32 heap_reclaim_empty(void) {
    mew4g_mutex_lock(&g_heap_lock);
    u32 reclaimed = reclaim_empty_slabs_locked();
    mew4g_mutex_unlock(&g_heap_lock);
    return reclaimed;
}

void* heap_alloc(u32 flags, usize size) {
    usize alloc_size = size ? size : 1;
    if (alloc_size > (usize)0xffffffffu - kRedzone - kSlack) {
        LOG_WARN("heap: allocation size 0x%zx is too large", size);
        return nullptr;
    }
    usize needed = alloc_size + kRedzone;
    if (needed < alloc_size) {
        // A guest SIZE_T near 4 GiB must not wrap into a small size class.
        LOG_WARN("heap: allocation size 0x%zx overflows", size);
        return nullptr;
    }
    bool exec = (flags & kCreateEnableExecute) != 0;
    u32 cls = exec ? kDirect : class_index_for(needed);

    if (cls == kDirect) {
        // needed > kMaxSmall >= 0x10000, so arena_alloc already adds one slack page.
        int prot = PROT_READ | PROT_WRITE | (exec ? PROT_EXEC : 0);
        u8* block = (u8*)arena_alloc(&g_arena, needed, kPageSize, 0, prot);
        if (!block) {
            mew4g_mutex_lock(&g_heap_lock);
            u32 freed = reclaim_empty_slabs_locked();
            mew4g_mutex_unlock(&g_heap_lock);
            if (freed > 0)
                block = (u8*)arena_alloc(&g_arena, needed, kPageSize, 0, prot);
        }
        if (!block)
            return nullptr;
        memset(block, 0, kRedzone);
        BlockHeader* h = (BlockHeader*)block;
        h->magic = kBlockMagic;
        h->size = (u32)size;
        h->cls = kDirect;
        h->capacity = (u32)alloc_size;
        h->owner = 0;
        h->owner_next = 0;
        h->owner_prev = 0;
        h->slab = nullptr;
        void* user = block + kRedzone;
        if (flags & kZeroMemory)
            memset(user, 0, size);
        return user;
    }

    mew4g_mutex_lock(&g_heap_lock);
    SizeClass& c = g_classes[cls];
    Slab* slab = c.partial;
    if (!slab) {
        if (!c.empty)
            grow_class(cls);
        if (c.empty) {
            slab = c.empty;
            slab_unlink(&c.empty, slab);
            c.empty_count--;
            slab_push(&c.partial, slab);
        }
    }
    u8* block = slab ? (u8*)slab->free_list : nullptr;
    if (block) {
        BlockHeader* free_header = (BlockHeader*)block;
        if (free_header->magic != kFreeMagic || free_header->cls != cls ||
            free_header->slab != slab) {
            // The free list itself is corrupt. Do not hand the block out:
            // the next allocation would otherwise expose another class's
            // memory or stale user data as a fresh object.
            LOG_ERROR("heap: free list corruption in class %u", cls);
            slab->free_list = nullptr;
            slab_unlink(&c.partial, slab);
            block = nullptr;
        } else {
            void** slot = (void**)(block + kRedzone);
            slab->free_list = *slot;
            slab->live_count++;
            if (!slab->free_list)
                slab_unlink(&c.partial, slab);
        }
    }
    mew4g_mutex_unlock(&g_heap_lock);
    if (!block)
        return nullptr;

    // The block was handed out from the free list, so re-zero the prefix:
    // the link word lives there while the block is free, and UbiArt reads
    // through it before the user pointer.
    memset(block, 0, kRedzone);
    BlockHeader* h = (BlockHeader*)block;
    h->magic = kBlockMagic;
    h->size = (u32)size;
    h->cls = cls;
    h->capacity = block_size_for(cls) - kRedzone;
    h->owner = 0;
    h->owner_next = 0;
    h->owner_prev = 0;
    h->slab = slab;
    void* user = block + kRedzone;
    if (flags & kZeroMemory)
        memset(user, 0, size);
    return user;
}

static bool heap_free_impl(void* mem, bool check_owner, u32 owner, u32* head) {
    if (!mem)
        return true;

    u8* direct_free_base = nullptr;
    u8* reclaim_base = nullptr;

    mew4g_mutex_lock(&g_heap_lock);
    BlockHeader* h = header_for(mem);
    if (!h) {
        uptr addr = (uptr)mem;
        bool double_free = false;
        if (addr >= (uptr)kRedzone) {
            BlockHeader* raw = (BlockHeader*)((u8*)mem - kRedzone);
            if (in_arena(raw, sizeof(BlockHeader)) && raw->magic == kFreeMagic)
                double_free = true;
        }
        mew4g_mutex_unlock(&g_heap_lock);
        if (double_free)
            LOG_WARN("heap: double free of %p", mem);
        return false;
    }
    if (check_owner && h->owner != owner) {
        mew4g_mutex_unlock(&g_heap_lock);
        return false;
    }
    if (head)
        owner_unlink(h, head);
    h->owner = 0;

    if (h->cls == kDirect) {
        __atomic_store_n(&h->magic, 0u, __ATOMIC_RELEASE);
        direct_free_base = (u8*)h;
        mew4g_mutex_unlock(&g_heap_lock);
        return arena_free(&g_arena, direct_free_base, 0);
    }

    u32 cls = h->cls;
    Slab* slab = h->slab;
    __atomic_store_n(&h->magic, kFreeMagic, __ATOMIC_RELEASE);
    void** slot = (void**)((u8*)h + kRedzone);
    if (slab) {
        SizeClass& c = g_classes[cls];
        bool was_full = (slab->free_list == nullptr);
        *slot = slab->free_list;
        slab->free_list = h;
        if (slab->live_count)
            slab->live_count--;
        if (slab->live_count == 0) {
            if (!was_full)
                slab_unlink(&c.partial, slab);
            if (c.empty_count >= 1) {
                reclaim_base = slab->base;
                free(slab);
            } else {
                slab_push(&c.empty, slab);
                c.empty_count++;
            }
        } else if (was_full) {
            slab_push(&c.partial, slab);
        }
    }
    mew4g_mutex_unlock(&g_heap_lock);
    if (reclaim_base)
        arena_free(&g_arena, reclaim_base, 0);
    return true;
}

bool heap_free(void* mem) {
    return heap_free_impl(mem, false, 0, nullptr);
}

void* heap_realloc(u32 flags, void* mem, usize size) {
    // HeapReAlloc/GlobalReAlloc treat a null block as an invalid argument, not
    // as an allocation request.
    if (!mem)
        return nullptr;
    // A zero-byte heap allocation remains a valid allocation; it is not the
    // C realloc(p, 0) free operation. Keep size == 0 so HeapSize reports 0.
    BlockHeader* h = header_for(mem);
    if (!h)
        return nullptr;

    if (size <= h->capacity) {
        if ((flags & kZeroMemory) && size > h->size)
            memset((u8*)mem + h->size, 0, size - h->size);
        h->size = (u32)size;
        return mem;
    }
    // HEAP_REALLOC_IN_PLACE_ONLY must fail instead of moving the block:
    // callers use the NULL result to keep their other references valid.
    if (flags & kReallocInPlaceOnly)
        return nullptr;

    u32 old_size = h->size;
    u32 owner = h->owner;
    void* n = heap_alloc(flags & kCreateEnableExecute, size);
    if (!n)
        return nullptr;
    header_for(n)->owner = owner;
    memcpy(n, mem, old_size < size ? old_size : size);
    if ((flags & kZeroMemory) && size > old_size)
        memset((u8*)n + old_size, 0, size - old_size);
    heap_free(mem);
    return n;
}

// --- private heap ownership tracking ---------------------------------------

void* heap_alloc_owned(u32 flags, usize size, u32 owner, u32* head) {
    if (!head)
        return nullptr;
    void* mem = heap_alloc(flags, size);
    if (!mem)
        return nullptr;
    BlockHeader* h = header_for(mem);
    if (!h)
        return mem;
    mew4g_mutex_lock(&g_heap_lock);
    owner_push(h, owner, head);
    mew4g_mutex_unlock(&g_heap_lock);
    return mem;
}

bool heap_free_owned(void* mem, u32 owner, u32* head) {
    if (!mem)
        return true;
    if (!head)
        return false;
    return heap_free_impl(mem, true, owner, head);
}

void* heap_realloc_owned(u32 flags, void* mem, usize size, u32 owner, u32* head) {
    if (!mem || !head)
        return nullptr;
    mew4g_mutex_lock(&g_heap_lock);
    BlockHeader* h = header_for(mem);
    if (!h || h->owner != owner) {
        mew4g_mutex_unlock(&g_heap_lock);
        return nullptr;
    }
    owner_unlink(h, head);
    // Mark in-flight so a concurrent HeapFree/HeapDestroy cannot match this
    // block while heap_realloc() is running unlocked.
    h->owner = 0xffffffffu;
    mew4g_mutex_unlock(&g_heap_lock);

    void* moved = heap_realloc(flags, mem, size);
    if (!moved) {
        // HeapReAlloc failed in place; the old block is still live, so put it
        // back on the owning list.
        mew4g_mutex_lock(&g_heap_lock);
        BlockHeader* old = header_for(mem);
        if (old)
            owner_push(old, owner, head);
        mew4g_mutex_unlock(&g_heap_lock);
        return nullptr;
    }
    BlockHeader* nh = header_for(moved);
    if (nh) {
        mew4g_mutex_lock(&g_heap_lock);
        owner_push(nh, owner, head);
        mew4g_mutex_unlock(&g_heap_lock);
    }
    return moved;
}

void heap_free_owner_blocks(u32 owner, u32* head) {
    if (!head)
        return;
    for (;;) {
        mew4g_mutex_lock(&g_heap_lock);
        BlockHeader* h = *head ? (BlockHeader*)(uptr)*head : nullptr;
        if (h && (!in_arena(h, sizeof(BlockHeader)) || h->magic != kBlockMagic ||
                  h->owner != owner)) {
            // A corrupt list must not take the process down during teardown.
            *head = 0;
            h = nullptr;
        }
        if (h)
            owner_unlink(h, head);
        mew4g_mutex_unlock(&g_heap_lock);
        if (!h)
            break;
        heap_free((u8*)h + kRedzone);
    }
}

usize heap_size(const void* mem) {
    if (!mem)
        return 0xffffffffu;
    BlockHeader* h = header_for(mem);
    if (!h)
        return 0xffffffffu;
    return h->size;
}

bool heap_valid(const void* mem) {
    return mem && header_for(mem) != nullptr;
}

bool heap_owned(const void* mem, u32 owner) {
    BlockHeader* h = header_for(mem);
    return h && h->owner == owner;
}

void heap_set_owner(void* mem, u32 owner) {
    BlockHeader* h = header_for(mem);
    if (h)
        h->owner = owner;
}

void* heap_aligned_alloc(usize alignment, usize size) {
    if (!power_of_two(alignment))
        return nullptr;
    // The CRT allows small power-of-two alignments; always keeping at least
    // 16 bytes guarantees a naturally aligned header before the user pointer.
    if (alignment < 16)
        alignment = 16;

    usize requested = size ? size : 1;
    usize total = requested + alignment + sizeof(AlignedHeader);
    if (total < requested || total > (usize)0xffffffffu)
        return nullptr;

    u8* base = (u8*)heap_alloc(0, total);
    if (!base)
        return nullptr;
    uptr user = ((uptr)base + sizeof(AlignedHeader) + alignment - 1) &
                ~(uptr)(alignment - 1);
    if (user + requested > (uptr)base + total) {
        heap_free(base);
        return nullptr;
    }

    AlignedHeader* h = (AlignedHeader*)(user - sizeof(AlignedHeader));
    h->magic = kAlignedMagic;
    h->alignment = (u32)alignment;
    h->size = (u32)size;
    h->base = (u32)(uptr)base;
    return (void*)user;
}

bool heap_aligned_free(void* mem) {
    if (!mem)
        return true;
    AlignedHeader* h = aligned_header_for(mem);
    if (!h)
        return false;
    u32 expected = kAlignedMagic;
    if (!__atomic_compare_exchange_n(&h->magic, &expected, 0u, false,
                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        return false;
    void* base = (void*)(uptr)h->base;
    return heap_free(base);
}

void* heap_aligned_realloc(usize alignment, void* mem, usize size) {
    if (!mem)
        return heap_aligned_alloc(alignment, size);
    if (!power_of_two(alignment))
        return nullptr;
    AlignedHeader* h = aligned_header_for(mem);
    if (!h)
        return nullptr;
    if (!size) {
        heap_aligned_free(mem);
        return nullptr;
    }
    u32 old_size = h->size;
    void* n = heap_aligned_alloc(alignment, size);
    if (!n)
        return nullptr;
    memcpy(n, mem, old_size < size ? old_size : size);
    heap_aligned_free(mem);
    return n;
}

usize heap_aligned_size(const void* mem) {
    if (!mem)
        return 0xffffffffu;
    const AlignedHeader* h = aligned_header_for(mem);
    return h ? h->size : 0xffffffffu;
}
