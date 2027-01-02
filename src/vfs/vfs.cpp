#include "vfs/vfs.h"
#include "core/log.h"
#include "core/unicode.h"
#include "core/sync.h"

#include <sys/stat.h>
#include <dirent.h>
#include <ctype.h>
#include <errno.h>
#include <strings.h>

struct Mount {
    char win[16];     // "C:" or "C:\\gamedir"
    char host[512];
    bool writable;
    bool host_canonical;
};

// Host trees that live outside the mount points but must be reported as if
// they were inside one (MEW4G_PE_PATH).
struct GuestAlias {
    char host[512];
    char win[256];
};

static Mount g_mounts[8];
static u32 g_mount_count = 0;
static GuestAlias g_aliases[4];
static u32 g_alias_count = 0;
static char g_prefix[512] = "";
static char g_cwd[512] = "C:\\";
static mew4g_mutex_t g_cwd_lock = MEW4G_MUTEX_INITIALIZER;

static void append_path(char* out, usize cap, const char* part) {
    usize n = strlen(out);
    if (n && out[n - 1] != '/') {
        if (n + 1 < cap) {
            out[n++] = '/';
            out[n] = 0;
        }
    }
    usize pn = strlen(part);
    if (n + pn >= cap)
        pn = cap > n ? cap - n - 1 : 0;
    memcpy(out + n, part, pn);
    out[n + pn] = 0;
}

static bool path_exists(const char* p) {
    struct stat st;
    return stat(p, &st) == 0;
}

static bool case_insensitive_walk(const char* base_dir, const char* rel_path,
                                  char* out, usize out_cap) {
    if (!rel_path || !out || out_cap == 0)
        return false;
    char norm[1024];
    usize n = strlen(rel_path);
    if (n >= sizeof(norm))
        return false;
    memcpy(norm, rel_path, n + 1);

    out[0] = 0;
    char build[1024];
    build[0] = 0;

    char* p = norm;
    bool is_abs = false;
    if (base_dir && base_dir[0]) {
        usize base_len = strlen(base_dir);
        if (base_len >= sizeof(build))
            return false;
        memcpy(build, base_dir, base_len + 1);
        is_abs = (build[0] == '/');
    } else if (*p == '/') {
        is_abs = true;
        build[0] = '/';
        build[1] = 0;
        p++;
    }

    while (*p) {
        while (*p == '/')
            p++;
        if (!*p)
            break;
        char* slash = strchr(p, '/');
        usize comp_len = slash ? (usize)(slash - p) : strlen(p);
        char comp[256];
        if (comp_len >= sizeof(comp))
            return false;
        memcpy(comp, p, comp_len);
        comp[comp_len] = 0;

        char candidate[1024];
        usize bn = strlen(build);
        if (bn >= sizeof(candidate) - comp_len - 2)
            return false;
        memcpy(candidate, build, bn);
        usize cn = bn;
        if (cn > 0 && candidate[cn - 1] != '/') {
            candidate[cn++] = '/';
        }
        memcpy(candidate + cn, comp, comp_len);
        candidate[cn + comp_len] = 0;

        if (path_exists(candidate)) {
            memcpy(build, candidate, cn + comp_len + 1);
        } else {
            // Scan the parent for a case-insensitive match.
            char parent[1024];
            memcpy(parent, build, bn);
            parent[bn] = 0;
            if (bn == 0)
                strcpy(parent, is_abs ? "/" : ".");
            DIR* d = opendir(parent);
            bool found = false;
            if (d) {
                struct dirent* de;
                while ((de = readdir(d)) != nullptr) {
                    if (unicode::utf8_iequals(de->d_name, comp)) {
                        memcpy(build, candidate, cn);
                        usize dnl = strlen(de->d_name);
                        if (cn + dnl >= sizeof(build)) {
                            closedir(d);
                            return false;
                        }
                        memcpy(build + cn, de->d_name, dnl + 1);
                        found = true;
                        break;
                    }
                }
                closedir(d);
            }
            if (!found) {
                // Keep the requested spelling; callers may be creating it.
                memcpy(build, candidate, cn + comp_len + 1);
            }
        }
        p += comp_len;
    }
    if (build[0] == 0)
        strcpy(build, is_abs ? "/" : ".");
    usize bl = strlen(build);
    if (bl >= out_cap)
        return false;
    memcpy(out, build, bl + 1);
    return true;
}

