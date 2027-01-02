#include "pe/pe_path.h"
#include "core/log.h"

#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

static bool ends_with_ci(const char* value, const char* suffix) {
    usize vn = strlen(value);
    usize sn = strlen(suffix);
    return vn >= sn && strcasecmp(value + vn - sn, suffix) == 0;
}

static bool is_pe_name(const char* name) {
    const char* base = name;
    for (const char* p = name; *p; p++) {
        if (*p == '/' || *p == '\\')
            base = p + 1;
    }
    return ends_with_ci(base, ".dll") || ends_with_ci(base, ".exe");
}

static bool is_regular_file(const char* path) {
    struct stat st;
    return path && stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

static bool path_exists(const char* path) {
    struct stat st;
    return path && stat(path, &st) == 0;
}

// Resolve a relative path below root case-insensitively, like Windows does.
static bool find_under_case_insensitive(const char* root, const char* rel,
                                        char* out, usize out_cap) {
    if (!root || !*root || !rel || !*rel || !out || !out_cap)
        return false;
    char cur[PATH_MAX];
    usize root_len = strlen(root);
    if (root_len + 1 >= sizeof(cur))
        return false;
    memcpy(cur, root, root_len + 1);
    while (root_len > 1 && cur[root_len - 1] == '/')
        cur[--root_len] = 0;

    char comp[1024];
    const char* p = rel;
    while (*p) {
        while (*p == '/' || *p == '\\')
            p++;
        if (!*p)
            break;
        const char* end = p;
        while (*end && *end != '/' && *end != '\\')
            end++;
        usize len = (usize)(end - p);
        if (len >= sizeof(comp))
            return false;
        memcpy(comp, p, len);
        comp[len] = 0;
        if (strcmp(comp, ".") == 0) {
            p = end;
            continue;
        }
        if (strcmp(comp, "..") == 0)
            return false;

        usize cur_len = strlen(cur);
        if (cur_len + 1 + len >= sizeof(cur))
            return false;
        memcpy(cur + cur_len, "/", 1);
        memcpy(cur + cur_len + 1, comp, len + 1);

        if (!path_exists(cur)) {
            // Scan the parent directory for a case-insensitive match.
            char parent[PATH_MAX];
            if (cur_len >= sizeof(parent))
                return false;
            memcpy(parent, cur, cur_len);
            parent[cur_len] = 0;
            DIR* d = opendir(parent);
            bool found = false;
            if (d) {
                struct dirent* ent;
                while ((ent = readdir(d)) != nullptr) {
                    if (strcasecmp(ent->d_name, comp) != 0)
                        continue;
                    usize dn = strlen(ent->d_name);
                    if (cur_len + 1 + dn >= sizeof(cur)) {
                        closedir(d);
                        return false;
                    }
                    memcpy(cur + cur_len + 1, ent->d_name, dn + 1);
                    found = true;
                    break;
                }
                closedir(d);
            }
            if (!found)
                return false;
        }
        p = end;
    }
    if (!is_regular_file(cur))
        return false;
    usize n = strlen(cur);
    if (n >= out_cap)
        return false;
    memcpy(out, cur, n + 1);
    return true;
}

bool pe_path_lookup(const char* name, char* host_out, usize host_cap) {
    if (!name || !*name || !host_out || !host_cap || !is_pe_name(name))
        return false;

    const char* env = getenv("MEW4G_PE_PATH");
    if (!env || !*env)
        return false;
    char root[PATH_MAX];
    if (!realpath(env, root)) {
        // Keep working with relative paths too, as long as the stat below
        // finds the directory.
        usize n = strlen(env);
        if (n >= sizeof(root))
            return false;
        memcpy(root, env, n + 1);
    }
    struct stat st;
    if (stat(root, &st) != 0 || !S_ISDIR(st.st_mode))
        return false;

    char normalized[1024];
    usize nn = strlen(name);
    if (nn >= sizeof(normalized))
        return false;
    for (usize i = 0; i <= nn; i++)
        normalized[i] = name[i] == '\\' ? '/' : name[i];

    // Strip a Windows drive or rooted prefix while keeping the path for the
    // basename fallback. Relative names are also tried verbatim below the PE
    // directory, so structured PE trees (Binaries/game.exe) work.
    const char* rel = normalized;
    bool rooted = false;
    if (rel[0] && rel[1] == ':') {
        rel += 2;
        rooted = true;
    }
    while (*rel == '/') {
        rel++;
        rooted = true;
    }

    const char* base = normalized;
    for (const char* p = normalized; *p; p++) {
        if (*p == '/')
            base = p + 1;
    }

    if (!rooted && *rel) {
        if (find_under_case_insensitive(root, rel, host_out, host_cap)) {
            LOG_DEBUG("pe_path: %s -> %s", name, host_out);
            return true;
        }
        // A flat PE directory can satisfy a relative path by matching its
        // basename.
        if (strcmp(base, rel) != 0 &&
            find_under_case_insensitive(root, base, host_out, host_cap)) {
            LOG_DEBUG("pe_path: %s -> %s", name, host_out);
            return true;
        }
        return false;
    }

    // Absolute Windows/Unix paths (including C:\gamedir\Binaries\foo.dll and
    // C:\windows\system32\foo.dll) are tried at every path suffix, ending
    // with the basename, so both structured PE directories and flat ones work.
    const char* suffix = rel;
    while (*suffix) {
        if (find_under_case_insensitive(root, suffix, host_out, host_cap)) {
            LOG_DEBUG("pe_path: %s -> %s", name, host_out);
            return true;
        }
        const char* slash = strchr(suffix, '/');
        if (!slash)
            break;
        suffix = slash + 1;
        while (*suffix == '/')
            suffix++;
    }
    return false;
}
