#include "core/handles.h"
#include "core/log.h"

#include <pthread.h>
#include "core/sync.h"

constexpr u32 kFreeEnd = 0xffffffffu;

struct HandleTable {
    HandleEntry* entries;
    u32 count;
    u32 cap;
    u32 free_head;
    u32 free_tail;
    mew4g_mutex_t lock;
};

static HandleTable g_handles = {nullptr, 0, 0, kFreeEnd, kFreeEnd, MEW4G_MUTEX_INITIALIZER};

// Handles are handed to 32-bit guest code as HANDLE (a void*, but frequently
// stored in a signed int). Windows only reserves -1 (INVALID_HANDLE_VALUE) and
// the small negative pseudo-handles, so a negative value with a valid index is
// interpreted as an error by games that test `h < 0` instead of `h == -1`.
// Windows also guarantees every kernel HANDLE is 4-byte aligned (bits 0-1 == 0),
// which Win32 relies on for tagged handles such as OVERLAPPED::hEvent | 1.
// Layout: bits 0..1 = 0, bits 2..17 = slot (1..65535), bits 18..30 = gen (1..8191).
constexpr u16 kMaxGeneration = 0x1fff;
constexpr u32 kHandleFlagProtectFromClose = 0x2;

static inline u32 encode_handle(u16 gen, u32 index) {
    return ((u32)gen << 18) | ((index + 1) << 2);
}

static inline bool decode_handle(u32 handle, u32* index_out, u32* gen_out) {
    if (handle == 0 || (handle & 0x80000003u) != 0)
        return false;
    u32 slot = (handle >> 2) & 0xffffu;
    u32 gen = handle >> 18;
    if (slot == 0 || gen == 0 || gen > kMaxGeneration)
        return false;
    *index_out = slot - 1;
    *gen_out = gen;
    return true;
}

static u16 next_generation(u16 gen) {
    gen++;
    return (gen == 0 || gen > kMaxGeneration) ? 1 : gen;
}

static void free_list_push_range(u32 start, u32 end) {
    for (u32 i = start; i < end; i++)
        g_handles.entries[i].next_free = (i + 1 < end) ? (i + 1) : kFreeEnd;
    if (g_handles.free_tail == kFreeEnd) {
        g_handles.free_head = start;
        g_handles.free_tail = end - 1;
    } else {
        g_handles.entries[g_handles.free_tail].next_free = start;
        g_handles.free_tail = end - 1;
    }
}

static void free_list_push(u32 index) {
    g_handles.entries[index].next_free = kFreeEnd;
    if (g_handles.free_tail == kFreeEnd) {
        g_handles.free_head = index;
        g_handles.free_tail = index;
    } else {
        g_handles.entries[g_handles.free_tail].next_free = index;
        g_handles.free_tail = index;
    }
}

// Called with the table lock held. Initialization must not publish a partial
// table or reinitialize the lock while another guest thread is using it.
static bool ensure_table(void) {
    if (g_handles.entries)
        return true;
    HandleEntry* entries = (HandleEntry*)calloc(1024, sizeof(HandleEntry));
    if (!entries)
        return false;
    g_handles.entries = entries;
    g_handles.cap = 1024;
    free_list_push_range(0, 1024);
    return true;
}

static bool grow(void) {
    if (g_handles.free_head != kFreeEnd)
        return true;
    if (g_handles.cap >= 0xffff)
        return false;
    u32 old_cap = g_handles.cap;
    u32 ncap = old_cap * 2;
    if (ncap > 0xffff)
        ncap = 0xffff;
    HandleEntry* ne = (HandleEntry*)realloc(g_handles.entries, (usize)ncap * sizeof(HandleEntry));
    if (!ne)
        return false;
    memset(ne + old_cap, 0, (usize)(ncap - old_cap) * sizeof(HandleEntry));
    g_handles.entries = ne;
    g_handles.cap = ncap;
    free_list_push_range(old_cap, ncap);
    return true;
}

static u32 alloc_slot_locked(HandleType type, void* ptr, u32 flags) {
    if (!ensure_table() || !grow() || g_handles.free_head == kFreeEnd)
        return 0;
    u32 i = g_handles.free_head;
    HandleEntry* e = &g_handles.entries[i];
    g_handles.free_head = e->next_free;
    if (g_handles.free_head == kFreeEnd)
        g_handles.free_tail = kFreeEnd;
    e->next_free = kFreeEnd;
    if (e->generation == 0 || e->generation > kMaxGeneration)
        e->generation = 1;
    e->type = type;
    e->ptr = ptr;
    e->flags = flags;
    g_handles.count++;
    return encode_handle(e->generation, i);
}

u32 handle_alloc(HandleType type, void* ptr, u32 flags) {
    mew4g_mutex_lock(&g_handles.lock);
    u32 h = alloc_slot_locked(type, ptr, flags);
    mew4g_mutex_unlock(&g_handles.lock);
    if (h)
        LOG_TRACE("handle: alloc %08x type=%u ptr=%p", h, (u32)type, ptr);
    return h;
}

void* handle_get_any(u32 handle, HandleType* type_out) {
    u32 index = 0, gen = 0;
    if (!decode_handle(handle, &index, &gen))
        return nullptr;
    mew4g_mutex_lock(&g_handles.lock);
    if (index >= g_handles.cap) {
        mew4g_mutex_unlock(&g_handles.lock);
        return nullptr;
    }
    HandleEntry* e = &g_handles.entries[index];
    if (e->type == HANDLE_NONE || e->generation != gen) {
        mew4g_mutex_unlock(&g_handles.lock);
        return nullptr;
    }
    if (type_out)
        *type_out = e->type;
    void* p = e->ptr;
    mew4g_mutex_unlock(&g_handles.lock);
    return p;
}

