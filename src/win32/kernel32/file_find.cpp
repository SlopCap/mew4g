#include "win32/kernel32/file_find.h"
#include "win32/win32.h"
#include "core/file_time.h"
#include "core/handles.h"
#include "core/log.h"
#include "core/strings.h"
#include "core/teb.h"
#include "core/wildcard.h"
#include "module/module.h"
#include "pe/loader.h"
#include "vfs/vfs.h"

#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>
#include <ctype.h>
#include <sys/stat.h>
#include <strings.h>
#include <errno.h>

constexpr u32 INVALID_FILE_ATTRIBUTES_LOCAL = 0xffffffffu;
constexpr u32 ERROR_NO_MORE_FILES_LOCAL = 18;

struct FindObj {
    DIR* dir;
    bool empty; // existing directory with no entries; dir may be null
    bool at_root; // drive root: "." and ".." refer back to the root itself
    char pattern[256];
    char host_dir[1024];
    char last_name[1024]; // full UTF-8 name, for the wide API's conversion
};

static void unix_to_filetime(i64 sec, u32 nsec, FILETIME* ft) {
    // A pre-1601 timestamp (all of them are below the Unix epoch) has no
    // unsigned FILETIME representation, so clamp to the epoch instead of
    // wrapping to a far-future date.
    i64 raw = (sec + 11644473600ll) * 10000000ll + (i64)(nsec / 100);
    u64 ticks = raw < 0 ? 0 : (u64)raw;
    ft->dwLowDateTime = (u32)ticks;
    ft->dwHighDateTime = (u32)(ticks >> 32);
}

// Must agree with GetFileAttributesA/GetFileAttributesExA: directories report
// FILE_ATTRIBUTE_DIRECTORY, regular files report FILE_ATTRIBUTE_ARCHIVE (plus
// FILE_ATTRIBUTE_READONLY when the host file has no write bit). Never combine
// FILE_ATTRIBUTE_NORMAL with other flags.
static u32 attributes_from_mode(u32 mode) {
    if ((mode & S_IFMT) == S_IFDIR)
        return 0x10; // FILE_ATTRIBUTE_DIRECTORY
    if (!(mode & (S_IWUSR | S_IWGRP | S_IWOTH)))
        return 0x20 | 0x01; // FILE_ATTRIBUTE_ARCHIVE | FILE_ATTRIBUTE_READONLY
    return 0x20;            // FILE_ATTRIBUTE_ARCHIVE
}

static void fill_data(const char* host_dir, const char* name, WIN32_FIND_DATAA* data) {
    memset(data, 0, sizeof(*data));
    char path[1200];
    snprintf(path, sizeof(path), "%s/%s", host_dir, name);
    struct stat st;
    if (stat(path, &st) == 0) {
        data->dwFileAttributes = attributes_from_mode(st.st_mode);
        i64 created_sec = 0;
        u32 created_nsec = 0;
        mew4g_file_creation_time(path, -1, &st, &created_sec, &created_nsec);
        unix_to_filetime(created_sec, created_nsec, &data->ftCreationTime);
        unix_to_filetime((i64)st.st_atim.tv_sec, (u32)st.st_atim.tv_nsec,
                         &data->ftLastAccessTime);
        unix_to_filetime((i64)st.st_mtim.tv_sec, (u32)st.st_mtim.tv_nsec,
                         &data->ftLastWriteTime);
        if (!S_ISDIR(st.st_mode)) {
            data->nFileSizeHigh = (u32)((u64)st.st_size >> 32);
            data->nFileSizeLow = (u32)st.st_size;
        }
    }
    utf8_to_acp(name, -1, data->cFileName, (i32)sizeof(data->cFileName));
}

static FindObj* find_from(u32 h) {
    return (FindObj*)handle_get(h, HANDLE_FIND);
}

