#include "loader/asi_loader.h"

#include "config.h"
#include "core/fp_state.h"
#include "core/log.h"
#include "module/module.h"
#include "pe/loader.h"
#include "vfs/vfs.h"

#include <dirent.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#if MEW4G_ASI_LOADER

// Plugin folders below each scan root, in the order Ultimate-ASI-Loader uses.
static const char* const kPluginFolders[] = {"", "scripts", "plugins", "update"};
static constexpr u32 kPluginFolderCount =
    sizeof(kPluginFolders) / sizeof(kPluginFolders[0]);

static constexpr u32 kMaxPluginNames = 128;
static constexpr u32 kMaxLoadedPlugins = 128;

enum AsiState : i32 {
    kAsiIdle = 0,
    kAsiLoading = 1,
    kAsiDone = 2,
};

static char g_roots[2][PATH_MAX];
static i32 g_root_count;
// Idle until the first trigger, then Loading, then Done. The thread that claims
// Idle runs the scan; other threads see Loading/Done and leave it to them.
static i32 g_state = kAsiIdle;
// "*" or "exe" in the trigger list loads at process start instead of waiting
// for a proxy DLL.
static bool g_wildcard;
// Defer static-import triggers until loader_load_exe() finishes resolving the
// executable's IAT, delay imports, and static DLL dependencies.
static bool g_process_ready;
static bool g_pending_trigger;
static char g_seen_paths[kMaxLoadedPlugins][PATH_MAX];
static u32 g_seen_count;
static Module* g_loaded_modules[kMaxLoadedPlugins];
static u32 g_loaded_count;

static bool path_is_dir(const char* path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static bool name_is_asi(const char* name) {
    usize n = strlen(name);
    return n > 4 && strcasecmp(name + n - 4, ".asi") == 0;
}

static bool path_join(const char* dir, const char* name, char* out, usize cap) {
    int n = snprintf(out, cap, "%s/%s", dir, name);
    return n > 0 && (usize)n < cap;
}

// Resolve a direct child directory case-insensitively so Windows mod layouts
// like Scripts/ or Plugins/ are found on case-sensitive Linux filesystems.
static bool find_subdir_ci(const char* root, const char* name, char* out,
                           usize cap) {
    if (!name || !*name) {
        int n = snprintf(out, cap, "%s", root);
        return n > 0 && (usize)n < cap && path_is_dir(out);
    }
    if (path_join(root, name, out, cap) && path_is_dir(out))
        return true;
    DIR* d = opendir(root);
    if (!d)
        return false;
    bool found = false;
    struct dirent* ent;
    while ((ent = readdir(d)) != nullptr) {
        if (strcasecmp(ent->d_name, name) != 0)
            continue;
        if (path_join(root, ent->d_name, out, cap) && path_is_dir(out)) {
            found = true;
            break;
        }
    }
    closedir(d);
    return found;
}

static void path_parent(const char* path, char* out, usize cap) {
    const char* slash = strrchr(path, '/');
    if (!slash) {
        snprintf(out, cap, ".");
        return;
    }
    usize n = (usize)(slash - path);
    if (n == 0)
        n = 1;
    if (n >= cap)
        n = cap - 1;
    memcpy(out, path, n);
    out[n] = 0;
}

struct Plugins {
    char names[kMaxPluginNames][256];
    u32 count;
};

static void plugins_add(Plugins* list, const char* name) {
    if (list->count >= kMaxPluginNames) {
        LOG_WARN("asi: plugin directory limit (%u) reached; skipping %s",
                 kMaxPluginNames, name);
        return;
    }
    snprintf(list->names[list->count], sizeof(list->names[0]), "%s", name);
    list->count++;
}

static int plugin_name_cmp(const void* a, const void* b) {
    return strcasecmp((const char*)a, (const char*)b);
}

// Collect the .asi files and (optionally) subdirectories of `dir`. A missing or
// unreadable directory leaves both lists empty.
static void collect_dir(const char* dir, Plugins* files, Plugins* subdirs) {
    DIR* d = opendir(dir);
    if (!d)
        return;
    char* full = (char*)malloc(PATH_MAX);
    if (!full) {
        closedir(d);
        return;
    }
    struct dirent* ent;
    while ((ent = readdir(d)) != nullptr) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0)
            continue;
        if (!path_join(dir, ent->d_name, full, PATH_MAX))
            continue;
        if (path_is_dir(full)) {
            if (subdirs)
                plugins_add(subdirs, ent->d_name);
        } else if (name_is_asi(ent->d_name)) {
            plugins_add(files, ent->d_name);
        }
    }
    free(full);
    closedir(d);
}

static bool plugin_already_seen(const char* host_path) {
    char real[PATH_MAX];
    const char* key = realpath(host_path, real) ? real : host_path;
    for (u32 i = 0; i < g_seen_count; ++i)
        if (strcmp(g_seen_paths[i], key) == 0)
            return true;
    return false;
}

