#include "module/module.h"
#include "config.h"
#include "core/log.h"
#include "core/teb.h"
#include "pe/pe_path.h"
#include "vfs/vfs.h"

#include <limits.h>
#include <strings.h>
#include <stdio.h>
#include <pthread.h>
#include "core/sync.h"

static constexpr u32 kMaxModules = 512;
static Module g_modules[kMaxModules];
// Keep Module addresses stable when a later load fails and is removed.
static Module* g_module_order[kMaxModules];
static u32 g_module_count = 0;
static Module* g_main = nullptr;
static mew4g_mutex_t g_module_lock = MEW4G_MUTEX_INITIALIZER;

struct ModuleAlias {
    char name[128];
    Module* target;
};
static ModuleAlias g_aliases[32];
static u32 g_alias_count = 0;

// Name/base indexes behind module_find() and module_find_by_base(). The
// module table has a fixed size, so the slot arrays are static and a rebuild
// cannot fail; every mutation (register, unregister, alias, data-only flag)
// rebuilds the indexes under g_module_lock, so a lookup needs no scan.
static Mew4gSymSlot g_module_name_slots[kMaxModules * 2];
static Mew4gSymSlot g_module_data_name_slots[kMaxModules * 2];
static Mew4gSymSlot g_module_alias_slots[64];
static Mew4gKeySlot g_module_base_slots[kMaxModules * 2];
static Mew4gSymMap g_module_names = {
    g_module_name_slots, kMaxModules * 2, 0, false };
static Mew4gSymMap g_module_data_names = {
    g_module_data_name_slots, kMaxModules * 2, 0, false };
static Mew4gSymMap g_module_alias_names = {
    g_module_alias_slots, 64, 0, false };
static Mew4gKeyMap g_module_bases = {
    g_module_base_slots, kMaxModules * 2, 0 };

static void module_clear_map(Mew4gSymMap* map) {
    if (map->slots)
        memset(map->slots, 0, map->cap * sizeof(*map->slots));
    map->count = 0;
}

static void module_clear_key_map(Mew4gKeyMap* map) {
    if (map->slots)
        memset(map->slots, 0, map->cap * sizeof(*map->slots));
    map->count = 0;
}

// Rebuild every module index from g_module_order, which keeps load order, so
// the first module with a name wins exactly as the old scans did. The slot
// arrays hold twice kMaxModules entries, so an insert never grows them.
static void module_rebuild_lookup_tables(void) {
    module_clear_map(&g_module_names);
    module_clear_map(&g_module_data_names);
    module_clear_map(&g_module_alias_names);
    module_clear_key_map(&g_module_bases);
    for (u32 i = 0; i < g_module_count; i++) {
        Module* m = g_module_order[i];
        u32 slot = (u32)(m - g_modules);
        if (m->data_only)
            mew4g_sym_map_insert(&g_module_data_names, m->name, slot);
        else
            mew4g_sym_map_insert(&g_module_names, m->name, slot);
        mew4g_key_map_insert(&g_module_bases, m->base, slot);
    }
    for (u32 i = 0; i < g_alias_count; i++)
        mew4g_sym_map_insert(&g_module_alias_names, g_aliases[i].name, i);
}

bool module_register_alias(const char* alias, Module* target) {
    if (!alias || !target)
        return false;
    char norm[128];
    module_normalize_name(alias, norm, sizeof(norm));
    mew4g_mutex_lock(&g_module_lock);
    for (u32 i = 0; i < g_alias_count; i++) {
        if (strcasecmp(g_aliases[i].name, norm) == 0) {
            g_aliases[i].target = target;
            module_rebuild_lookup_tables();
            mew4g_mutex_unlock(&g_module_lock);
            return true;
        }
    }
    if (g_alias_count >= ARRAY_SIZE(g_aliases)) {
        mew4g_mutex_unlock(&g_module_lock);
        return false;
    }
    strncpy(g_aliases[g_alias_count].name, norm,
            sizeof(g_aliases[g_alias_count].name) - 1);
    g_aliases[g_alias_count].target = target;
    g_alias_count++;
    module_rebuild_lookup_tables();
    mew4g_mutex_unlock(&g_module_lock);
    return true;
}

