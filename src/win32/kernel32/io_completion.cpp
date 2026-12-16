#include "win32/kernel32/internal.h"

// ---------------------------------------------------------------------------
// I/O completion ports
//
// File I/O runs synchronously and overlapped socket receives complete on their
// worker thread, so a port has nothing to drive: it is a queue of completion
// packets that GetQueuedCompletionStatus waits on. A handle associated through
// CreateIoCompletionPort publishes its completion through iocp_complete, and
// PostQueuedCompletionStatus lets the guest feed a port directly.
// ---------------------------------------------------------------------------

extern "C" {

PortAssociation g_port_assocs[kMaxPortAssociations];
mew4g_mutex_t g_port_lock = MEW4G_MUTEX_INITIALIZER;

void port_destroy(CompletionPort* p) {
    mew4g_mutex_destroy(&p->lock);
    mew4g_cond_destroy(&p->cond);
    free(p->packets);
    free(p);
}

// g_port_lock must be held.
void port_release_locked(CompletionPort* p) {
    if (--p->refs == 0 && p->closed)
        port_destroy(p);
}

// g_port_lock must be held, so a concurrent close cannot free the port before
// the packet is in the queue.
bool port_push_locked(CompletionPort* p, const CompletionPacket& pkt) {
    mew4g_mutex_lock(&p->lock);
    if (p->closed) {
        mew4g_mutex_unlock(&p->lock);
        return false;
    }
    if (p->count == p->cap) {
        u32 ncap = p->cap ? p->cap * 2 : 16;
        CompletionPacket* np = (CompletionPacket*)realloc(p->packets, ncap * sizeof(*np));
        if (!np) {
            mew4g_mutex_unlock(&p->lock);
            return false;
        }
        p->packets = np;
        p->cap = ncap;
    }
    if (p->head + p->count == p->cap) {
        memmove(p->packets, p->packets + p->head, p->count * sizeof(*p->packets));
        p->head = 0;
    }
    p->packets[p->head + p->count++] = pkt;
    mew4g_cond_signal(&p->cond);
    mew4g_mutex_unlock(&p->lock);
    return true;
}

// g_port_lock must be held.
CompletionPort* port_for_handle_locked(u32 handle, u32* key) {
    for (u32 i = 0; i < kMaxPortAssociations; i++) {
        if (g_port_assocs[i].port && g_port_assocs[i].handle == handle) {
            if (key)
                *key = g_port_assocs[i].key;
            return g_port_assocs[i].port;
        }
    }
    return nullptr;
}

bool port_take_locked(CompletionPort* p, CompletionPacket* out) {
    if (!p->count)
        return false;
    *out = p->packets[p->head++];
    if (--p->count == 0)
        p->head = 0;
    return true;
}

void port_close(CompletionPort* p) {
    mew4g_mutex_lock(&g_port_lock);
    if (p->handle_refs && --p->handle_refs == 0) {
        for (u32 i = 0; i < kMaxPortAssociations; i++) {
            if (g_port_assocs[i].port == p)
                g_port_assocs[i] = {0, nullptr, 0};
        }
        mew4g_mutex_lock(&p->lock);
        p->closed = true;
        mew4g_cond_broadcast(&p->cond);
        mew4g_mutex_unlock(&p->lock);
    }
    port_release_locked(p);
    mew4g_mutex_unlock(&g_port_lock);
}


// Called by the I/O paths in this file and by the overlapped socket
// operations, which share the port queue through this hook.
extern "C" bool iocp_complete(u32 handle, void* overlapped, u32 bytes, u32 status) {
    if (!handle || !overlapped)
        return false;
    // Bit 0 of OVERLAPPED.hEvent suppresses IOCP queueing on Windows.
    if ((((const Overlapped32*)overlapped)->event & 1u) != 0)
        return false;
    mew4g_mutex_lock(&g_port_lock);
    u32 key = 0;
    CompletionPort* p = port_for_handle_locked(handle, &key);
    bool queued = p && port_push_locked(p, {key, overlapped, bytes, status});
    mew4g_mutex_unlock(&g_port_lock);
    return queued;
}

extern "C" void iocp_forget_handle(u32 handle) {
    if (!handle)
        return;
    mew4g_mutex_lock(&g_port_lock);
    for (u32 i = 0; i < kMaxPortAssociations; i++) {
        if (g_port_assocs[i].port && g_port_assocs[i].handle == handle)
            g_port_assocs[i] = {0, nullptr, 0};
    }
    mew4g_mutex_unlock(&g_port_lock);
}

// Pending pipe operations keep a duplicate descriptor and are cancelled before
// their owning handle is closed, so completion never writes into freed buffers.
struct PendingPipeIo {
    PendingPipeIo* next;
    u32 handle, thread, completion;
    int fd;
    Overlapped32* ov;
    void* buffer;
    u32 size;
    bool writing;
    u32 cancelled;
};
static PendingPipeIo* g_pending_pipe_io;
static mew4g_mutex_t g_pending_pipe_lock = MEW4G_MUTEX_INITIALIZER;

static void* pending_pipe_worker(void* arg) {
    PendingPipeIo* op = (PendingPipeIo*)arg;
    u32 error = 0, bytes = 0;
    for (;;) {
        if (__atomic_load_n(&op->cancelled, __ATOMIC_ACQUIRE)) { error = ERROR_OPERATION_ABORTED; break; }
        if (!op->size) break;
        struct pollfd pfd = {op->fd, (short)(op->writing ? POLLOUT : POLLIN), 0};
        int rc = poll(&pfd, 1, 20);
        if (rc < 0) { if (errno == EINTR) continue; error = ERROR_BROKEN_PIPE; break; }
        if (!rc) continue;
        ssize_t n = op->writing ? send(op->fd, op->buffer, op->size, MSG_DONTWAIT | MSG_NOSIGNAL)
                                : recv(op->fd, op->buffer, op->size, MSG_DONTWAIT);
        if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) continue;
        if (n < 0 || (!n && op->size && !op->writing)) error = ERROR_BROKEN_PIPE;
        else bytes = (u32)n;
        break;
    }
    u32 event = op->completion ? 0 : op->ov->event;
    op->ov->internal_high = bytes;
    __atomic_store_n(&op->ov->internal, error ? (error == ERROR_OPERATION_ABORTED ? 0xc0000120u : 0xc000014bu) : 0u, __ATOMIC_RELEASE);
    if (op->completion) {
        apc_push_to(op->thread, op->completion, error, bytes, (u32)(uptr)op->ov, 0, false, 0);
    } else {
        iocp_complete(op->handle, op->ov, bytes, error);
        if (u32 ev = event & ~1u)
            SetEvent(ev);
    }
    close(op->fd);
    mew4g_mutex_lock(&g_pending_pipe_lock);
    PendingPipeIo** link = &g_pending_pipe_io;
    while (*link && *link != op) link = &(*link)->next;
    if (*link) *link = op->next;
    free(op);
    mew4g_mutex_unlock(&g_pending_pipe_lock);
    return nullptr;
}