bool vfs_case_insensitive_lookup(const char* host_path, char* out, usize out_cap) {
    return case_insensitive_walk(nullptr, host_path, out, out_cap);
}

static const Mount* find_mount(const char* win, const char** rest) {
    const Mount* best = nullptr;
    usize best_len = 0;
    for (u32 i = 0; i < g_mount_count; i++) {
        usize l = strlen(g_mounts[i].win);
        if (strncasecmp(win, g_mounts[i].win, l) == 0 &&
            (win[l] == 0 || win[l] == '\\' || win[l] == '/')) {
            if (l > best_len) {
                best = &g_mounts[i];
                best_len = l;
            }
        }
    }
    if (best)
        *rest = win + best_len;
    return best;
}

bool vfs_resolve(const char* win_path, char* host_path, usize host_cap, bool for_write) {
    if (!win_path || !win_path[0] || !host_path || host_cap == 0)
        return false;
    char norm[1024];
    usize n = strlen(win_path);
    if (n + 1 >= sizeof(norm))
        return false;
    // Convert separators and handle Win32 extended/device/UNC prefixes.
    bool verbatim = false;
    const char* src = win_path;
    if (!strncmp(src, "\\\\?\\", 4)) {
        verbatim = true;
        src += 4;
        if (strncasecmp(src, "UNC\\", 4) == 0)
            return false;
    } else if (!strncmp(src, "\\\\.\\", 4) || !strncmp(src, "//./", 4)) {
        return false;
    } else if ((src[0] == '\\' && src[1] == '\\') || (src[0] == '/' && src[1] == '/')) {
        return false;
    }
    n = strlen(src);
    if (n == 0 || n + 1 >= sizeof(norm))
        return false;
    for (usize i = 0; i <= n; i++)
        norm[i] = (src[i] == '\\') ? '/' : src[i];

    // A drive designator without a separator is relative to that drive's
    // current directory, not to its root. The VFS currently mounts only C:.
    if (isalpha((unsigned char)norm[0]) && norm[1] == ':' && norm[2] != '/') {
        if (verbatim)
            return false;
        char cwd[512];
        mew4g_mutex_lock(&g_cwd_lock);
        memcpy(cwd, g_cwd, sizeof(cwd));
        mew4g_mutex_unlock(&g_cwd_lock);
        if (tolower((unsigned char)norm[0]) != tolower((unsigned char)cwd[0]))
            return false;
        char full[1024];
        int len = snprintf(full, sizeof(full), "%s\\%s", cwd, norm + 2);
        if (len < 0 || (usize)len >= sizeof(full)) return false;
        return vfs_resolve(full, host_path, host_cap, for_write);
    }

    // Canonicalize guest components before choosing the longest mount. This
    // keeps .. at the Windows drive root and lets C:/gamedir/.. resolve to C:.
    if (!verbatim && isalpha((unsigned char)norm[0]) && norm[1] == ':') {
        char clean[1024] = {};
        clean[0] = norm[0]; clean[1] = ':';
        usize used = 2;
        const char* part = norm + 2;
        while (*part) {
            while (*part == '/') ++part;
            if (!*part) break;
            const char* end = part;
            while (*end && *end != '/') ++end;
            usize len = (usize)(end - part);
            if (len == 1 && part[0] == '.') {
                // nothing
            } else if (len == 2 && part[0] == '.' && part[1] == '.') {
                while (used > 2 && clean[used - 1] != '/') --used;
                if (used > 2) --used;
                clean[used] = 0;
            } else {
                while (len > 0 && (part[len - 1] == ' ' || part[len - 1] == '.'))
                    len--;
                if (len == 0)
                    return false;
                if (used + 1 + len >= sizeof(clean)) return false;
                clean[used++] = '/';
                memcpy(clean + used, part, len);
                used += len; clean[used] = 0;
            }
            part = end;
        }
        memcpy(norm, clean, used + 1);
    }

    const Mount* m = nullptr;
    const char* rest = nullptr;
    if (isalpha((unsigned char)norm[0]) && norm[1] == ':') {
        m = find_mount(norm, &rest);
        if (!m) {
            LOG_DEBUG("vfs: no mount for %s", win_path);
            return false;
        }
    } else {
        // Relative or rooted path: use drive C and the guest cwd for relative.
        if (norm[0] == '/') {
            char full[1024];
            if (strlen(norm) + 3 > sizeof(full)) return false;
            snprintf(full, sizeof(full), "C:%s", norm);
            return vfs_resolve(full, host_path, host_cap, for_write);
        } else {
            char cwd[512];
            mew4g_mutex_lock(&g_cwd_lock);
            memcpy(cwd, g_cwd, sizeof(cwd));
            mew4g_mutex_unlock(&g_cwd_lock);
            char full[1024];
            usize cn = strlen(cwd);
            if (cn >= sizeof(full))
                return false;
            memcpy(full, cwd, cn);
            if (cn && full[cn - 1] != '\\')
                full[cn++] = '\\';
            usize rn = strlen(norm);
            if (cn + rn >= sizeof(full))
                return false;
            memcpy(full + cn, norm, rn + 1);
            return vfs_resolve(full, host_path, host_cap, for_write);
        }
    }

    if (for_write && !m->writable)
        return false;

    while (*rest == '\\' || *rest == '/')
        rest++;
    if (m->host_canonical) {
        if (!case_insensitive_walk(m->host, rest, host_path, host_cap)) {
            LOG_DEBUG("vfs: cannot resolve %s", win_path);
            return false;
        }
    } else {
        char host[1024];
        usize hn = strlen(m->host);
        if (hn >= sizeof(host))
            return false;
        memcpy(host, m->host, hn);
        host[hn] = 0;
        if (*rest) {
            if (hn + 1 + strlen(rest) >= sizeof(host))
                return false;
            append_path(host, sizeof(host), rest);
        }
        if (!vfs_case_insensitive_lookup(host, host_path, host_cap)) {
            LOG_DEBUG("vfs: cannot resolve %s", win_path);
            return false;
        }
    }
    // Resolve symlinks in the existing part of the path and reject those that
    // leave the mount, including a symlink immediately above a new file.
    char* root_alloc = m->host_canonical ? nullptr : realpath(m->host, nullptr);
    const char* root = m->host_canonical ? m->host : root_alloc;
    if (!root) return false;
    char* existing = strdup(host_path);
    if (!existing) {
        free(root_alloc);
        return false;
    }
    char* resolved = nullptr;
    while (!(resolved = realpath(existing, nullptr))) {
        struct stat st;
        // A dangling symlink must not be treated as a missing path: an open
        // with O_CREAT could otherwise follow it outside the mount.
        if (lstat(existing, &st) == 0 && S_ISLNK(st.st_mode)) {
            free(existing);
            free(root_alloc);
            return false;
        }
        char* slash = strrchr(existing, '/');
        if (!slash || slash == existing) {
            free(existing);
            free(root_alloc);
            return false;
        }
        *slash = 0;
    }
    free(existing);
    usize root_len = strlen(root);
    bool inside = strncmp(root, resolved, root_len) == 0 &&
                  (root_len <= 1 || !resolved[root_len] || resolved[root_len] == '/');
    free(resolved);
    free(root_alloc);
    if (!inside)
        return false;
    LOG_DEBUG("vfs: %s -> %s", win_path, host_path);
    return true;
}