void module_normalize_name(const char* in, char* out, usize out_cap) {
    if (!in || !out || out_cap == 0)
        return;
    const char* base = in;
    for (const char* p = in; *p; p++) {
        if (*p == '/' || *p == '\\')
            base = p + 1;
    }
    usize n = 0;
    while (base[n] && n + 1 < out_cap) {
        char c = base[n];
        if (c >= 'A' && c <= 'Z')
            c = (char)(c - 'A' + 'a');
        out[n] = c;
        n++;
    }
    out[n] = 0;
    // Check for any dot *before* stripping trailing dots: on Windows, a
    // trailing dot ("foo.") suppresses the default ".dll" extension.
    bool has_dot = false;
    for (usize i = 0; i < n; i++) {
        if (out[i] == '.') {
            has_dot = true;
            break;
        }
    }
    // Windows ignores trailing dots and spaces in a module name, so
    // "plugin.dll." and "plugin.dll " name the same module.
    while (n && (out[n - 1] == '.' || out[n - 1] == ' '))
        out[--n] = 0;

    // If there is no extension (and no trailing dot), assume .dll.
    if (!has_dot && n + 4 < out_cap) {
        memcpy(out + n, ".dll", 5);
    }
}

void module_init(void) {
    memset(g_modules, 0, sizeof(g_modules));
    memset(g_module_order, 0, sizeof(g_module_order));
    g_module_count = 0;
    g_main = nullptr;
    module_rebuild_lookup_tables();
}

// A module named in MEW4G_DLL_OVERRIDES (config.h) or added at runtime with
// module_add_native_override() is not registered as a builtin, so the loader
// resolves it from the game directory as a real PE instead. This is how a
// native WineD3D d3d9.dll is dropped in without touching the runtime's own
// D3D/OpenGL modules.
//
// Syntax: comma/semicolon separated entries, "name" or "name=native" /
// "name=n" to force the native DLL, "name=builtin" / "name=b" to keep the
// builtin.
static char g_native_overrides[256];

void module_add_native_override(const char* name) {
    if (!name || !*name)
        return;
    usize n = strlen(g_native_overrides);
    if (n && n + 1 < sizeof(g_native_overrides))
        g_native_overrides[n++] = ',';
    usize add = strlen(name);
    if (n + add >= sizeof(g_native_overrides))
        add = sizeof(g_native_overrides) - n - 1;
    memcpy(g_native_overrides + n, name, add);
    g_native_overrides[n + add] = 0;
}

// 0 = no override, 1 = force native PE, 2 = force builtin.
static int config_module_override(const char* module_name) {
    const char* envs[2] = { MEW4G_DLL_OVERRIDES, g_native_overrides };
    char norm[128];
    module_normalize_name(module_name, norm, sizeof(norm));
    for (u32 e = 0; e < 2; e++) {
        const char* p = envs[e];
        if (!p || !*p)
            continue;
        while (*p) {
            while (*p == ',' || *p == ';' || *p == ' ' || *p == '\t')
                p++;
            const char* start = p;
            while (*p && *p != ',' && *p != ';' && *p != ' ' && *p != '\t')
                p++;
            usize len = (usize)(p - start);
            if (!len)
                continue;
            const char* eq = nullptr;
            for (usize i = 0; i < len; i++) {
                if (start[i] == '=') { eq = start + i; break; }
            }
            char entry[128];
            usize name_len = eq ? (usize)(eq - start) : len;
            if (name_len >= sizeof(entry))
                continue;
            memcpy(entry, start, name_len);
            entry[name_len] = 0;
            char entry_norm[128];
            module_normalize_name(entry, entry_norm, sizeof(entry_norm));
            if (strcasecmp(entry_norm, norm) != 0)
                continue;
            if (!eq)
                return 1;
            const char* value = eq + 1;
            usize vlen = len - name_len - 1;
            if ((vlen >= 1 && (value[0] == 'b' || value[0] == 'B')) &&
                (vlen == 1 || strncasecmp(value, "builtin", vlen) == 0))
                return 2;
            return 1;
        }
    }
    return 0;
}

