#include "win32/kernel32/internal.h"
#include "config.h"

extern "C" {


// The default standard handles are the Win32 pseudo-handle constants, which
// ReadFile/WriteFile already map to fds 0/1/2. SetStdHandle replaces them with
// a real handle so guest redirection (e.g. logging to a file) takes effect.
static u32 g_std_handles[3] = {(u32)(i32)-10, (u32)(i32)-11, (u32)(i32)-12};

u32 MEW4GAPI GetStdHandle(u32 nStdHandle) {
    switch (nStdHandle) {
    case STD_INPUT_HANDLE:
        return g_std_handles[0];
    case STD_OUTPUT_HANDLE:
        return g_std_handles[1];
    case STD_ERROR_HANDLE:
        return g_std_handles[2];
    default:
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return kInvalidHandleValue;
    }
}

BOOL MEW4GAPI SetStdHandle(u32 nStdHandle, u32 handle) {
    u32 slot;
    switch (nStdHandle) {
    case STD_INPUT_HANDLE: slot = 0; break;
    case STD_OUTPUT_HANDLE: slot = 1; break;
    case STD_ERROR_HANDLE: slot = 2; break;
    default:
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    // NULL clears the handle, like Windows. The default pseudo-handles and the
    // process/thread pseudo-handles are accepted without a table entry.
    if (handle && !handle_get_any(handle, nullptr) &&
        handle != 0xffffffffu && handle != 0xfffffffeu &&
        handle != (u32)(i32)-10 && handle != (u32)(i32)-11 &&
        handle != (u32)(i32)-12) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    g_std_handles[slot] = handle;
    return TRUE_;
}

u32 MEW4GAPI GetFileType(u32 hFile) {
    if ((i32)hFile == -10 || (i32)hFile == -11 || (i32)hFile == -12)
        return FILE_TYPE_CHAR;
    FileRef fref(hFile);
    FileObject* f = fref.ptr;
    if (!f) {
        if (handle_get(hFile, HANDLE_SOCKET))
            return FILE_TYPE_PIPE;
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FILE_TYPE_UNKNOWN;
    }
    if (f->is_pipe || f->is_mailslot)
        return FILE_TYPE_PIPE;
    return f->console ? FILE_TYPE_CHAR : FILE_TYPE_DISK;
}

u32 file_error_from_errno(int err);

BOOL MEW4GAPI WriteFile(u32 hFile, const void* lpBuffer, u32 nBytes, u32* lpWritten,
                      void* lpOverlapped) {
    Overlapped32* ov = (Overlapped32*)lpOverlapped;
    FileRef fref(hFile);
    FileObject* wf = fref.ptr;
    usize written = 0;
    int fd = -1;
    if ((i32)hFile == -11)
        fd = 1;
    else if ((i32)hFile == -12)
        fd = 2;
    else if ((i32)hFile == -10)
        fd = 0;
    else {
        if (!wf) {
            teb_set_last_error(ERROR_INVALID_HANDLE);
            return FALSE_;
        }
        fd = wf->fd;
    }
    bool ok;
    const bool pipe_like = wf && (wf->is_pipe || wf->pipe || wf->is_mailslot);
    if (wf && wf->overlapped && !ov) {
        // An overlapped handle requires an OVERLAPPED structure.
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    if (wf && wf->is_pipe && wf->overlapped && ov) {
        if (lpWritten) *lpWritten = 0;
        if (!pending_pipe_submit(hFile, fd, ov, (void*)lpBuffer, nBytes, true, 0)) {
            teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY); return FALSE_;
        }
        teb_set_last_error(997); return FALSE_;
    }
    if (pipe_like)
        LOG_DEBUG("pipe write fd=%d req=%u", fd, nBytes);
    // Win32 honours the OVERLAPPED offset on both overlapped and synchronous
    // disk file handles; pipes and mailslots are not seekable.
    bool use_offset = ov && wf && !pipe_like;
    errno = 0; // a short write or EOF path does not set errno
#if MEW4G_HIDE_GUEST_STDIO
    if (fd == 1 || fd == 2 || (wf && wf->console)) {
        written = nBytes;
        ok = true;
    } else
#endif
    if (use_offset) {
        u64 off = ((u64)ov->offset_high << 32) | ov->offset;
        ok = true;
        while (written < nBytes) {
            ssize_t w = pwrite(fd, (const u8*)lpBuffer + written, nBytes - written,
                               (off_t)(off + written));
            if (w < 0) {
                if (errno == EINTR)
                    continue;
                ok = false;
                break;
            }
            if (w == 0) {
                // No progress: report the short write instead of claiming the
                // whole buffer was saved.
                ok = written == nBytes;
                break;
            }
            written += (usize)w;
        }
        if (!wf->overlapped)
            lseek(fd, (off_t)(off + written), SEEK_SET);
    } else if (pipe_like) {
        ok = write_socket_all(fd, lpBuffer, nBytes, &written);
    } else {
        ok = write_all(fd, lpBuffer, nBytes, &written);
    }
    int io_errno = ok ? 0 : errno;
    u32 error = 0;
    if (!ok)
        error = pipe_like ? ERROR_BROKEN_PIPE
                          : (io_errno ? file_error_from_errno(io_errno) : ERROR_ACCESS_DENIED);
    if (lpWritten)
        *lpWritten = (u32)written;
    if (ov) {
        ov->internal = ok ? 0 : (error == ERROR_BROKEN_PIPE ? 0xC000014Bu : 0xC0000001u);
        ov->internal_high = (u32)written;
        u32 ev = ov->event & ~1u;
        if (ev)
            SetEvent(ev);
        bool skip_iocp = (ov->event & 1u) != 0 ||
                         (ok && wf && (wf->completion_modes & 1u));
        if (wf && wf->overlapped && !skip_iocp)
            iocp_complete(hFile, ov, (u32)written, error);
    }
    if (!ok) {
        teb_set_last_error(error);
        return FALSE_;
    }
    return TRUE_;
}

BOOL MEW4GAPI ReadFile(u32 hFile, void* lpBuffer, u32 nBytes, u32* lpRead, void* lpOverlapped) {
    Overlapped32* ov = (Overlapped32*)lpOverlapped;
    FileRef fref(hFile);
    FileObject* rf = fref.ptr;
    if (ov) {
        LOG_DEBUG("READ OVL handle=%08x off=%08x:%08x ev=%08x n=%u",
                  hFile, ov->offset, ov->offset_high, ov->event, nBytes);
    }
    usize got = 0;
    int fd = -1;
    if ((i32)hFile == -10)
        fd = 0;
    else {
        if (!rf) {
            teb_set_last_error(ERROR_INVALID_HANDLE);
            return FALSE_;
        }
        fd = rf->fd;
    }
    if (rf && rf->overlapped && !ov) {
        // An overlapped handle requires an OVERLAPPED structure.
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    if (rf && rf->is_pipe && rf->overlapped && ov) {
        if (lpRead) *lpRead = 0;
        if (!pending_pipe_submit(hFile, fd, ov, lpBuffer, nBytes, false, 0)) {
            teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY); return FALSE_;
        }
        teb_set_last_error(997); return FALSE_;
    }
    bool ok;
    bool pipe_broken = false;
    bool eof_error = false;
    errno = 0; // a short read at EOF does not set errno
    if (rf && (rf->is_pipe || rf->pipe || rf->is_mailslot)) {
        // A pipe read returns what is currently in the pipe; it must not wait
        // for the requested length like read_all does. Mailslot reads return one
        // datagram and honour the slot's read timeout.
        if (rf->is_mailslot && rf->is_server && rf->mailslot && rf->mailslot->read_timeout &&
            rf->mailslot->read_timeout != 0xffffffffu) {
            u32 ms = rf->mailslot->read_timeout;
            int wait = ms > 0x7fffffffu ? -1 : (int)ms;
            struct pollfd pfd = {fd, POLLIN, 0};
            int pr;
            do {
                pr = poll(&pfd, 1, wait);
            } while (pr < 0 && errno == EINTR);
            if (pr == 0) {
                if (lpRead)
                    *lpRead = 0;
                teb_set_last_error(ERROR_SEM_TIMEOUT);
                return FALSE_;
            }
        }
        if (nBytes == 0) {
            // ReadFile of zero bytes succeeds without touching the pipe.
            got = 0;
            ok = true;
        } else {
            ssize_t r;
            do {
                r = read(fd, lpBuffer, nBytes);
            } while (r < 0 && errno == EINTR);
            LOG_DEBUG("pipe read fd=%d req=%u r=%d errno=%d", fd, nBytes, (int)r, errno);
            if (r > 0) {
                got = (usize)r;
                ok = true;
            } else if (r == 0) {
                got = 0;
                ok = false;
                pipe_broken = true;
            } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
                // A synchronous pipe read must block until data or EOF arrives;
                // reporting success with zero bytes is read as EOF.
                struct pollfd pfd = {fd, POLLIN, 0};
                int pr;
                do {
                    pr = poll(&pfd, 1, -1);
                } while (pr < 0 && errno == EINTR);
                if (pr > 0) {
                    do {
                        r = read(fd, lpBuffer, nBytes);
                    } while (r < 0 && errno == EINTR);
                    if (r > 0) {
                        got = (usize)r;
                        ok = true;
                    } else if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                        got = 0;
                        ok = true;
                    } else {
                        got = 0;
                        ok = false;
                        pipe_broken = true;
                    }
                } else {
                    got = 0;
                    ok = false;
                    pipe_broken = true;
                }
            } else {
                got = 0;
                ok = false;
                pipe_broken = true;
            }
        }
    } else {
        // Win32 honours the OVERLAPPED offset on both overlapped and
        // synchronous disk file handles.
        bool use_offset = ov && rf;
        if (use_offset) {
            u64 off = ((u64)ov->offset_high << 32) | ov->offset;
            ok = true;
            while (got < nBytes) {
                ssize_t r = pread(fd, (u8*)lpBuffer + got, nBytes - got,
                                  (off_t)(off + got));
                if (r < 0) {
                    if (errno == EINTR)
                        continue;
                    ok = false;
                    break;
                }
                if (r == 0)
                    break;
                got += (usize)r;
            }
            if (!rf->overlapped)
                lseek(fd, (off_t)(off + got), SEEK_SET);
            if (ok && rf->overlapped && nBytes > 0 && got == 0) {
                ok = false;
                eof_error = true;
            }
        } else {
            ok = read_all(fd, lpBuffer, nBytes, &got);
        }
    }
    int io_errno = ok ? 0 : errno;
    u32 error = 0;
    if (!ok)
        error = eof_error ? ERROR_HANDLE_EOF
              : pipe_broken ? ERROR_BROKEN_PIPE
                            : (io_errno ? file_error_from_errno(io_errno) : ERROR_ACCESS_DENIED);
    if (lpRead)
        *lpRead = (u32)got;
    if (ov) {
        ov->internal = ok ? 0
                     : eof_error ? 0xC0000011u
                     : pipe_broken ? 0xC000014Bu
                     : 0xC0000001u;
        ov->internal_high = (u32)got;
        u32 ev = ov->event & ~1u;
        if (ev)
            SetEvent(ev);
        bool skip_iocp = (ov->event & 1u) != 0 ||
                         (ok && rf && (rf->completion_modes & 1u));
        if (rf && rf->overlapped && !skip_iocp)
            iocp_complete(hFile, ov, (u32)got, error);
    }
    if (!ok) {
        teb_set_last_error(error);
        return FALSE_;
    }
    return TRUE_;
}

BOOL MEW4GAPI GetOverlappedResult(u32 hFile, void* lpOverlapped,
                                  u32* transferred, BOOL wait) {
    (void)hFile;
    if (!lpOverlapped) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    Overlapped32* ov = (Overlapped32*)lpOverlapped;
    if (transferred)
        *transferred = ov->internal_high;
    if (__atomic_load_n(&ov->internal, __ATOMIC_ACQUIRE) == 0x103u) {
        if (!wait) { teb_set_last_error(996 /* ERROR_IO_INCOMPLETE */); return FALSE_; }
        while (__atomic_load_n(&ov->internal, __ATOMIC_ACQUIRE) == 0x103u) {
            thread_check_terminate();
            time_sleep_ms(1);
        }
        if (transferred) *transferred = ov->internal_high;
    }
    if ((i32)ov->internal < 0) {
        u32 status = __atomic_load_n(&ov->internal, __ATOMIC_ACQUIRE);
        teb_set_last_error(status == 0xc0000011u ? ERROR_HANDLE_EOF :
                           status == 0xc0000120u ? ERROR_OPERATION_ABORTED :
                           status == 0xc000014bu ? ERROR_BROKEN_PIPE : ERROR_ACCESS_DENIED);
        return FALSE_;
    }
    return TRUE_;
}

