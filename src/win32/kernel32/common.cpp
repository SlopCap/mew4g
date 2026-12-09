#include "win32/kernel32/internal.h"

mew4g_mutex_t g_file_share_lock = MEW4G_MUTEX_INITIALIZER;
FileObject* g_file_shares;

mew4g_mutex_t g_file_lock_mutex = MEW4G_MUTEX_INITIALIZER;
FileLockRange* g_file_locks;

mew4g_mutex_t g_mapping_names_lock = MEW4G_MUTEX_INITIALIZER;
MappingObj* g_named_mappings = nullptr;


// Non-blocking on the host: a blocking LockFileEx polls this so a terminated
// guest thread can still unwind (see lock_range).
int host_lock(int fd, u64 offset, u64 end, bool exclusive) {
    struct flock fl;
    memset(&fl, 0, sizeof(fl));
    fl.l_type = exclusive ? F_WRLCK : F_RDLCK;
    fl.l_whence = SEEK_SET;
    fl.l_start = (off_t)offset;
    fl.l_len = end == ~0ull ? 0 : (off_t)(end - offset);
    int r;
    do {
        r = fcntl(fd, F_OFD_SETLK, &fl);
    } while (r != 0 && errno == EINTR);
    return r;
}

bool file_lock_conflict(dev_t dev, ino_t ino, u64 offset, u64 end,
                               bool exclusive) {
    for (FileLockRange* l = g_file_locks; l; l = l->next) {
        if (l->dev != dev || l->ino != ino)
            continue;
        if (offset >= l->end || l->offset >= end)
            continue;
        if (exclusive || l->exclusive)
            return true;
    }
    return false;
}

// Called with the last handle to the file object going away.
void file_locks_release(FileObject* f) {
    mew4g_mutex_lock(&g_file_lock_mutex);
    FileLockRange** link = &g_file_locks;
    while (*link) {
        FileLockRange* l = *link;
        if (l->owner != f) {
            link = &l->next;
            continue;
        }
        *link = l->next;
        if (l->lock_fd >= 0)
            close(l->lock_fd);
        free(l);
    }
    mew4g_mutex_unlock(&g_file_lock_mutex);
}

bool file_share_conflict(const struct stat* st, u32 access, u32 share) {
    for (FileObject* f = g_file_shares; f; f = f->share_next) {
        if (f->share_dev == st->st_dev && f->share_ino == st->st_ino &&
            ((access & ~f->share_mode) || (f->share_access & ~share)))
            return true;
    }
    return false;
}

// DeleteFile only needs every open handle to allow FILE_SHARE_DELETE; it does
// not take a share mode of its own.
bool file_delete_blocked(const struct stat* st) {
    for (FileObject* f = g_file_shares; f; f = f->share_next) {
        if (f->share_dev == st->st_dev && f->share_ino == st->st_ino &&
            (4u & ~f->share_mode))
            return true;
    }
    return false;
}

MappingObj* mapping_find_named(const char* name) {
    for (MappingObj* m = g_named_mappings; m; m = m->next_named)
        if (m->name && strcasecmp(m->name, name) == 0)
            return m;
    return nullptr;
}

int prot_from_win32(u32 protect) {
    protect &= 0xff;
    switch (protect) {
    case PAGE_NOACCESS: return PROT_NONE;
    case PAGE_READONLY: return PROT_READ;
    case PAGE_READWRITE:
    case PAGE_WRITECOPY: return PROT_READ | PROT_WRITE;
    case PAGE_EXECUTE: return PROT_EXEC;
    case PAGE_EXECUTE_READ: return PROT_READ | PROT_EXEC;
    case PAGE_EXECUTE_READWRITE:
    case PAGE_EXECUTE_WRITECOPY: return PROT_READ | PROT_WRITE | PROT_EXEC;
    default: return PROT_READ | PROT_WRITE;
    }
}

u32 win32_from_prot(int prot) {
    if (prot == PROT_NONE) return PAGE_NOACCESS;
    if ((prot & (PROT_READ | PROT_WRITE | PROT_EXEC)) == (PROT_READ | PROT_WRITE | PROT_EXEC))
        return PAGE_EXECUTE_READWRITE;
    if ((prot & (PROT_READ | PROT_EXEC)) == (PROT_READ | PROT_EXEC))
        return PAGE_EXECUTE_READ;
    if (prot & PROT_EXEC) return PAGE_EXECUTE;
    if ((prot & (PROT_READ | PROT_WRITE)) == (PROT_READ | PROT_WRITE)) return PAGE_READWRITE;
    if (prot & PROT_READ) return PAGE_READONLY;
    return PAGE_NOACCESS;
}

FileObject* file_from_handle(u32 h) {
    return (FileObject*)handle_get(h, HANDLE_FILE);
}

bool resolve_path(const char* guest, char* host, usize cap, bool for_write) {
    return vfs_resolve(guest, host, cap, for_write);
}

FILETIME ft_from_unix(i64 sec, i64 nsec) {
    // FILETIME counts 100ns units from 1601 and is unsigned; a clock before
    // that (a zeroed FILETIME is 1601-01-01) has no representation, so it
    // clamps to the epoch instead of wrapping to a far-future date.
    i64 raw = (sec + 11644473600ll) * 10000000ll + nsec / 100;
    u64 ticks = raw < 0 ? 0 : (u64)raw;
    FILETIME ft;
    ft.dwLowDateTime = (u32)ticks;
    ft.dwHighDateTime = (u32)(ticks >> 32);
    return ft;
}

u32 attributes_from_mode(u32 mode) {
    if ((mode & S_IFMT) == S_IFDIR)
        return 0x10; // FILE_ATTRIBUTE_DIRECTORY
    if (!(mode & (S_IWUSR | S_IWGRP | S_IWOTH)))
        return 0x20 | 0x01; // FILE_ATTRIBUTE_ARCHIVE | FILE_ATTRIBUTE_READONLY
    return 0x20 | FILE_ATTRIBUTE_NORMAL; // FILE_ATTRIBUTE_ARCHIVE | FILE_ATTRIBUTE_NORMAL
}

bool write_all(int fd, const void* buf, usize len, usize* written) {
    const u8* p = (const u8*)buf;
    usize off = 0;
    while (off < len) {
        ssize_t n = write(fd, p + off, len - off);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            *written = off;
            return false;
        }
        if (n == 0) {
            // A short write must be reported to the guest; otherwise the game
            // believes a save completed when the file is actually truncated.
            *written = off;
            return false;
        }
        off += (usize)n;
    }
    *written = off;
    return true;
}

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

// Pipes and mailslots are host sockets. A peer that closed its end must make
// the guest write fail with an error, not deliver SIGPIPE to the emulator.
bool write_socket_all(int fd, const void* buf, usize len, usize* written) {
    const u8* p = (const u8*)buf;
    usize off = 0;
    while (off < len) {
        ssize_t n = send(fd, p + off, len - off, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            *written = off;
            return false;
        }
        if (n == 0) {
            *written = off;
            return false;
        }
        off += (usize)n;
    }
    *written = off;
    return true;
}

bool read_all(int fd, void* buf, usize len, usize* got) {
    u8* p = (u8*)buf;
    usize off = 0;
    while (off < len) {
        ssize_t n = read(fd, p + off, len - off);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            *got = off;
            return false;
        }
        if (n == 0)
            break;
        off += (usize)n;
    }
    *got = off;
    return true;
}