static void plugin_mark_seen(const char* host_path) {
    if (g_seen_count >= kMaxLoadedPlugins) {
        LOG_WARN("asi: seen plugin table full (%u entries)", kMaxLoadedPlugins);
        return;
    }
    char real[PATH_MAX];
    const char* key = realpath(host_path, real) ? real : host_path;
    snprintf(g_seen_paths[g_seen_count], sizeof(g_seen_paths[0]), "%s", key);
    g_seen_count++;
}

static bool module_already_initialized(Module* m) {
    for (u32 i = 0; i < g_loaded_count; ++i)
        if (g_loaded_modules[i] == m)
            return true;
    return false;
}

static void module_mark_initialized(Module* m) {
    if (g_loaded_count >= kMaxLoadedPlugins) {
        LOG_WARN("asi: loaded plugin table full (%u entries)", kMaxLoadedPlugins);
        return;
    }
    g_loaded_modules[g_loaded_count++] = m;
}

// Load one plugin the way Ultimate-ASI-Loader does: with the current directory
// set to the plugin's folder, then call its InitializeASI export if present.
static void load_plugin(const char* host_path) {
    if (plugin_already_seen(host_path))
        return;
    plugin_mark_seen(host_path);

    char guest_path[1024];
    const char* load_name = host_path;
    if (vfs_guest_path(host_path, guest_path, sizeof(guest_path)))
        load_name = guest_path;
    LOG_INFO("asi: loading %s", load_name);

    char prev_cwd[1024];
    snprintf(prev_cwd, sizeof(prev_cwd), "%s", vfs_cwd());
    char parent[PATH_MAX];
    path_parent(host_path, parent, sizeof(parent));
    char parent_guest[1024];
    bool cwd_changed = vfs_guest_path(parent, parent_guest, sizeof(parent_guest)) &&
                       vfs_set_cwd(parent_guest);

    Module* m = loader_load_library(load_name);
    if (!m) {
        if (cwd_changed)
            vfs_set_cwd(prev_cwd);
        LOG_WARN("asi: %s failed to load", load_name);
        return;
    }

    if (module_already_initialized(m)) {
        if (cwd_changed)
            vfs_set_cwd(prev_cwd);
        LOG_WARN("asi: %s resolved to already-loaded module %s; skipping duplicate InitializeASI",
                 load_name, m->name);
        return;
    }
    module_mark_initialized(m);

    // InitializeASI runs after the plugin's DllMain, still in its folder.
    if (void* fn = module_get_proc(m, "InitializeASI", 0)) {
        typedef void(MEW4GCDECL *InitializeAsiFn)(void);
        LOG_DEBUG("asi: %s InitializeASI", m->name);
        GuestCallFp fp;
        ((InitializeAsiFn)(uptr)fn)();
    }
    if (cwd_changed)
        vfs_set_cwd(prev_cwd);
}

// Load a folder's plugins, then those of each direct subfolder (the one-level
// recursion of LoadRecursively=1), each in alphabetical order.
static void load_folder(const char* dir, bool recurse) {
    Plugins* files = (Plugins*)calloc(1, sizeof(Plugins));
    Plugins* subdirs = recurse ? (Plugins*)calloc(1, sizeof(Plugins)) : nullptr;
    if (!files || (recurse && !subdirs)) {
        free(files);
        free(subdirs);
        return;
    }
    collect_dir(dir, files, subdirs);
    qsort(files->names, files->count, sizeof(files->names[0]), plugin_name_cmp);
    if (subdirs)
        qsort(subdirs->names, subdirs->count, sizeof(subdirs->names[0]),
              plugin_name_cmp);

    char* full = (char*)malloc(PATH_MAX);
    if (!full) {
        free(files);
        free(subdirs);
        return;
    }

    for (u32 i = 0; i < files->count; ++i) {
        if (path_join(dir, files->names[i], full, PATH_MAX))
            load_plugin(full);
    }
    free(files);

    if (subdirs) {
        char* sub = (char*)malloc(PATH_MAX);
        Plugins* sub_files = (Plugins*)malloc(sizeof(Plugins));
        if (sub && sub_files) {
            for (u32 i = 0; i < subdirs->count; ++i) {
                if (!path_join(dir, subdirs->names[i], sub, PATH_MAX))
                    continue;
                sub_files->count = 0;
                collect_dir(sub, sub_files, nullptr);
                qsort(sub_files->names, sub_files->count,
                      sizeof(sub_files->names[0]), plugin_name_cmp);
                for (u32 j = 0; j < sub_files->count; ++j) {
                    if (path_join(sub, sub_files->names[j], full, PATH_MAX))
                        load_plugin(full);
                }
            }
        }
        free(sub_files);
        free(sub);
        free(subdirs);
    }

    free(full);
}