Module* module_register_builtin(const char* name, const ModuleExport* exports, u32 count,
                                u16 ordinal_base, void* dllmain) {
    int override = config_module_override(name);
    if (override == 1) {
        LOG_INFO("module: %s uses the native DLL", name);
        return nullptr;
    }
    char pe_file[PATH_MAX];
    // A PE placed in MEW4G_PE_PATH is queried first for every DLL/EXE load.
    // Core builtins yield to it unless the build/config explicitly forces the
    // builtin implementation.
    bool force_builtin = override == 2 ||
        (MEW4G_BUILTIN_MSVCRT && strcasecmp(name, "msvcrt.dll") == 0);
    if (!force_builtin && pe_path_lookup(name, pe_file, sizeof(pe_file))) {
        LOG_INFO("module: %s uses %s from MEW4G_PE_PATH", name, pe_file);
        return nullptr;
    }
    mew4g_mutex_lock(&g_module_lock);
    if (g_module_count >= kMaxModules) { mew4g_mutex_unlock(&g_module_lock); return nullptr; }
    Module* m = nullptr;
    for (u32 i = 0; i < kMaxModules; ++i) {
        if (!g_modules[i].loaded) { m = &g_modules[i]; break; }
    }
    if (!m) { mew4g_mutex_unlock(&g_module_lock); return nullptr; }
    g_module_order[g_module_count++] = m;
    memset(m, 0, sizeof(*m));
    module_normalize_name(name, m->name, sizeof(m->name));
    m->builtin = true;
    m->loaded = true;
    m->is_dll = true;
    m->refcount = 1;
    m->base = 0xF0000000u + (u32)(m - g_modules) * 0x10000u;
    m->size = 0x10000;
    // Callers pass static const tables (often .rodata). Several init helpers
    // patch the fn/ordinal fields in place (module_set_export_fn,
    // module_install_ordinals), so always work on a private writable copy.
    if (count) {
        ModuleExport* copy = (ModuleExport*)malloc((usize)count * sizeof(ModuleExport));
        if (copy) {
            memcpy(copy, exports, (usize)count * sizeof(ModuleExport));
            m->exports = copy;
            m->export_cap = count;
            m->owns_exports = true;
        } else {
            m->exports = (ModuleExport*)exports;
            m->export_cap = count;
            m->owns_exports = false;
        }
    } else {
        m->exports = (ModuleExport*)exports;
        m->export_cap = 0;
        m->owns_exports = false;
    }
    m->export_count = count;
    m->ordinal_base = ordinal_base;
    m->dllmain = dllmain;
    module_rebuild_lookup_tables();
    mew4g_mutex_unlock(&g_module_lock);
    teb_ldr_add(m->name, m->name, m->base, 0, m->size);
    LOG_DEBUG("module: builtin %s (%u exports)", m->name, count);
    return m;
}

Module* module_register_pe(const char* path, u32 base, u32 size, u32 entry_rva, bool is_dll) {
    mew4g_mutex_lock(&g_module_lock);
    if (g_module_count >= kMaxModules) { mew4g_mutex_unlock(&g_module_lock); return nullptr; }
    Module* m = nullptr;
    for (u32 i = 0; i < kMaxModules; ++i) {
        if (!g_modules[i].loaded) { m = &g_modules[i]; break; }
    }
    if (!m) { mew4g_mutex_unlock(&g_module_lock); return nullptr; }
    g_module_order[g_module_count++] = m;
    memset(m, 0, sizeof(*m));
    module_normalize_name(path, m->name, sizeof(m->name));
    usize pn = strlen(path);
    if (pn >= sizeof(m->path))
        pn = sizeof(m->path) - 1;
    memcpy(m->path, path, pn);
    m->path[pn] = 0;
    m->base = base;
    m->size = size;
    m->entry_rva = entry_rva;
    m->is_dll = is_dll;
    m->loaded = true;
    module_rebuild_lookup_tables();
    mew4g_mutex_unlock(&g_module_lock);
    char full[1024];
    const char* full_name = m->name;
    if (m->path[0] && vfs_guest_path(m->path, full, sizeof(full)))
        full_name = full;
    teb_ldr_add(full_name, m->name, m->base,
                m->entry_rva ? m->base + m->entry_rva : 0, m->size);
    LOG_DEBUG("module: PE %s base=%08x size=%08x", m->name, base, size);
    return m;
}