u32 MEW4GAPI SetFilePointer(u32 hFile, i32 lDistanceToMove, i32* lpDistanceToMoveHigh,
                          u32 dwMoveMethod) {
    FileRef fref(hFile);
    FileObject* f = fref.ptr;
    if (!f) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return INVALID_SET_FILE_POINTER;
    }
    if (dwMoveMethod != FILE_BEGIN && dwMoveMethod != FILE_CURRENT && dwMoveMethod != FILE_END) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return INVALID_SET_FILE_POINTER;
    }
    i64 dist = lDistanceToMove;
    if (lpDistanceToMoveHigh)
        dist = (i64)(((u64)(u32)*lpDistanceToMoveHigh << 32) | (u32)lDistanceToMove);
    if ((i64)(off_t)dist != dist) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return INVALID_SET_FILE_POINTER;
    }
    int whence = dwMoveMethod == FILE_BEGIN ? SEEK_SET : dwMoveMethod == FILE_END ? SEEK_END : SEEK_CUR;
    off_t r = lseek(f->fd, (off_t)dist, whence);
    if (r < 0) {
        // lseek reports EINVAL for a resulting negative position.
        teb_set_last_error(errno == EINVAL && dist < 0 ? 131 /* ERROR_NEGATIVE_SEEK */
                                                       : ERROR_INVALID_PARAMETER);
        return INVALID_SET_FILE_POINTER;
    }
    if (lpDistanceToMoveHigh)
        *lpDistanceToMoveHigh = (i32)((u64)r >> 32);
    teb_set_last_error(0);
    return (u32)r;
}