void* handle_get(u32 handle, HandleType type) {
    HandleType actual;
    void* p = handle_get_any(handle, &actual);
    if (!p || actual != type)
        return nullptr;
    return p;
}

void* handle_acquire(u32 handle, HandleType type, void (*retain)(void*)) {
    u32 index = 0, gen = 0;
    if (!retain || !decode_handle(handle, &index, &gen))
        return nullptr;
    mew4g_mutex_lock(&g_handles.lock);
    void* ptr = nullptr;
    if (index < g_handles.cap) {
        HandleEntry* e = &g_handles.entries[index];
        if (e->type == type && e->generation == gen && e->ptr) {
            ptr = e->ptr;
            retain(ptr);
        }
    }
    mew4g_mutex_unlock(&g_handles.lock);
    return ptr;
}

bool handle_close(u32 handle, void** ptr_out, HandleType* type_out, HandleType excluded_type,
                  bool allow_special_handles, HandleType required_type) {
    u32 index = 0, gen = 0;
    if (!decode_handle(handle, &index, &gen))
        return false;
    mew4g_mutex_lock(&g_handles.lock);
    if (index >= g_handles.cap) {
        mew4g_mutex_unlock(&g_handles.lock);
        return false;
    }
    HandleEntry* e = &g_handles.entries[index];
    if (e->type == HANDLE_NONE || e->type == excluded_type || e->generation != gen ||
        (e->flags & kHandleFlagProtectFromClose) ||
        (required_type != HANDLE_NONE && e->type != required_type) ||
        (!allow_special_handles && (e->type == HANDLE_SOCKET || e->type == HANDLE_WSAEVENT ||
                                    e->type == HANDLE_INTERNET))) {
        mew4g_mutex_unlock(&g_handles.lock);
        return false;
    }
    if (ptr_out)
        *ptr_out = e->ptr;
    if (type_out)
        *type_out = e->type;
    e->type = HANDLE_NONE;
    e->ptr = nullptr;
    e->flags = 0;
    e->generation = next_generation(e->generation);
    g_handles.count--;
    free_list_push(index);
    mew4g_mutex_unlock(&g_handles.lock);
    LOG_TRACE("handle: close %08x", handle);
    return true;
}

static int g_current_process_object;

bool handle_is_current_process(u32 handle) {
    return handle == 0xffffffffu || handle_get(handle, HANDLE_PROCESS) == &g_current_process_object;
}

u32 handle_current_process_duplicate(void) {
    return handle_alloc(HANDLE_PROCESS, &g_current_process_object);
}

bool handle_duplicate(u32 handle, u32* out) {
    u32 index = 0, gen = 0;
    if (!out || !decode_handle(handle, &index, &gen))
        return false;
    mew4g_mutex_lock(&g_handles.lock);
    if (index >= g_handles.cap) {
        mew4g_mutex_unlock(&g_handles.lock);
        return false;
    }
    HandleEntry* src = &g_handles.entries[index];
    HandleType type = src->type;
    void* p = src->ptr;
    u32 flags = src->flags;
    if (type == HANDLE_NONE || src->generation != gen || !p ||
        type == HANDLE_REGKEY || type == HANDLE_SOCKET || type == HANDLE_WSAEVENT ||
        type == HANDLE_INTERNET || type == HANDLE_HEAP || type == HANDLE_WAVEOUT ||
        type == HANDLE_FIND) {
        mew4g_mutex_unlock(&g_handles.lock);
        return false;
    }
    u32 dup = alloc_slot_locked(type, p, flags & ~kHandleFlagProtectFromClose);
    mew4g_mutex_unlock(&g_handles.lock);
    if (!dup)
        return false;
    *out = dup;
    LOG_TRACE("handle: dup %08x -> %08x type=%u ptr=%p", handle, *out, (u32)type, p);
    return true;
}

bool handle_flags_get(u32 handle, u32* out) {
    u32 index = 0, gen = 0;
    if (!decode_handle(handle, &index, &gen))
        return false;
    mew4g_mutex_lock(&g_handles.lock);
    bool ok = false;
    if (index < g_handles.cap) {
        HandleEntry* e = &g_handles.entries[index];
        if (e->type != HANDLE_NONE && e->generation == gen) {
            if (out)
                *out = e->flags;
            ok = true;
        }
    }
    mew4g_mutex_unlock(&g_handles.lock);
    return ok;
}

bool handle_flags_set(u32 handle, u32 mask, u32 flags) {
    u32 index = 0, gen = 0;
    if (!decode_handle(handle, &index, &gen))
        return false;
    mew4g_mutex_lock(&g_handles.lock);
    bool ok = false;
    if (index < g_handles.cap) {
        HandleEntry* e = &g_handles.entries[index];
        if (e->type != HANDLE_NONE && e->generation == gen) {
            e->flags = (e->flags & ~mask) | (flags & mask);
            ok = true;
        }
    }
    mew4g_mutex_unlock(&g_handles.lock);
    return ok;
}

u32 handle_count(void) {
    mew4g_mutex_lock(&g_handles.lock);
    u32 count = g_handles.count;
    mew4g_mutex_unlock(&g_handles.lock);
    return count;
}
