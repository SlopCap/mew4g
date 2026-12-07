#pragma once

#include "core/common.h"

#include <sys/stat.h>
#include <fcntl.h>

// Linux does not fill st_ctime with a creation time: it is the inode change
// time and jumps forward on every write or chmod. Windows keeps ftCreationTime
// fixed, so prefer statx(STATX_BTIME) and fall back to ctime only when the
// filesystem cannot report a birth time.
static inline void mew4g_file_creation_time(const char* path, int fd,
                                            const struct stat* st, i64* sec,
                                            u32* nsec) {
    *sec = (i64)st->st_ctim.tv_sec;
    *nsec = (u32)st->st_ctim.tv_nsec;
#ifdef STATX_BTIME
    struct statx sx;
    int dirfd = AT_FDCWD;
    const char* p = path;
    int flags = AT_STATX_SYNC_AS_STAT;
    if (fd >= 0) {
        dirfd = fd;
        p = "";
        flags |= AT_EMPTY_PATH;
    } else if (!p) {
        return;
    }
    if (statx(dirfd, p, flags, STATX_BTIME, &sx) == 0 &&
        (sx.stx_mask & STATX_BTIME) && sx.stx_btime.tv_sec != 0) {
        *sec = sx.stx_btime.tv_sec;
        *nsec = sx.stx_btime.tv_nsec;
    }
#else
    (void)path;
    (void)fd;
#endif
}