void module_unregister(Module* m) {
    if (!m)
        return;
    mew4g_mutex_lock(&g_module_lock);
    u32 base = 0;
    for (u32 idx = 0; idx < g_module_count; ++idx) {
        if (g_module_order[idx] != m) continue;
        base = m->base;
        for (u32 i = 0; i < g_alias_count;) {
            if (g_aliases[i].target == m) g_aliases[i] = g_aliases[--g_alias_count];
            else ++i;
        }
        for (u32 i = idx; i + 1 < g_module_count; ++i)
            g_module_order[i] = g_module_order[i + 1];
        g_module_order[--g_module_count] = nullptr;
        if (g_main == m) g_main = nullptr;
        if (m->export_names) {
            mew4g_sym_map_free(m->export_names);
            free(m->export_names);
        }
        if (m->export_ordinals) {
            free(m->export_ordinals->entries);
            free(m->export_ordinals);
        }
        if (m->owns_exports) {
            if (!m->builtin) {
                for (u32 i = 0; i < m->export_count; ++i) {
                    free((void*)m->exports[i].name);
                    free((void*)m->exports[i].forwarder);
                }
            }
            free(m->exports);
        }
        free(m->deps);
        memset(m, 0, sizeof(*m));
        module_rebuild_lookup_tables();
        break;
    }
    mew4g_mutex_unlock(&g_module_lock);
    if (base) teb_ldr_remove(base);
}

void module_addref(Module* m) {
    if (!m)
        return;
    mew4g_mutex_lock(&g_module_lock);
    if (!m->unloading)
        m->refcount++;
    mew4g_mutex_unlock(&g_module_lock);
}

int module_release(Module* m) {
    if (!m)
        return -1;
    mew4g_mutex_lock(&g_module_lock);
    int left = -1;
    if (m->loaded && m->refcount > 0) {
        m->refcount--;
        left = m->refcount;
        if (left == 0 && m->is_dll && !m->builtin && !m->pinned)
            m->unloading = true;
    }
    mew4g_mutex_unlock(&g_module_lock);
    return left;
}

void module_pin(Module* m) {
    if (!m)
        return;
    mew4g_mutex_lock(&g_module_lock);
    m->pinned = true;
    mew4g_mutex_unlock(&g_module_lock);
}

bool module_is_pinned(Module* m) {
    return m && m->pinned;
}

bool module_is_unloading(Module* m) {
    return m && m->unloading;
}

bool module_add_dependency(Module* owner, Module* dep) {
    if (!owner || !dep)
        return false;
    if (owner == dep)
        return true;
    mew4g_mutex_lock(&g_module_lock);
    for (u32 i = 0; i < owner->dep_count; i++) {
        if (owner->deps[i] == dep) {
            mew4g_mutex_unlock(&g_module_lock);
            return true;
        }
    }
    bool ok = true;
    if (owner->dep_count == owner->dep_cap) {
        u32 cap = owner->dep_cap ? owner->dep_cap * 2 : 8;
        Module** grown = (Module**)realloc(owner->deps, (usize)cap * sizeof(Module*));
        if (!grown)
            ok = false;
        else {
            owner->deps = grown;
            owner->dep_cap = cap;
        }
    }
    if (ok) {
        owner->deps[owner->dep_count++] = dep;
        dep->refcount++;
    }
    mew4g_mutex_unlock(&g_module_lock);
    return ok;
}

Module** module_take_dependencies(Module* m, u32* count_out) {
    if (count_out)
        *count_out = 0;
    if (!m)
        return nullptr;
    mew4g_mutex_lock(&g_module_lock);
    u32 count = m->dep_count;
    Module** out = nullptr;
    if (count) {
        out = (Module**)malloc((usize)count * sizeof(Module*));
        if (out) {
            memcpy(out, m->deps, (usize)count * sizeof(Module*));
        } else {
            // Never drop references silently: keep the list so a later unload
            // (or process exit) can still release them.
            count = 0;
        }
    }
    if (out || !m->dep_count) {
        m->dep_count = 0;
        free(m->deps);
        m->deps = nullptr;
        m->dep_cap = 0;
    }
    mew4g_mutex_unlock(&g_module_lock);
    if (count_out)
        *count_out = count;
    return out;
}

Module* module_find(const char* name) {
    if (!name)
        return nullptr;
    char norm[128];
    module_normalize_name(name, norm, sizeof(norm));
    mew4g_mutex_lock(&g_module_lock);
    Module* found = nullptr;
    u32 index;
    // Same precedence as the old scan: a loaded module, then a data-only one
    // (LOAD_LIBRARY_AS_DATAFILE), then a registered alias.
    if (mew4g_sym_map_get(&g_module_names, norm, &index))
        found = &g_modules[index];
    else if (mew4g_sym_map_get(&g_module_data_names, norm, &index))
        found = &g_modules[index];
    else if (mew4g_sym_map_get(&g_module_alias_names, norm, &index))
        found = g_aliases[index].target;
    mew4g_mutex_unlock(&g_module_lock);
    return found;
}

