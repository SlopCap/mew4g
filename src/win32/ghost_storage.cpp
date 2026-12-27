// Local replacement for GOG Galaxy's GhostRemoteStorage.
//
// Just Cause 2 stores its savegames through GHOST_API.DLL, not through plain
// CreateFile: CSaveManager::GetSaveMetaData opens every slot with
// GhostRemoteStorage::FileExists/GetFileSize, and loading/writing a save goes
// through the same interface. The DLL the game ships detects that no Galaxy
// client is running and falls back to an inert implementation whose
// GetFileSize always returns 1 and whose WriteFile does nothing. The game then
// treats every save as empty: Continue is unavailable, saves never get written
// and the files on disk are left half-updated.
//
// The interface is small (thiscall methods, `this` holds the vtable pointer as
// its first field). Implement it against the VFS so the game's saves live in
// the same drive_c tree as everything else.
//
//   +0x00 write(name, data, length)   -> bool
//   +0x04 get_size(name)              -> u32 (0 on failure)
//   +0x08 read(name, buffer, length)  -> u32 bytes read
//   +0x0c exists(name)                -> bool
//   +0x18 get_space(u32*, u32*)       -> bool

#include "win32/ghost_storage.h"
#include "config.h"

#ifdef MEW4G_NO_GALAXY

// The ghost_api.dll shim is disabled at build time (MEW4G_ENABLE_GALAXY=OFF):
// let the loader bind GHOST_API.DLL's own GhostRemoteStorage instead.
void* ghost_remote_storage_fn(void) {
    return nullptr;
}
void ghost_api_register_builtin(void) {}

#else // !MEW4G_NO_GALAXY

#include "core/common.h"
#include "core/log.h"
#include "module/module.h"
#include "vfs/vfs.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {

struct GhostStorage {
    void** vtable;
};

// The game passes guest paths such as
// "C:/users/user/Documents/My Games/Just Cause 2/Saves\\JustCause2Save00.sav".
static bool host_path(const char* name, char* host, usize cap) {
    return name && *name && vfs_resolve(name, host, cap, true);
}

static i32 MEW4GTHIS ghost_write(void*, const char* name, const void* data, u32 len) {
    if (len && !data)
        return 0;
    char host[1024];
    if (!host_path(name, host, sizeof(host)))
        return 0;
    int fd = open(host, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0)
        return 0;
    const u8* p = (const u8*)data;
    u32 off = 0;
    while (off < len) {
        ssize_t n = write(fd, p + off, len - off);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            close(fd);
            return 0;
        }
        if (n == 0)
            break;
        off += (u32)n;
    }
    close(fd);
    return off == len ? 1 : 0;
}

static u32 MEW4GTHIS ghost_get_size(void*, const char* name) {
    char host[1024];
    if (!host_path(name, host, sizeof(host)))
        return 0;
    struct stat st;
    if (stat(host, &st) != 0 || st.st_size < 0)
        return 0;
    return (u32)st.st_size;
}

static u32 MEW4GTHIS ghost_read(void*, const char* name, void* buffer, u32 len) {
    if (len && !buffer)
        return 0;
    char host[1024];
    if (!host_path(name, host, sizeof(host)))
        return 0;
    int fd = open(host, O_RDONLY);
    if (fd < 0)
        return 0;
    u8* p = (u8*)buffer;
    u32 got = 0;
    while (got < len) {
        ssize_t n = read(fd, p + got, len - got);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (n == 0)
            break;
        got += (u32)n;
    }
    close(fd);
    return got;
}

static i32 MEW4GTHIS ghost_exists(void*, const char* name) {
    char host[1024];
    if (!host_path(name, host, sizeof(host)))
        return 0;
    struct stat st;
    return stat(host, &st) == 0 ? 1 : 0;
}

// Same signature as SteamAPI_WriteMiniDump: the game's crash handler passes the
// exception code, an EXCEPTION_POINTERS pointer and the build id. mew4g has no
// crash-dump writer, so record the event and return.
static void MEW4GCDECL ghost_write_minidump(u32 code, void* info, u32 build) {
    LOG_WARN("ghost_api: WriteMiniDump code=0x%08x info=%p build=%u (no dump written)",
             code, info, build);
}

static i32 MEW4GTHIS ghost_get_space(void*, u32* free_bytes, u32* total_bytes) {
    if (free_bytes)
        *free_bytes = 0x3fffffffu;
    if (total_bytes)
        *total_bytes = 0x7fffffffu;
    return 1;
}

static i32 MEW4GTHIS ghost_delete(void*, const char* name) {
    char host[1024];
    if (!host_path(name, host, sizeof(host)))
        return 0;
    return unlink(host) == 0 ? 1 : 0;
}

// Fallback slots must pop the same number of argument bytes their __thiscall
// caller pushed; returning from a zero-argument stub would leave %esp
// unbalanced. File operations in this interface take a name plus optionally a
// buffer and length.
static i32 MEW4GTHIS ghost_stub_1(void*, const char*) {
    return 0;
}

static i32 MEW4GTHIS ghost_stub_3(void*, const char*, void*, u32) {
    return 0;
}

void* g_ghost_vtable[32] = {};
GhostStorage g_ghost_storage = {g_ghost_vtable};

struct GhostVtableInit {
    GhostVtableInit() {
        for (u32 i = 0; i < ARRAY_SIZE(g_ghost_vtable); i++)
            g_ghost_vtable[i] = (void*)&ghost_stub_3;
        g_ghost_vtable[0] = (void*)&ghost_write;
        g_ghost_vtable[1] = (void*)&ghost_get_size;
        g_ghost_vtable[2] = (void*)&ghost_read;
        g_ghost_vtable[3] = (void*)&ghost_exists;
        g_ghost_vtable[4] = (void*)&ghost_delete;
        g_ghost_vtable[5] = (void*)&ghost_stub_1;
        g_ghost_vtable[6] = (void*)&ghost_get_space;
    }
};
GhostVtableInit g_ghost_vtable_init;

} // namespace

extern "C" void* MEW4GCDECL mew4g_ghost_remote_storage(void) {
    return &g_ghost_storage;
}

void* ghost_remote_storage_fn(void) {
    return (void*)&mew4g_ghost_remote_storage;
}

static const ModuleExport g_ghost_api_exports[] = {
    {"GhostRemoteStorage", 0, (void*)&mew4g_ghost_remote_storage, nullptr},
    {"GhostAPI_WriteMiniDump", 0, (void*)&ghost_write_minidump, nullptr},
};

void ghost_api_register_builtin(void) {
    if (module_find("ghost_api.dll"))
        return;
    module_register_builtin("ghost_api.dll", g_ghost_api_exports,
                            (u32)ARRAY_SIZE(g_ghost_api_exports), 0, nullptr);
}

#endif // MEW4G_NO_GALAXY