static bool build_guest_path(const char* win_root, const char* host_path,
                             usize host_len, char* win_path, usize win_cap) {
    const char* rest = host_path + host_len;
    while (*rest == '/')
        rest++;
    usize wn = strlen(win_root);
    bool is_drive_root = (wn == 2 && win_root[1] == ':');
    bool need_sep = (*rest != 0) || is_drive_root;
    if (wn + (need_sep ? 1 : 0) + strlen(rest) >= win_cap)
        return false;
    usize pos = 0;
    for (usize k = 0; k < wn; k++)
        win_path[pos++] = (win_root[k] == '/') ? '\\' : win_root[k];
    if (need_sep)
        win_path[pos++] = '\\';
    while (*rest) {
        win_path[pos++] = (*rest == '/') ? '\\' : *rest;
        rest++;
    }
    win_path[pos] = 0;
    return true;
}

void vfs_add_guest_alias(const char* host_dir, const char* win_dir) {
    if (!host_dir || !*host_dir || !win_dir || !*win_dir)
        return;
    char host[sizeof(g_aliases[0].host)];
    char win[sizeof(g_aliases[0].win)];
    usize hn = strlen(host_dir);
    while (hn > 1 && host_dir[hn - 1] == '/')
        hn--;
    if (hn >= sizeof(host))
        hn = sizeof(host) - 1;
    memcpy(host, host_dir, hn);
    host[hn] = 0;
    usize wn = strlen(win_dir);
    while (wn > 1 && (win_dir[wn - 1] == '\\' || win_dir[wn - 1] == '/'))
        wn--;
    if (wn >= sizeof(win))
        wn = sizeof(win) - 1;
    memcpy(win, win_dir, wn);
    win[wn] = 0;
    for (u32 i = 0; i < g_alias_count; i++) {
        if (strcmp(g_aliases[i].host, host) == 0 &&
            strcmp(g_aliases[i].win, win) == 0)
            return;
    }
    if (g_alias_count >= ARRAY_SIZE(g_aliases))
        return;
    GuestAlias* a = &g_aliases[g_alias_count++];
    memcpy(a->host, host, hn + 1);
    memcpy(a->win, win, wn + 1);
    LOG_DEBUG("vfs: alias %s -> %s", a->host, a->win);
}