Module* module_find_by_base(u32 base) {
    mew4g_mutex_lock(&g_module_lock);
    u32 index;
    Module* found = mew4g_key_map_get(&g_module_bases, base, &index)
                        ? &g_modules[index]
                        : nullptr;
    mew4g_mutex_unlock(&g_module_lock);
    return found;
}

Module* module_find_containing(u32 addr) {
    mew4g_mutex_lock(&g_module_lock);
    Module* found = nullptr;
    for (u32 i = 0; i < g_module_count; i++) {
        Module* m = g_module_order[i];
        if (m->base && addr >= m->base && addr < m->base + m->size) {
            found = m;
            break;
        }
    }
    mew4g_mutex_unlock(&g_module_lock);
    return found;
}

Module* module_main(void) {
    return g_main;
}

void module_set_main(Module* m) {
    g_main = m;
}

void module_set_data_only(Module* m, bool data_only) {
    if (!m)
        return;
    mew4g_mutex_lock(&g_module_lock);
    if (m->data_only != data_only) {
        m->data_only = data_only;
        module_rebuild_lookup_tables();
    }
    mew4g_mutex_unlock(&g_module_lock);
}

// Serializes the one-time build of a module's export hashes. It is separate
// from g_module_lock because lookups run with that lock held
// (module_forward_api_sets resolves every API-set export while holding it).
static mew4g_mutex_t g_export_map_lock = MEW4G_MUTEX_INITIALIZER;

static int ordinal_entry_cmp(const void* a, const void* b) {
    const ModuleOrdinalEntry* ea = (const ModuleOrdinalEntry*)a;
    const ModuleOrdinalEntry* eb = (const ModuleOrdinalEntry*)b;
    if (ea->ordinal != eb->ordinal)
        return ea->ordinal < eb->ordinal ? -1 : 1;
    // Keep index order so deduplication retains the last matching export.
    if (ea->index != eb->index)
        return ea->index < eb->index ? -1 : 1;
    return 0;
}

// Build the name hashtable for `m` once and publish it atomically.
static void module_ensure_export_names(Module* m) {
    if (__atomic_load_n(&m->export_names, __ATOMIC_ACQUIRE))
        return;
    mew4g_mutex_lock(&g_export_map_lock);
    if (!__atomic_load_n(&m->export_names, __ATOMIC_RELAXED)) {
        Mew4gSymMap* names = (Mew4gSymMap*)calloc(1, sizeof(*names));
        bool ok = names != nullptr;
        if (ok && m->export_count)
            ok = mew4g_sym_map_grow(names, m->export_count);
        for (u32 i = 0; ok && i < m->export_count; i++) {
            if (m->exports[i].name)
                ok = mew4g_sym_map_insert(names, m->exports[i].name, i);
        }
        if (ok) {
            __atomic_store_n(&m->export_names, names, __ATOMIC_RELEASE);
        } else if (names) {
            mew4g_sym_map_free(names);
            free(names);
        }
    }
    mew4g_mutex_unlock(&g_export_map_lock);
}