static FindObj* find_open(const char* pattern, WIN32_FIND_DATAA* data, u32* error) {
    if (!pattern || !data) {
        *error = ERROR_INVALID_PARAMETER;
        return nullptr;
    }
    char guest_dir[1024];
    const char* slash = nullptr;
    for (const char* p = pattern; *p; p++) {
        if (*p == '\\' || *p == '/')
            slash = p;
    }
    // "C:name" is relative to drive C's current directory, not a file named
    // "C:name" in the process current directory.
    if (!slash && isalpha((unsigned char)pattern[0]) && pattern[1] == ':' && pattern[2]) {
        const char* cwd = vfs_cwd();
        if (tolower((unsigned char)pattern[0]) != tolower((unsigned char)cwd[0])) {
            *error = ERROR_PATH_NOT_FOUND;
            return nullptr;
        }
        char joined[1024];
        int n = snprintf(joined, sizeof(joined), "%s\\%s", cwd, pattern + 2);
        if (n < 0 || (usize)n >= sizeof(joined)) {
            *error = 206; // ERROR_FILENAME_EXCED_RANGE
            return nullptr;
        }
        return find_open(joined, data, error);
    }
    if (slash) {
        usize n = (usize)(slash - pattern);
        if (n >= sizeof(guest_dir)) {
            *error = 206; // ERROR_FILENAME_EXCED_RANGE
            return nullptr;
        }
        memcpy(guest_dir, pattern, n);
        guest_dir[n] = 0;
        if (n == 0)
            strcpy(guest_dir, "\\");
        else if (n == 2 && pattern[1] == ':') {
            guest_dir[2] = '\\';
            guest_dir[3] = 0;
        }
    } else {
        strcpy(guest_dir, ".");
    }
    const char* pat = slash ? slash + 1 : pattern;
    if (strlen(pat) >= sizeof(FindObj::pattern)) {
        *error = 206; // ERROR_FILENAME_EXCED_RANGE
        return nullptr;
    }

    char host_dir[1024];
    if (!vfs_resolve(guest_dir, host_dir, sizeof(host_dir), false)) {
        *error = ERROR_PATH_NOT_FOUND;
        return nullptr;
    }
    // At the drive root ".." is the root itself; Windows does not enumerate
    // the two dot entries there (it does everywhere else).
    char root_host[1024];
    bool at_root = vfs_resolve("\\", root_host, sizeof(root_host), false) &&
                   strcmp(root_host, host_dir) == 0;
    DIR* d = opendir(host_dir);
    if (!d) {
        *error = errno == EACCES ? ERROR_ACCESS_DENIED :
                 errno == ENOTDIR ? 267 /* ERROR_DIRECTORY */ : ERROR_PATH_NOT_FOUND;
        return nullptr;
    }
    FindObj* f = (FindObj*)calloc(1, sizeof(FindObj));
    if (!f) {
        closedir(d);
        *error = ERROR_NOT_ENOUGH_MEMORY;
        return nullptr;
    }
    f->dir = d;
    strncpy(f->pattern, pat, sizeof(f->pattern) - 1);
    usize hn = strlen(host_dir);
    if (hn >= sizeof(f->host_dir))
        hn = sizeof(f->host_dir) - 1;
    memcpy(f->host_dir, host_dir, hn);
    f->host_dir[hn] = 0;
    f->at_root = at_root;

    // Windows returns the "." and ".." entries when the pattern matches them.
    // MSVC's std::filesystem relies on this: on an empty directory it still
    // gets a valid find handle for ".", so directory iteration succeeds with
    // zero entries instead of failing with ERROR_FILE_NOT_FOUND.
    struct dirent* de;
    while ((de = readdir(d)) != nullptr) {
        if (f->at_root && de->d_name[0] == '.' &&
            (de->d_name[1] == 0 || (de->d_name[1] == '.' && de->d_name[2] == 0)))
            continue;
        if (!win32_wildcard_match(f->pattern, de->d_name))
            continue;
        strncpy(f->last_name, de->d_name, sizeof(f->last_name) - 1);
        fill_data(host_dir, de->d_name, data);
        return f;
    }
    closedir(d);
    free(f);
    *error = ERROR_FILE_NOT_FOUND;
    return nullptr;
}