BOOL MEW4GAPI SetFilePointerEx(u32 hFile, i64 dist, i64* newpos, u32 method) {
    FileRef fref(hFile);
    FileObject* f = fref.ptr;
    if (!f) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    if (method != FILE_BEGIN && method != FILE_CURRENT && method != FILE_END) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    if ((i64)(off_t)dist != dist) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    int whence = method == FILE_BEGIN ? SEEK_SET : method == FILE_END ? SEEK_END : SEEK_CUR;
    off_t r = lseek(f->fd, (off_t)dist, whence);
    if (r < 0) {
        teb_set_last_error(errno == EINVAL && dist < 0 ? 131 /* ERROR_NEGATIVE_SEEK */
                                                       : ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    if (newpos)
        *newpos = (i64)r;
    teb_set_last_error(0);
    return TRUE_;
}

static struct timespec filetime_to_timespec(i64 ticks) {
    struct timespec ts;
    i64 sec = ticks / 10000000ll;
    i64 rem = ticks % 10000000ll;
    // FILETIME is unsigned: a pre-1970 value (including the zeroed struct that
    // SetFileTime is often given) made tv_nsec negative, and the resulting
    // timespec was rejected. Clamp to the Unix epoch instead.
    if (rem < 0) {
        rem += 10000000ll;
        sec--;
    }
    sec -= 11644473600ll;
    if (sec < 0) {
        sec = 0;
        rem = 0;
    }
    ts.tv_sec = (time_t)sec;
    ts.tv_nsec = (long)(rem * 100);
    return ts;
}

u32 file_error_from_errno(int err) {
    switch (err) {
    case 0: return 0;
    case ENOENT: return ERROR_FILE_NOT_FOUND;
    case EEXIST: return ERROR_ALREADY_EXISTS;
    case ENOSPC: return 112 /* ERROR_DISK_FULL */;
    case ENAMETOOLONG: return ERROR_FILENAME_EXCED_RANGE;
    case EINVAL: return ERROR_INVALID_PARAMETER;
    default: return ERROR_ACCESS_DENIED;
    }
}

BOOL MEW4GAPI SetFileInformationByHandle(u32 hFile, u32 cls, void* info, u32 size) {
    FileRef fref(hFile);
    FileObject* f = fref.ptr;
    if (!f) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    switch (cls) {
    case FileBasicInfo: {
        if (!info || size < sizeof(FILE_BASIC_INFO_)) {
            teb_set_last_error(ERROR_BAD_LENGTH);
            return FALSE_;
        }
        FILE_BASIC_INFO_ bi;
        memcpy(&bi, info, sizeof(bi));
        // 0 means "no change"; -1 ("disable updates") cannot be expressed on
        // the host, so it is treated the same way.
        bool set_access = bi.last_access_time > 0;
        bool set_write = bi.last_write_time > 0;
        if (set_access || set_write) {
            struct timespec times[2];
            times[0].tv_sec = 0;
            times[0].tv_nsec = UTIME_OMIT;
            times[1] = times[0];
            if (set_access)
                times[0] = filetime_to_timespec(bi.last_access_time);
            if (set_write)
                times[1] = filetime_to_timespec(bi.last_write_time);
            if (futimens(f->fd, times) != 0) {
                teb_set_last_error(file_error_from_errno(errno));
                return FALSE_;
            }
        }
        // Creation and change times have no POSIX equivalent (ctime belongs to
        // the kernel), so they are ignored.
        if (bi.file_attributes) {
            struct stat st;
            if (fstat(f->fd, &st) != 0) {
                teb_set_last_error(file_error_from_errno(errno));
                return FALSE_;
            }
            mode_t mode = st.st_mode;
            if (bi.file_attributes & FILE_ATTRIBUTE_READONLY)
                mode &= ~(S_IWUSR | S_IWGRP | S_IWOTH);
            else
                mode |= S_IWUSR;
            if (fchmod(f->fd, mode) != 0) {
                teb_set_last_error(file_error_from_errno(errno));
                return FALSE_;
            }
        }
        teb_set_last_error(0);
        return TRUE_;
    }
    case FileDispositionInfo:
    case FileDispositionInfoEx: {
        bool del;
        if (cls == FileDispositionInfo) {
            if (!info || size < sizeof(FILE_DISPOSITION_INFO_)) {
                teb_set_last_error(ERROR_BAD_LENGTH);
                return FALSE_;
            }
            del = ((const FILE_DISPOSITION_INFO_*)info)->delete_file != 0;
        } else {
            if (!info || size < sizeof(FILE_DISPOSITION_INFO_EX_)) {
                teb_set_last_error(ERROR_BAD_LENGTH);
                return FALSE_;
            }
            del = (((const FILE_DISPOSITION_INFO_EX_*)info)->flags & FILE_DISPOSITION_DELETE) != 0;
        }
        if (!del)
            break;
        // POSIX unlink is the host equivalent of Windows' delete-on-last-close:
        // the name disappears now and the data lives until this handle is
        // closed. Cancelling the delete afterwards is therefore impossible.
        if (unlink(f->path) != 0 && errno != ENOENT) {
            if ((errno == EISDIR || errno == EPERM) && rmdir(f->path) == 0) {
                break;
            }
            teb_set_last_error(file_error_from_errno(errno));
            return FALSE_;
        }
        break;
    }
    case FileAllocationInfo: {
        if (!info || size < sizeof(FILE_ALLOCATION_INFO_)) {
            teb_set_last_error(ERROR_BAD_LENGTH);
            return FALSE_;
        }
        i64 want = ((const FILE_ALLOCATION_INFO_*)info)->allocation_size;
        if (want < 0) {
            teb_set_last_error(ERROR_INVALID_PARAMETER);
            return FALSE_;
        }
        struct stat st;
        if (fstat(f->fd, &st) != 0) {
            teb_set_last_error(file_error_from_errno(errno));
            return FALSE_;
        }
        // Juiced DFEngine preallocates its save files here. Reserve the space
        // without moving the end of file, so GetFileSize keeps reporting the
        // real data length. Shrinking a request only releases reserved space
        // on Windows, so it never truncates here either.
        if (want > (i64)st.st_size) {
            if (fallocate(f->fd, FALLOC_FL_KEEP_SIZE, 0, (off_t)want) != 0 &&
                errno != EOPNOTSUPP && errno != ENOSYS && errno != EINVAL) {
                teb_set_last_error(file_error_from_errno(errno));
                return FALSE_;
            }
        }
        break;
    }
    case FileEndOfFileInfo: {
        if (!info || size < sizeof(FILE_END_OF_FILE_INFO_)) {
            teb_set_last_error(ERROR_BAD_LENGTH);
            return FALSE_;
        }
        i64 want = ((const FILE_END_OF_FILE_INFO_*)info)->end_of_file;
        if (want < 0) {
            teb_set_last_error(ERROR_INVALID_PARAMETER);
            return FALSE_;
        }
        // ftruncate, like SetEndOfFile, leaves the file pointer alone.
        if (ftruncate(f->fd, (off_t)want) != 0) {
            teb_set_last_error(file_error_from_errno(errno));
            return FALSE_;
        }
        break;
    }
    case FileRenameInfo: {
        const FILE_RENAME_INFO_* ri = (const FILE_RENAME_INFO_*)info;
        if (!ri || size < kFileRenameInfoHeaderSize || !ri->file_name_length ||
            (ri->file_name_length & 1) || ri->file_name_length > size - kFileRenameInfoHeaderSize) {
            teb_set_last_error(ERROR_BAD_LENGTH);
            return FALSE_;
        }
        char name[1024];
        i32 n = utf16_to_utf8(ri->file_name, (i32)(ri->file_name_length / 2), name, sizeof(name) - 1);
        if (n <= 0 || n >= (i32)sizeof(name)) {
            teb_set_last_error(n <= 0 ? ERROR_INVALID_PARAMETER : ERROR_FILENAME_EXCED_RANGE);
            return FALSE_;
        }
        name[n] = 0;
        char guest[1200];
        if (ri->root_directory) {
            // Relative to the directory the RootDirectory handle refers to.
            FileRef root_ref(ri->root_directory);
            FileObject* root = root_ref.ptr;
            char dir[1024];
            if (!root) {
                teb_set_last_error(ERROR_INVALID_HANDLE);
                return FALSE_;
            }
            if (!vfs_guest_path(root->path, dir, sizeof(dir))) {
                teb_set_last_error(ERROR_INVALID_HANDLE);
                return FALSE_;
            }
            int length = snprintf(guest, sizeof(guest), "%s\\%s", dir, name);
            if (length < 0 || (usize)length >= sizeof(guest)) {
                teb_set_last_error(ERROR_FILENAME_EXCED_RANGE);
                return FALSE_;
            }
        } else {
            snprintf(guest, sizeof(guest), "%s", name);
        }
        char host[1024];
        if (!resolve_path(guest, host, sizeof(host), true)) {
            teb_set_last_error(ERROR_PATH_NOT_FOUND);
            return FALSE_;
        }
        if (strlen(host) >= sizeof(f->path)) {
            teb_set_last_error(ERROR_FILENAME_EXCED_RANGE);
            return FALSE_;
        }
        int result;
        if (ri->replace_if_exists & FILE_RENAME_REPLACE_IF_EXISTS) {
            result = rename(f->path, host);
        } else {
#ifdef SYS_renameat2
            result = (int)syscall(SYS_renameat2, AT_FDCWD, f->path, AT_FDCWD, host,
                                  1 /* RENAME_NOREPLACE */);
#else
            errno = ENOSYS;
            result = -1;
#endif
            if (result && (errno == ENOSYS || errno == EINVAL)) {
                teb_set_last_error(ERROR_CALL_NOT_IMPLEMENTED);
                return FALSE_;
            }
        }
        if (result != 0) {
            teb_set_last_error(file_error_from_errno(errno));
            return FALSE_;
        }
        // Later calls that go through this handle (rename, delete) must see the
        // new name.
        strncpy(f->path, host, sizeof(f->path) - 1);
        f->path[sizeof(f->path) - 1] = 0;
        break;
    }
    default:
        // Get-only classes (FileStandardInfo, FileNameInfo, FileStreamInfo,
        // FileCompressionInfo, FileAttributeTagInfo, ...) and unknown values
        // are rejected, as they are on Windows.
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    teb_set_last_error(0);
    return TRUE_;
}

u32 MEW4GAPI GetFileSize(u32 hFile, u32* lpFileSizeHigh) {
    FileRef fref(hFile);
    FileObject* f = fref.ptr;
    if (!f) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return 0xffffffffu;
    }
    struct stat st;
    if (fstat(f->fd, &st) != 0) {
        teb_set_last_error(ERROR_ACCESS_DENIED);
        return 0xffffffffu;
    }
    if (lpFileSizeHigh)
        *lpFileSizeHigh = (u32)((u64)st.st_size >> 32);
    teb_set_last_error(0);
    return (u32)st.st_size;
}

BOOL MEW4GAPI GetFileSizeEx(u32 hFile, i64* lpFileSize) {
    FileRef fref(hFile);
    FileObject* f = fref.ptr;
    if (!f) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    struct stat st;
    if (fstat(f->fd, &st) != 0) {
        teb_set_last_error(ERROR_ACCESS_DENIED);
        return FALSE_;
    }
    if (lpFileSize)
        *lpFileSize = (i64)st.st_size;
    teb_set_last_error(0);
    return TRUE_;
}

// Windows distinguishes a missing final component (FILE_NOT_FOUND) from a
// missing directory component (PATH_NOT_FOUND); Linux stat() reports ENOENT
// for both, so inspect the parent before deciding.
static u32 file_error_from_path_errno(const char* host, int err) {
    switch (err) {
    case EEXIST: return 80; // ERROR_FILE_EXISTS
    case EACCES:
    case EPERM:
    case EISDIR:
    case EROFS: return ERROR_ACCESS_DENIED;
    case ENOSPC: return 112; // ERROR_DISK_FULL
    case ENAMETOOLONG: return ERROR_FILENAME_EXCED_RANGE;
    case ENOTDIR: return ERROR_PATH_NOT_FOUND;
    case ENOENT: {
        char parent[1024];
        usize n = strlen(host);
        if (n >= sizeof(parent))
            n = sizeof(parent) - 1;
        memcpy(parent, host, n);
        parent[n] = 0;
        char* slash = strrchr(parent, '/');
        if (slash && slash != parent) {
            *slash = 0;
            struct stat st;
            if (stat(parent, &st) != 0 || !S_ISDIR(st.st_mode))
                return ERROR_PATH_NOT_FOUND;
        }
        return ERROR_FILE_NOT_FOUND;
    }
    default: return ERROR_PATH_NOT_FOUND;
    }
}

static u32 create_file_a(const char* name, u32 access, u32 share, void* sa, u32 creation,
                         u32 flags, u32 templ) {
    (void)sa;
    (void)templ;
    if (!name || !*name) {
        teb_set_last_error(ERROR_PATH_NOT_FOUND);
        return kInvalidHandleValue;
    }
    if (creation < CREATE_NEW || creation > TRUNCATE_EXISTING) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return kInvalidHandleValue;
    }
    // Pipes and mailslots live in their own namespaces, not in the host tree.
    if (is_pipe_path(name))
        return pipe_client_open(name, (flags & 0x40000000u) != 0);
    if (is_mailslot_path(name))
        return mailslot_client_open(name);
    // Win32 console and null devices (e.g. freopen("CONOUT$", "w", stdout)).
    {
        const char* dev = name;
        if (!strncmp(dev, "\\\\.\\", 4) || !strncmp(dev, "//./", 4) ||
            !strncmp(dev, "\\\\?\\", 4))
            dev += 4;
        int dev_fd = -1;
        bool is_console = false;
        if (strcasecmp(dev, "CONOUT$") == 0) {
            dev_fd = dup(1);
            is_console = true;
        } else if (strcasecmp(dev, "CONIN$") == 0) {
            dev_fd = dup(0);
            is_console = true;
        } else if (strcasecmp(dev, "NUL") == 0) {
            dev_fd = open("/dev/null", O_RDWR);
        }
        if (dev_fd >= 0) {
            FileObject* f = (FileObject*)calloc(1, sizeof(FileObject));
            if (!f) {
                close(dev_fd);
                teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
                return kInvalidHandleValue;
            }
            f->fd = dev_fd;
            f->console = is_console;
            u32 hflags = (sa && ((const u32*)sa)[2] != 0) ? 1u : 0u;
            u32 h = handle_alloc(HANDLE_FILE, f, hflags);
            if (!h) {
                close(dev_fd);
                free(f);
                teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
                return kInvalidHandleValue;
            }
            teb_set_last_error(0);
            return h;
        }
    }
    char host[1024];
    // Windows access rights are not just the two GENERIC_* bits: callers
    // routinely request FILE_APPEND_DATA or FILE_WRITE_DATA alone (CRT append
    // mode, log writers) and a zero access mask is a query-only open.
    constexpr u32 FILE_READ_DATA = 0x0001u;
    constexpr u32 FILE_WRITE_DATA = 0x0002u;
    constexpr u32 FILE_APPEND_DATA = 0x0004u;
    constexpr u32 FILE_READ_EA = 0x0008u;
    constexpr u32 FILE_WRITE_EA = 0x0010u;
    constexpr u32 FILE_WRITE_ATTRIBUTES = 0x0100u;
    bool rd = (access & (GENERIC_READ | GENERIC_ALL | FILE_READ_DATA | FILE_READ_EA)) != 0;
    // FILE_WRITE_ATTRIBUTES alone changes metadata (timestamps/attributes),
    // not file contents, so it must not force a writable host descriptor.
    bool wr = (access & (GENERIC_WRITE | GENERIC_ALL | FILE_WRITE_DATA |
                         FILE_APPEND_DATA | FILE_WRITE_EA)) != 0;
    bool changes_file = wr || (access & FILE_WRITE_ATTRIBUTES) || creation != OPEN_EXISTING;
    if (!resolve_path(name, host, sizeof(host), changes_file)) {
        teb_set_last_error(changes_file ? ERROR_ACCESS_DENIED : ERROR_PATH_NOT_FOUND);
        return kInvalidHandleValue;
    }
    if (creation == TRUNCATE_EXISTING && !wr) {
        teb_set_last_error(ERROR_ACCESS_DENIED);
        return kInvalidHandleValue;
    }
    int oflags = 0;
    if (rd && wr)
        oflags = O_RDWR;
    else if (wr)
        oflags = O_WRONLY;
    else
        oflags = O_RDONLY;
    // FILE_APPEND_DATA alone means every write goes to the end of the file;
    // with any plain write right, writes honour the file pointer instead.
    if ((access & FILE_APPEND_DATA) &&
        !(access & (FILE_WRITE_DATA | GENERIC_WRITE | GENERIC_ALL)))
        oflags |= O_APPEND;
    switch (creation) {
    case CREATE_NEW: oflags |= O_CREAT | O_EXCL; break;
    case CREATE_ALWAYS: oflags |= O_CREAT | O_TRUNC; break;
    case OPEN_ALWAYS: oflags |= O_CREAT; break;
    case TRUNCATE_EXISTING: oflags |= O_TRUNC; break;
    case OPEN_EXISTING: break;
    default: break;
    }
    // FILE_FLAG_OVERLAPPED is 0x40000000 (0x80000000 is WRITE_THROUGH).
    // Only overlapped handles may use the offset in an OVERLAPPED structure;
    // on synchronous handles Windows ignores it and uses the file pointer.
    const bool overlapped = (flags & 0x40000000u) != 0;
    if (overlapped)
        oflags |= O_NONBLOCK;
    u32 share_access = (rd ? 1u : 0u) | (wr ? 2u : 0u) |
                       ((access & 0x00010000u) ? 4u : 0u);
    mew4g_mutex_lock(&g_file_share_lock);
    struct stat st;
    bool existed = stat(host, &st) == 0;
    if (existed && S_ISDIR(st.st_mode)) {
        if (!(flags & 0x02000000u /* FILE_FLAG_BACKUP_SEMANTICS */)) {
            mew4g_mutex_unlock(&g_file_share_lock);
            teb_set_last_error(ERROR_ACCESS_DENIED);
            return kInvalidHandleValue;
        }
        oflags = (oflags & ~(O_ACCMODE | O_CREAT | O_TRUNC | O_APPEND)) | O_RDONLY;
    }
    if (existed && file_share_conflict(&st, share_access, share)) {
        mew4g_mutex_unlock(&g_file_share_lock);
        teb_set_last_error(32); // ERROR_SHARING_VIOLATION
        return kInvalidHandleValue;
    }
    int fd = open(host, oflags, 0666);
    LOG_DEBUG("CreateFileA %s -> %s oflags=%x fd=%d errno=%d", name, host, oflags, fd, errno);
    if (fd >= 0) {
        // Windows only opens a directory when FILE_FLAG_BACKUP_SEMANTICS is
        // given (backup/restore tools); otherwise it is ERROR_ACCESS_DENIED.
        struct stat dst;
        if (fstat(fd, &dst) == 0 && S_ISDIR(dst.st_mode) &&
            !(flags & 0x02000000u /* FILE_FLAG_BACKUP_SEMANTICS */)) {
            close(fd);
            mew4g_mutex_unlock(&g_file_share_lock);
            teb_set_last_error(ERROR_ACCESS_DENIED);
            return kInvalidHandleValue;
        }
    }
    if (fd < 0) {
        int error = errno;
        mew4g_mutex_unlock(&g_file_share_lock);
        teb_set_last_error(file_error_from_path_errno(host, error));
        return kInvalidHandleValue;
    }
    FileObject* f = (FileObject*)calloc(1, sizeof(FileObject));
    if (!f) {
        close(fd);
        mew4g_mutex_unlock(&g_file_share_lock);
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return kInvalidHandleValue;
    }
    f->fd = fd;
    f->console = isatty(fd) != 0;
    f->overlapped = overlapped;
    f->delete_on_close = (flags & 0x04000000u) != 0;
    strncpy(f->path, host, sizeof(f->path) - 1);
    u32 hflags = (sa && ((const u32*)sa)[2] != 0) ? 1u : 0u; // SECURITY_ATTRIBUTES.bInheritHandle
    u32 h = handle_alloc(HANDLE_FILE, f, hflags);
    if (!h) {
        close(fd);
        free(f);
        mew4g_mutex_unlock(&g_file_share_lock);
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return kInvalidHandleValue;
    }
    if (fstat(fd, &st) == 0) {
        f->share_dev = st.st_dev;
        f->share_ino = st.st_ino;
        f->share_access = share_access;
        f->share_mode = share;
        f->share_registered = true;
        f->share_next = g_file_shares;
        g_file_shares = f;
    }
    mew4g_mutex_unlock(&g_file_share_lock);
    teb_set_last_error(existed && (creation == OPEN_ALWAYS || creation == CREATE_ALWAYS)
                           ? ERROR_ALREADY_EXISTS : 0);
    return h;
}

u32 MEW4GAPI CreateFileA(const char* lpFileName, u32 dwDesiredAccess, u32 dwShareMode,
                       void* lpSecurityAttributes, u32 dwCreationDisposition,
                       u32 dwFlagsAndAttributes, u32 hTemplateFile) {
    if (!lpFileName) {
        teb_set_last_error(ERROR_PATH_NOT_FOUND);
        return kInvalidHandleValue;
    }
    char buf[1024];
    if (acp_to_utf8(lpFileName, -1, buf, sizeof(buf)) >= (i32)sizeof(buf)) {
        teb_set_last_error(ERROR_FILENAME_EXCED_RANGE);
        return kInvalidHandleValue;
    }
    return create_file_a(buf, dwDesiredAccess, dwShareMode, lpSecurityAttributes,
                         dwCreationDisposition, dwFlagsAndAttributes, hTemplateFile);
}

u32 MEW4GAPI CreateFileW(const u16* lpFileName, u32 dwDesiredAccess, u32 dwShareMode,
                       void* lpSecurityAttributes, u32 dwCreationDisposition,
                       u32 dwFlagsAndAttributes, u32 hTemplateFile) {
    if (!lpFileName) {
        teb_set_last_error(ERROR_PATH_NOT_FOUND);
        return kInvalidHandleValue;
    }
    char buf[1024];
    if (utf16_to_utf8(lpFileName, -1, buf, sizeof(buf)) >= (i32)sizeof(buf)) {
        teb_set_last_error(ERROR_FILENAME_EXCED_RANGE);
        return kInvalidHandleValue;
    }
    return create_file_a(buf, dwDesiredAccess, dwShareMode, lpSecurityAttributes,
                         dwCreationDisposition, dwFlagsAndAttributes, hTemplateFile);
}

u32 MEW4GAPI CreateFile2(const u16* lpFileName, u32 dwDesiredAccess, u32 dwShareMode,
                         u32 dwCreationDisposition, const void* pCreateExParams) {
    u32 flags = 0;
    void* sa = nullptr;
    u32 tmpl = 0;
    if (pCreateExParams) {
        const u32* p = (const u32*)pCreateExParams;
        if (p[0] >= 24) {
            flags = p[1] | p[2] | p[3];
            sa = (void*)(uptr)p[4];
            tmpl = p[5];
        }
    }
    return CreateFileW(lpFileName, dwDesiredAccess, dwShareMode, sa,
                       dwCreationDisposition, flags, tmpl);
}

static BOOL delete_file_utf8(const char* name) {
    if (!name) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    char host[1024];
    if (!resolve_path(name, host, sizeof(host), true)) {
        teb_set_last_error(ERROR_PATH_NOT_FOUND);
        return FALSE_;
    }
    mew4g_mutex_lock(&g_file_share_lock);
    struct stat st;
    if (stat(host, &st) != 0) {
        int e = errno;
        mew4g_mutex_unlock(&g_file_share_lock);
        teb_set_last_error(e == ENOENT ? ERROR_FILE_NOT_FOUND : ERROR_ACCESS_DENIED);
        return FALSE_;
    }
    // Windows refuses to delete a directory with DeleteFile, a read-only file,
    // or a file another handle opened without FILE_SHARE_DELETE.
    bool read_only = (attributes_from_mode(st.st_mode) & 0x01) != 0;
    if (S_ISDIR(st.st_mode) || read_only || file_delete_blocked(&st)) {
        mew4g_mutex_unlock(&g_file_share_lock);
        teb_set_last_error(S_ISDIR(st.st_mode) || read_only
                               ? ERROR_ACCESS_DENIED
                               : 32 /* ERROR_SHARING_VIOLATION */);
        return FALSE_;
    }
    int result = unlink(host);
    int error = errno;
    mew4g_mutex_unlock(&g_file_share_lock);
    if (result != 0) {
        teb_set_last_error(error == ENOENT ? ERROR_FILE_NOT_FOUND : ERROR_ACCESS_DENIED);
        return FALSE_;
    }
    return TRUE_;
}

BOOL MEW4GAPI DeleteFileA(const char* name) {
    if (!name) { teb_set_last_error(ERROR_INVALID_PARAMETER); return FALSE_; }
    char buf[1024];
    if (acp_to_utf8(name, -1, buf, sizeof(buf)) >= (i32)sizeof(buf)) {
        teb_set_last_error(ERROR_FILENAME_EXCED_RANGE);
        return FALSE_;
    }
    return delete_file_utf8(buf);
}

BOOL MEW4GAPI DeleteFileW(const u16* name) {
    if (!name) { teb_set_last_error(ERROR_INVALID_PARAMETER); return FALSE_; }
    char buf[1024];
    if (utf16_to_utf8(name, -1, buf, sizeof(buf)) >= (i32)sizeof(buf)) {
        teb_set_last_error(ERROR_FILENAME_EXCED_RANGE);
        return FALSE_;
    }
    return delete_file_utf8(buf);
}

static BOOL create_directory_utf8(const char* name) {
    if (!name) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    char host[1024];
    if (!resolve_path(name, host, sizeof(host), true)) {
        teb_set_last_error(ERROR_PATH_NOT_FOUND);
        return FALSE_;
    }
    if (mkdir(host, 0777) != 0) {
        teb_set_last_error(errno == EEXIST ? 183 /* ERROR_ALREADY_EXISTS */
                                           : ERROR_PATH_NOT_FOUND);
        return FALSE_;
    }
    return TRUE_;
}

BOOL MEW4GAPI CreateDirectoryW(const u16* name, void* sa) {
    (void)sa;
    if (!name) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    char buf[1024];
    if (utf16_to_utf8(name, -1, buf, sizeof(buf)) >= (i32)sizeof(buf)) {
        teb_set_last_error(ERROR_FILENAME_EXCED_RANGE);
        return FALSE_;
    }
    return create_directory_utf8(buf);
}

BOOL MEW4GAPI CreateDirectoryA(const char* name, void* sa) {
    (void)sa;
    if (!name) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    char buf[1024];
    if (acp_to_utf8(name, -1, buf, sizeof(buf)) >= (i32)sizeof(buf)) {
        teb_set_last_error(ERROR_FILENAME_EXCED_RANGE);
        return FALSE_;
    }
    return create_directory_utf8(buf);
}

static u32 get_file_attributes_utf8(const char* name) {
    if (!name) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return INVALID_FILE_ATTRIBUTES;
    }
    char host[1024];
    if (!resolve_path(name, host, sizeof(host), false)) {
        teb_set_last_error(ERROR_PATH_NOT_FOUND);
        return INVALID_FILE_ATTRIBUTES;
    }
    struct stat st;
    if (stat(host, &st) != 0) {
        teb_set_last_error(file_error_from_path_errno(host, errno));
        return INVALID_FILE_ATTRIBUTES;
    }
    return attributes_from_mode(st.st_mode);
}

