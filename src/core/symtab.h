#pragma once

#include "core/common.h"

#include <string.h>

// Hash tables behind symbol resolution. Every name lookup - PE exports, the
// GL dispatch table and the Vulkan entry points - goes through one of these
// instead of scanning the underlying array, which kept GetProcAddress,
// wglGetProcAddress and the vkGet*ProcAddr paths linear in the number of
// symbols.
//
// A table is filled by its owner before lookups start (mew4g_sym_map_insert /
// mew4g_key_map_insert) and is read-only afterwards, so lookups take no lock.
// Name keys compare byte-for-byte by default, matching the case-sensitive
// Windows export names and GL/Vulkan entry points; a map filled with
// mew4g_sym_map_insert_ci folds case for names looked up that way.

struct Mew4gSymSlot {
    const char* name; // nullptr marks an empty slot
    u32 value;
};

struct Mew4gSymMap {
    Mew4gSymSlot* slots;
    u32 cap; // power of two, or 0 before the first insert
    u32 count;
    // Compare keys case-insensitively. Set by mew4g_sym_map_insert_ci before
    // the first insert; the Steam interface names are matched that way.
    bool ci;
};

struct Mew4gKeySlot {
    u32 key; // 0 marks an empty slot; zero is never a valid symbol key
    u32 value;
};

struct Mew4gKeyMap {
    Mew4gKeySlot* slots;
    u32 cap;
    u32 count;
};

static constexpr u8 mew4g_sym_fold(u8 c) {
    return (c >= 'A' && c <= 'Z') ? (u8)(c - 'A' + 'a') : c;
}

static constexpr u32 mew4g_sym_hash(const char* name) {
    u32 h = 2166136261u; // FNV-1a
    while (*name) {
        h ^= (u32)(u8)*name++;
        h *= 16777619u;
    }
    return h;
}

static constexpr u32 mew4g_sym_hash_ci(const char* name) {
    u32 h = 2166136261u;
    while (*name) {
        h ^= (u32)mew4g_sym_fold((u8)*name++);
        h *= 16777619u;
    }
    return h;
}

static constexpr bool mew4g_sym_icmp(const char* a, const char* b) {
    while (*a && *b) {
        if (mew4g_sym_fold((u8)*a) != mew4g_sym_fold((u8)*b))
            return false;
        a++;
        b++;
    }
    return *a == *b;
}

static inline u32 mew4g_sym_map_hash(const Mew4gSymMap* map, const char* name) {
    return map->ci ? mew4g_sym_hash_ci(name) : mew4g_sym_hash(name);
}

static inline bool mew4g_sym_map_eq(const Mew4gSymMap* map, const char* a,
                                    const char* b) {
    return map->ci ? mew4g_sym_icmp(a, b) : strcmp(a, b) == 0;
}

static inline u32 mew4g_key_hash(u32 key) {
    key *= 2654435761u;
    return key ^ (key >> 16);
}

// Grow to keep the load factor at or below 1/2. The old slot array is freed
// only after the entries have been rehashed into the new one.
static inline bool mew4g_sym_map_grow(Mew4gSymMap* map, u32 want) {
    if (want <= map->cap / 2)
        return true;
    u32 cap = map->cap ? map->cap : 16;
    while (want > cap / 2)
        cap *= 2;
    Mew4gSymSlot* slots = (Mew4gSymSlot*)calloc(cap, sizeof(Mew4gSymSlot));
    if (!slots)
        return false;
    for (u32 i = 0; i < map->cap; i++) {
        const Mew4gSymSlot* old = &map->slots[i];
        if (!old->name)
            continue;
        u32 mask = cap - 1;
        u32 j = mew4g_sym_map_hash(map, old->name) & mask;
        while (slots[j].name)
            j = (j + 1) & mask;
        slots[j] = *old;
    }
    free(map->slots);
    map->slots = slots;
    map->cap = cap;
    return true;
}

// The first binding for a duplicate name wins, matching the in-order scan that
// module_find_export used before.
static inline bool mew4g_sym_map_insert(Mew4gSymMap* map, const char* name, u32 value) {
    if (!name)
        return false;
    if (!mew4g_sym_map_grow(map, map->count + 1))
        return false;
    u32 mask = map->cap - 1;
    u32 i = mew4g_sym_map_hash(map, name) & mask;
    while (map->slots[i].name) {
        if (mew4g_sym_map_eq(map, map->slots[i].name, name))
            return true;
        i = (i + 1) & mask;
    }
    map->slots[i].name = name;
    map->slots[i].value = value;
    map->count++;
    return true;
}

// Case-insensitive insert. Must be used for every entry of the map: the flag
// selects the hash function, so it cannot be mixed with plain inserts.
static inline bool mew4g_sym_map_insert_ci(Mew4gSymMap* map, const char* name,
                                          u32 value) {
    map->ci = true;
    return mew4g_sym_map_insert(map, name, value);
}