extern "C" {

static u32 find_first_utf8(const char* pattern, WIN32_FIND_DATAA* data,
                           char* utf8_name_out = nullptr, usize utf8_name_cap = 0) {
    u32 error = ERROR_FILE_NOT_FOUND;
    FindObj* f = find_open(pattern, data, &error);
    if (!f) {
        teb_set_last_error(error);
        return 0xffffffffu;
    }
    if (utf8_name_out && utf8_name_cap) {
        strncpy(utf8_name_out, f->last_name, utf8_name_cap - 1);
        utf8_name_out[utf8_name_cap - 1] = 0;
    }
    u32 h = handle_alloc(HANDLE_FIND, f);
    if (!h) {
        closedir(f->dir);
        free(f);
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return 0xffffffffu;
    }
    return h;
}

u32 MEW4GAPI FindFirstFileA(const char* pattern, WIN32_FIND_DATAA* data) {
    if (!pattern || !data) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0xffffffffu;
    }
    char pat[1024];
    if (acp_to_utf8(pattern, -1, pat, sizeof(pat)) >= (i32)sizeof(pat)) {
        teb_set_last_error(206); // ERROR_FILENAME_EXCED_RANGE
        return 0xffffffffu;
    }
    return find_first_utf8(pat, data);
}

u32 MEW4GAPI FindFirstFileW(const u16* pattern, WIN32_FIND_DATAW* data) {
    if (!pattern || !data) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0xffffffffu;
    }
    char pat[1024];
    char utf8_name[1024];
    WIN32_FIND_DATAA a;
    if (utf16_to_utf8(pattern, -1, pat, sizeof(pat)) >= (i32)sizeof(pat)) {
        teb_set_last_error(206); // ERROR_FILENAME_EXCED_RANGE
        return 0xffffffffu;
    }
    u32 h = find_first_utf8(pat, &a, utf8_name, sizeof(utf8_name));
    if (h != 0xffffffffu) {
        memset(data, 0, sizeof(*data));
        data->dwFileAttributes = a.dwFileAttributes;
        data->ftCreationTime = a.ftCreationTime;
        data->ftLastAccessTime = a.ftLastAccessTime;
        data->ftLastWriteTime = a.ftLastWriteTime;
        data->nFileSizeHigh = a.nFileSizeHigh;
        data->nFileSizeLow = a.nFileSizeLow;
        utf8_to_utf16(utf8_name, -1, data->cFileName, 260);
    }
    return h;
}

// FindFirstFileEx is the newer enumeration API. Modern MSVC's
// std::filesystem::directory_iterator uses it exclusively, so a missing
// implementation makes every directory scan fail (GOG's ghost_api aborts
// on it). Only the standard info level and name-match search are meaningful
// here; basic info uses the same WIN32_FIND_DATA layout.
u32 MEW4GAPI FindFirstFileExA(const char* pattern, i32 info_level, void* data,
                              i32 search_op, const void* filter, u32 flags) {
    (void)filter;
    (void)flags;
    if (!data || (info_level != 0 && info_level != 1)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0xffffffffu;
    }
    // 0 = FindExSearchNameMatch, 1 = FindExSearchLimitToDirectories (advisory
    // filtering only, so returning every match is allowed).
    if (search_op != 0 && search_op != 1) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0xffffffffu;
    }
    return FindFirstFileA(pattern, (WIN32_FIND_DATAA*)data);
}