bool vfs_guest_path(const char* host_path, char* win_path, usize win_cap) {
    if (!host_path || !win_path || win_cap < 4)
        return false;
    const GuestAlias* best_alias = nullptr;
    usize best_alias_len = 0;
    for (u32 i = 0; i < g_alias_count; i++) {
        usize l = strlen(g_aliases[i].host);
        if (!strncmp(host_path, g_aliases[i].host, l) &&
            (host_path[l] == 0 || host_path[l] == '/') && l > best_alias_len) {
            best_alias = &g_aliases[i];
            best_alias_len = l;
        }
    }
    if (best_alias)
        return build_guest_path(best_alias->win, host_path, best_alias_len, win_path, win_cap);
    const Mount* best_mount = nullptr;
    usize best_mount_len = 0;
    for (u32 i = 0; i < g_mount_count; i++) {
        usize l = strlen(g_mounts[i].host);
        if (!strncmp(host_path, g_mounts[i].host, l) &&
            (host_path[l] == 0 || host_path[l] == '/') && l > best_mount_len) {
            best_mount = &g_mounts[i];
            best_mount_len = l;
        }
    }
    if (best_mount)
        return build_guest_path(best_mount->win, host_path, best_mount_len, win_path, win_cap);
    return false;
}

static void add_mount(const char* win, const char* host, bool writable) {
    if (g_mount_count >= ARRAY_SIZE(g_mounts))
        return;
    // Store the canonical host path: vfs_guest_path compares against
    // realpath() output, so a symlinked or trailing-slash mount would never
    // match and vfs_set_cwd would fall back to a relative guest path.
    char* canonical = host ? realpath(host, nullptr) : nullptr;
    if (canonical)
        host = canonical;
    Mount* m = &g_mounts[g_mount_count++];
    memset(m, 0, sizeof(*m));
    usize n = strlen(win);
    if (n >= sizeof(m->win))
        n = sizeof(m->win) - 1;
    memcpy(m->win, win, n);
    m->win[n] = 0;
    n = strlen(host);
    if (n >= sizeof(m->host))
        n = sizeof(m->host) - 1;
    memcpy(m->host, host, n);
    m->host[n] = 0;
    m->host_canonical = canonical != nullptr && strlen(canonical) < sizeof(m->host);
    free(canonical);
    m->writable = writable;
    LOG_DEBUG("vfs: mount %s -> %s%s", m->win, m->host, writable ? " (rw)" : "");
}

static void mkdir_p(const char* path) {
    char tmp[1024];
    usize n = strlen(path);
    if (n == 0 || n >= sizeof(tmp))
        return;
    memcpy(tmp, path, n + 1);
    for (usize i = 1; i < n; i++) {
        if (tmp[i] == '/') {
            tmp[i] = 0;
            mkdir(tmp, 0777);
            tmp[i] = '/';
        }
    }
    mkdir(tmp, 0777);
}

