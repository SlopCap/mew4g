#include "win32/shlwapi.h"
#include "win32/win32.h"
#include "core/log.h"
#include "core/strings.h"
#include "core/teb.h"
#include "core/wildcard.h"
#include "module/module.h"

#include <strings.h>
#include <ctype.h>

constexpr u32 INVALID_FILE_ATTRIBUTES_ = 0xffffffffu;

extern "C" u32 MEW4GAPI GetFileAttributesA(const char* name);
extern "C" BOOL MEW4GAPI PathCanonicalizeA(char* dst, const char* src);
extern "C" BOOL MEW4GAPI PathCanonicalizeW(u16* dst, const u16* src);
extern "C" i32 MEW4GAPI lstrcmpW(const u16* a, const u16* b);
extern "C" i32 MEW4GAPI RegOpenKeyExA(u32 hkey, const char* subkey, u32 options, u32 access,
                                      u32* result);
extern "C" i32 MEW4GAPI RegQueryValueExA(u32 hkey, const char* name, u32* reserved,
                                       u32* type, u8* data, u32* size);
extern "C" i32 MEW4GAPI RegEnumKeyExA(u32 hkey, u32 index, char* name, u32* name_size,
                                     u32* reserved, char* class_name, u32* class_size,
                                     FILETIME* last_write);
extern "C" i32 MEW4GAPI RegCloseKey(u32 hkey);
extern "C" i32 MEW4GAPI RegDeleteKeyA(u32 hkey, const char* subkey);

static inline u16 ascii_tolower_w(u16 c) {
    return (c >= 'A' && c <= 'Z') ? (u16)(c + ('a' - 'A')) : c;
}