u32 MEW4GAPI FindFirstFileExW(const u16* pattern, i32 info_level, void* data,
                              i32 search_op, const void* filter, u32 flags) {
    (void)filter;
    (void)flags;
    if (!data || (info_level != 0 && info_level != 1)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0xffffffffu;
    }
    if (search_op != 0 && search_op != 1) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0xffffffffu;
    }
    return FindFirstFileW(pattern, (WIN32_FIND_DATAW*)data);
}

static BOOL find_next_utf8(u32 handle, WIN32_FIND_DATAA* data,
                           char* utf8_name_out = nullptr, usize utf8_name_cap = 0) {
    FindObj* f = find_from(handle);
    if (!f) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    if (!data) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    if (f->empty || !f->dir) {
        teb_set_last_error(ERROR_NO_MORE_FILES_LOCAL);
        return FALSE_;
    }
    struct dirent* de;
    while ((de = readdir(f->dir)) != nullptr) {
        if (f->at_root && de->d_name[0] == '.' &&
            (de->d_name[1] == 0 || (de->d_name[1] == '.' && de->d_name[2] == 0)))
            continue;
        if (!win32_wildcard_match(f->pattern, de->d_name))
            continue;
        strncpy(f->last_name, de->d_name, sizeof(f->last_name) - 1);
        f->last_name[sizeof(f->last_name) - 1] = 0;
        if (utf8_name_out && utf8_name_cap) {
            strncpy(utf8_name_out, de->d_name, utf8_name_cap - 1);
            utf8_name_out[utf8_name_cap - 1] = 0;
        }
        fill_data(f->host_dir, de->d_name, data);
        return TRUE_;
    }
    teb_set_last_error(ERROR_NO_MORE_FILES_LOCAL);
    return FALSE_;
}

BOOL MEW4GAPI FindNextFileA(u32 handle, WIN32_FIND_DATAA* data) {
    return find_next_utf8(handle, data);
}

BOOL MEW4GAPI FindNextFileW(u32 handle, WIN32_FIND_DATAW* data) {
    if (!data) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    WIN32_FIND_DATAA a;
    char utf8_name[1024];
    if (!find_next_utf8(handle, &a, utf8_name, sizeof(utf8_name)))
        return FALSE_;
    memset(data, 0, sizeof(*data));
    data->dwFileAttributes = a.dwFileAttributes;
    data->ftCreationTime = a.ftCreationTime;
    data->ftLastAccessTime = a.ftLastAccessTime;
    data->ftLastWriteTime = a.ftLastWriteTime;
    data->nFileSizeHigh = a.nFileSizeHigh;
    data->nFileSizeLow = a.nFileSizeLow;
    utf8_to_utf16(utf8_name, -1, data->cFileName, 260);
    return TRUE_;
}