bool vfs_init(const char* prefix, const char* game_dir) {
    g_mount_count = 0;
    usize n = strlen(prefix);
    if (n >= sizeof(g_prefix))
        return false;
    memcpy(g_prefix, prefix, n + 1);

    char drive_c[512];
    snprintf(drive_c, sizeof(drive_c), "%s/drive_c", prefix);
    mkdir_p(drive_c);
    add_mount("C:", drive_c, true);
    static const char* const kProfileDirs[] = {
        "C:\\users\\user\\AppData\\Roaming",
        "C:\\users\\user\\AppData\\Local",
        "C:\\users\\user\\Documents",
        "C:\\ProgramData",
        "C:\\windows\\system32",
    };
    for (usize i = 0; i < ARRAY_SIZE(kProfileDirs); i++)
        vfs_ensure_dir(kProfileDirs[i]);
    if (game_dir && *game_dir) {
        char game_mount[512];
        snprintf(game_mount, sizeof(game_mount), "C:/gamedir");
        add_mount(game_mount, game_dir, true);
    }
    // The mount is the game root. main() moves the guest into the
    // executable's directory inside it once MEW4G_EXE resolves, as a Windows
    // launch does.
    if (game_dir && *game_dir)
        strcpy(g_cwd, "C:\\gamedir");
    else
        strcpy(g_cwd, "C:\\");
    LOG_INFO("vfs: prefix %s%s%s (cwd %s)", prefix, game_dir ? ", game " : "",
             game_dir ? game_dir : "", g_cwd);
    return true;
}

bool vfs_ensure_dir(const char* win_path) {
    char host[1024];
    if (!vfs_resolve(win_path, host, sizeof(host), true))
        return false;
    char tmp[1024];
    usize n = strlen(host);
    if (n == 0 || n >= sizeof(tmp))
        return false;
    memcpy(tmp, host, n + 1);
    for (usize i = 1; i < n; i++) {
        if (tmp[i] == '/') {
            tmp[i] = 0;
            if (mkdir(tmp, 0777) != 0 && errno != EEXIST)
                return false;
            tmp[i] = '/';
        }
    }
    if (mkdir(tmp, 0777) != 0 && errno != EEXIST)
        return false;
    return true;
}

const char* vfs_prefix(void) {
    return g_prefix;
}

const char* vfs_cwd(void) {
    static thread_local char tls_cwd[sizeof(g_cwd)];
    mew4g_mutex_lock(&g_cwd_lock);
    memcpy(tls_cwd, g_cwd, sizeof(tls_cwd));
    tls_cwd[sizeof(tls_cwd) - 1] = 0;
    mew4g_mutex_unlock(&g_cwd_lock);
    return tls_cwd;
}

bool vfs_set_cwd(const char* win_path) {
    char host[1024];
    if (!vfs_resolve(win_path, host, sizeof(host), false))
        return false;
    struct stat st;
    if (stat(host, &st) != 0 || !S_ISDIR(st.st_mode))
        return false;
    char guest[1024];
    char* resolved = realpath(host, nullptr);
    if (resolved && vfs_guest_path(resolved, guest, sizeof(guest))) {
        usize gl = strlen(guest);
        free(resolved);
        if (gl >= sizeof(g_cwd))
            return false;
        mew4g_mutex_lock(&g_cwd_lock);
        memcpy(g_cwd, guest, gl + 1);
        mew4g_mutex_unlock(&g_cwd_lock);
    } else {
        free(resolved);
        // Never store a relative path: vfs_resolve prefixes g_cwd to every
        // relative path, so a relative cwd would nest once per lookup and
        // eventually overflow the resolver.
        char combined[1024];
        const char* guest_src = win_path;
        if (win_path[0] == '\\' || win_path[0] == '/') {
            int len = snprintf(combined, sizeof(combined), "C:%s", win_path);
            if (len < 0 || (usize)len >= sizeof(combined))
                return false;
            guest_src = combined;
        } else if (!(isalpha((unsigned char)win_path[0]) && win_path[1] == ':')) {
            char cwd[512];
            mew4g_mutex_lock(&g_cwd_lock);
            memcpy(cwd, g_cwd, sizeof(cwd));
            mew4g_mutex_unlock(&g_cwd_lock);
            int len = snprintf(combined, sizeof(combined), "%s\\%s", cwd, win_path);
            if (len < 0 || (usize)len >= sizeof(combined))
                return false;
            guest_src = combined;
        }
        usize n = strlen(guest_src);
        if (n >= sizeof(g_cwd))
            return false;
        mew4g_mutex_lock(&g_cwd_lock);
        memcpy(g_cwd, guest_src, n + 1);
        mew4g_mutex_unlock(&g_cwd_lock);
    }
    return true;
}