u32 MEW4GAPI GetFileAttributesA(const char* name) {
    if (!name) { teb_set_last_error(ERROR_INVALID_PARAMETER); return INVALID_FILE_ATTRIBUTES; }
    char buf[1024];
    if (acp_to_utf8(name, -1, buf, sizeof(buf)) >= (i32)sizeof(buf)) {
        teb_set_last_error(ERROR_FILENAME_EXCED_RANGE);
        return INVALID_FILE_ATTRIBUTES;
    }
    return get_file_attributes_utf8(buf);
}

u32 MEW4GAPI GetFileAttributesW(const u16* name) {
    if (!name) { teb_set_last_error(ERROR_INVALID_PARAMETER); return INVALID_FILE_ATTRIBUTES; }
    char buf[1024];
    if (utf16_to_utf8(name, -1, buf, sizeof(buf)) >= (i32)sizeof(buf)) {
        teb_set_last_error(ERROR_FILENAME_EXCED_RANGE);
        return INVALID_FILE_ATTRIBUTES;
    }
    return get_file_attributes_utf8(buf);
}


static void file_destroy(FileObject* f) {
    file_locks_release(f);
    // FILE_FLAG_DELETE_ON_CLOSE removes the file when its last handle
    // goes away, not when the create call returns.
    if (f->delete_on_close && f->path[0] && !f->is_pipe && !f->is_mailslot)
        unlink(f->path);
    if (f->pipe)
        pipe_release_object(f->pipe, f->is_server);
    if (f->is_mailslot && f->is_server && f->mailslot)
        mailslot_release_object(f->mailslot);
    file_notify_state_free(f->change_state);
    close(f->fd);
    free(f);
}

void file_obj_unref(FileObject* f) {
    if (!f)
        return;
    if (__atomic_fetch_sub(&f->extra_refs, 1, __ATOMIC_ACQ_REL) == 0)
        file_destroy(f);
}

static bool is_closehandle_type(HandleType type) {
    switch (type) {
    case HANDLE_FILE:
    case HANDLE_EVENT:
    case HANDLE_MUTEX:
    case HANDLE_SEMAPHORE:
    case HANDLE_THREAD:
    case HANDLE_PROCESS:
    case HANDLE_MAPPING:
    case HANDLE_TIMER:
    case HANDLE_COMPLETION:
    case HANDLE_TOKEN:
    case HANDLE_SCM:
    case HANDLE_SERVICE:
    case HANDLE_SNAPSHOT:
        return true;
    default:
        return false;
    }
}