BOOL MEW4GAPI FindClose(u32 handle) {
    void* ptr = nullptr;
    if (!handle_close(handle, &ptr, nullptr, HANDLE_NONE, false, HANDLE_FIND)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    FindObj* f = (FindObj*)ptr;
    if (f->dir)
        closedir(f->dir);
    free(f);
    return TRUE_;
}

extern BOOL MEW4GAPI MoveFileExA(const char* from, const char* to, u32 flags);
extern BOOL MEW4GAPI CopyFileExA(const char* from, const char* to, u32 progress, void* data,
                                 BOOL* cancel, u32 flags);
extern BOOL MEW4GAPI MoveFileExW(const u16* from, const u16* to, u32 flags);
extern BOOL MEW4GAPI CopyFileExW(const u16* from, const u16* to, u32 progress, void* data,
                                 BOOL* cancel, u32 flags);

BOOL MEW4GAPI MoveFileA(const char* from, const char* to) {
    return MoveFileExA(from, to, 2 /* MOVEFILE_COPY_ALLOWED */);
}

BOOL MEW4GAPI MoveFileW(const u16* from, const u16* to) {
    return MoveFileExW(from, to, 2 /* MOVEFILE_COPY_ALLOWED */);
}

BOOL MEW4GAPI CopyFileA(const char* from, const char* to, BOOL fail_if_exists) {
    return CopyFileExA(from, to, 0, nullptr, nullptr, fail_if_exists ? 1 : 0);
}

BOOL MEW4GAPI CopyFileW(const u16* from, const u16* to, BOOL fail_if_exists) {
    return CopyFileExW(from, to, 0, nullptr, nullptr, fail_if_exists ? 1 : 0);
}

static BOOL remove_directory_utf8(const char* path) {
    char host[1024];
    if (!vfs_resolve(path, host, sizeof(host), true)) {
        teb_set_last_error(ERROR_PATH_NOT_FOUND);
        return FALSE_;
    }
    if (rmdir(host) != 0) {
        switch (errno) {
        case ENOENT: teb_set_last_error(ERROR_PATH_NOT_FOUND); break;
        case ENOTEMPTY:
        case EEXIST: teb_set_last_error(ERROR_DIR_NOT_EMPTY); break;
        case EACCES:
        case EPERM: teb_set_last_error(ERROR_ACCESS_DENIED); break;
        default: teb_set_last_error(ERROR_ACCESS_DENIED); break;
        }
        return FALSE_;
    }
    return TRUE_;
}

BOOL MEW4GAPI RemoveDirectoryA(const char* path) {
    if (!path) { teb_set_last_error(ERROR_INVALID_PARAMETER); return FALSE_; }
    char tmp[1024];
    if (acp_to_utf8(path, -1, tmp, sizeof(tmp)) >= (i32)sizeof(tmp)) {
        teb_set_last_error(206); // ERROR_FILENAME_EXCED_RANGE
        return FALSE_;
    }
    return remove_directory_utf8(tmp);
}

BOOL MEW4GAPI RemoveDirectoryW(const u16* path) {
    if (!path) { teb_set_last_error(ERROR_INVALID_PARAMETER); return FALSE_; }
    char tmp[1024];
    if (utf16_to_utf8(path, -1, tmp, sizeof(tmp)) >= (i32)sizeof(tmp)) {
        teb_set_last_error(206); // ERROR_FILENAME_EXCED_RANGE
        return FALSE_;
    }
    return remove_directory_utf8(tmp);
}

} // extern "C"

static const ModuleExport g_find_exports[] = {
    {"FindFirstFileA", 0, (void*)(uptr)&FindFirstFileA, nullptr},
    {"FindFirstFileW", 0, (void*)(uptr)&FindFirstFileW, nullptr},
    {"FindFirstFileExA", 0, (void*)(uptr)&FindFirstFileExA, nullptr},
    {"FindFirstFileExW", 0, (void*)(uptr)&FindFirstFileExW, nullptr},
    {"FindNextFileA", 0, (void*)(uptr)&FindNextFileA, nullptr},
    {"FindNextFileW", 0, (void*)(uptr)&FindNextFileW, nullptr},
    {"FindClose", 0, (void*)(uptr)&FindClose, nullptr},
    {"MoveFileA", 0, (void*)(uptr)&MoveFileA, nullptr},
    {"MoveFileW", 0, (void*)(uptr)&MoveFileW, nullptr},
    {"CopyFileA", 0, (void*)(uptr)&CopyFileA, nullptr},
    {"CopyFileW", 0, (void*)(uptr)&CopyFileW, nullptr},
    {"RemoveDirectoryA", 0, (void*)(uptr)&RemoveDirectoryA, nullptr},
    {"RemoveDirectoryW", 0, (void*)(uptr)&RemoveDirectoryW, nullptr},
};

void file_find_init(void) {
    Module* m = module_find("kernel32.dll");
    if (!m)
        return;
    u32 installed = 0;
    for (u32 i = 0; i < (u32)ARRAY_SIZE(g_find_exports); i++)
        installed += module_set_export_fn(m, g_find_exports[i].name, g_find_exports[i].fn);
    LOG_DEBUG("kernel32: installed %u file/find exports", installed);
}
