#include "win32/kernel32/internal.h"

extern "C" {

// ---------------------------------------------------------------------------
// Per-thread APCs, used by ReadFileEx completions.
//
// mew4g performs file I/O synchronously, so a ReadFileEx request is completed
// immediately and its completion routine is queued. SleepEx/WaitForSingleObjectEx
// with bAlertable set deliver the queue, matching the Win32 contract closely
// enough for overlapped-loader code.
// ---------------------------------------------------------------------------

struct ApcInvocation {
    u32 routine;
    u32 error;
    u32 bytes;
    u32 overlapped;
    u32 timer;
    u32 flags;
    bool socket;
    bool user;
};

struct ApcQueue {
    u32 teb_key;
    u32 used;
    u32 head;
    u32 count;
    ApcInvocation items[64];
};

ApcQueue g_apc_queues[128];
mew4g_mutex_t g_apc_lock = MEW4G_MUTEX_INITIALIZER;

ApcQueue* apc_find_current_locked(void) {
    // Guest thread ids are unique and never reused, unlike TEB addresses.
    u32 key = guest_thread_current_id();
    if (!key)
        key = (u32)(uptr)teb_current();
    if (!key)
        return nullptr;
    for (u32 i = 0; i < ARRAY_SIZE(g_apc_queues); i++) {
        if (g_apc_queues[i].used && g_apc_queues[i].teb_key == key)
            return &g_apc_queues[i];
    }
    return nullptr;
}

bool apc_push_to(u32 target, u32 routine, u32 error, u32 bytes, u32 overlapped, u32 timer,
                 bool socket = false, u32 flags = 0) {
    if (!routine || !target)
        return false;
    mew4g_mutex_lock(&g_apc_lock);
    ApcQueue* q = nullptr;
    for (u32 i = 0; i < ARRAY_SIZE(g_apc_queues); ++i)
        if (g_apc_queues[i].used && g_apc_queues[i].teb_key == target) {
            q = &g_apc_queues[i]; break;
        }
    if (!q) {
        for (u32 i = 0; i < ARRAY_SIZE(g_apc_queues); i++) {
            if (!g_apc_queues[i].used) {
                q = &g_apc_queues[i];
                memset(q, 0, sizeof(*q));
                q->used = 1;
                q->teb_key = target;
                break;
            }
        }
    }
    if (q && timer) {
        for (u32 i = 0; i < q->count; ++i)
            if (q->items[(q->head + i) % ARRAY_SIZE(q->items)].timer == timer) {
                mew4g_mutex_unlock(&g_apc_lock);
                return true;
            }
    }
    if (!q || q->count >= ARRAY_SIZE(q->items)) {
        mew4g_mutex_unlock(&g_apc_lock);
        return false;
    }
    ApcInvocation* inv = &q->items[(q->head + q->count) % ARRAY_SIZE(q->items)];
    inv->routine = routine;
    inv->error = error;
    inv->bytes = bytes;
    inv->overlapped = overlapped;
    inv->timer = timer;
    inv->socket = socket;
    inv->user = !socket && flags == 0x80000000u;
    inv->flags = flags;
    q->count++;
    mew4g_mutex_unlock(&g_apc_lock);
    return true;
}

bool apc_push(u32 routine, u32 error, u32 bytes, u32 overlapped) {
    u32 target = guest_thread_current_id();
    if (!target) target = (u32)(uptr)teb_current();
    return apc_push_to(target, routine, error, bytes, overlapped, 0);
}

u32 apc_deliver(void) {
    u32 delivered = 0;
    for (;;) {
        ApcInvocation inv;
        mew4g_mutex_lock(&g_apc_lock);
        ApcQueue* q = apc_find_current_locked();
        if (!q || !q->count) {
            mew4g_mutex_unlock(&g_apc_lock);
            break;
        }
        inv = q->items[q->head];
        q->head = (q->head + 1) % ARRAY_SIZE(q->items);
        q->count--;
        mew4g_mutex_unlock(&g_apc_lock);

        if (inv.user) {
            typedef void(MEW4GAPI *UserApcRoutine)(u32);
            ((UserApcRoutine)(uptr)inv.routine)(inv.error);
        } else if (inv.socket) {
            typedef void(MEW4GAPI *SocketApcRoutine)(u32, u32, u32, u32);
            ((SocketApcRoutine)(uptr)inv.routine)(inv.error, inv.bytes, inv.overlapped, inv.flags);
        } else {
            typedef void(MEW4GAPI *ApcRoutine)(u32, u32, u32);
            ((ApcRoutine)(uptr)inv.routine)(inv.error, inv.bytes, inv.overlapped);
        }
        delivered++;
    }
    return delivered;
}


bool kernel32_queue_timer_apc(u32 thread_id, u32 timer, u32 routine, u32 arg, u32 low, u32 high) {
    return apc_push_to(thread_id, routine, arg, low, high, timer);
}

bool kernel32_queue_socket_apc(u32 thread_id, u32 routine, u32 error,
                               u32 bytes, u32 overlapped, u32 flags) {
    return apc_push_to(thread_id, routine, error, bytes, overlapped, 0, true, flags);
}

void kernel32_apc_thread_exit(u32 thread_id) {
    if (!thread_id)
        return;
    mew4g_mutex_lock(&g_apc_lock);
    for (u32 i = 0; i < ARRAY_SIZE(g_apc_queues); ++i) {
        if (g_apc_queues[i].used && g_apc_queues[i].teb_key == thread_id) {
            memset(&g_apc_queues[i], 0, sizeof(g_apc_queues[i]));
            break;
        }
    }
    mew4g_mutex_unlock(&g_apc_lock);
}

void kernel32_cancel_timer_apc(u32 timer) {
    mew4g_mutex_lock(&g_apc_lock);
    for (u32 i = 0; i < ARRAY_SIZE(g_apc_queues); ++i) {
        ApcQueue& q = g_apc_queues[i];
        u32 count = q.count, kept = 0;
        for (u32 j = 0; j < count; ++j) {
            ApcInvocation inv = q.items[(q.head + j) % ARRAY_SIZE(q.items)];
            if (inv.timer != timer)
                q.items[(q.head + kept++) % ARRAY_SIZE(q.items)] = inv;
        }
        q.count = kept;
    }
    mew4g_mutex_unlock(&g_apc_lock);
}

constexpr u32 kWaitIoCompletion = 192;

BOOL MEW4GAPI ReadFileEx(u32 hFile, void* lpBuffer, u32 nBytes,
                         void* lpOverlapped, u32 completion_routine) {
    Overlapped32* ov = (Overlapped32*)lpOverlapped;
    FileObject* f = file_from_handle(hFile);
    if (!f || !ov || ((i32)hFile == -10)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }

    if (f->is_pipe) {
        if (!completion_routine || !f->overlapped ||
            !pending_pipe_submit(hFile, f->fd, ov, lpBuffer, nBytes, false, completion_routine)) {
            teb_set_last_error(ERROR_INVALID_PARAMETER); return FALSE_;
        }
        return TRUE_;
    }
    u64 off = ((u64)ov->offset_high << 32) | ov->offset;
    usize got = 0;
    bool ok = true;
    u32 error = 0;
    u32 nt_status = 0;
    while (got < nBytes) {
        ssize_t r = pread(f->fd, (u8*)lpBuffer + got, nBytes - got,
                          (off_t)(off + got));
        if (r < 0) {
            if (errno == EINTR)
                continue;
            ok = false;
            error = file_error_from_errno(errno);
            nt_status = 0xC0000001u; // STATUS_UNSUCCESSFUL
            break;
        }
        if (r == 0)
            break;
        got += (usize)r;
    }
    if (ok && got == 0 && nBytes > 0) {
        // Starting at or past EOF completes with STATUS_END_OF_FILE; a short
        // read that transferred some bytes still succeeds.
        ok = false;
        error = ERROR_HANDLE_EOF;
        nt_status = 0xC0000011u; // STATUS_END_OF_FILE
    }

    ov->internal = nt_status;
    ov->internal_high = (u32)got;
    // A handle associated with a completion port reports the operation there;
    // the packet is the completion, so no APC is queued for it. Windows
    // ReadFileEx ignores OVERLAPPED::hEvent (callers may store opaque data).
    if (!iocp_complete(hFile, ov, (u32)got, ok ? 0 : error) && completion_routine) {
        apc_push(completion_routine, ok ? 0 : error,
                 (u32)got, (u32)(uptr)ov);
    }
    teb_set_last_error(ok ? 0 : error);
    return TRUE_;
}

u32 MEW4GAPI SleepEx(u32 ms, BOOL alertable) {
    thread_check_terminate();
    if (alertable) {
        if (apc_deliver())
            return kWaitIoCompletion;
        // Poll in short slices so APCs queued by another thread (or by a
        // completion higher up the stack) are observed.
        if (ms == 0) {
            time_sleep_ms(0);
            return 0;
        }
        u64 deadline = ms == (u32)INFINITE ? 0 : time_monotonic_ns() + (u64)ms * 1000000ull;
        for (;;) {
            u32 slice = 10;
            if (deadline) {
                u64 now = time_monotonic_ns();
                if (now >= deadline)
                    return 0;
                u64 left_ms = (deadline - now) / 1000000ull;
                if (left_ms < slice)
                    slice = (u32)left_ms;
            }
            time_sleep_ms(slice);
            if (apc_deliver())
                return kWaitIoCompletion;
        }
    }
    time_sleep_ms(ms);
    return 0;
}

extern "C" u32 MEW4GAPI WaitForSingleObject(u32 handle, u32 ms);

u32 MEW4GAPI WaitForSingleObjectEx(u32 handle, u32 ms, BOOL alertable) {
    if (!alertable)
        return WaitForSingleObject(handle, ms);
    u64 start = time_monotonic_ns();
    for (;;) {
        if (apc_deliver()) return kWaitIoCompletion;
        u64 elapsed = (time_monotonic_ns() - start) / 1000000ull;
        u32 slice = ms == INFINITE ? 10 : (elapsed >= ms ? 0 :
                    (u32)((ms - elapsed) < 10 ? ms - elapsed : 10));
        u32 rc = WaitForSingleObject(handle, slice);
        if (rc != WAIT_TIMEOUT) return rc;
        if (ms != INFINITE && (time_monotonic_ns() - start) / 1000000ull >= ms)
            return WAIT_TIMEOUT;
    }
}

extern "C" u32 MEW4GAPI WaitForMultipleObjects(u32 count, const u32* handles, BOOL wait_all, u32 ms);

u32 MEW4GAPI WaitForMultipleObjectsEx(u32 count, const u32* handles, BOOL wait_all,
                                     u32 ms, BOOL alertable) {
    if (!alertable)
        return WaitForMultipleObjects(count, handles, wait_all, ms);
    u64 start = time_monotonic_ns();
    for (;;) {
        if (apc_deliver()) return kWaitIoCompletion;
        u32 slice = 10;
        if (ms != (u32)INFINITE) {
            u64 elapsed = (time_monotonic_ns() - start) / 1000000ull;
            if (elapsed >= ms) slice = 0;
            else if (ms - elapsed < slice) slice = (u32)(ms - elapsed);
        }
        u32 rc = WaitForMultipleObjects(count, handles, wait_all, slice);
        if (rc != WAIT_TIMEOUT) return rc;
        if (ms != (u32)INFINITE && (time_monotonic_ns() - start) / 1000000ull >= ms)
            return WAIT_TIMEOUT;
    }
}

void MEW4GAPI Sleep(u32 ms) {
    thread_check_terminate();
    if (!MEW4G_DIAG_WAITS) {
        time_sleep_ms(ms);
        return;
    }
    uptr caller = (uptr)__builtin_return_address(0);
    u64 t0 = time_monotonic_ns();
    time_sleep_ms(ms);
    u64 d = time_monotonic_ns() - t0;
    if (d > 40000000ull)
        LOG_DEBUG("DIAGWAIT Sleep ms=%u took=%llums thread=%u caller=%08x", ms,
                 (unsigned long long)(d / 1000000), guest_thread_current_id(), (u32)caller);
}

u32 MEW4GAPI GetTickCount(void) {
    return time_get_tick_count();
}

u64 MEW4GAPI GetTickCount64(void) {
    return time_get_tick_count64();
}

BOOL MEW4GAPI QueryPerformanceCounter(i64* out) {
    if (!out)
        return FALSE_;
    *out = (i64)time_monotonic_ns();
    return TRUE_;
}

BOOL MEW4GAPI QueryPerformanceFrequency(i64* out) {
    if (!out)
        return FALSE_;
    *out = 1000000000ll;
    return TRUE_;
}


} // extern "C"