static inline bool mew4g_sym_map_get(const Mew4gSymMap* map, const char* name, u32* value) {
    if (!map || !map->slots || !name)
        return false;
    u32 mask = map->cap - 1;
    u32 i = mew4g_sym_map_hash(map, name) & mask;
    for (u32 probe = 0; probe < map->cap; probe++) {
        const Mew4gSymSlot* slot = &map->slots[i];
        if (!slot->name)
            return false;
        if (mew4g_sym_map_eq(map, slot->name, name)) {
            if (value)
                *value = slot->value;
            return true;
        }
        i = (i + 1) & mask;
    }
    return false;
}

static inline void mew4g_sym_map_free(Mew4gSymMap* map) {
    if (!map)
        return;
    free(map->slots);
    map->slots = nullptr;
    map->cap = 0;
    map->count = 0;
    map->ci = false;
}

static inline bool mew4g_key_map_grow(Mew4gKeyMap* map, u32 want) {
    if (want <= map->cap / 2)
        return true;
    u32 cap = map->cap ? map->cap : 16;
    while (want > cap / 2)
        cap *= 2;
    Mew4gKeySlot* slots = (Mew4gKeySlot*)calloc(cap, sizeof(Mew4gKeySlot));
    if (!slots)
        return false;
    for (u32 i = 0; i < map->cap; i++) {
        const Mew4gKeySlot* old = &map->slots[i];
        if (!old->key)
            continue;
        u32 mask = cap - 1;
        u32 j = mew4g_key_hash(old->key) & mask;
        while (slots[j].key)
            j = (j + 1) & mask;
        slots[j] = *old;
    }
    free(map->slots);
    map->slots = slots;
    map->cap = cap;
    return true;
}

// A later binding replaces an earlier one: Windows resolves a duplicated
// ordinal to the last matching export, which is what the reverse scan did.
static inline bool mew4g_key_map_insert(Mew4gKeyMap* map, u32 key, u32 value) {
    if (!key)
        return false;
    if (!mew4g_key_map_grow(map, map->count + 1))
        return false;
    u32 mask = map->cap - 1;
    u32 i = mew4g_key_hash(key) & mask;
    while (map->slots[i].key) {
        if (map->slots[i].key == key) {
            map->slots[i].value = value;
            return true;
        }
        i = (i + 1) & mask;
    }
    map->slots[i].key = key;
    map->slots[i].value = value;
    map->count++;
    return true;
}

static inline bool mew4g_key_map_get(const Mew4gKeyMap* map, u32 key, u32* value) {
    if (!map || !map->slots || !key)
        return false;
    u32 mask = map->cap - 1;
    u32 i = mew4g_key_hash(key) & mask;
    for (u32 probe = 0; probe < map->cap; probe++) {
        const Mew4gKeySlot* slot = &map->slots[i];
        if (!slot->key)
            return false;
        if (slot->key == key) {
            if (value)
                *value = slot->value;
            return true;
        }
        i = (i + 1) & mask;
    }
    return false;
}

static inline void mew4g_key_map_free(Mew4gKeyMap* map) {
    if (!map)
        return;
    free(map->slots);
    map->slots = nullptr;
    map->cap = 0;
    map->count = 0;
}

// A name index baked into the binary. The table is built from a compile-time
// name list (generated for the GL/Vulkan/Steam tables, written out for the
// small WGL/OpenAL lists), so no startup allocation or table hashing is
// needed; a lookup hashes the query once and probes the existing slots.
// `index` is 1-based and 0 marks an empty slot; a hash match is confirmed
// against the name table, so hash collisions cannot return a wrong symbol.
struct Mew4gStaticSlot {
    u32 hash;
    u32 index;
};

template <u32 N, u32 Cap>
struct Mew4gStaticMap {
    Mew4gStaticSlot slots[Cap];
};

template <bool Ci, u32 N, u32 Cap>
constexpr Mew4gStaticMap<N, Cap> mew4g_static_map_build(const char* const (&names)[N]) {
    static_assert(Cap >= 2 * N, "static symbol map needs a load factor of at most 1/2");
    Mew4gStaticMap<N, Cap> map = {};
    for (u32 i = 0; i < N; i++) {
        u32 hash = Ci ? mew4g_sym_hash_ci(names[i]) : mew4g_sym_hash(names[i]);
        u32 slot = hash & (Cap - 1);
        while (map.slots[slot].index)
            slot = (slot + 1) & (Cap - 1);
        map.slots[slot].hash = hash;
        map.slots[slot].index = i + 1;
    }
    return map;
}

template <bool Ci, u32 N, u32 Cap>
static inline bool mew4g_static_map_get(const Mew4gStaticMap<N, Cap>& map,
                                        const char* const (&names)[N],
                                        const char* name, u32* value) {
    if (!name)
        return false;
    u32 hash = Ci ? mew4g_sym_hash_ci(name) : mew4g_sym_hash(name);
    u32 mask = Cap - 1;
    u32 slot = hash & mask;
    for (u32 probe = 0; probe < Cap; probe++) {
        const Mew4gStaticSlot& s = map.slots[slot];
        if (!s.index)
            return false;
        if (s.hash == hash) {
            u32 index = s.index - 1;
            if (Ci ? mew4g_sym_icmp(names[index], name)
                   : strcmp(names[index], name) == 0) {
                if (value)
                    *value = index;
                return true;
            }
        }
        slot = (slot + 1) & mask;
    }
    return false;
}