bool pending_pipe_submit(u32 handle, int fd, Overlapped32* ov, void* buffer,
                                u32 size, bool writing, u32 completion) {
    PendingPipeIo* op = (PendingPipeIo*)calloc(1, sizeof(*op));
    if (!op) return false;
    op->fd = dup(fd);
    if (op->fd < 0) { free(op); return false; }
    op->handle = handle; op->ov = ov; op->buffer = buffer; op->size = size;
    op->writing = writing; op->completion = completion; op->thread = guest_thread_current_id();
    if (!op->thread) op->thread = (u32)(uptr)teb_current();
    ov->internal_high = 0;
    __atomic_store_n(&ov->internal, 0x103u, __ATOMIC_RELEASE);
    if (!completion) {
        if (u32 ev = ov->event & ~1u)
            ResetEvent(ev);
    }
    mew4g_mutex_lock(&g_pending_pipe_lock);
    op->next = g_pending_pipe_io; g_pending_pipe_io = op;
    Mew4gThread* worker = mew4g_thread_create("mew4g-pipe-io", pending_pipe_worker, op, 0, 1);
    if (!worker) {
        g_pending_pipe_io = op->next;
        __atomic_store_n(&ov->internal, 0xc0000001u, __ATOMIC_RELEASE);
        close(op->fd); free(op);
    }
    mew4g_mutex_unlock(&g_pending_pipe_lock);
    return worker != nullptr;
}