// Build the sorted ordinal table for `m` once (only when `m->has_ordinals`).
// Lookups use binary search over the compact sorted array.
static void module_ensure_ordinal_table(Module* m) {
    if (!m->has_ordinals || __atomic_load_n(&m->export_ordinals, __ATOMIC_ACQUIRE))
        return;
    mew4g_mutex_lock(&g_export_map_lock);
    if (m->has_ordinals && !__atomic_load_n(&m->export_ordinals, __ATOMIC_RELAXED)) {
        u32 n = 0;
        for (u32 i = 0; i < m->export_count; i++) {
            if (m->exports[i].ordinal)
                n++;
        }
        ModuleOrdinalTable* table = (ModuleOrdinalTable*)calloc(1, sizeof(*table));
        if (table) {
            if (n) {
                ModuleOrdinalEntry* entries =
                    (ModuleOrdinalEntry*)malloc((usize)n * sizeof(ModuleOrdinalEntry));
                if (entries) {
                    u32 w = 0;
                    for (u32 i = 0; i < m->export_count; i++) {
                        if (m->exports[i].ordinal) {
                            entries[w].ordinal = m->exports[i].ordinal;
                            entries[w].index = i;
                            w++;
                        }
                    }
                    qsort(entries, w, sizeof(ModuleOrdinalEntry), ordinal_entry_cmp);
                    // Deduplicate: Windows resolves a duplicated ordinal to the
                    // last matching export (highest index).
                    u32 out = 0;
                    for (u32 i = 0; i < w; i++) {
                        if (out && entries[out - 1].ordinal == entries[i].ordinal)
                            entries[out - 1].index = entries[i].index;
                        else
                            entries[out++] = entries[i];
                    }
                    table->entries = entries;
                    table->count = out;
                } else {
                    free(table);
                    table = nullptr;
                }
            }
            if (table)
                __atomic_store_n(&m->export_ordinals, table, __ATOMIC_RELEASE);
        }
    }
    mew4g_mutex_unlock(&g_export_map_lock);
}

// Drop the sorted ordinal table so the next ordinal lookup rebuilds it.
static void module_drop_ordinal_table(Module* m) {
    mew4g_mutex_lock(&g_export_map_lock);
    ModuleOrdinalTable* ords = m->export_ordinals;
    m->export_ordinals = nullptr;
    mew4g_mutex_unlock(&g_export_map_lock);
    if (ords) {
        free(ords->entries);
        free(ords);
    }
}

ModuleExport* module_find_export(Module* m, const char* name, u16 ordinal) {
    if (!m || !m->exports)
        return nullptr;
    // module_parse_exports publishes `exports` before `export_count`; do not
    // cache a hash built from that half-published table.
    if (!m->export_count)
        return nullptr;
    if (name) {
        module_ensure_export_names(m);
        Mew4gSymMap* names = __atomic_load_n(&m->export_names, __ATOMIC_ACQUIRE);
        u32 index;
        if (names && mew4g_sym_map_get(names, name, &index))
            return index < m->export_count ? &m->exports[index] : nullptr;
        if (names)
            return nullptr; // built and the name is absent
        // The hash could not be allocated; keep the old scan as a fallback
        // so an out-of-memory build still resolves exports.
        for (u32 i = 0; i < m->export_count; i++) {
            if (m->exports[i].name && strcmp(m->exports[i].name, name) == 0)
                return &m->exports[i];
        }
        return nullptr;
    }
    // Ordinal lookup only works for modules with a real ordinal table. The
    // generated manifests number exports sequentially, which is not a Windows
    // ordinal, so those entries are ignored until an init function installs
    // the authoritative table.
    if (ordinal == 0 || !m->has_ordinals)
        return nullptr;
    module_ensure_ordinal_table(m);
    ModuleOrdinalTable* ords = __atomic_load_n(&m->export_ordinals, __ATOMIC_ACQUIRE);
    if (ords) {
        u32 lo = 0, hi = ords->count;
        while (lo < hi) {
            u32 mid = lo + (hi - lo) / 2;
            u16 o = ords->entries[mid].ordinal;
            if (o == ordinal) {
                u32 index = ords->entries[mid].index;
                return index < m->export_count ? &m->exports[index] : nullptr;
            }
            if (o < ordinal)
                lo = mid + 1;
            else
                hi = mid;
        }
        return nullptr;
    }
    for (u32 i = m->export_count; i-- > 0;) {
        if (m->exports[i].ordinal == ordinal)
            return &m->exports[i];
    }
    return nullptr;
}

void* module_get_proc(Module* m, const char* name, u16 ordinal) {
    ModuleExport* e = module_find_export(m, name, ordinal);
    if (!e)
        return nullptr;
    return e->fn;
}

bool module_set_export_fn(Module* m, const char* name, void* fn) {
    if (!m || !name || !m->exports || !m->export_count)
        return false;
    module_ensure_export_names(m);
    Mew4gSymMap* names = __atomic_load_n(&m->export_names, __ATOMIC_ACQUIRE);
    if (names) {
        u32 index;
        if (mew4g_sym_map_get(names, name, &index) && index < m->export_count) {
            m->exports[index].fn = fn;
            return true;
        }
        return false;
    }
    for (u32 i = 0; i < m->export_count; i++) {
        if (m->exports[i].name && strcmp(m->exports[i].name, name) == 0) {
            m->exports[i].fn = fn;
            return true;
        }
    }
    return false;
}