BOOL MEW4GAPI CloseHandle(u32 hObject) {
    void* ptr = nullptr;
    HandleType type = HANDLE_NONE;
    u32 hflags = 0;
    if (!handle_get_any(hObject, &type) || !is_closehandle_type(type) ||
        !handle_flags_get(hObject, &hflags) || (hflags & 0x2u /* HANDLE_FLAG_PROTECT_FROM_CLOSE */)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    if (type == HANDLE_FILE) {
        pending_pipe_cancel(hObject, nullptr, 0, true);
        pending_directory_cancel(hObject, nullptr, 0, true);
    }
    if (!handle_close(hObject, &ptr, &type, HANDLE_NONE, false, type)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    // A closed handle must not stay associated with a completion port.
    iocp_forget_handle(hObject);
    if (type == HANDLE_FILE && ptr) {
        FileObject* f = (FileObject*)ptr;
        mew4g_mutex_lock(&g_file_share_lock);
        if (f->duplicate_refs) {
            --f->duplicate_refs;
        } else if (f->share_registered) {
            FileObject** link = &g_file_shares;
            while (*link && *link != f)
                link = &(*link)->share_next;
            if (*link)
                *link = f->share_next;
            f->share_registered = false;
        }
        mew4g_mutex_unlock(&g_file_share_lock);
        file_obj_unref(f);
    } else if (type == HANDLE_MAPPING && ptr) {
        mapping_unref((MappingObj*)ptr);
    } else if (type == HANDLE_COMPLETION && ptr) {
        port_close((CompletionPort*)ptr);
    } else if (type == HANDLE_TOKEN && ptr) {
        token_close_object(ptr);
    } else if (type == HANDLE_SCM || type == HANDLE_SERVICE) {
        services_close_object(ptr, (u32)type);
    } else if (type == HANDLE_SNAPSHOT && ptr) {
        toolhelp_close_object(ptr);
    } else {
        thread_close_object(type, ptr);
    }
    return TRUE_;
}


BOOL MEW4GAPI GetFileTime(u32 hFile, FILETIME* creation, FILETIME* access,
                        FILETIME* write) {
    FileRef fref(hFile);
    FileObject* f = fref.ptr;
    if (!f) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    struct stat st;
    if (fstat(f->fd, &st) != 0) {
        teb_set_last_error(ERROR_ACCESS_DENIED);
        return FALSE_;
    }
    if (creation) {
        i64 sec = 0;
        u32 nsec = 0;
        mew4g_file_creation_time(nullptr, f->fd, &st, &sec, &nsec);
        *creation = ft_from_unix(sec, nsec);
    }
    if (access)
        *access = ft_from_unix((i64)st.st_atim.tv_sec, st.st_atim.tv_nsec);
    if (write)
        *write = ft_from_unix((i64)st.st_mtim.tv_sec, st.st_mtim.tv_nsec);
    return TRUE_;
}

// Converts a Win32 FILETIME to host time. Returns 0 for "do not change"
// (NULL or zero), -2 for the all-ones "preserve this timestamp" value the
// host cannot express, -1 for a value that is not representable, and 1 for a
// valid timestamp.
static int filetime_to_host(const FILETIME* ft, struct timespec* out) {
    if (!ft)
        return 0;
    u64 ticks = ((u64)ft->dwHighDateTime << 32) | ft->dwLowDateTime;
    if (!ticks)
        return 0;
    if (ticks == ~0ull)
        return -2;
    if (ticks & (1ull << 63))
        return -1;
    i64 seconds = (i64)(ticks / 10000000ull) - 11644473600ll;
    time_t host_seconds = (time_t)seconds;
    if ((i64)host_seconds != seconds)
        return -1;
    out->tv_sec = host_seconds;
    out->tv_nsec = (long)((ticks % 10000000ull) * 100);
    return 1;
}

BOOL MEW4GAPI SetFileTime(u32 hFile, const FILETIME* creation, const FILETIME* access,
                        const FILETIME* write) {
    FileRef fref(hFile);
    FileObject* f = fref.ptr;
    if (!f) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    struct timespec times[2];
    times[0].tv_sec = 0;
    times[0].tv_nsec = UTIME_OMIT;
    times[1].tv_sec = 0;
    times[1].tv_nsec = UTIME_OMIT;
    struct timespec creation_time;
    int creation_state = filetime_to_host(creation, &creation_time);
    if (creation_state == -1) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    if (creation_state == -2)
        creation_state = 0; // creation time is never changed by this layer
    const FILETIME* input[] = {access, write};
    bool changed = false;
    for (u32 i = 0; i < ARRAY_SIZE(input); ++i) {
        struct timespec value;
        int state = filetime_to_host(input[i], &value);
        if (state == -1) {
            teb_set_last_error(ERROR_INVALID_PARAMETER);
            return FALSE_;
        }
        if (state == -2) {
            // The host cannot suppress future timestamp updates for this
            // handle, which is what the preserve value asks for.
            teb_set_last_error(ERROR_CALL_NOT_IMPLEMENTED);
            return FALSE_;
        }
        if (!state)
            continue;
        times[i] = value;
        changed = true;
    }
    // Linux cannot change a file's birth time, and this layer has no durable
    // override to report back from GetFileTime. A creation-only request must
    // not silently report success while changing nothing; when access/write
    // are also supplied, apply those and ignore creation as Wine does.
    if (creation_state > 0 && !changed) {
        teb_set_last_error(ERROR_CALL_NOT_IMPLEMENTED);
        return FALSE_;
    }
    if (futimens(f->fd, times) != 0) {
        teb_set_last_error(ERROR_ACCESS_DENIED);
        return FALSE_;
    }
    return TRUE_;
}

static BOOL get_file_attributes_ex_utf8(const char* name, u32 level, void* info) {
    if (!name || !info || level != 0 /* GetFileExInfoStandard */) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    char host[1024];
    if (!resolve_path(name, host, sizeof(host), false)) {
        teb_set_last_error(ERROR_PATH_NOT_FOUND);
        return FALSE_;
    }
    struct stat st;
    if (stat(host, &st) != 0) {
        teb_set_last_error(file_error_from_path_errno(host, errno));
        return FALSE_;
    }
    WIN32_FILE_ATTRIBUTE_DATA* d = (WIN32_FILE_ATTRIBUTE_DATA*)info;
    memset(d, 0, sizeof(*d));
    d->dwFileAttributes = attributes_from_mode(st.st_mode);
    i64 created_sec = 0;
    u32 created_nsec = 0;
    mew4g_file_creation_time(host, -1, &st, &created_sec, &created_nsec);
    d->ftCreationTime = ft_from_unix(created_sec, created_nsec);
    d->ftLastAccessTime = ft_from_unix((i64)st.st_atim.tv_sec, st.st_atim.tv_nsec);
    d->ftLastWriteTime = ft_from_unix((i64)st.st_mtim.tv_sec, st.st_mtim.tv_nsec);
    if (!S_ISDIR(st.st_mode)) {
        d->nFileSizeHigh = (u32)((u64)st.st_size >> 32);
        d->nFileSizeLow = (u32)st.st_size;
    }
    return TRUE_;
}

BOOL MEW4GAPI GetFileAttributesExA(const char* name, u32 level, void* info) {
    if (!name || !info || level != 0 /* GetFileExInfoStandard */) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    char tmp[1024];
    if (acp_to_utf8(name, -1, tmp, sizeof(tmp)) >= (i32)sizeof(tmp)) {
        teb_set_last_error(ERROR_FILENAME_EXCED_RANGE);
        return FALSE_;
    }
    return get_file_attributes_ex_utf8(tmp, level, info);
}

BOOL MEW4GAPI GetFileAttributesExW(const u16* name, u32 level, void* info) {
    if (!name || !info || level != 0 /* GetFileExInfoStandard */) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    char tmp[1024];
    if (utf16_to_utf8(name, -1, tmp, sizeof(tmp)) >= (i32)sizeof(tmp)) {
        teb_set_last_error(ERROR_FILENAME_EXCED_RANGE);
        return FALSE_;
    }
    return get_file_attributes_ex_utf8(tmp, level, info);
}

u32 MEW4GAPI GetFinalPathNameByHandleW(u32 handle, u16* path, u32 cap, u32 flags) {
    FileRef fref(handle);
    FileObject* f = fref.ptr;
    if (!f) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return 0;
    }
    // FileObject::path is the host path; guests get the Windows spelling of
    // the same file, in the namespace form requested by dwFlags.
    char guest_path[1024];
    const char* src = f->path[0] ? f->path : "";
    if (f->path[0] && vfs_guest_path(f->path, guest_path, sizeof(guest_path)))
        src = guest_path;
    char full[1200];
    const char* after_drive = (src[0] && src[1] == ':') ? src + 2 : nullptr;
    switch (flags & 0x7u) {
    case 4: // VOLUME_NAME_NONE
        snprintf(full, sizeof(full), "%s", after_drive ? after_drive : src);
        break;
    case 2: // VOLUME_NAME_NT
        snprintf(full, sizeof(full), "\\??\\%s", src);
        break;
    case 1: // VOLUME_NAME_GUID: mew4g has one fixed volume, C:
        snprintf(full, sizeof(full),
                 "\\\\?\\Volume{00000000-0000-0000-0000-000000000001}\\%s",
                 after_drive ? (after_drive[0] == '\\' ? after_drive + 1 : after_drive)
                             : src);
        break;
    default: // VOLUME_NAME_DOS | FILE_NAME_NORMALIZED
        snprintf(full, sizeof(full), "\\\\?\\%s", src);
        break;
    }
    src = full;
    i32 n = utf8_to_utf16(src, -1, nullptr, 0);
    if (n < 0)
        n = 0;
    u32 need = (u32)n + 1; // including terminator
    if (!path || cap == 0)
        return need;
    if (cap < need) {
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return need;
    }
    utf8_to_utf16(src, -1, path, (i32)need);
    return (u32)n;
}

static BOOL set_file_attributes_utf8(const char* name, u32 attrs) {
    char host[1024];
    if (!name || !resolve_path(name, host, sizeof(host), true)) {
        teb_set_last_error(ERROR_FILE_NOT_FOUND);
        return FALSE_;
    }
    struct stat st;
    if (stat(host, &st) != 0) {
        teb_set_last_error(ERROR_FILE_NOT_FOUND);
        return FALSE_;
    }
    mode_t mode = st.st_mode;
    if (attrs & 1) // FILE_ATTRIBUTE_READONLY
        mode &= ~(S_IWUSR | S_IWGRP | S_IWOTH);
    else
        mode |= S_IWUSR;
    if (chmod(host, mode) != 0) {
        teb_set_last_error(ERROR_ACCESS_DENIED);
        return FALSE_;
    }
    return TRUE_;
}

BOOL MEW4GAPI SetFileAttributesA(const char* name, u32 attrs) {
    if (!name) { teb_set_last_error(ERROR_INVALID_PARAMETER); return FALSE_; }
    char tmp[1024];
    if (acp_to_utf8(name, -1, tmp, sizeof(tmp)) >= (i32)sizeof(tmp)) {
        teb_set_last_error(ERROR_FILENAME_EXCED_RANGE);
        return FALSE_;
    }
    return set_file_attributes_utf8(tmp, attrs);
}

BOOL MEW4GAPI SetFileAttributesW(const u16* name, u32 attrs) {
    if (!name) { teb_set_last_error(ERROR_INVALID_PARAMETER); return FALSE_; }
    char tmp[1024];
    if (utf16_to_utf8(name, -1, tmp, sizeof(tmp)) >= (i32)sizeof(tmp)) {
        teb_set_last_error(ERROR_FILENAME_EXCED_RANGE);
        return FALSE_;
    }
    return set_file_attributes_utf8(tmp, attrs);
}

BOOL MEW4GAPI FlushFileBuffers(u32 hFile) {
    if (hFile == STD_OUTPUT_HANDLE || hFile == STD_ERROR_HANDLE || hFile == STD_INPUT_HANDLE)
        return TRUE_;
    FileRef fref(hFile);
    FileObject* f = fref.ptr;
    if (!f) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    if (f->pipe)
        return TRUE_;
    if (fsync(f->fd) != 0) {
        if (errno == EINVAL || errno == EROFS)
            return TRUE_;
        teb_set_last_error(file_error_from_errno(errno));
        return FALSE_;
    }
    return TRUE_;
}

BOOL MEW4GAPI SetEndOfFile(u32 hFile) {
    FileRef fref(hFile);
    FileObject* f = fref.ptr;
    if (!f) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    off_t pos = lseek(f->fd, 0, SEEK_CUR);
    if (pos < 0 || ftruncate(f->fd, pos) != 0) {
        teb_set_last_error(ERROR_ACCESS_DENIED);
        return FALSE_;
    }
    return TRUE_;
}

BOOL MEW4GAPI GetFileInformationByHandle(u32 hFile, BY_HANDLE_FILE_INFORMATION* info) {
    FileRef fref(hFile);
    FileObject* f = fref.ptr;
    if (!f || !info) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    struct stat st;
    if (fstat(f->fd, &st) != 0) {
        teb_set_last_error(ERROR_ACCESS_DENIED);
        return FALSE_;
    }
    memset(info, 0, sizeof(*info));
    info->dwFileAttributes = attributes_from_mode(st.st_mode);
    i64 created_sec = 0;
    u32 created_nsec = 0;
    mew4g_file_creation_time(nullptr, f->fd, &st, &created_sec, &created_nsec);
    info->ftCreationTime = ft_from_unix(created_sec, created_nsec);
    info->ftLastAccessTime = ft_from_unix((i64)st.st_atim.tv_sec, st.st_atim.tv_nsec);
    info->ftLastWriteTime = ft_from_unix((i64)st.st_mtim.tv_sec, st.st_mtim.tv_nsec);
    info->nFileSizeHigh = (u32)((u64)st.st_size >> 32);
    info->nFileSizeLow = (u32)st.st_size;
    info->nNumberOfLinks = (u32)st.st_nlink;
    info->dwVolumeSerialNumber = VOLUME_SERIAL_NUMBER;
    // Mix in the device so equal inode numbers on different mounts cannot
    // produce the same file index.
    u64 file_index = (u64)st.st_ino ^ ((u64)st.st_dev << 32);
    info->nFileIndexHigh = (u32)(file_index >> 32);
    info->nFileIndexLow = (u32)file_index;
    return TRUE_;
}

constexpr u32 ERROR_LOCK_VIOLATION = 33;
constexpr u32 LOCKFILE_FAIL_IMMEDIATELY = 0x00000001;
constexpr u32 LOCKFILE_EXCLUSIVE_LOCK = 0x00000002;

static BOOL set_lock_error(int err) {
    switch (err) {
    case EACCES:
    case EAGAIN:
    case EDEADLK: teb_set_last_error(ERROR_LOCK_VIOLATION); break;
    case EBADF: teb_set_last_error(ERROR_ACCESS_DENIED); break;
    case EINVAL: teb_set_last_error(ERROR_INVALID_PARAMETER); break;
    default: teb_set_last_error(ERROR_ACCESS_DENIED); break;
    }
    return FALSE_;
}

// Resolve a Win32 range. A zero length is a no-op that reserves nothing (Wine
// and Windows both succeed without taking a lock); a length too large for the
// host means "through end of file" (compiler-rt locks MAXDWORD bytes).
static bool lock_params(u32 offset_low, u32 offset_high, u32 bytes_low, u32 bytes_high,
                        u64* offset_out, u64* end_out) {
    constexpr u64 kMaxOff = sizeof(off_t) >= 8 ? 0x7fffffffffffffffull : 0x7fffffffull;
    u64 offset = ((u64)offset_high << 32) | offset_low;
    u64 bytes = ((u64)bytes_high << 32) | bytes_low;
    if (offset > kMaxOff) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return false;
    }
    *offset_out = offset;
    *end_out = (bytes > kMaxOff - offset) ? ~0ull : offset + bytes;
    return true;
}

static BOOL lock_range(FileObject* f, u32 offset_low, u32 offset_high, u32 bytes_low,
                       u32 bytes_high, bool exclusive, bool wait) {
    u64 offset = 0, end = 0;
    if (!lock_params(offset_low, offset_high, bytes_low, bytes_high, &offset, &end))
        return FALSE_;
    if (end == offset)
        return TRUE_;
    struct stat st;
    if (fstat(f->fd, &st) != 0) {
        teb_set_last_error(ERROR_ACCESS_DENIED);
        return FALSE_;
    }

    for (;;) {
        int err = 0;
        mew4g_mutex_lock(&g_file_lock_mutex);
        if (!file_lock_conflict(st.st_dev, st.st_ino, offset, end, exclusive)) {
            // Reopen through procfs to give each range its own open file
            // description, even when ranges share the same guest handle.
            char fd_path[64];
            snprintf(fd_path, sizeof(fd_path), "/proc/self/fd/%d", f->fd);
            int access = fcntl(f->fd, F_GETFL);
            int mode = access < 0 ? -1 : (access & O_ACCMODE);
            int lock_fd = -1;
            int host_err = 0;
            bool got_lock = false;
            bool in_process_only = false;
            // Windows allows an exclusive range lock on a read-only handle;
            // the host fcntl needs a writable descriptor for F_WRLCK.
            if (exclusive && mode == O_RDONLY)
                lock_fd = open(fd_path, O_RDWR | O_CLOEXEC);
            if (lock_fd < 0 && mode >= 0)
                lock_fd = open(fd_path, mode | O_CLOEXEC);
            if (lock_fd < 0) {
                host_err = errno;
            } else if (host_lock(lock_fd, offset, end, exclusive) == 0) {
                got_lock = true;
            } else if (exclusive && mode == O_RDONLY && errno == EBADF) {
                // The file itself is not writable, so no writable descriptor
                // exists. Keep the range in the process table: the API must
                // still succeed and conflict with other locks in this process.
                in_process_only = true;
                got_lock = true;
            } else {
                host_err = errno;
            }
            if (in_process_only) {
                close(lock_fd);
                lock_fd = -1;
            }
            if (got_lock) {
                FileLockRange* l = (FileLockRange*)calloc(1, sizeof(FileLockRange));
                if (!l) {
                    if (lock_fd >= 0)
                        close(lock_fd);
                    mew4g_mutex_unlock(&g_file_lock_mutex);
                    teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
                    return FALSE_;
                }
                l->owner = f;
                l->lock_fd = lock_fd;
                l->dev = st.st_dev;
                l->ino = st.st_ino;
                l->offset = offset;
                l->end = end;
                l->exclusive = exclusive;
                l->next = g_file_locks;
                g_file_locks = l;
                mew4g_mutex_unlock(&g_file_lock_mutex);
                return TRUE_;
            }
            err = host_err;
            if (lock_fd >= 0)
                close(lock_fd);
        }
        mew4g_mutex_unlock(&g_file_lock_mutex);

        if (!wait) {
            if (err)
                return set_lock_error(err);
            teb_set_last_error(ERROR_LOCK_VIOLATION);
            return FALSE_;
        }
        // Retry only conflicts; a real error (invalid fd, unsupported lock)
        // will not improve by waiting. Sleep() runs thread_check_terminate(),
        // so a terminated guest thread unwinds instead of hanging here.
        if (err && err != EACCES && err != EAGAIN && err != EDEADLK)
            return set_lock_error(err);
        Sleep(1);
    }
}