bool pending_pipe_cancel(u32 handle, Overlapped32* ov, u32 thread, bool wait) {
    bool found = false;
    for (;;) {
        bool active = false;
        mew4g_mutex_lock(&g_pending_pipe_lock);
        for (PendingPipeIo* p = g_pending_pipe_io; p; p = p->next) {
            if (p->handle == handle && (!ov || p->ov == ov) && (!thread || p->thread == thread)) {
                __atomic_store_n(&p->cancelled, 1u, __ATOMIC_RELEASE);
                found = active = true;
            }
        }
        mew4g_mutex_unlock(&g_pending_pipe_lock);
        if (!wait || !active) return found;
        time_sleep_ms(1);
    }
}

PendingDirectoryIo* g_pending_directory_io;
mew4g_mutex_t g_pending_directory_lock = MEW4G_MUTEX_INITIALIZER;

bool pending_directory_cancel(u32 handle, Overlapped32* ov, u32 thread, bool wait) {
    bool found = false;
    for (;;) {
        bool active = false;
        mew4g_mutex_lock(&g_pending_directory_lock);
        for (PendingDirectoryIo* p = g_pending_directory_io; p; p = p->next) {
            if (p->handle == handle && (!ov || p->ov == ov) && (!thread || p->thread == thread)) {
                __atomic_store_n(&p->cancelled, 1u, __ATOMIC_RELEASE);
                found = active = true;
            }
        }
        mew4g_mutex_unlock(&g_pending_directory_lock);
        if (!wait || !active) return found;
        time_sleep_ms(1);
    }
}

u32 pending_directory_read(PendingDirectoryIo* op, u32* bytes) {
    for (;;) {
        if (__atomic_load_n(&op->cancelled, __ATOMIC_ACQUIRE)) return ERROR_OPERATION_ABORTED;
        u32 result = file_notify_read(&op->state, op->path, op->subtree, op->filter,
                                      op->buffer, op->size, bytes);
        if (result == kFileNotifyFailed) return ERROR_ACCESS_DENIED;
        if (result == kFileNotifyOverflow) { *bytes = 0; return 0; }
        if (result == kFileNotifyChanged) return 0;
        time_sleep_ms(20);
    }
}

void pending_directory_remove(PendingDirectoryIo* op) {
    file_notify_state_free(op->state);
    mew4g_mutex_lock(&g_pending_directory_lock);
    PendingDirectoryIo** link = &g_pending_directory_io;
    while (*link && *link != op) link = &(*link)->next;
    if (*link) *link = op->next;
    mew4g_mutex_unlock(&g_pending_directory_lock);
}

void* pending_directory_worker(void* arg) {
    PendingDirectoryIo* op = (PendingDirectoryIo*)arg;
    u32 bytes = 0, error = pending_directory_read(op, &bytes);
    u32 event = op->completion ? 0 : op->ov->event;
    op->ov->internal_high = bytes;
    __atomic_store_n(&op->ov->internal, error ? (error == ERROR_OPERATION_ABORTED ? 0xc0000120u : 0xc0000001u) : 0u, __ATOMIC_RELEASE);
    if (op->completion)
        apc_push_to(op->thread, op->completion, error, bytes, (u32)(uptr)op->ov, 0, false, 0);
    else {
        iocp_complete(op->handle, op->ov, bytes, error);
        if (u32 ev = event & ~1u)
            SetEvent(ev);
    }
    pending_directory_remove(op);
    free(op);
    return nullptr;
}


u32 MEW4GAPI CreateIoCompletionPort(u32 file_handle, u32 existing_port,
                                    u32 completion_key, u32 concurrent_threads) {
    (void)concurrent_threads; // the queue never throttles runnable threads
    if (file_handle == kInvalidHandleValue) {
        CompletionPort* p = (CompletionPort*)calloc(1, sizeof(*p));
        if (!p) {
            teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
            return 0;
        }
        mew4g_mutex_init(&p->lock, 0);
        mew4g_cond_init(&p->cond);
        p->refs = 1;
        p->handle_refs = 1;
        u32 handle = handle_alloc(HANDLE_COMPLETION, p);
        if (!handle) {
            mew4g_mutex_destroy(&p->lock);
            mew4g_cond_destroy(&p->cond);
            free(p);
            teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
            return 0;
        }
        teb_set_last_error(0);
        return handle;
    }
    if (!existing_port) {
        u32 port = CreateIoCompletionPort(kInvalidHandleValue, 0, 0, concurrent_threads);
        if (!port) return 0;
        if (!CreateIoCompletionPort(file_handle, port, completion_key, concurrent_threads)) {
            CloseHandle(port);
            return 0;
        }
        return port;
    }
    mew4g_mutex_lock(&g_port_lock);
    CompletionPort* p = (CompletionPort*)handle_get(existing_port, HANDLE_COMPLETION);
    if (!p || p->closed || !handle_get_any(file_handle, nullptr)) {
        mew4g_mutex_unlock(&g_port_lock);
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return 0;
    }
    u32 slot = kMaxPortAssociations;
    for (u32 i = 0; i < kMaxPortAssociations; i++) {
        if (g_port_assocs[i].port && g_port_assocs[i].handle == file_handle) {
            slot = i;
            break;
        }
        if (!g_port_assocs[i].port && slot == kMaxPortAssociations)
            slot = i;
    }
    if (slot == kMaxPortAssociations) {
        mew4g_mutex_unlock(&g_port_lock);
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return 0;
    }
    g_port_assocs[slot] = {file_handle, p, completion_key};
    mew4g_mutex_unlock(&g_port_lock);
    teb_set_last_error(0);
    return existing_port;
}