void module_install_ordinals(Module* m, const ModuleOrdinal* table, u32 count) {
    if (!m || !m->exports)
        return;
    for (u32 i = 0; i < m->export_count; i++) {
        if (m->exports[i].name)
            m->exports[i].ordinal = 0;
    }
    u32 applied = 0;
    for (u32 i = 0; i < count; i++) {
        ModuleExport* e = module_find_export(m, table[i].name, 0);
        if (!e) {
            LOG_WARN("module: %s has no export '%s' for ordinal %u", m->name,
                     table[i].name, table[i].ordinal);
            continue;
        }
        e->ordinal = table[i].ordinal;
        applied++;
    }
    m->has_ordinals = true;
    module_drop_ordinal_table(m);
    LOG_DEBUG("module: %s ordinals: %u installed", m->name, applied);
}

void module_mark_ordinals(Module* m) {
    if (!m)
        return;
    m->has_ordinals = true;
    module_drop_ordinal_table(m);
}

bool module_add_export(Module* m, const char* name, void* fn) {
    if (!m || !name)
        return false;
    if (module_set_export_fn(m, name, fn))
        return true;
    if (!m->owns_exports) {
        u32 cap = m->export_count ? m->export_count * 2 : 16;
        if (cap <= m->export_count)
            cap = m->export_count + 1;
        ModuleExport* ne = (ModuleExport*)calloc(cap, sizeof(ModuleExport));
        if (!ne)
            return false;
        if (m->export_count)
            memcpy(ne, m->exports, (usize)m->export_count * sizeof(ModuleExport));
        m->exports = ne;
        m->export_cap = cap;
        m->owns_exports = true;
    } else if (m->export_count >= m->export_cap) {
        u32 cap = m->export_cap ? m->export_cap * 2 : 16;
        if (cap <= m->export_count)
            cap = m->export_count + 1;
        ModuleExport* ne =
            (ModuleExport*)realloc(m->exports, (usize)cap * sizeof(ModuleExport));
        if (!ne)
            return false;
        m->exports = ne;
        m->export_cap = cap;
    }
    u32 new_index = m->export_count++;
    ModuleExport* e = &m->exports[new_index];
    memset(e, 0, sizeof(*e));
    e->name = strdup(name);
    e->fn = fn;
    e->ordinal = 0;
    e->forwarder = nullptr;
    // Update the name hashtable incrementally so repeated init-time additions
    // stay O(1) instead of dropping and rebuilding the whole map each time.
    mew4g_mutex_lock(&g_export_map_lock);
    Mew4gSymMap* names = m->export_names;
    if (names && e->name) {
        if (!mew4g_sym_map_insert(names, e->name, new_index)) {
            m->export_names = nullptr;
            mew4g_sym_map_free(names);
            free(names);
        }
    }
    mew4g_mutex_unlock(&g_export_map_lock);
    return true;
}

void module_forward_api_sets(void) {
    Module* k32 = module_find("kernel32.dll");
    Module* kbase = module_find("kernelbase.dll");
    Module* ntdll = module_find("ntdll.dll");
    u32 forwarded = 0;
    mew4g_mutex_lock(&g_module_lock);
    for (u32 i = 0; i < g_module_count; i++) {
        Module* m = g_module_order[i];
        if (strncasecmp(m->name, "api-ms-win-", 11) != 0 || !m->exports)
            continue;
        for (u32 j = 0; j < m->export_count; j++) {
            ModuleExport* e = &m->exports[j];
            if (!e->name)
                continue;
            void* fn = k32 ? module_get_proc(k32, e->name, 0) : nullptr;
            if (!fn && kbase)
                fn = module_get_proc(kbase, e->name, 0);
            if (!fn && ntdll)
                fn = module_get_proc(ntdll, e->name, 0);
            if (fn) {
                e->fn = fn;
                forwarded++;
            }
        }
    }
    mew4g_mutex_unlock(&g_module_lock);
    LOG_DEBUG("module: forwarded %u API-set exports", forwarded);
}

u32 module_count(void) {
    return g_module_count;
}

Module* module_at(u32 index) {
    return index < g_module_count ? g_module_order[index] : nullptr;
}

static bool range_ok(u32 rva, u32 need, u32 image_size) {
    return rva < image_size && need <= image_size - rva;
}