static BOOL unlock_range(FileObject* f, u32 offset_low, u32 offset_high, u32 bytes_low,
                         u32 bytes_high) {
    u64 offset = 0, end = 0;
    if (!lock_params(offset_low, offset_high, bytes_low, bytes_high, &offset, &end))
        return FALSE_;
    // A zero-length lock never reserved anything, and Windows reports success
    // for the matching unlock.
    if (end == offset)
        return TRUE_;
    mew4g_mutex_lock(&g_file_lock_mutex);
    for (FileLockRange** link = &g_file_locks; *link; link = &(*link)->next) {
        FileLockRange* l = *link;
        if (l->owner != f || l->offset != offset || l->end != end)
            continue;
        *link = l->next;
        if (l->lock_fd >= 0)
            close(l->lock_fd);
        free(l);
        mew4g_mutex_unlock(&g_file_lock_mutex);
        return TRUE_;
    }
    mew4g_mutex_unlock(&g_file_lock_mutex);
    teb_set_last_error(ERROR_NOT_LOCKED);
    return FALSE_;
}

BOOL MEW4GAPI LockFile(u32 hFile, u32 offset_low, u32 offset_high, u32 bytes_low,
                     u32 bytes_high) {
    FileRef fref(hFile);
    FileObject* f = fref.ptr;
    if (!f) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    // LockFile never blocks: a conflicting lock fails immediately.
    return lock_range(f, offset_low, offset_high, bytes_low, bytes_high, true, false);
}

BOOL MEW4GAPI UnlockFile(u32 hFile, u32 offset_low, u32 offset_high, u32 bytes_low,
                       u32 bytes_high) {
    FileRef fref(hFile);
    FileObject* f = fref.ptr;
    if (!f) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    return unlock_range(f, offset_low, offset_high, bytes_low, bytes_high);
}

// ---- Additional file APIs ----

constexpr u32 FileStandardInfo = 1;
constexpr u32 FileNameInfo = 2;
constexpr u32 FileAttributeTagInfo = 9;
constexpr u32 ERROR_MORE_DATA = 234;
constexpr u32 ERROR_FILE_EXISTS = 80;
constexpr u32 ERROR_DISK_FULL = 112;
constexpr u32 ERROR_REQUEST_ABORTED = 1235;
constexpr u32 ERROR_NOTIFY_ENUM_DIR = 1022;
constexpr u32 MOVEFILE_REPLACE_EXISTING = 0x00000001;
constexpr u32 MOVEFILE_COPY_ALLOWED = 0x00000002;

static i64 ft_to_ticks(FILETIME ft) {
    return (i64)(((u64)ft.dwHighDateTime << 32) | ft.dwLowDateTime);
}

struct FILE_STANDARD_INFO_ {
    i64 allocation_size;
    i64 end_of_file;
    u32 number_of_links;
    u8 delete_pending;
    u8 directory;
    u8 pad[2];
};

struct FILE_ATTRIBUTE_TAG_INFO_ {
    u32 file_attributes;
    u32 reparse_tag;
};

u32 MEW4GAPI GetFinalPathNameByHandleA(u32 handle, char* path, u32 cap, u32 flags) {
    // Ask for the required size first: a fixed buffer would make a long path
    // read uninitialised stack when the guest asks for the size or passes a
    // buffer that turns out to be too small.
    u32 needed = GetFinalPathNameByHandleW(handle, nullptr, 0, flags);
    if (!needed)
        return 0;
    u16* wide = (u16*)malloc((usize)needed * sizeof(u16));
    if (!wide) {
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return 0;
    }
    u32 got = GetFinalPathNameByHandleW(handle, wide, needed, flags);
    if (!got) {
        free(wide);
        return 0;
    }
    usize tmp_cap = (usize)needed * 4 + 1;
    char* utf8_tmp = (char*)malloc(tmp_cap);
    char* acp_tmp = (char*)malloc(tmp_cap);
    if (!utf8_tmp || !acp_tmp) {
        free(wide);
        free(utf8_tmp);
        free(acp_tmp);
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return 0;
    }
    i32 ulen = utf16_to_utf8(wide, (i32)got, utf8_tmp, (i32)tmp_cap);
    free(wide);
    if (ulen < 0)
        ulen = 0;
    utf8_tmp[ulen] = 0;
    i32 len = utf8_to_acp(utf8_tmp, ulen, acp_tmp, (i32)tmp_cap);
    free(utf8_tmp);
    if (len < 0)
        len = 0;
    u32 aneed = (u32)len + 1;
    if (!path || cap == 0) {
        free(acp_tmp);
        return aneed;
    }
    if (cap < aneed) {
        free(acp_tmp);
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return aneed;
    }
    memcpy(path, acp_tmp, aneed);
    free(acp_tmp);
    return (u32)len;
}

BOOL MEW4GAPI GetFileInformationByHandleEx(u32 hFile, u32 cls, void* info, u32 size) {
    FileRef fref(hFile);
    FileObject* f = fref.ptr;
    if (!f) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    struct stat st;
    if (fstat(f->fd, &st) != 0) {
        teb_set_last_error(file_error_from_errno(errno));
        return FALSE_;
    }
    switch (cls) {
    case FileBasicInfo: {
        if (!info || size < sizeof(FILE_BASIC_INFO_)) {
            teb_set_last_error(ERROR_BAD_LENGTH);
            return FALSE_;
        }
        FILE_BASIC_INFO_ bi;
        memset(&bi, 0, sizeof(bi));
        i64 created_sec = 0;
        u32 created_nsec = 0;
        mew4g_file_creation_time(nullptr, f->fd, &st, &created_sec, &created_nsec);
        bi.creation_time = ft_to_ticks(ft_from_unix(created_sec, created_nsec));
        bi.last_access_time = ft_to_ticks(ft_from_unix((i64)st.st_atim.tv_sec, st.st_atim.tv_nsec));
        bi.last_write_time = ft_to_ticks(ft_from_unix((i64)st.st_mtim.tv_sec, st.st_mtim.tv_nsec));
        bi.change_time = ft_to_ticks(ft_from_unix((i64)st.st_ctim.tv_sec, st.st_ctim.tv_nsec));
        bi.file_attributes = attributes_from_mode(st.st_mode);
        memcpy(info, &bi, sizeof(bi));
        break;
    }
    case FileStandardInfo: {
        if (!info || size < sizeof(FILE_STANDARD_INFO_)) {
            teb_set_last_error(ERROR_BAD_LENGTH);
            return FALSE_;
        }
        FILE_STANDARD_INFO_ si;
        memset(&si, 0, sizeof(si));
        u64 eof = (u64)st.st_size;
        si.allocation_size = (i64)((eof + 4095) & ~(u64)4095);
        si.end_of_file = (i64)eof;
        si.number_of_links = (u32)st.st_nlink;
        si.directory = S_ISDIR(st.st_mode) ? 1 : 0;
        memcpy(info, &si, sizeof(si));
        break;
    }
    case FileNameInfo: {
        char guest[1024];
        const char* src = vfs_guest_path(f->path, guest, sizeof(guest)) ? guest : f->path;
        u16 wide[1024];
        i32 n = utf8_to_utf16(src, -1, wide, (i32)ARRAY_SIZE(wide));
        if (n < 0)
            n = 0;
        u32 bytes = (u32)n * 2;
        u32 need = 4 + bytes + 2;
        if (!info || size < need) {
            if (info && size >= 4)
                memcpy(info, &bytes, 4);
            teb_set_last_error(ERROR_MORE_DATA);
            return FALSE_;
        }
        memcpy(info, &bytes, 4);
        memcpy((u8*)info + 4, wide, (usize)bytes + 2);
        break;
    }
    case FileAttributeTagInfo: {
        if (!info || size < sizeof(FILE_ATTRIBUTE_TAG_INFO_)) {
            teb_set_last_error(ERROR_BAD_LENGTH);
            return FALSE_;
        }
        FILE_ATTRIBUTE_TAG_INFO_ ti;
        ti.file_attributes = attributes_from_mode(st.st_mode);
        ti.reparse_tag = 0;
        memcpy(info, &ti, sizeof(ti));
        break;
    }
    default:
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    teb_set_last_error(0);
    return TRUE_;
}

BOOL MEW4GAPI GetFileInformationByHandleExW(u32 hFile, u32 cls, void* info, u32 size) {
    return GetFileInformationByHandleEx(hFile, cls, info, size);
}

BOOL MEW4GAPI SetFileInformationByHandleW(u32 hFile, u32 cls, void* info, u32 size) {
    return SetFileInformationByHandle(hFile, cls, info, size);
}

BOOL MEW4GAPI LockFileEx(u32 hFile, u32 flags, u32 reserved, u32 bytes_low,
                         u32 bytes_high, void* overlapped) {
    if (reserved) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    FileRef fref(hFile);
    FileObject* f = fref.ptr;
    if (!f) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    Overlapped32* ov = (Overlapped32*)overlapped;
    if (!ov) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    // The runtime locks synchronously: without FAIL_IMMEDIATELY a conflict
    // waits in the host instead of completing through the OVERLAPPED event.
    BOOL ok = lock_range(f, ov->offset, ov->offset_high, bytes_low, bytes_high,
                         (flags & LOCKFILE_EXCLUSIVE_LOCK) != 0,
                         (flags & LOCKFILE_FAIL_IMMEDIATELY) == 0);
    ov->internal = ok ? 0 : 0xC0000001u;
    ov->internal_high = 0;
    if (ov->event) {
        u32 ev = handle_get(ov->event, HANDLE_EVENT) ? ov->event : (ov->event & ~1u);
        if (ev) SetEvent(ev);
    }
    return ok;
}

BOOL MEW4GAPI UnlockFileEx(u32 hFile, u32 reserved, u32 bytes_low, u32 bytes_high,
                           void* overlapped) {
    if (reserved) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    FileRef fref(hFile);
    FileObject* f = fref.ptr;
    if (!f) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    Overlapped32* ov = (Overlapped32*)overlapped;
    if (!ov) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    BOOL ok = unlock_range(f, ov->offset, ov->offset_high, bytes_low, bytes_high);
    ov->internal = ok ? 0 : 0xC0000001u;
    ov->internal_high = 0;
    if (ov->event) {
        u32 ev = handle_get(ov->event, HANDLE_EVENT) ? ov->event : (ov->event & ~1u);
        if (ev) SetEvent(ev);
    }
    return ok;
}

// Snapshot the directory at submission, then wait until a matching change or
// cancellation. The operation owns its snapshot and path until it completes.
BOOL MEW4GAPI ReadDirectoryChangesW(u32 hDirectory, void* lpBuffer, u32 nBufferLength,
                                    BOOL bWatchSubtree, u32 dwNotifyFilter,
                                    u32* lpBytesReturned, void* lpOverlapped,
                                    void* lpCompletionRoutine) {
    if (lpBytesReturned)
        *lpBytesReturned = 0;
    FileRef fref(hDirectory);
    FileObject* f = fref.ptr;
    if (!f) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    struct stat st;
    if (fstat(f->fd, &st) != 0 || !S_ISDIR(st.st_mode) || !dwNotifyFilter || !lpBuffer ||
        nBufferLength < 12) {
        LOG_DEBUG("ReadDirectoryChangesW: rejected %s (filter=%x buffer=%u)", f->path,
                  dwNotifyFilter, nBufferLength);
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    if ((f->overlapped && !lpOverlapped) || (!f->overlapped && lpCompletionRoutine)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    PendingDirectoryIo* op = (PendingDirectoryIo*)calloc(1, sizeof(*op));
    if (!op) { teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY); return FALSE_; }
    op->handle = hDirectory; op->thread = guest_thread_current_id();
    if (!op->thread) op->thread = (u32)(uptr)teb_current();
    op->completion = (u32)(uptr)lpCompletionRoutine;
    op->filter = dwNotifyFilter; op->subtree = bWatchSubtree != 0;
    op->buffer = lpBuffer; op->size = nBufferLength;
    op->ov = f->overlapped ? (Overlapped32*)lpOverlapped : nullptr;
    memcpy(op->path, f->path, sizeof(op->path));
    u32 bytes = 0;
    if (file_notify_read(&op->state, op->path, op->subtree, op->filter,
                         lpBuffer, nBufferLength, &bytes) == kFileNotifyFailed) {
        free(op); teb_set_last_error(ERROR_ACCESS_DENIED); return FALSE_;
    }
    if (op->ov) {
        op->ov->internal_high = 0;
        __atomic_store_n(&op->ov->internal, 0x103u, __ATOMIC_RELEASE);
        if (!op->completion) {
            if (u32 ev = op->ov->event & ~1u)
                ResetEvent(ev);
        }
    }
    mew4g_mutex_lock(&g_pending_directory_lock);
    op->next = g_pending_directory_io; g_pending_directory_io = op;
    if (op->ov) {
        Mew4gThread* worker = mew4g_thread_create("mew4g-dir-io", pending_directory_worker, op, 0, 1);
        if (!worker) {
            g_pending_directory_io = op->next;
            __atomic_store_n(&op->ov->internal, 0xc0000001u, __ATOMIC_RELEASE);
            file_notify_state_free(op->state); free(op);
            mew4g_mutex_unlock(&g_pending_directory_lock);
            teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY); return FALSE_;
        }
        mew4g_mutex_unlock(&g_pending_directory_lock);
        return TRUE_;
    }
    mew4g_mutex_unlock(&g_pending_directory_lock);
    u32 error = pending_directory_read(op, &bytes);
    pending_directory_remove(op);
    free(op);
    if (lpBytesReturned) *lpBytesReturned = bytes;
    if (error) { teb_set_last_error(error); return FALSE_; }
    return TRUE_;
}

static u32 find_first_change_notification_utf8(const char* lpPathName, BOOL bWatchSubtree,
                                               u32 dwNotifyFilter) {
    if (!lpPathName || !dwNotifyFilter) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return kInvalidHandleValue;
    }
    char host[1024];
    if (!resolve_path(lpPathName, host, sizeof(host), false)) {
        teb_set_last_error(ERROR_PATH_NOT_FOUND);
        return kInvalidHandleValue;
    }
    struct stat st;
    if (stat(host, &st) != 0 || !S_ISDIR(st.st_mode)) {
        teb_set_last_error(ERROR_PATH_NOT_FOUND);
        return kInvalidHandleValue;
    }
    ChangeWatch* watch = file_notify_watch_open(host, bWatchSubtree != 0, dwNotifyFilter);
    if (!watch) {
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return kInvalidHandleValue;
    }
    u32 handle = handle_alloc(HANDLE_CHANGE, watch);
    if (!handle) {
        file_notify_watch_free(watch);
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return kInvalidHandleValue;
    }
    teb_set_last_error(0);
    return handle;
}