BOOL MEW4GAPI PostQueuedCompletionStatus(u32 port_handle, u32 bytes,
                                         u32 completion_key, void* overlapped) {
    mew4g_mutex_lock(&g_port_lock);
    CompletionPort* p = (CompletionPort*)handle_get(port_handle, HANDLE_COMPLETION);
    bool queued = p && port_push_locked(p, {completion_key, overlapped, bytes, 0});
    mew4g_mutex_unlock(&g_port_lock);
    if (!queued) {
        teb_set_last_error(p ? ERROR_NOT_ENOUGH_MEMORY : ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    teb_set_last_error(0);
    return TRUE_;
}

BOOL MEW4GAPI GetQueuedCompletionStatus(u32 port_handle, u32* bytes,
                                        u32* completion_key, void** overlapped,
                                        u32 timeout_ms) {
    if (bytes)
        *bytes = 0;
    if (completion_key)
        *completion_key = 0;
    if (overlapped)
        *overlapped = nullptr;

    mew4g_mutex_lock(&g_port_lock);
    CompletionPort* p = (CompletionPort*)handle_get(port_handle, HANDLE_COMPLETION);
    if (!p) {
        mew4g_mutex_unlock(&g_port_lock);
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    p->refs++;
    mew4g_mutex_unlock(&g_port_lock);

    const bool timed = timeout_ms != INFINITE;
    const u64 start_ms = (timed && timeout_ms > 0) ? time_monotonic_ns() / 1000000ull : 0;

    CompletionPacket pkt = {};
    u32 status = 0;
    bool dequeued = false;
    bool abandoned = false;
    mew4g_mutex_lock(&p->lock);
    for (;;) {
        if (port_take_locked(p, &pkt)) {
            dequeued = true;
            break;
        }
        if (p->closed) {
            abandoned = true;
            break;
        }
        if (!timed) {
            mew4g_cond_wait(&p->cond, &p->lock);
            continue;
        }
        if (timeout_ms == 0) {
            status = WAIT_TIMEOUT;
            break;
        }
        u64 elapsed = time_monotonic_ns() / 1000000ull - start_ms;
        if (elapsed >= timeout_ms) {
            status = WAIT_TIMEOUT;
            break;
        }
        u32 rem = (u32)(timeout_ms - elapsed);
        // A signal can race the deadline; take a queued packet either way.
        if (mew4g_cond_timedwait_ms(&p->cond, &p->lock, rem) != 0 && !p->count) {
            status = WAIT_TIMEOUT;
            break;
        }
    }
    mew4g_mutex_unlock(&p->lock);

    mew4g_mutex_lock(&g_port_lock);
    port_release_locked(p);
    mew4g_mutex_unlock(&g_port_lock);

    if (abandoned) {
        teb_set_last_error(kErrorAbandonedWait0);
        return FALSE_;
    }
    if (!dequeued) {
        teb_set_last_error(status);
        return FALSE_;
    }
    if (bytes)
        *bytes = pkt.bytes;
    if (completion_key)
        *completion_key = pkt.key;
    if (overlapped)
        *overlapped = pkt.overlapped;
    // The packet is delivered even when the I/O it describes failed; Windows
    // reports that case through FALSE plus the error code.
    if (pkt.status) {
        teb_set_last_error(pkt.status);
        return FALSE_;
    }
    teb_set_last_error(0);
    return TRUE_;
}

} // extern "C"