bool module_parse_exports(Module* m, const u8* image, u32 image_size) {
    if (!m || !image)
        return true;
    // The PE header is still present at the image base.
    const DosHeader* dos = (const DosHeader*)image;
    if (dos->e_magic != kDosMagic)
        return false;
    const u32 nt = dos->e_lfanew;
    const OptionalHeader32* opt =
        (const OptionalHeader32*)(image + nt + 4 + sizeof(FileHeader));
    u32 flags = *(const u32*)(image + nt);
    if (flags != kNtSignature || opt->Magic != kPe32Magic)
        return false;

    if (opt->NumberOfRvaAndSizes <= kDirExport)
        return true;
    const DataDirectory& dd = opt->DataDir[kDirExport];
    if (!dd.VirtualAddress || dd.Size < sizeof(ExportDirectory))
        return true;
    if (!range_ok(dd.VirtualAddress, sizeof(ExportDirectory), image_size))
        return false;

    const ExportDirectory* ed = (const ExportDirectory*)(image + dd.VirtualAddress);
    if (ed->NumberOfFunctions > 65536 || ed->NumberOfNames > 65536)
        return false;
    if (ed->NumberOfFunctions == 0)
        return true;
    if (!range_ok(ed->AddressOfFunctions, ed->NumberOfFunctions * 4, image_size))
        return false;
    if (ed->NumberOfNames &&
        (!range_ok(ed->AddressOfNames, ed->NumberOfNames * 4, image_size) ||
         !range_ok(ed->AddressOfNameOrdinals, ed->NumberOfNames * 2, image_size)))
        return false;

    const u32* funcs = (const u32*)(image + ed->AddressOfFunctions);
    const u32* names = ed->NumberOfNames ? (const u32*)(image + ed->AddressOfNames) : nullptr;
    const u16* ords =
        ed->NumberOfNames ? (const u16*)(image + ed->AddressOfNameOrdinals) : nullptr;

    u32 max_exports = ed->NumberOfFunctions + ed->NumberOfNames;
    ModuleExport* exports = (ModuleExport*)calloc(max_exports, sizeof(ModuleExport));
    if (!exports)
        return false;

    u32 export_end = dd.Size <= image_size - dd.VirtualAddress
                         ? dd.VirtualAddress + dd.Size
                         : image_size;
    for (u32 i = 0; i < ed->NumberOfFunctions; i++) {
        u32 rva = funcs[i];
        if (rva == 0)
            continue;
        exports[i].ordinal = (u16)(ed->Base + i);
        if (rva >= dd.VirtualAddress && rva < export_end && rva < image_size) {
            const char* fwd = (const char*)(image + rva);
            usize max = image_size - rva;
            usize len = strnlen(fwd, max);
            if (len < max) {
                exports[i].forwarder = strdup(fwd);
                exports[i].fn = nullptr;
                continue;
            }
        }
        if (rva < image_size)
            exports[i].fn = (void*)(uptr)(m->base + rva);
    }

    u32 count = ed->NumberOfFunctions;
    for (u32 i = 0; i < ed->NumberOfNames; i++) {
        u16 oi = ords[i];
        if (oi >= ed->NumberOfFunctions)
            continue;
        u32 nrva = names[i];
        if (nrva >= image_size)
            continue;
        const char* nm = (const char*)(image + nrva);
        usize max = image_size - nrva;
        usize len = strnlen(nm, max);
        if (len >= max)
            continue;
        if (!exports[oi].name) {
            exports[oi].name = strdup(nm);
        } else {
            ModuleExport& alias = exports[count++];
            alias.name = strdup(nm);
            alias.ordinal = exports[oi].ordinal;
            alias.fn = exports[oi].fn;
            alias.forwarder = exports[oi].forwarder ? strdup(exports[oi].forwarder) : nullptr;
        }
    }

    m->exports = exports;
    m->export_count = count;
    m->export_cap = max_exports;
    m->ordinal_base = (u16)ed->Base;
    m->owns_exports = true;
    m->has_ordinals = true;

    u32 named = 0;
    for (u32 i = 0; i < count; i++)
        named += exports[i].name != nullptr;
    LOG_DEBUG("module: %s exports %u functions, %u named, base ordinal %u", m->name,
              ed->NumberOfFunctions, named, ed->Base);
    return true;
}
