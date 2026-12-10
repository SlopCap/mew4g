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
static char g_loaded_paths[kMaxLoadedPlugins][PATH_MAX];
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
    if (list->count >= kMaxPluginNames)
        return;
    snprintf(list->names[list->count], sizeof(list->names[0]), "%s", name);
    list->count++;
}

static int plugin_name_cmp(const void* a, const void* b) {
    return strcasecmp((const char*)a, (const char*)b);
}

// Collect the .asi files and the subdirectories of `dir`. A missing or
// unreadable directory leaves both lists empty.
static void collect_dir(const char* dir, Plugins* files, Plugins* subdirs) {
    DIR* d = opendir(dir);
    if (!d)
        return;
    struct dirent* ent;
    while ((ent = readdir(d)) != nullptr) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0)
            continue;
        char full[PATH_MAX];
        if (!path_join(dir, ent->d_name, full, sizeof(full)))
            continue;
        if (path_is_dir(full))
            plugins_add(subdirs, ent->d_name);
        else if (name_is_asi(ent->d_name))
            plugins_add(files, ent->d_name);
    }
    closedir(d);
}

static bool plugin_already_loaded(const char* host_path) {
    char real[PATH_MAX];
    const char* key = realpath(host_path, real) ? real : host_path;
    for (u32 i = 0; i < g_loaded_count; ++i)
        if (strcmp(g_loaded_paths[i], key) == 0)
            return true;
    return false;
}

static void plugin_mark_loaded(const char* host_path) {
    if (g_loaded_count >= kMaxLoadedPlugins)
        return;
    char real[PATH_MAX];
    const char* key = realpath(host_path, real) ? real : host_path;
    snprintf(g_loaded_paths[g_loaded_count], sizeof(g_loaded_paths[0]), "%s", key);
    g_loaded_count++;
}

// Load one plugin the way Ultimate-ASI-Loader does: with the current directory
// set to the plugin's folder, then call its InitializeASI export if present.
static void load_plugin(const char* host_path) {
    if (plugin_already_loaded(host_path))
        return;
    plugin_mark_loaded(host_path);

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
    Plugins files = {};
    Plugins subdirs = {};
    collect_dir(dir, &files, &subdirs);
    qsort(files.names, files.count, sizeof(files.names[0]), plugin_name_cmp);
    qsort(subdirs.names, subdirs.count, sizeof(subdirs.names[0]), plugin_name_cmp);

    if (recurse) {
        for (u32 i = 0; i < subdirs.count; ++i) {
            char sub[PATH_MAX];
            if (!path_join(dir, subdirs.names[i], sub, sizeof(sub)))
                continue;
            Plugins sub_files = {};
            Plugins ignored = {};
            collect_dir(sub, &sub_files, &ignored);
            qsort(sub_files.names, sub_files.count, sizeof(sub_files.names[0]),
                  plugin_name_cmp);
            for (u32 j = 0; j < sub_files.count; ++j) {
                char full[PATH_MAX];
                if (path_join(sub, sub_files.names[j], full, sizeof(full)))
                    load_plugin(full);
            }
        }
    }

    for (u32 i = 0; i < files.count; ++i) {
        char full[PATH_MAX];
        if (path_join(dir, files.names[i], full, sizeof(full)))
            load_plugin(full);
    }
}

static void load_all(void) {
    if (!__sync_bool_compare_and_swap(&g_state, (i32)kAsiIdle, (i32)kAsiLoading))
        return;
    LOG_INFO("asi: loading plugins (trigger \"%s\")", MEW4G_ASI_TRIGGER_DLLS);
    for (i32 r = 0; r < g_root_count; ++r) {
        for (u32 f = 0; f < kPluginFolderCount; ++f) {
            char dir[PATH_MAX];
            if (!path_join(g_roots[r], kPluginFolders[f], dir, sizeof(dir)))
                continue;
            if (path_is_dir(dir))
                load_folder(dir, true);
        }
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
    LOG_INFO("asi: trigger DLL %s loaded", module_name);
    load_all();
}

void asi_loader_process_ready(void) {
    if (__atomic_load_n(&g_state, __ATOMIC_ACQUIRE) != (i32)kAsiIdle)
        return;
    if (!g_wildcard)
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