static void load_all(void) {
    if (!__sync_bool_compare_and_swap(&g_state, (i32)kAsiIdle, (i32)kAsiLoading))
        return;
    LOG_INFO("asi: loading plugins (trigger \"%s\")", MEW4G_ASI_TRIGGER_DLLS);
    char* dir = (char*)malloc(PATH_MAX);
    if (dir) {
        for (i32 r = 0; r < g_root_count; ++r) {
            for (u32 f = 0; f < kPluginFolderCount; ++f) {
                if (!find_subdir_ci(g_roots[r], kPluginFolders[f], dir, PATH_MAX))
                    continue;
                // Do not recurse from the root itself: that would scan every
                // unrelated game subdirectory and overlap scripts/plugins/update.
                bool recurse = kPluginFolders[f][0] != '\0';
                load_folder(dir, recurse);
            }
        }
        free(dir);
    }
    if (g_loaded_count)
        LOG_INFO("asi: %u plugin(s) loaded", g_loaded_count);
    __atomic_store_n(&g_state, (i32)kAsiDone, __ATOMIC_RELEASE);
}

static bool is_wildcard_entry(const char* start, usize len) {
    return (len == 1 && start[0] == '*') ||
           (len == 3 && strncasecmp(start, "exe", 3) == 0);
}

static bool trigger_matches(const char* module_name) {
    char norm[128];
    module_normalize_name(module_name, norm, sizeof(norm));
    const char* p = MEW4G_ASI_TRIGGER_DLLS;
    while (*p) {
        while (*p == ',' || *p == ';' || *p == ' ' || *p == '\t')
            p++;
        const char* start = p;
        while (*p && *p != ',' && *p != ';' && *p != ' ' && *p != '\t')
            p++;
        usize len = (usize)(p - start);
        if (!len || is_wildcard_entry(start, len))
            continue;
        char entry[128];
        if (len >= sizeof(entry))
            continue;
        memcpy(entry, start, len);
        entry[len] = 0;
        char want[128];
        module_normalize_name(entry, want, sizeof(want));
        if (strcasecmp(want, norm) == 0)
            return true;
    }
    return false;
}

void asi_loader_init(const char* game_dir, const char* exe_dir) {
    g_root_count = 0;
    g_state = kAsiIdle;
    g_process_ready = false;
    g_pending_trigger = false;
    g_seen_count = 0;
    g_loaded_count = 0;

    const char* candidates[2] = {game_dir, exe_dir};
    for (u32 i = 0; i < 2; ++i) {
        const char* dir = candidates[i];
        if (!dir || !*dir || g_root_count >= 2)
            continue;
        char real[PATH_MAX];
        const char* root = realpath(dir, real) ? real : dir;
        bool duplicate = false;
        for (i32 r = 0; r < g_root_count; ++r)
            if (strcmp(g_roots[r], root) == 0)
                duplicate = true;
        if (duplicate)
            continue;
        snprintf(g_roots[g_root_count], sizeof(g_roots[0]), "%s", root);
        g_root_count++;
    }

    g_wildcard = false;
    const char* p = MEW4G_ASI_TRIGGER_DLLS;
    while (*p) {
        while (*p == ',' || *p == ';' || *p == ' ' || *p == '\t')
            p++;
        const char* start = p;
        while (*p && *p != ',' && *p != ';' && *p != ' ' && *p != '\t')
            p++;
        usize len = (usize)(p - start);
        if (is_wildcard_entry(start, len))
            g_wildcard = true;
    }
}

void asi_loader_notify_loaded(const char* module_name) {
    if (!module_name || !*module_name)
        return;
    if (__atomic_load_n(&g_state, __ATOMIC_ACQUIRE) != (i32)kAsiIdle)
        return;
    if (g_wildcard)
        return;
    if (!trigger_matches(module_name))
        return;
    if (!__atomic_load_n(&g_process_ready, __ATOMIC_ACQUIRE)) {
        if (!__atomic_exchange_n(&g_pending_trigger, true, __ATOMIC_ACQ_REL))
            LOG_INFO("asi: trigger DLL %s loaded (deferring until process image is ready)",
                     module_name);
        return;
    }
    LOG_INFO("asi: trigger DLL %s loaded", module_name);
    load_all();
}

void asi_loader_process_ready(void) {
    __atomic_store_n(&g_process_ready, true, __ATOMIC_RELEASE);
    if (__atomic_load_n(&g_state, __ATOMIC_ACQUIRE) != (i32)kAsiIdle)
        return;
    if (!g_wildcard && !__atomic_load_n(&g_pending_trigger, __ATOMIC_ACQUIRE))
        return;
    load_all();
}

#else

void asi_loader_init(const char* game_dir, const char* exe_dir) {
    (void)game_dir;
    (void)exe_dir;
}

void asi_loader_notify_loaded(const char* module_name) {
    (void)module_name;
}

void asi_loader_process_ready(void) {}

#endif