extern "C" {

char* MEW4GAPI PathAddBackslashA(char* path) {
    if (!path)
        return nullptr;
    usize n = strlen(path);
    if (n && path[n - 1] != '\\' && path[n - 1] != '/') {
        if (n >= 259) return nullptr;
        path[n] = '\\';
        path[n + 1] = 0;
        n++;
    }
    return path + n;
}

u16* MEW4GAPI PathAddBackslashW(u16* path) {
    if (!path)
        return nullptr;
    usize n = 0;
    while (path[n])
        n++;
    if (n && path[n - 1] != '\\' && path[n - 1] != '/') {
        if (n >= 259) return nullptr;
        path[n] = '\\';
        path[n + 1] = 0;
        n++;
    }
    return path + n;
}

void MEW4GAPI PathRemoveArgsA(char* path) {
    if (!path) return;
    bool quoted = false;
    for (char* p = path; *p; ++p) {
        if (*p == '"') quoted = !quoted;
        else if (!quoted && (*p == ' ' || *p == '\t')) {
            *p = 0;
            return;
        }
    }
}

void MEW4GAPI PathUnquoteSpacesA(char* path) {
    if (!path || path[0] != '"') return;
    usize n = strlen(path);
    if (n >= 2 && path[n - 1] == '"') {
        memmove(path, path + 1, n - 2);
        path[n - 2] = 0;
    }
}

void MEW4GAPI PathUnquoteSpacesW(u16* path) {
    if (!path || path[0] != '"') return;
    usize n = (usize)string_len_w(path);
    if (n >= 2 && path[n - 1] == '"') {
        memmove(path, path + 1, (n - 2) * sizeof(*path));
        path[n - 2] = 0;
    }
}

char* MEW4GAPI PathRemoveBackslashA(char* path) {
    if (!path) return nullptr;
    usize n = strlen(path);
    if (n && (path[n - 1] == '\\' || path[n - 1] == '/')) {
        if (n == 1 || (n == 3 && path[1] == ':'))
            return path + n - 1;
        path[--n] = 0;
    }
    return path + n;
}

void MEW4GAPI PathRemoveExtensionA(char* path) {
    if (!path)
        return;
    char* slash = strrchr(path, '\\');
    char* fwd = strrchr(path, '/');
    if (fwd && (!slash || fwd > slash))
        slash = fwd;
    char* dot = strrchr(path, '.');
    if (dot && (!slash || dot > slash))
        *dot = 0;
}

void MEW4GAPI PathRemoveExtensionW(u16* path) {
    if (!path)
        return;
    i32 n = string_len_w(path);
    i32 last_slash = -1, last_dot = -1;
    for (i32 i = 0; i < n; i++) {
        if (path[i] == '\\' || path[i] == '/')
            last_slash = i;
        if (path[i] == '.')
            last_dot = i;
    }
    if (last_dot > last_slash)
        path[last_dot] = 0;
}

BOOL MEW4GAPI PathRenameExtensionA(char* path, const char* ext) {
    if (!path || !ext)
        return FALSE_;
    char* slash = strrchr(path, '\\');
    char* fwd = strrchr(path, '/');
    if (fwd && (!slash || fwd > slash))
        slash = fwd;
    const char* name = slash ? slash + 1 : path;
    char* dot = strrchr((char*)name, '.');
    char* dst = dot ? dot : path + strlen(path);
    usize base_len = (usize)(dst - path);
    usize ext_len = strlen(ext);
    if (base_len + ext_len >= 260)
        return FALSE_;
    memmove(dst, ext, ext_len + 1);
    return TRUE_;
}

BOOL MEW4GAPI PathRenameExtensionW(u16* path, const u16* ext) {
    if (!path || !ext)
        return FALSE_;
    i32 n = string_len_w(path);
    i32 last_slash = -1, last_dot = -1;
    for (i32 i = 0; i < n; i++) {
        if (path[i] == '\\' || path[i] == '/')
            last_slash = i;
        if (path[i] == '.')
            last_dot = i;
    }
    usize base_len = (last_dot > last_slash) ? (usize)last_dot : (usize)n;
    usize ext_len = (usize)string_len_w(ext);
    if (base_len + ext_len >= 260)
        return FALSE_;
    memmove(path + base_len, ext, (ext_len + 1) * sizeof(u16));
    return TRUE_;
}

void MEW4GAPI PathStripPathA(char* path) {
    if (!path)
        return;
    char* f = strrchr(path, '\\');
    char* g = strrchr(path, '/');
    char* p = f > g ? f : g;
    if (p)
        memmove(path, p + 1, strlen(p + 1) + 1);
}

void MEW4GAPI PathStripPathW(u16* path) {
    if (!path)
        return;
    i32 n = string_len_w(path);
    i32 last = -1;
    for (i32 i = 0; i < n; i++)
        if (path[i] == '\\' || path[i] == '/')
            last = i;
    if (last >= 0)
        memmove(path, path + last + 1, (usize)(n - last) * 2);
}

BOOL MEW4GAPI PathFileExistsA(const char* path) {
    if (!path || !*path)
        return FALSE_;
    return GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES_ ? TRUE_ : FALSE_;
}

BOOL MEW4GAPI PathFileExistsW(const u16* path) {
    if (!path) return FALSE_;
    char tmp[1024];
    utf16_to_utf8(path, -1, tmp, sizeof(tmp));
    return PathFileExistsA(tmp);
}

BOOL MEW4GAPI PathIsDirectoryA(const char* path) {
    if (!path)
        return FALSE_;
    u32 attrs = GetFileAttributesA(path);
    return attrs != INVALID_FILE_ATTRIBUTES_ ? (BOOL)(attrs & 0x10) : FALSE_;
}

BOOL MEW4GAPI PathIsDirectoryW(const u16* path) {
    if (!path) return FALSE_;
    char tmp[1024];
    utf16_to_utf8(path, -1, tmp, sizeof(tmp));
    return PathIsDirectoryA(tmp);
}

char* MEW4GAPI PathCombineA(char* dst, const char* dir, const char* file) {
    if (!dst)
        return nullptr;
    if (!dir && !file) {
        dst[0] = 0;
        return nullptr;
    }
    if (!dir)
        dir = "";
    if (!file)
        file = "";
    char result[260];
    bool file_drive = isalpha((u8)file[0]) && file[1] == ':';
    bool file_unc = (file[0] == '\\' && file[1] == '\\') || (file[0] == '/' && file[1] == '/');
    bool file_rooted = !file_unc && (file[0] == '\\' || file[0] == '/');
    if (file_drive || file_unc) {
        usize f = strlen(file);
        if (f >= sizeof(result)) return nullptr;
        memcpy(result, file, f + 1);
    } else if (file_rooted) {
        usize f = strlen(file);
        if (isalpha((u8)dir[0]) && dir[1] == ':') {
            if (2 + f >= sizeof(result)) return nullptr;
            result[0] = dir[0];
            result[1] = ':';
            memcpy(result + 2, file, f + 1);
        } else {
            if (f >= sizeof(result)) return nullptr;
            memcpy(result, file, f + 1);
        }
    } else {
        usize n = strlen(dir), f = strlen(file);
        bool separator = n && dir[n - 1] != '\\' && dir[n - 1] != '/';
        if (n + (separator ? 1 : 0) + f >= sizeof(result))
            return nullptr;
        memcpy(result, dir, n);
        if (separator) result[n++] = '\\';
        memcpy(result + n, file, f + 1);
    }
    // PathCombine canonicalizes the result (collapses "." and "..").
    if (!PathCanonicalizeA(dst, result))
        return nullptr;
    return dst;
}

u16* MEW4GAPI PathCombineW(u16* dst, const u16* dir, const u16* file) {
    if (!dst) return nullptr;
    if (!dir && !file) {
        dst[0] = 0;
        return nullptr;
    }
    u16 result[260];
    usize dn = dir ? (usize)string_len_w(dir) : 0;
    usize fn = file ? (usize)string_len_w(file) : 0;
    bool file_drive = file && file[0] < 128 && isalpha((u8)file[0]) && file[1] == ':';
    bool file_unc = file && ((file[0] == '\\' && file[1] == '\\') || (file[0] == '/' && file[1] == '/'));
    bool file_rooted = file && !file_unc && (file[0] == '\\' || file[0] == '/');
    if (file_drive || file_unc) {
        dn = 0;
    } else if (file_rooted) {
        if (dir && dn >= 2 && dir[0] < 128 && isalpha((u8)dir[0]) && dir[1] == ':')
            dn = 2;
        else
            dn = 0;
    }
    bool separator = !file_rooted && dn && dir[dn - 1] != '\\' && dir[dn - 1] != '/';
    if (dn + (separator ? 1 : 0) + fn >= ARRAY_SIZE(result)) return nullptr;
    if (dn) memcpy(result, dir, dn * sizeof(u16));
    if (separator) result[dn++] = '\\';
    if (fn) memcpy(result + dn, file, fn * sizeof(u16));
    result[dn + fn] = 0;
    if (!PathCanonicalizeW(dst, result))
        return nullptr;
    return dst;
}

BOOL MEW4GAPI PathRemoveFileSpecA(char* path) {
    if (!path)
        return FALSE_;
    char* last = strrchr(path, '\\');
    char* last2 = strrchr(path, '/');
    if (last2 > last)
        last = last2;
    if (!last)
        return FALSE_;
    if (last == path || (last == path + 2 && isalpha((u8)path[0]) && path[1] == ':')) {
        if (!last[1]) return FALSE_;
        last[1] = 0;
    } else {
        *last = 0;
    }
    return TRUE_;
}

BOOL MEW4GAPI PathRemoveFileSpecW(u16* path) {
    if (!path)
        return FALSE_;
    i32 n = string_len_w(path);
    i32 last = -1;
    for (i32 i = 0; i < n; i++)
        if (path[i] == '\\' || path[i] == '/')
            last = i;
    if (last < 0)
        return FALSE_;
    bool root = last == 0 || (last == 2 && path[0] < 128 && isalpha((u8)path[0]) && path[1] == ':');
    if (root && !path[last + 1]) return FALSE_;
    path[root ? last + 1 : last] = 0;
    return TRUE_;
}

char* MEW4GAPI PathFindFileNameA(const char* path) {
    if (!path)
        return nullptr;
    const char* f = strrchr(path, '\\');
    const char* g = strrchr(path, '/');
    const char* p = f > g ? f : g;
    return (char*)(p ? p + 1 : path);
}

u16* MEW4GAPI PathFindFileNameW(const u16* path) {
    if (!path)
        return nullptr;
    i32 n = string_len_w(path);
    for (i32 i = n - 1; i >= 0; i--)
        if (path[i] == '\\' || path[i] == '/')
            return (u16*)(path + i + 1);
    return (u16*)path;
}

char* MEW4GAPI PathFindExtensionA(const char* path) {
    if (!path)
        return nullptr;
    const char* f = PathFindFileNameA(path);
    const char* dot = strrchr(f, '.');
    return (char*)(dot ? dot : f + strlen(f));
}

u16* MEW4GAPI PathFindExtensionW(const u16* path) {
    if (!path)
        return nullptr;
    const u16* f = PathFindFileNameW(path);
    i32 n = string_len_w(f);
    for (i32 i = n - 1; i >= 0; i--)
        if (f[i] == '.')
            return (u16*)(f + i);
    return (u16*)(f + n);
}

BOOL MEW4GAPI PathIsRelativeA(const char* path) {
    if (!path || !*path)
        return TRUE_;
    if (isalpha((u8)path[0]) && path[1] == ':')
        return FALSE_;
    if (path[0] == '\\' || path[0] == '/')
        return FALSE_;
    return TRUE_;
}

BOOL MEW4GAPI PathIsRelativeW(const u16* path) {
    if (!path || !*path)
        return TRUE_;
    if (path[0] < 128 && isalpha((u8)path[0]) && path[1] == ':')
        return FALSE_;
    if (path[0] == '\\' || path[0] == '/')
        return FALSE_;
    return TRUE_;
}

BOOL MEW4GAPI PathAppendA(char* path, const char* more) {
    if (!path || !more) return FALSE_;
    while (*more == '\\' || *more == '/') ++more;
    return PathCombineA(path, path, more) ? TRUE_ : FALSE_;
}

BOOL MEW4GAPI PathAppendW(u16* path, const u16* more) {
    if (!path || !more) return FALSE_;
    while (*more == '\\' || *more == '/') ++more;
    return PathCombineW(path, path, more) ? TRUE_ : FALSE_;
}

BOOL MEW4GAPI PathIsRootA(const char* path) {
    if (!path)
        return FALSE_;
    usize n = strlen(path);
    if (n == 3 && isalpha((u8)path[0]) && path[1] == ':' && (path[2] == '\\' || path[2] == '/'))
        return TRUE_;
    if (n == 1 && (path[0] == '\\' || path[0] == '/'))
        return TRUE_;
    return FALSE_;
}

BOOL MEW4GAPI PathIsRootW(const u16* path) {
    char tmp[1024];
    utf16_to_utf8(path, -1, tmp, sizeof(tmp));
    return PathIsRootA(tmp);
}

BOOL MEW4GAPI PathIsUNCA(const char* path) {
    return path && path[0] == '\\' && path[1] == '\\' ? TRUE_ : FALSE_;
}

BOOL MEW4GAPI PathIsUNCW(const u16* path) {
    return path && path[0] == '\\' && path[1] == '\\' ? TRUE_ : FALSE_;
}

BOOL MEW4GAPI PathIsUNCServerShareA(const char* path) {
    if (!PathIsUNCA(path))
        return FALSE_;
    const char* p = path + 2;
    const char* slash = strchr(p, '\\');
    if (!slash)
        return FALSE_;
    return strchr(slash + 1, '\\') == nullptr ? TRUE_ : FALSE_;
}

BOOL MEW4GAPI PathIsUNCServerShareW(const u16* path) {
    if (!PathIsUNCW(path)) return FALSE_;
    const u16* p = path + 2;
    while (*p && *p != '\\') ++p;
    if (!*p) return FALSE_;
    while (*++p)
        if (*p == '\\') return FALSE_;
    return TRUE_;
}

BOOL MEW4GAPI PathIsNetworkPathA(const char* path) {
    return PathIsUNCA(path);
}

BOOL MEW4GAPI PathIsNetworkPathW(const u16* path) {
    return PathIsUNCW(path);
}

BOOL MEW4GAPI PathStripToRootA(char* path) {
    if (!path) return FALSE_;
    if (isalpha((u8)path[0]) && path[1] == ':' && (path[2] == '\\' || path[2] == '/')) {
        path[3] = 0;
        return TRUE_;
    }
    if (path[0] == '\\') {
        if (path[1] != '\\') { path[1] = 0; return TRUE_; }
        char* p = path + 2;
        while (*p && *p != '\\') ++p;
        if (!*p) return FALSE_;
        while (*++p && *p != '\\') {}
        *p = 0;
        return TRUE_;
    }
    return FALSE_;
}

BOOL MEW4GAPI PathStripToRootW(u16* path) {
    if (!path) return FALSE_;
    if (path[0] < 128 && isalpha((u8)path[0]) && path[1] == ':' &&
        (path[2] == '\\' || path[2] == '/')) {
        path[3] = 0;
        return TRUE_;
    }
    if (path[0] == '\\') {
        if (path[1] != '\\') { path[1] = 0; return TRUE_; }
        u16* p = path + 2;
        while (*p && *p != '\\') ++p;
        if (!*p) return FALSE_;
        while (*++p && *p != '\\') {}
        *p = 0;
        return TRUE_;
    }
    return FALSE_;
}

static bool path_canonicalize_utf8(const char* src, char* dst, usize dst_cap) {
    if (!dst || !src || dst_cap == 0)
        return false;
    usize slen = strlen(src);
    char* work = (char*)malloc(slen + 2);
    char* prefix = (char*)malloc(slen + 4);
    char* parts[128];
    int n = 0;
    usize rlen = 0;
    if (!work || !prefix) {
        free(work);
        free(prefix);
        return false;
    }
    memcpy(work, src, slen + 1);
    for (usize i = 0; work[i]; i++)
        if (work[i] == '/')
            work[i] = '\\';
    // Keep whatever identifies where the path starts: a drive letter, a UNC
    // server/share pair, or a leading root backslash. Dropping the leading
    // separator turned PathCombine("\\", "file") into a relative "file", and
    // always appending '\\' turned the drive-relative "C:foo" into "C:\\foo".
    prefix[0] = 0;
    bool rooted = false;
    char* p = work;
    if (isalpha((u8)p[0]) && p[1] == ':') {
        prefix[0] = p[0];
        prefix[1] = ':';
        prefix[2] = 0;
        p += 2;
        if (*p == '\\') {
            rooted = true;
            p++;
        }
    } else if (p[0] == '\\' && p[1] == '\\') {
        strcpy(prefix, "\\\\");
        usize plen = 2;
        p += 2;
        for (int part = 0; part < 2 && *p; part++) {
            const char* start = p;
            while (*p && *p != '\\')
                p++;
            usize len = (usize)(p - start);
            if (part)
                prefix[plen++] = '\\';
            memcpy(prefix + plen, start, len);
            plen += len;
            if (*p == '\\')
                p++;
        }
        prefix[plen] = 0;
        rooted = *p != 0;
    } else if (p[0] == '\\') {
        rooted = true;
        p++;
    }

    while (*p) {
        while (*p == '\\')
            p++;
        if (!*p)
            break;
        char* start = p;
        while (*p && *p != '\\')
            p++;
        if (*p)
            *p++ = 0;
        if (!strcmp(start, "."))
            continue;
        if (!strcmp(start, "..")) {
            if (n > 0 && strcmp(parts[n - 1], "..") != 0) {
                n--;
            } else if (!rooted) {
                // A drive-relative path ("C:a\..\..") can climb to "C:..";
                // rooted paths cannot go above their root.
                if (n < (int)ARRAY_SIZE(parts))
                    parts[n++] = start;
            }
            continue;
        }
        if (n < (int)ARRAY_SIZE(parts))
            parts[n++] = start;
    }

    usize plen0 = strlen(prefix);
    if (plen0 >= dst_cap)
        goto fail;
    memcpy(dst, prefix, plen0);
    rlen = plen0;
    if (rooted) {
        if (rlen + 1 >= dst_cap)
            goto fail;
        dst[rlen++] = '\\';
    }
    for (int i = 0; i < n; i++) {
        if (i) {
            if (rlen + 1 >= dst_cap)
                goto fail;
            dst[rlen++] = '\\';
        }
        usize len = strlen(parts[i]);
        if (rlen + len >= dst_cap)
            goto fail;
        memcpy(dst + rlen, parts[i], len);
        rlen += len;
    }
    dst[rlen] = 0;
    free(work);
    free(prefix);
    return true;
fail:
    free(work);
    free(prefix);
    return false;
}

BOOL MEW4GAPI PathCanonicalizeA(char* dst, const char* src) {
    if (!dst || !src || strlen(src) >= 260)
        return FALSE_;
    return path_canonicalize_utf8(src, dst, 260) ? TRUE_ : FALSE_;
}

BOOL MEW4GAPI PathCanonicalizeW(u16* dst, const u16* src) {
    if (!dst || !src || string_len_w(src) >= 260)
        return FALSE_;
    i32 bytes = utf16_to_utf8(src, -1, nullptr, 0);
    if (bytes < 0)
        return FALSE_;
    char* a = (char*)malloc((usize)bytes + 1);
    char* b = (char*)malloc((usize)bytes + 8);
    if (!a || !b) {
        free(a);
        free(b);
        return FALSE_;
    }
    utf16_to_utf8(src, -1, a, bytes + 1);
    bool ok = path_canonicalize_utf8(a, b, (usize)bytes + 8);
    i32 out_units = ok ? utf8_to_utf16(b, -1, nullptr, 0) : -1;
    if (!ok || out_units < 0 || out_units >= 260) {
        free(a);
        free(b);
        return FALSE_;
    }
    utf8_to_utf16(b, -1, dst, 260);
    free(a);
    free(b);
    return TRUE_;
}

BOOL MEW4GAPI PathMatchSpecA(const char* file, const char* spec) {
    if (!file || !spec)
        return FALSE_;
    // DOS compatibility: the literal mask "*.*" matches every path.
    if (!strcmp(spec, "*.*"))
        return TRUE_;
    char tmp[1024];
    strncpy(tmp, spec, sizeof(tmp) - 1);
    tmp[sizeof(tmp) - 1] = 0;
    char* p = tmp;
    while (*p) {
        char* semi = strchr(p, ';');
        if (semi)
            *semi = 0;
        if (shlwapi_wildcard_match(p, file))
            return TRUE_;
        if (!semi)
            break;
        p = semi + 1;
    }
    return FALSE_;
}

BOOL MEW4GAPI PathMatchSpecW(const u16* file, const u16* spec) {
    char a[1024], b[1024];
    utf16_to_utf8(file, -1, a, sizeof(a));
    utf16_to_utf8(spec, -1, b, sizeof(b));
    return PathMatchSpecA(a, b);
}

void MEW4GAPI PathRemoveBlanksA(char* path) {
    if (!path)
        return;
    char* start = path;
    while (*start == ' ' || *start == '\t')
        start++;
    if (start != path)
        memmove(path, start, strlen(start) + 1);
    usize n = strlen(path);
    while (n && (path[n - 1] == ' ' || path[n - 1] == '\t'))
        path[--n] = 0;
}

void MEW4GAPI PathRemoveBlanksW(u16* path) {
    if (!path)
        return;
    i32 n = string_len_w(path);
    i32 start = 0;
    while (start < n && (path[start] == ' ' || path[start] == '\t'))
        start++;
    if (start)
        memmove(path, path + start, (usize)(n - start + 1) * 2);
    n = string_len_w(path);
    while (n > 0 && (path[n - 1] == ' ' || path[n - 1] == '\t'))
        path[--n] = 0;
}

BOOL MEW4GAPI PathRelativePathToA(char* dst, const char* from, u32 from_attr,
                                const char* to, u32 to_attr) {
    (void)to_attr;
    if (!dst || !from || !to)
        return FALSE_;
    char fbuf[260], tbuf[260];
    usize flen = strlen(from), tlen = strlen(to);
    if (flen >= sizeof(fbuf) || tlen >= sizeof(tbuf))
        return FALSE_;
    memcpy(fbuf, from, flen + 1);
    memcpy(tbuf, to, tlen + 1);
    for (usize i = 0; i < flen; i++)
        if (fbuf[i] == '/') fbuf[i] = '\\';
    for (usize i = 0; i < tlen; i++)
        if (tbuf[i] == '/') tbuf[i] = '\\';
    // When `from` is a file (not a directory), compute relative path from its parent directory.
    if (!(from_attr & 0x10)) {
        char* slash = strrchr(fbuf, '\\');
        if (slash) {
            if (slash == fbuf || (slash == fbuf + 2 && isalpha((u8)fbuf[0]) && fbuf[1] == ':'))
                slash[1] = 0;
            else
                *slash = 0;
        } else {
            fbuf[0] = 0;
        }
    }
    char* fp = fbuf;
    char* tp = tbuf;
    bool f_drive = isalpha((u8)fp[0]) && fp[1] == ':';
    bool t_drive = isalpha((u8)tp[0]) && tp[1] == ':';
    if (f_drive || t_drive) {
        if (!f_drive || !t_drive || tolower((u8)fp[0]) != tolower((u8)tp[0]))
            return FALSE_;
        fp += 2;
        tp += 2;
    } else if (fp[0] == '\\' && fp[1] == '\\') {
        if (!(tp[0] == '\\' && tp[1] == '\\'))
            return FALSE_;
        fp += 2;
        tp += 2;
        // Match \\server\share
        for (int s = 0; s < 2; s++) {
            char* fstart = fp;
            while (*fp && *fp != '\\') fp++;
            char* tstart = tp;
            while (*tp && *tp != '\\') tp++;
            usize fn = (usize)(fp - fstart), tn = (usize)(tp - tstart);
            if (fn == 0 || fn != tn || strncasecmp(fstart, tstart, fn) != 0)
                return FALSE_;
            if (*fp == '\\') fp++;
            if (*tp == '\\') tp++;
        }
    } else if (tp[0] == '\\' && tp[1] == '\\') {
        return FALSE_;
    }

    char* fparts[128];
    char* tparts[128];
    int nf = 0, nt = 0;
    while (*fp) {
        while (*fp == '\\') fp++;
        if (!*fp) break;
        char* s = fp;
        while (*fp && *fp != '\\') fp++;
        if (*fp) *fp++ = 0;
        if (nf < (int)ARRAY_SIZE(fparts)) fparts[nf++] = s;
    }
    while (*tp) {
        while (*tp == '\\') tp++;
        if (!*tp) break;
        char* s = tp;
        while (*tp && *tp != '\\') tp++;
        if (*tp) *tp++ = 0;
        if (nt < (int)ARRAY_SIZE(tparts)) tparts[nt++] = s;
    }

    int common = 0;
    while (common < nf && common < nt && !strcasecmp(fparts[common], tparts[common]))
        common++;

    char out[260];
    usize w = 0;
    if (common == nf && common == nt) {
        out[0] = '.';
        out[1] = 0;
        w = 1;
    } else {
        for (int i = common; i < nf; i++) {
            if (w) {
                if (w + 1 >= sizeof(out)) return FALSE_;
                out[w++] = '\\';
            }
            if (w + 2 >= sizeof(out)) return FALSE_;
            out[w++] = '.';
            out[w++] = '.';
        }
        for (int i = common; i < nt; i++) {
            if (w) {
                if (w + 1 >= sizeof(out)) return FALSE_;
                out[w++] = '\\';
            }
            usize len = strlen(tparts[i]);
            if (w + len >= sizeof(out)) return FALSE_;
            memcpy(out + w, tparts[i], len);
            w += len;
        }
        out[w] = 0;
    }
    memcpy(dst, out, w + 1);
    return TRUE_;
}

BOOL MEW4GAPI PathRelativePathToW(u16* dst, const u16* from, u32 from_attr,
                                const u16* to, u32 to_attr) {
    if (!dst || !from || !to)
        return FALSE_;
    char a[1024], b[1024], c[1024];
    utf16_to_utf8(from, -1, a, sizeof(a));
    utf16_to_utf8(to, -1, b, sizeof(b));
    if (!PathRelativePathToA(c, a, from_attr, b, to_attr))
        return FALSE_;
    // Windows returns MAX_PATH characters or fails: a longer result must not be
    // written past the caller's 260-unit buffer.
    i32 n = utf8_to_utf16(c, -1, nullptr, 0);
    if (n < 0 || n >= 260)
        return FALSE_;
    utf8_to_utf16(c, -1, dst, 260);
    return TRUE_;
}

char* MEW4GAPI StrStrA(const char* str, const char* search) {
    if (!str || !search || !*search)
        return nullptr;
    return (char*)strstr(str, search);
}

u16* MEW4GAPI StrStrW(const u16* str, const u16* search) {
    if (!str || !search || !*search)
        return nullptr;
    i32 n = string_len_w(str), m = string_len_w(search);
    for (i32 i = 0; i + m <= n; i++)
        if (!memcmp(str + i, search, (usize)m * 2))
            return (u16*)(str + i);
    return nullptr;
}

char* MEW4GAPI StrStrIA(const char* str, const char* search) {
    if (!str || !search || !*search)
        return nullptr;
    usize m = strlen(search);
    for (const char* p = str; *p; p++)
        if (!strncasecmp(p, search, m))
            return (char*)p;
    return nullptr;
}

u16* MEW4GAPI StrStrIW(const u16* str, const u16* search) {
    if (!str || !search || !*search)
        return nullptr;
    i32 n = string_len_w(str), m = string_len_w(search);
    for (i32 i = 0; i + m <= n; i++) {
        i32 k = 0;
        while (k < m && ascii_tolower_w(str[i + k]) == ascii_tolower_w(search[k]))
            k++;
        if (k == m)
            return (u16*)(str + i);
    }
    return nullptr;
}

char* MEW4GAPI StrRStrIA(const char* str, const char* last, const char* search) {
    if (!str || !search || !*search)
        return nullptr;
    usize m = strlen(search);
    const char* end = last ? last : str + strlen(str);
    if (end <= str)
        return nullptr;
    const char* found = nullptr;
    for (const char* p = str; *p && p < end; p++)
        if (!strncasecmp(p, search, m))
            found = p;
    return (char*)found;
}

u16* MEW4GAPI StrRStrIW(const u16* str, const u16* last, const u16* search) {
    if (!str || !search || !*search)
        return nullptr;
    i32 n = string_len_w(str), m = string_len_w(search);
    i32 limit = n;
    if (last) {
        if (last <= str)
            return nullptr;
        usize diff = (usize)(last - str);
        if (diff < (usize)limit)
            limit = (i32)diff;
    }
    i32 start = limit - 1;
    if (start > n - m)
        start = n - m;
    for (i32 i = start; i >= 0; i--) {
        i32 k = 0;
        while (k < m && ascii_tolower_w(str[i + k]) == ascii_tolower_w(search[k]))
            k++;
        if (k == m)
            return (u16*)(str + i);
    }
    return nullptr;
}

i32 MEW4GAPI StrCmpW(const u16* a, const u16* b) {
    return lstrcmpW(a, b);
}

i32 MEW4GAPI StrCmpIW(const u16* a, const u16* b) {
    if (!a) a = (const u16*)u"";
    if (!b) b = (const u16*)u"";
    while (*a && ascii_tolower_w(*a) == ascii_tolower_w(*b)) { a++; b++; }
    return (i32)ascii_tolower_w(*a) - (i32)ascii_tolower_w(*b);
}

i32 MEW4GAPI StrCmpNIA(const char* a, const char* b, i32 n) {
    if (n <= 0) return 0;
    if (!a) a = "";
    if (!b) b = "";
    return strncasecmp(a, b, (usize)n);
}

i32 MEW4GAPI StrCmpNIW(const u16* a, const u16* b, i32 n) {
    if (n <= 0) return 0;
    if (!a) a = (const u16*)u"";
    if (!b) b = (const u16*)u"";
    for (i32 i = 0; i < n; i++) {
        u16 ca = ascii_tolower_w(a[i]), cb = ascii_tolower_w(b[i]);
        if (ca != cb)
            return (i32)ca - (i32)cb;
        if (!a[i])
            break;
    }
    return 0;
}

i32 MEW4GAPI StrCmpNCA(const char* a, const char* b, i32 n) {
    if (n <= 0) return 0;
    if (!a) a = "";
    if (!b) b = "";
    return strncmp(a, b, (usize)n);
}

i32 MEW4GAPI StrCmpNCW(const u16* a, const u16* b, i32 n) {
    if (n <= 0) return 0;
    if (!a) a = (const u16*)u"";
    if (!b) b = (const u16*)u"";
    for (i32 i = 0; i < n; i++) {
        if (a[i] != b[i])
            return (i32)a[i] - (i32)b[i];
        if (!a[i])
            break;
    }
    return 0;
}

i32 MEW4GAPI StrCmpNICA(const char* a, const char* b, i32 n) {
    return StrCmpNIA(a, b, n);
}

i32 MEW4GAPI StrCmpNICW(const u16* a, const u16* b, i32 n) {
    return StrCmpNIW(a, b, n);
}

u16* MEW4GAPI StrCpyNW(u16* dst, const u16* src, i32 n) {
    if (!dst || n <= 0)
        return dst;
    i32 i = 0;
    if (src) {
        for (; i < n - 1 && src[i]; i++)
            dst[i] = src[i];
    }
    dst[i] = 0;
    return dst;
}

char* MEW4GAPI StrCatBuffA(char* dst, const char* src, i32 n) {
    if (!dst || n <= 0)
        return dst;
    usize used = strlen(dst);
    if (used < (usize)n)
        strncat(dst, src ? src : "", (usize)n - used - 1);
    return dst;
}

u16* MEW4GAPI StrCatBuffW(u16* dst, const u16* src, i32 n) {
    if (!dst || n <= 0)
        return dst;
    i32 used = string_len_w(dst);
    if (used < n) {
        i32 k = 0;
        while (src && src[k] && used + k < n - 1) {
            dst[used + k] = src[k];
            k++;
        }
        dst[used + k] = 0;
    }
    return dst;
}

char* MEW4GAPI StrNCatA(char* dst, const char* src, i32 n) {
    if (!dst || n <= 0)
        return dst;
    if (src && n > 1)
        strncat(dst, src, (usize)(n - 1));
    return dst;
}

char* MEW4GAPI StrChrA(const char* str, i32 ch) {
    return str ? (char*)strchr(str, ch) : nullptr;
}

char* MEW4GAPI StrRChrA(const char* str, const char* end, i32 ch) {
    if (!str)
        return nullptr;
    const char* last = nullptr;
    for (const char* p = str; (!end || p < end) && *p; ++p)
        if ((u8)*p == (u8)ch)
            last = p;
    return (char*)last;
}

i32 MEW4GAPI StrToIntA(const char* str) {
    return str ? atoi(str) : 0;
}

char* MEW4GAPI StrDupA(const char* str) {
    return str ? strdup(str) : nullptr;
}

u16* MEW4GAPI StrDupW(const u16* str) {
    if (!str)
        return nullptr;
    i32 n = string_len_w(str);
    u16* out = (u16*)malloc(((usize)n + 1) * 2);
    if (out)
        memcpy(out, str, ((usize)n + 1) * 2);
    return out;
}

u32 MEW4GAPI SHInterlockedCompareExchange(u32* dst, u32 exchange, u32 comparand) {
    return (u32)__sync_val_compare_and_swap(dst, comparand, exchange);
}

// ── URL helpers ──────────────────────────────────────────────────────────

static int url_hex(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static bool url_is_unescaped_char(char c) {
    return isalnum((u8)c) || c == '-' || c == '_' || c == '.' || c == '~' || c == '/' ||
           c == ':' || c == '?' || c == '=' || c == '&' || c == '#' || c == '%' || c == '+' ||
           c == '@' || c == '!' || c == '$' || c == '\'' || c == '(' || c == ')' || c == '*' ||
           c == ',' || c == ';';
}

i32 MEW4GAPI UrlCanonicalizeA(const char* url, char* out, u32* out_len, u32 flags) {
    (void)flags;
    if (!url || !out || !out_len)
        return 0x80070057u; // E_INVALIDARG
    char work[2048];
    usize n = strlen(url);
    if (n >= sizeof(work)) return 0x80070057u;
    memcpy(work, url, n + 1);
    for (usize i = 0; i < n; i++)
        if (work[i] == '\\')
            work[i] = '/';
    // Collapse repeated slashes (keep the protocol's "//").
    char compact[2048];
    usize w = 0;
    bool in_scheme = true;
    for (usize i = 0; i < n; i++) {
        if (work[i] == '/' && w && compact[w - 1] == '/' && !in_scheme &&
            !(w >= 2 && compact[w - 2] == ':'))
            continue;
        compact[w++] = work[i];
        if (work[i] == ':')
            in_scheme = false;
    }
    compact[w] = 0;
    // Query strings and fragments are opaque: "."/".." inside them must not
    // be resolved, and their delimiters must survive unchanged.
    char tail[2048];
    tail[0] = 0;
    if (char* delim = strpbrk(compact, "?#")) {
        usize tail_len = strlen(delim);
        if (tail_len >= sizeof(tail))
            return 0x80070057u;
        memcpy(tail, delim, tail_len + 1);
        *delim = 0;
        w = (usize)(delim - compact);
    }
    // Resolve "." and ".." path segments.
    char result[2048];
    usize r = 0;
    const char* p = compact;
    // Preserve "http://host/" prefix so ".." segments cannot erase scheme/authority.
    const char* scheme_end = strstr(compact, "://");
    usize root_min = 0;
    if (scheme_end) {
        usize pre = (usize)(scheme_end - compact) + 3;
        while (pre < w && compact[pre] == '/')
            pre++;
        usize host_end = pre;
        while (host_end < w && compact[host_end] != '/')
            host_end++;
        memcpy(result, compact, host_end);
        r = host_end;
        root_min = host_end;
        p = compact + host_end;
        if (*p == '/') {
            result[r++] = '/';
            root_min = r;
            p++;
        }
    }
    while (*p) {
        const char* start = p;
        while (*p && *p != '/')
            p++;
        usize len = (usize)(p - start);
        bool slash = *p == '/';
        if (slash)
            p++;
        if (len == 1 && start[0] == '.')
            continue;
        if (len == 2 && start[0] == '.' && start[1] == '.') {
            if (r > root_min) {
                if (result[r - 1] == '/')
                    r--;
                while (r > root_min && result[r - 1] != '/')
                    r--;
            }
            continue;
        }
        if (r && result[r - 1] != '/')
            result[r++] = '/';
        if (len) {
            memcpy(result + r, start, len);
            r += len;
        }
    }
    result[r] = 0;
    // Keep an explicit trailing slash.
    if (w && compact[w - 1] == '/' && (r == 0 || result[r - 1] != '/'))
        result[r++] = '/';
    result[r] = 0;
    if (tail[0]) {
        usize tail_len = strlen(tail);
        if (r + tail_len >= sizeof(result))
            return 0x80070057u;
        memcpy(result + r, tail, tail_len + 1);
        r += tail_len;
    }
    u32 need = (u32)r + 1;
    if (*out_len < need) {
        *out_len = need;
        return (i32)0x80004003u; // E_POINTER
    }
    memcpy(out, result, need);
    *out_len = r;
    return 0;
}

i32 MEW4GAPI UrlCombineA(const char* base, const char* relative, char* out, u32* out_len,
                        u32 flags) {
    (void)flags;
    if (!base || !relative || !out || !out_len)
        return 0x80070057u;
    // A relative URL with a scheme is already absolute.
    const char* colon = strstr(relative, "://");
    if (colon) {
        u32 n = (u32)strlen(relative) + 1;
        if (*out_len < n) {
            *out_len = n;
            return (i32)0x80004003u; // E_POINTER
        }
        memcpy(out, relative, n);
        *out_len = n - 1;
        return 0;
    }
    char combined[2048];
    usize bn = strlen(base);
    if (bn >= sizeof(combined))
        return 0x80070057u;
    memcpy(combined, base, bn);
    usize w = bn;
    if (relative[0] == '/') {
        // Root-relative: keep scheme://host from the base.
        const char* scheme = strstr(base, "://");
        if (scheme) {
            const char* slash = strchr(scheme + 3, '/');
            if (slash)
                w = (usize)(slash - base);
        }
    } else if (w && combined[w - 1] != '/' && combined[w - 1] != '\\') {
        const char* scheme = strstr(base, "://");
        const char* path = scheme ? strchr(scheme + 3, '/') : base;
        const char* slash = path ? strrchr(path, '/') : nullptr;
        if (slash) w = (usize)(slash - base) + 1;
        else combined[w++] = '/';
    }
    const char* rel = relative;
    while (rel[0] == '/' && w && combined[w - 1] == '/')
        rel++;
    usize rn = strlen(rel);
    if (w + rn + 1 > sizeof(combined))
        return 0x80070057u;
    memcpy(combined + w, rel, rn + 1);
    return UrlCanonicalizeA(combined, out, out_len, 0);
}

constexpr u32 URL_UNESCAPE_INPLACE_ = 0x00100000u;

i32 MEW4GAPI UrlUnescapeA(char* url, char* out, u32* out_len, u32 flags) {
    if (!url)
        return (i32)0x80070057u;
    bool inplace = (flags & URL_UNESCAPE_INPLACE_) != 0;
    if (!inplace && (!out || !out_len))
        return (i32)0x80070057u;
    char* dst = inplace ? url : out;
    u32 cap = inplace ? (u32)strlen(url) + 1 : *out_len;
    u32 w = 0;
    for (u32 i = 0; url[i]; i++) {
        char c;
        if (url[i] == '%' && url_hex(url[i + 1]) >= 0 && url_hex(url[i + 2]) >= 0) {
            c = (char)((url_hex(url[i + 1]) << 4) | url_hex(url[i + 2]));
            i += 2;
        } else {
            c = url[i];
        }
        if (w + 1 < cap)
            dst[w] = c;
        w++;
    }
    if (w + 1 > cap) {
        if (out_len)
            *out_len = w + 1;
        return (i32)0x80004003u; // E_POINTER
    }
    dst[w] = 0;
    if (out_len)
        *out_len = w;
    return 0;
}

i32 MEW4GAPI UrlUnescapeW(u16* url, u16* out, u32* out_len, u32 flags) {
    if (!url)
        return (i32)0x80070057u;
    bool inplace = (flags & URL_UNESCAPE_INPLACE_) != 0;
    if (!inplace && (!out || !out_len))
        return (i32)0x80070057u;
    char tmp[2048];
    if (utf16_to_utf8(url, -1, tmp, sizeof(tmp)) < 0)
        return (i32)0x80070057u;
    char dst[2048];
    u32 dcap = sizeof(dst);
    i32 hr = UrlUnescapeA(tmp, dst, &dcap, flags & ~URL_UNESCAPE_INPLACE_);
    if (hr != 0) {
        if (hr == (i32)0x80004003u && out_len)
            *out_len = dcap;
        return hr;
    }
    i32 need = utf8_to_utf16(dst, -1, nullptr, 0);
    if (need < 0)
        return (i32)0x80070057u;
    u16* target = inplace ? url : out;
    u32 tcap = inplace ? (u32)string_len_w(url) + 1 : *out_len;
    if ((u32)(need + 1) > tcap) {
        if (out_len)
            *out_len = (u32)(need + 1);
        return (i32)0x80004003u; // E_POINTER
    }
    utf8_to_utf16(dst, -1, target, (i32)tcap);
    if (out_len)
        *out_len = (u32)need;
    return 0;
}

i32 MEW4GAPI UrlEscapeW(const u16* url, u16* out, u32* out_len, u32 flags) {
    (void)flags;
    if (!url || !out || !out_len)
        return (i32)0x80070057u;
    char tmp[2048];
    if (utf16_to_utf8(url, -1, tmp, sizeof(tmp)) < 0)
        return (i32)0x80070057u;
    char esc[6144];
    u32 w = 0;
    for (u32 i = 0; tmp[i]; i++) {
        u8 c = (u8)tmp[i];
        if (url_is_unescaped_char((char)c)) {
            esc[w++] = (char)c;
        } else {
            w += (u32)snprintf(esc + w, sizeof(esc) - w, "%%%02X", c);
        }
        if (w + 4 >= sizeof(esc)) return (i32)0x80004003u; // E_POINTER
    }
    esc[w] = 0;
    i32 need = utf8_to_utf16(esc, -1, nullptr, 0);
    if (need < 0)
        return (i32)0x80070057u;
    if ((u32)(need + 1) > *out_len) {
        *out_len = (u32)(need + 1);
        return (i32)0x80004003u; // E_POINTER
    }
    utf8_to_utf16(esc, -1, out, (i32)*out_len);
    *out_len = (u32)need;
    return 0;
}

// ── Registry helpers ─────────────────────────────────────────────────────

i32 MEW4GAPI SHGetValueA(u32 hkey, const char* subkey, const char* value, u32* type,
                       void* data, u32* size) {
    u32 key = hkey;
    if (subkey && *subkey) {
        key = 0;
        i32 rc = RegOpenKeyExA(hkey, subkey, 0, 0x20019, &key);
        if (rc != 0)
            return rc;
    }
    i32 rc = RegQueryValueExA(key, value, nullptr, type, (u8*)data, size);
    if (subkey && *subkey)
        RegCloseKey(key);
    return rc;
}

i32 MEW4GAPI SHDeleteKeyA(u32 hkey, const char* subkey) {
    if (!subkey || !*subkey)
        return 87; // ERROR_INVALID_PARAMETER
    u32 key = 0;
    i32 rc = RegOpenKeyExA(hkey, subkey, 0, 0x2001f, &key);
    if (rc != 0)
        return rc;
    // Delete children first so the final delete can succeed on an empty key.
    for (;;) {
        char name[256];
        u32 name_size = sizeof(name);
        rc = RegEnumKeyExA(key, 0, name, &name_size, nullptr, nullptr, nullptr, nullptr);
        if (rc != 0)
            break;
        i32 drc = SHDeleteKeyA(key, name);
        if (drc != 0) {
            RegCloseKey(key);
            return drc;
        }
    }
    RegCloseKey(key);
    return RegDeleteKeyA(hkey, subkey);
}

i32 MEW4GAPI SHDeleteKeyW(u32 hkey, const u16* subkey) {
    char tmp[512];
    if (!subkey)
        return 87;
    if (utf16_to_utf8(subkey, -1, tmp, sizeof(tmp)) < 0)
        return 87;
    return SHDeleteKeyA(hkey, tmp);
}

i32 MEW4GAPI SHRegGetUSValueA(const char* subkey, const char* value, u32* type, void* data,
                            u32* size, BOOL ignore_hkcu, void* default_data,
                            u32 default_size) {
    u32 key = ignore_hkcu ? 0x80000002u : 0x80000001u;
    i32 rc = SHGetValueA(key, subkey, value, type, data, size);
    if (rc == 0)
        return 0;
    // Only a missing value falls through to the machine hive. A buffer-size
    // error must reach the caller, or it silently gets a different value.
    if (rc != 2 /* ERROR_FILE_NOT_FOUND */)
        return rc;
    if (!ignore_hkcu) {
        rc = SHGetValueA(0x80000002u, subkey, value, type, data, size);
        if (rc == 0)
            return 0;
        if (rc != 2)
            return rc;
    }
    if (default_data && default_size && size) {
        if (!data) {
            *size = default_size;
            return 0;
        }
        if (*size < default_size) {
            *size = default_size;
            return 234; // ERROR_MORE_DATA
        }
        memcpy(data, default_data, default_size);
        *size = default_size;
        return 0;
    }
    return rc;
}

} // extern "C"

static const ModuleExport g_shlwapi_exports[] = {
    {"PathAddBackslashA", 0, (void*)(uptr)&PathAddBackslashA, nullptr},
    {"PathAddBackslashW", 0, (void*)(uptr)&PathAddBackslashW, nullptr},
    {"PathRemoveArgsA", 0, (void*)(uptr)&PathRemoveArgsA, nullptr},
    {"PathUnquoteSpacesA", 0, (void*)(uptr)&PathUnquoteSpacesA, nullptr},
    {"PathUnquoteSpacesW", 0, (void*)(uptr)&PathUnquoteSpacesW, nullptr},
    {"PathRemoveBackslashA", 0, (void*)(uptr)&PathRemoveBackslashA, nullptr},
    {"PathRemoveExtensionA", 0, (void*)(uptr)&PathRemoveExtensionA, nullptr},
    {"PathRemoveExtensionW", 0, (void*)(uptr)&PathRemoveExtensionW, nullptr},
    {"PathRenameExtensionA", 0, (void*)(uptr)&PathRenameExtensionA, nullptr},
    {"PathRenameExtensionW", 0, (void*)(uptr)&PathRenameExtensionW, nullptr},
    {"PathStripPathA", 0, (void*)(uptr)&PathStripPathA, nullptr},
    {"PathStripPathW", 0, (void*)(uptr)&PathStripPathW, nullptr},
    {"PathFileExistsA", 0, (void*)(uptr)&PathFileExistsA, nullptr},
    {"PathFileExistsW", 0, (void*)(uptr)&PathFileExistsW, nullptr},
    {"PathIsDirectoryA", 0, (void*)(uptr)&PathIsDirectoryA, nullptr},
    {"PathIsDirectoryW", 0, (void*)(uptr)&PathIsDirectoryW, nullptr},
    {"PathCombineA", 0, (void*)(uptr)&PathCombineA, nullptr},
    {"PathCombineW", 0, (void*)(uptr)&PathCombineW, nullptr},
    {"PathRemoveFileSpecA", 0, (void*)(uptr)&PathRemoveFileSpecA, nullptr},
    {"PathRemoveFileSpecW", 0, (void*)(uptr)&PathRemoveFileSpecW, nullptr},
    {"PathFindFileNameA", 0, (void*)(uptr)&PathFindFileNameA, nullptr},
    {"PathFindFileNameW", 0, (void*)(uptr)&PathFindFileNameW, nullptr},
    {"PathFindExtensionA", 0, (void*)(uptr)&PathFindExtensionA, nullptr},
    {"PathFindExtensionW", 0, (void*)(uptr)&PathFindExtensionW, nullptr},
    {"PathIsRelativeA", 0, (void*)(uptr)&PathIsRelativeA, nullptr},
    {"PathIsRelativeW", 0, (void*)(uptr)&PathIsRelativeW, nullptr},
    {"PathAppendA", 0, (void*)(uptr)&PathAppendA, nullptr},
    {"PathAppendW", 0, (void*)(uptr)&PathAppendW, nullptr},
    {"PathIsRootA", 0, (void*)(uptr)&PathIsRootA, nullptr},
    {"PathIsRootW", 0, (void*)(uptr)&PathIsRootW, nullptr},
    {"PathIsUNCA", 0, (void*)(uptr)&PathIsUNCA, nullptr},
    {"PathIsUNCW", 0, (void*)(uptr)&PathIsUNCW, nullptr},
    {"PathIsUNCServerShareA", 0, (void*)(uptr)&PathIsUNCServerShareA, nullptr},
    {"PathIsUNCServerShareW", 0, (void*)(uptr)&PathIsUNCServerShareW, nullptr},
    {"PathIsNetworkPathA", 0, (void*)(uptr)&PathIsNetworkPathA, nullptr},
    {"PathIsNetworkPathW", 0, (void*)(uptr)&PathIsNetworkPathW, nullptr},
    {"PathStripToRootA", 0, (void*)(uptr)&PathStripToRootA, nullptr},
    {"PathStripToRootW", 0, (void*)(uptr)&PathStripToRootW, nullptr},
    {"PathCanonicalizeA", 0, (void*)(uptr)&PathCanonicalizeA, nullptr},
    {"PathCanonicalizeW", 0, (void*)(uptr)&PathCanonicalizeW, nullptr},
    {"PathMatchSpecA", 0, (void*)(uptr)&PathMatchSpecA, nullptr},
    {"PathMatchSpecW", 0, (void*)(uptr)&PathMatchSpecW, nullptr},
    {"PathRemoveBlanksA", 0, (void*)(uptr)&PathRemoveBlanksA, nullptr},
    {"PathRemoveBlanksW", 0, (void*)(uptr)&PathRemoveBlanksW, nullptr},
    {"PathRelativePathToA", 0, (void*)(uptr)&PathRelativePathToA, nullptr},
    {"PathRelativePathToW", 0, (void*)(uptr)&PathRelativePathToW, nullptr},
    {"StrStrA", 0, (void*)(uptr)&StrStrA, nullptr},
    {"StrStrW", 0, (void*)(uptr)&StrStrW, nullptr},
    {"StrStrIA", 0, (void*)(uptr)&StrStrIA, nullptr},
    {"StrStrIW", 0, (void*)(uptr)&StrStrIW, nullptr},
    {"StrRStrIA", 0, (void*)(uptr)&StrRStrIA, nullptr},
    {"StrRStrIW", 0, (void*)(uptr)&StrRStrIW, nullptr},
    {"StrCmpW", 0, (void*)(uptr)&StrCmpW, nullptr},
    {"StrCmpIW", 0, (void*)(uptr)&StrCmpIW, nullptr},
    {"StrCmpNIA", 0, (void*)(uptr)&StrCmpNIA, nullptr},
    {"StrCmpNIW", 0, (void*)(uptr)&StrCmpNIW, nullptr},
    {"StrCmpNCA", 0, (void*)(uptr)&StrCmpNCA, nullptr},
    {"StrCmpNCW", 0, (void*)(uptr)&StrCmpNCW, nullptr},
    {"StrCmpNICA", 0, (void*)(uptr)&StrCmpNICA, nullptr},
    {"StrCmpNICW", 0, (void*)(uptr)&StrCmpNICW, nullptr},
    {"StrCpyNW", 0, (void*)(uptr)&StrCpyNW, nullptr},
    {"StrCatBuffA", 0, (void*)(uptr)&StrCatBuffA, nullptr},
    {"StrCatBuffW", 0, (void*)(uptr)&StrCatBuffW, nullptr},
    {"StrNCatA", 0, (void*)(uptr)&StrNCatA, nullptr},
    {"StrChrA", 0, (void*)(uptr)&StrChrA, nullptr},
    {"StrRChrA", 0, (void*)(uptr)&StrRChrA, nullptr},
    {"StrToIntA", 0, (void*)(uptr)&StrToIntA, nullptr},
    {"StrDupA", 0, (void*)(uptr)&StrDupA, nullptr},
    {"StrDupW", 0, (void*)(uptr)&StrDupW, nullptr},
    {"SHInterlockedCompareExchange", 0, (void*)(uptr)&SHInterlockedCompareExchange, nullptr},
    {"UrlCanonicalizeA", 0, (void*)(uptr)&UrlCanonicalizeA, nullptr},
    {"UrlCombineA", 0, (void*)(uptr)&UrlCombineA, nullptr},
    {"UrlUnescapeA", 0, (void*)(uptr)&UrlUnescapeA, nullptr},
    {"UrlUnescapeW", 0, (void*)(uptr)&UrlUnescapeW, nullptr},
    {"UrlEscapeW", 0, (void*)(uptr)&UrlEscapeW, nullptr},
    {"SHGetValueA", 0, (void*)(uptr)&SHGetValueA, nullptr},
    {"SHDeleteKeyA", 0, (void*)(uptr)&SHDeleteKeyA, nullptr},
    {"SHDeleteKeyW", 0, (void*)(uptr)&SHDeleteKeyW, nullptr},
    {"SHRegGetUSValueA", 0, (void*)(uptr)&SHRegGetUSValueA, nullptr},
};

void shlwapi_init(void) {
    Module* m = module_find("shlwapi.dll");
    if (!m)
        return;
    u32 installed = 0;
    for (u32 i = 0; i < ARRAY_SIZE(g_shlwapi_exports); i++)
        installed += module_add_export(m, g_shlwapi_exports[i].name,
                                       g_shlwapi_exports[i].fn);
    // Fixed shlwapi ordinals (Windows 8.1 and 10; ordinal-only in XP).
    static const ModuleOrdinal ordinals[] = {
        {151, "StrCmpNCA"},
        {152, "StrCmpNCW"},
        {153, "StrCmpNICA"},
        {154, "StrCmpNICW"},
        {219, "QISearch"},
    };
    module_install_ordinals(m, ordinals, (u32)ARRAY_SIZE(ordinals));
    LOG_DEBUG("shlwapi: installed %u path/string exports", installed);
}