u32 MEW4GAPI FindFirstChangeNotificationA(const char* lpPathName, BOOL bWatchSubtree,
                                          u32 dwNotifyFilter) {
    if (!lpPathName || !dwNotifyFilter) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return kInvalidHandleValue;
    }
    char buf[1024];
    if (acp_to_utf8(lpPathName, -1, buf, sizeof(buf)) >= (i32)sizeof(buf)) {
        teb_set_last_error(ERROR_FILENAME_EXCED_RANGE);
        return kInvalidHandleValue;
    }
    return find_first_change_notification_utf8(buf, bWatchSubtree, dwNotifyFilter);
}

u32 MEW4GAPI FindFirstChangeNotificationW(const u16* lpPathName, BOOL bWatchSubtree,
                                          u32 dwNotifyFilter) {
    if (!lpPathName || !dwNotifyFilter) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return kInvalidHandleValue;
    }
    char buf[1024];
    if (utf16_to_utf8(lpPathName, -1, buf, sizeof(buf)) >= (i32)sizeof(buf)) {
        teb_set_last_error(ERROR_FILENAME_EXCED_RANGE);
        return kInvalidHandleValue;
    }
    return find_first_change_notification_utf8(buf, bWatchSubtree, dwNotifyFilter);
}

BOOL MEW4GAPI FindNextChangeNotification(u32 hChangeHandle) {
    ChangeWatch* watch = (ChangeWatch*)handle_get(hChangeHandle, HANDLE_CHANGE);
    if (!watch || !file_notify_watch_next(watch)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    return TRUE_;
}

BOOL MEW4GAPI FindCloseChangeNotification(u32 hChangeHandle) {
    void* ptr = nullptr;
    if (!handle_close(hChangeHandle, &ptr, nullptr, HANDLE_NONE, false, HANDLE_CHANGE)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    file_notify_watch_free((ChangeWatch*)ptr);
    return TRUE_;
}

extern "C" BOOL MEW4GAPI CopyFileA(const char* from, const char* to, BOOL fail_if_exists);

typedef u32(MEW4GAPI* CopyProgressRoutine)(i64 total, i64 transferred, i64 stream_size,
                                           i64 stream_transferred, u32 number, u32 reason,
                                           u32 src_handle, u32 dst_handle, void* data);

static BOOL copy_file_ex_utf8(const char* from, const char* to, u32 progress, void* data,
                              BOOL* cancel, u32 flags) {
    char a[1024], b[1024];
    if (!from || !to || !vfs_resolve(from, a, sizeof(a), false) ||
        !vfs_resolve(to, b, sizeof(b), true)) {
        teb_set_last_error(ERROR_PATH_NOT_FOUND);
        return FALSE_;
    }
    bool fail_if_exists = (flags & 1) != 0; // COPY_FILE_FAIL_IF_EXISTS
    int in = open(a, O_RDONLY);
    if (in < 0) {
        teb_set_last_error(ERROR_FILE_NOT_FOUND);
        return FALSE_;
    }
    struct stat st, dst_st;
    if (fstat(in, &st) != 0 || !S_ISREG(st.st_mode)) {
        close(in);
        teb_set_last_error(ERROR_ACCESS_DENIED);
        return FALSE_;
    }
    i64 total = (i64)st.st_size;
    int out = open(b, O_WRONLY | O_CREAT | (fail_if_exists ? O_EXCL : 0), 0666);
    if (out < 0) {
        int err = errno;
        close(in);
        teb_set_last_error(err == EEXIST ? ERROR_FILE_EXISTS : ERROR_ACCESS_DENIED);
        return FALSE_;
    }
    if (fstat(out, &dst_st) != 0 ||
        (st.st_dev == dst_st.st_dev && st.st_ino == dst_st.st_ino) ||
        ftruncate(out, 0) != 0) {
        close(in);
        close(out);
        teb_set_last_error(ERROR_ACCESS_DENIED);
        return FALSE_;
    }
    CopyProgressRoutine routine = (CopyProgressRoutine)(uptr)progress;
    i64 done = 0;
    u32 reason = 1; // CALLBACK_STREAM_SWITCH
    bool aborted = false, quiet = false, preserve_partial = false;
    char buf[8192];
    for (;;) {
        if (cancel && *cancel) {
            aborted = true;
            break;
        }
        ssize_t n = read(in, buf, sizeof(buf));
        if (n < 0) {
            if (errno == EINTR) continue;
            close(in);
            close(out);
            unlink(b);
            teb_set_last_error(ERROR_ACCESS_DENIED);
            return FALSE_;
        }
        if (n == 0)
            break;
        ssize_t off = 0;
        while (off < n) {
            ssize_t w = write(out, buf + off, (size_t)(n - off));
            if (w <= 0) {
                if (w < 0 && errno == EINTR) continue;
                close(in);
                close(out);
                unlink(b);
                teb_set_last_error(ERROR_DISK_FULL);
                return FALSE_;
            }
            off += w;
        }
        done += n;
        if (routine && !quiet) {
            u32 r = routine(total, done, total, done, 0, reason, 0, 0, data);
            reason = 0; // CALLBACK_CHUNK_FINISHED
            if (r == 1 || r == 2) { // PROGRESS_CANCEL / PROGRESS_STOP
                aborted = true;
                preserve_partial = r == 2;
                break;
            }
            if (r == 3) // PROGRESS_QUIET
                quiet = true;
        }
    }
    if (!aborted) {
        // CopyFile preserves the source's attributes and timestamps.
        fchmod(out, st.st_mode & 0777);
        struct timespec times[2] = {st.st_atim, st.st_mtim};
        futimens(out, times);
    }
    close(in);
    close(out);
    if (aborted) {
        if (!preserve_partial) unlink(b);
        teb_set_last_error(ERROR_REQUEST_ABORTED);
        return FALSE_;
    }
    return TRUE_;
}

BOOL MEW4GAPI CopyFileExA(const char* from, const char* to, u32 progress, void* data,
                          BOOL* cancel, u32 flags) {
    char a[1024], b[1024];
    if (!from || !to) { teb_set_last_error(ERROR_INVALID_PARAMETER); return FALSE_; }
    if (acp_to_utf8(from, -1, a, sizeof(a)) >= (i32)sizeof(a) ||
        acp_to_utf8(to, -1, b, sizeof(b)) >= (i32)sizeof(b)) {
        teb_set_last_error(ERROR_FILENAME_EXCED_RANGE);
        return FALSE_;
    }
    return copy_file_ex_utf8(a, b, progress, data, cancel, flags);
}

BOOL MEW4GAPI CopyFileExW(const u16* from, const u16* to, u32 progress, void* data,
                          BOOL* cancel, u32 flags) {
    char a[1024], b[1024];
    if (!from || !to) { teb_set_last_error(ERROR_INVALID_PARAMETER); return FALSE_; }
    i32 an = utf16_to_utf8(from, -1, a, sizeof(a));
    i32 bn = utf16_to_utf8(to, -1, b, sizeof(b));
    if (an >= (i32)sizeof(a) || bn >= (i32)sizeof(b)) {
        teb_set_last_error(ERROR_FILENAME_EXCED_RANGE);
        return FALSE_;
    }
    return copy_file_ex_utf8(a, b, progress, data, cancel, flags);
}

static BOOL move_file_ex_utf8(const char* from, const char* to, u32 flags) {
    char a[1024], b[1024];
    if (!from || !to || !vfs_resolve(from, a, sizeof(a), true) ||
        !vfs_resolve(to, b, sizeof(b), true)) {
        teb_set_last_error(ERROR_PATH_NOT_FOUND);
        return FALSE_;
    }
    int result;
    if (flags & MOVEFILE_REPLACE_EXISTING) {
        result = rename(a, b);
    } else {
        // Linux renameat2 makes the no-replace check atomic with the rename.
#ifdef SYS_renameat2
        result = (int)syscall(SYS_renameat2, AT_FDCWD, a, AT_FDCWD, b, 1 /* RENAME_NOREPLACE */);
#else
        errno = ENOSYS;
        result = -1;
#endif
        if (result && (errno == ENOSYS || errno == EINVAL)) {
            // Never fall back to a check-then-rename that can overwrite a
            // concurrently created destination.
            teb_set_last_error(ERROR_CALL_NOT_IMPLEMENTED);
            return FALSE_;
        }
    }
    if (result == 0)
        return TRUE_;
    int err = errno;
    if (err == EEXIST || err == ENOTEMPTY) {
        teb_set_last_error(ERROR_ALREADY_EXISTS);
        return FALSE_;
    }
    if (err == EXDEV && (flags & MOVEFILE_COPY_ALLOWED)) {
        if (!copy_file_ex_utf8(from, to, 0, nullptr, nullptr,
                               (flags & MOVEFILE_REPLACE_EXISTING) ? 0u : 1u))
            return FALSE_;
        if (unlink(a) != 0) {
            teb_set_last_error(ERROR_ACCESS_DENIED);
            return FALSE_;
        }
        return TRUE_;
    }
    teb_set_last_error(err == ENOENT ? ERROR_FILE_NOT_FOUND : ERROR_ACCESS_DENIED);
    return FALSE_;
}

BOOL MEW4GAPI MoveFileExA(const char* from, const char* to, u32 flags) {
    char a[1024], b[1024];
    if (!from || !to) { teb_set_last_error(ERROR_INVALID_PARAMETER); return FALSE_; }
    if (acp_to_utf8(from, -1, a, sizeof(a)) >= (i32)sizeof(a) ||
        acp_to_utf8(to, -1, b, sizeof(b)) >= (i32)sizeof(b)) {
        teb_set_last_error(ERROR_FILENAME_EXCED_RANGE);
        return FALSE_;
    }
    return move_file_ex_utf8(a, b, flags);
}

BOOL MEW4GAPI MoveFileExW(const u16* from, const u16* to, u32 flags) {
    char a[1024], b[1024];
    if (!from || !to) { teb_set_last_error(ERROR_INVALID_PARAMETER); return FALSE_; }
    i32 an = utf16_to_utf8(from, -1, a, sizeof(a));
    i32 bn = utf16_to_utf8(to, -1, b, sizeof(b));
    if (an >= (i32)sizeof(a) || bn >= (i32)sizeof(b)) {
        teb_set_last_error(ERROR_FILENAME_EXCED_RANGE);
        return FALSE_;
    }
    return move_file_ex_utf8(a, b, flags);
}

static BOOL replace_file_utf8(const char* replaced, const char* replacement,
                              const char* backup, u32 flags, void* exclude, void* reserved) {
    (void)flags; (void)exclude; (void)reserved;
    char a[1024], b[1024], c[1024];
    if (!replaced || !replacement || !vfs_resolve(replaced, a, sizeof(a), true) ||
        !vfs_resolve(replacement, b, sizeof(b), true)) {
        teb_set_last_error(ERROR_PATH_NOT_FOUND);
        return FALSE_;
    }
    if (access(a, F_OK) != 0) {
        teb_set_last_error(ERROR_FILE_NOT_FOUND);
        return FALSE_;
    }
    if (backup && *backup) {
        if (!vfs_resolve(backup, c, sizeof(c), true)) {
            teb_set_last_error(ERROR_PATH_NOT_FOUND);
            return FALSE_;
        }
        if (rename(a, c) != 0) {
            teb_set_last_error(ERROR_ACCESS_DENIED);
            return FALSE_;
        }
        if (rename(b, a) != 0) {
            rename(c, a); // put the original back
            teb_set_last_error(ERROR_ACCESS_DENIED);
            return FALSE_;
        }
        return TRUE_;
    }
    if (rename(b, a) != 0) {
        teb_set_last_error(ERROR_ACCESS_DENIED);
        return FALSE_;
    }
    return TRUE_;
}

BOOL MEW4GAPI ReplaceFileA(const char* replaced, const char* replacement,
                           const char* backup, u32 flags, void* exclude, void* reserved) {
    if (!replaced || !replacement) { teb_set_last_error(ERROR_INVALID_PARAMETER); return FALSE_; }
    char a[1024], b[1024], c[1024];
    if (acp_to_utf8(replaced, -1, a, sizeof(a)) >= (i32)sizeof(a) ||
        acp_to_utf8(replacement, -1, b, sizeof(b)) >= (i32)sizeof(b) ||
        (backup && acp_to_utf8(backup, -1, c, sizeof(c)) >= (i32)sizeof(c))) {
        teb_set_last_error(ERROR_FILENAME_EXCED_RANGE);
        return FALSE_;
    }
    return replace_file_utf8(a, b, backup ? c : nullptr, flags, exclude, reserved);
}

BOOL MEW4GAPI ReplaceFileW(const u16* replaced, const u16* replacement,
                           const u16* backup, u32 flags, void* exclude, void* reserved) {
    if (!replaced || !replacement) { teb_set_last_error(ERROR_INVALID_PARAMETER); return FALSE_; }
    char a[1024], b[1024], c[1024];
    i32 an = utf16_to_utf8(replaced, -1, a, sizeof(a));
    i32 bn = utf16_to_utf8(replacement, -1, b, sizeof(b));
    i32 cn = backup ? utf16_to_utf8(backup, -1, c, sizeof(c)) : 0;
    if (an >= (i32)sizeof(a) || bn >= (i32)sizeof(b) || cn >= (i32)sizeof(c)) {
        teb_set_last_error(ERROR_FILENAME_EXCED_RANGE);
        return FALSE_;
    }
    return replace_file_utf8(a, b, backup ? c : nullptr, flags, exclude, reserved);
}

static BOOL create_hard_link_utf8(const char* name, const char* existing, void* sa) {
    (void)sa;
    char a[1024], b[1024];
    if (!name || !existing || !vfs_resolve(name, a, sizeof(a), true) ||
        !vfs_resolve(existing, b, sizeof(b), true)) {
        teb_set_last_error(ERROR_PATH_NOT_FOUND);
        return FALSE_;
    }
    if (link(b, a) != 0) {
        teb_set_last_error(errno == EEXIST ? ERROR_ALREADY_EXISTS
                         : errno == ENOENT ? ERROR_FILE_NOT_FOUND
                                           : ERROR_ACCESS_DENIED);
        return FALSE_;
    }
    return TRUE_;
}

BOOL MEW4GAPI CreateHardLinkA(const char* name, const char* existing, void* sa) {
    if (!name || !existing) { teb_set_last_error(ERROR_INVALID_PARAMETER); return FALSE_; }
    char a[1024], b[1024];
    if (acp_to_utf8(name, -1, a, sizeof(a)) >= (i32)sizeof(a) ||
        acp_to_utf8(existing, -1, b, sizeof(b)) >= (i32)sizeof(b)) {
        teb_set_last_error(ERROR_FILENAME_EXCED_RANGE);
        return FALSE_;
    }
    return create_hard_link_utf8(a, b, sa);
}

BOOL MEW4GAPI CreateHardLinkW(const u16* name, const u16* existing, void* sa) {
    if (!name || !existing) { teb_set_last_error(ERROR_INVALID_PARAMETER); return FALSE_; }
    char a[1024], b[1024];
    i32 an = utf16_to_utf8(name, -1, a, sizeof(a));
    i32 bn = utf16_to_utf8(existing, -1, b, sizeof(b));
    if (an >= (i32)sizeof(a) || bn >= (i32)sizeof(b)) {
        teb_set_last_error(ERROR_FILENAME_EXCED_RANGE);
        return FALSE_;
    }
    return create_hard_link_utf8(a, b, sa);
}

u32 MEW4GAPI GetModuleFileNameA(u32 hModule, char* buf, u32 size);

BOOL MEW4GAPI SearchPathA(const char* path, const char* name, const char* extension,
                          u32 cap, char* out, char** file_part) {
    if (!name || (cap && !out)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    const char* base = name;
    for (const char* p = name; *p; ++p)
        if (*p == '/' || *p == '\\') base = p + 1;
    const char* suffix = extension && !strchr(base, '.') ? extension : "";
    char file[1024] = {0};
    int file_len = snprintf(file, sizeof(file), "%s%s", name, suffix);
    if (file_len < 0 || (usize)file_len >= sizeof(file)) {
        teb_set_last_error(ERROR_FILENAME_EXCED_RANGE);
        return 0;
    }
    const char* dirs[64];
    u32 ndirs = 0;
    char* list = nullptr;
    char* path_copy = nullptr;
    char app_dir[1024] = {0};
    char windows_dir[1024] = {0};
    char system_dir[1024] = {0};
    if (path && *path) {
        list = strdup(path);
        if (list) {
            char* save = nullptr;
            for (char* d = strtok_r(list, ";", &save); d && ndirs < 32;
                 d = strtok_r(nullptr, ";", &save))
                dirs[ndirs++] = d;
        }
    } else {
        // lpPath == NULL means the registry system search path: the
        // application directory, the current directory, the Windows and
        // system directories, then the guest's PATH. The guest PATH is a
        // Windows value; the host PATH must never leak into the search.
        if (GetModuleFileNameA(0, app_dir, sizeof(app_dir)) > 0) {
            char* slash = strrchr(app_dir, '\\');
            char* fslash = strrchr(app_dir, '/');
            char* last =
                !slash ? fslash : !fslash ? slash : slash > fslash ? slash : fslash;
            if (last)
                *last = 0;
            else
                app_dir[0] = 0;
            if (app_dir[0])
                dirs[ndirs++] = app_dir;
        }
        dirs[ndirs++] = ".";
        const char* sysroot = guest_env_get("SYSTEMROOT");
        if (!sysroot || !*sysroot)
            sysroot = "C:\\Windows";
        snprintf(windows_dir, sizeof(windows_dir), "%s", sysroot);
        snprintf(system_dir, sizeof(system_dir), "%s\\System32", sysroot);
        dirs[ndirs++] = system_dir;
        if (strcasecmp(system_dir, windows_dir) != 0)
            dirs[ndirs++] = windows_dir;
        const char* guest_path = guest_env_get("PATH");
        path_copy = guest_path ? strdup(guest_path) : nullptr;
        if (path_copy) {
            char* save = nullptr;
            for (char* d = strtok_r(path_copy, ";", &save); d && ndirs < ARRAY_SIZE(dirs);
                 d = strtok_r(nullptr, ";", &save))
                dirs[ndirs++] = d;
        }
    }
    char found[1024];
    char host[1024];
    bool have = false;
    if (strchr(file, '\\') || strchr(file, '/') || (file[1] == ':')) {
        if (vfs_resolve(file, host, sizeof(host), false) && access(host, F_OK) == 0) {
            snprintf(found, sizeof(found), "%s", file);
            have = true;
        }
    } else {
        for (u32 i = 0; i < ndirs && !have; i++) {
            char candidate[1024];
            int length = snprintf(candidate, sizeof(candidate), "%s\\%s", dirs[i], file);
            if (length < 0 || (usize)length >= sizeof(candidate)) continue;
            if (vfs_resolve(candidate, host, sizeof(host), false) && access(host, F_OK) == 0) {
                snprintf(found, sizeof(found), "%s", candidate);
                have = true;
            }
        }
    }
    free(path_copy);
    free(list);
    if (!have) {
        teb_set_last_error(ERROR_FILE_NOT_FOUND);
        return 0;
    }
    u32 need = (u32)strlen(found) + 1;
    if (cap < need) {
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return need;
    }
    memcpy(out, found, need);
    if (file_part) {
        char* slash = strrchr(out, '\\');
        char* fslash = strrchr(out, '/');
        char* start = !slash ? fslash : !fslash ? slash : slash > fslash ? slash : fslash;
        *file_part = start ? start + 1 : out;
    }
    return need - 1;
}

BOOL MEW4GAPI SearchPathW(const u16* path, const u16* name, const u16* extension,
                          u32 cap, u16* out, u16** file_part) {
    char p[2048], n[1024], e[64];
    if (!name || (cap && !out)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    if ((path && utf16_to_utf8(path, -1, p, sizeof(p)) >= (i32)sizeof(p)) ||
        utf16_to_utf8(name, -1, n, sizeof(n)) >= (i32)sizeof(n) ||
        (extension && utf16_to_utf8(extension, -1, e, sizeof(e)) >= (i32)sizeof(e))) {
        teb_set_last_error(ERROR_FILENAME_EXCED_RANGE);
        return 0;
    }
    char tmp[2048];
    char* part = nullptr;
    u32 result = SearchPathA(path ? p : nullptr, n, extension ? e : nullptr,
                             sizeof(tmp), tmp, &part);
    if (!result || result >= sizeof(tmp)) return 0;
    i32 chars = utf8_to_utf16(tmp, -1, nullptr, 0);
    if ((u32)chars >= cap) return (u32)chars + 1;
    utf8_to_utf16(tmp, -1, out, (i32)cap);
    if (file_part) {
        // `part` is a byte offset; convert the prefix to UTF-16 units.
        i32 index = part ? utf8_to_utf16(tmp, (i32)(part - tmp), nullptr, 0) : 0;
        *file_part = out + (index > 0 ? index : 0);
    }
    return (u32)chars;
}

BOOL MEW4GAPI CancelIo(u32 hFile) {
    FileRef fref(hFile);
    FileObject* f = fref.ptr;
    if (!f) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    u32 thread = guest_thread_current_id();
    if (!thread) thread = (u32)(uptr)teb_current();
    pending_pipe_cancel(hFile, nullptr, thread, false);
    pending_directory_cancel(hFile, nullptr, thread, false);
    return TRUE_;
}

BOOL MEW4GAPI CancelIoEx(u32 hFile, void* overlapped) {
    FileRef fref(hFile);
    if (!fref.ptr) { teb_set_last_error(ERROR_INVALID_HANDLE); return FALSE_; }
    bool pipe = pending_pipe_cancel(hFile, (Overlapped32*)overlapped, 0, false);
    bool directory = pending_directory_cancel(hFile, (Overlapped32*)overlapped, 0, false);
    if (!pipe && !directory) {
        teb_set_last_error(1168); return FALSE_; // ERROR_NOT_FOUND
    }
    return TRUE_;
}

BOOL MEW4GAPI SetFileCompletionNotificationModes(u32 hFile, u8 flags) {
    FileRef fref(hFile);
    FileObject* f = fref.ptr;
    if (!f) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    if (flags & ~0x03) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    f->completion_modes = flags;
    return TRUE_;
}

void* MEW4GAPI MapViewOfFileEx(u32 hMap, u32 access, u32 offset_high, u32 offset_low,
                               u32 bytes, void* base) {
    return map_view_of_file(hMap, access, offset_high, offset_low, bytes, base);
}

static u32 get_compressed_file_size_utf8(const char* name, u32* high) {
    char host[1024];
    if (!name || !resolve_path(name, host, sizeof(host), false)) {
        teb_set_last_error(ERROR_FILE_NOT_FOUND);
        if (high)
            *high = 0xffffffffu;
        return 0xffffffffu;
    }
    struct stat st;
    if (stat(host, &st) != 0) {
        teb_set_last_error(ERROR_FILE_NOT_FOUND);
        if (high)
            *high = 0xffffffffu;
        return 0xffffffffu;
    }
    u64 size = (u64)st.st_size;
    if (high)
        *high = (u32)(size >> 32);
    teb_set_last_error(0);
    return (u32)size;
}

u32 MEW4GAPI GetCompressedFileSizeA(const char* name, u32* high) {
    if (!name) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        if (high) *high = 0xffffffffu;
        return 0xffffffffu;
    }
    char tmp[1024];
    if (acp_to_utf8(name, -1, tmp, sizeof(tmp)) >= (i32)sizeof(tmp)) {
        teb_set_last_error(ERROR_FILENAME_EXCED_RANGE);
        if (high) *high = 0xffffffffu;
        return 0xffffffffu;
    }
    return get_compressed_file_size_utf8(tmp, high);
}

u32 MEW4GAPI GetCompressedFileSizeW(const u16* name, u32* high) {
    if (!name) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        if (high) *high = 0xffffffffu;
        return 0xffffffffu;
    }
    char tmp[1024];
    if (utf16_to_utf8(name, -1, tmp, sizeof(tmp)) >= (i32)sizeof(tmp)) {
        teb_set_last_error(ERROR_FILENAME_EXCED_RANGE);
        if (high) *high = 0xffffffffu;
        return 0xffffffffu;
    }
    return get_compressed_file_size_utf8(tmp, high);
}

} // extern "C"
