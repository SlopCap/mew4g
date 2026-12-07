#include "win32/kernel32/internal.h"

extern "C" {

// ---------------------------------------------------------------------------
// Thread pools
//
// The Windows thread-pool API hands the guest opaque pointers (PTP_TIMER,
// PTP_WAIT, PTP_WORK), not table handles. Each object below owns a native
// thread that performs the actual delay/wait and then calls the guest
// callback. A callback instance is stack-allocated per invocation so
// FreeLibraryWhenCallbackReturns can release the module after the callback
// has returned.
// ---------------------------------------------------------------------------

extern "C" BOOL MEW4GAPI ReleaseMutex(u32 handle);
extern "C" BOOL MEW4GAPI ReleaseSemaphore(u32 handle, i32 release, i32* previous);
extern "C" u32 MEW4GAPI WaitForSingleObject(u32 handle, u32 ms);


namespace {

struct PoolCallbackInstance {
    u32 free_module;
};

// FILETIME due times are either a negative relative interval in 100ns units
// or an absolute UTC time. Both are converted to a delay from now.
static u64 pool_due_ms(const FILETIME* due) {
    if (!due)
        return 0;
    i64 ticks = (i64)(((u64)due->dwHighDateTime << 32) | due->dwLowDateTime);
    if (ticks < 0)
        return (0ull - (u64)ticks) / 10000ull;
    struct timespec now_ts;
    clock_gettime(CLOCK_REALTIME, &now_ts);
    u64 now = (u64)(now_ts.tv_sec + 11644473600ll) * 10000000ull +
              (u64)now_ts.tv_nsec / 100;
    if ((u64)ticks <= now)
        return 0;
    return ((u64)ticks - now) / 10000;
}

static void add_ms64(struct timespec* ts, u64 ms) {
    u64 sec = ms / 1000ull;
    if (sec > 0x3fffffffu)
        sec = 0x3fffffffu;
    ts->tv_sec += (time_t)sec;
    ts->tv_nsec += (long)(ms % 1000ull) * 1000000L;
    if (ts->tv_nsec >= 1000000000L) {
        ts->tv_nsec -= 1000000000L;
        ts->tv_sec += 1;
    }
}

static void pool_call_done(PoolCallbackInstance* inst) {
    if (inst->free_module)
        FreeLibrary(inst->free_module);
}

struct PoolTimer {
    mew4g_mutex_t lock;
    mew4g_cond_t cond;
    GuestThread thread;
    PoolTimerCallback callback;
    void* param;
    u64 due_ms;
    u32 period_ms;
    u32 generation;
    bool active;
    bool running;
    bool closing;
};

static void* pool_timer_thread(void* arg) {
    PoolTimer* t = (PoolTimer*)arg;
    mew4g_mutex_lock(&t->lock);
    for (;;) {
        while (!t->closing && (!t->active || t->running))
            mew4g_cond_wait(&t->cond, &t->lock);
        if (t->closing)
            break;
        struct timespec deadline;
        clock_gettime(CLOCK_REALTIME, &deadline);
        add_ms64(&deadline, t->due_ms);
        u32 wait_gen = t->generation;
        while (t->active && !t->closing) {
            if (mew4g_cond_timedwait(&t->cond, &t->lock, &deadline) != 0)
                break;
            // Signalled: only recompute the deadline when SetThreadpoolTimer rearmed it.
            if (!t->active)
                break;
            if (t->generation != wait_gen) {
                wait_gen = t->generation;
                clock_gettime(CLOCK_REALTIME, &deadline);
                add_ms64(&deadline, t->due_ms);
            }
        }
        if (!t->active || t->closing)
            continue;
        t->running = true;
        u32 generation = t->generation;
        PoolTimerCallback cb = t->callback;
        void* param = t->param;
        mew4g_mutex_unlock(&t->lock);
        PoolCallbackInstance inst = {};
        cb(&inst, param, t);
        pool_call_done(&inst);
        mew4g_mutex_lock(&t->lock);
        t->running = false;
        if (t->generation == generation) {
            if (t->period_ms)
                t->due_ms = t->period_ms;
            else
                t->active = false;
        }
        mew4g_cond_broadcast(&t->cond);
    }
    mew4g_mutex_unlock(&t->lock);
    return nullptr;
}

struct PoolWait {
    mew4g_mutex_t lock;
    mew4g_cond_t cond;
    GuestThread thread;
    PoolWaitCallback callback;
    void* param;
    u32 object;
    bool has_timeout;
    u64 timeout_ms;
    u32 generation;
    bool active;
    bool running;
    bool closing;
};

static void* pool_wait_thread(void* arg) {
    PoolWait* w = (PoolWait*)arg;
    mew4g_mutex_lock(&w->lock);
    for (;;) {
        while (!w->closing && !w->active)
            mew4g_cond_wait(&w->cond, &w->lock);
        if (w->closing)
            break;
        u32 object = w->object;
        u32 generation = w->generation;
        bool has_timeout = w->has_timeout;
        u64 remaining = w->timeout_ms;
        u32 result = WAIT_TIMEOUT;
        // Poll in bounded slices so cancellation, replacement and close can
        // interrupt an otherwise infinite wait on a guest object.
        do {
            u32 slice = has_timeout && remaining < 20 ? (u32)remaining : 20;
            struct timespec before, after;
            clock_gettime(CLOCK_MONOTONIC, &before);
            mew4g_mutex_unlock(&w->lock);
            result = WaitForSingleObject(object, slice);
            clock_gettime(CLOCK_MONOTONIC, &after);
            mew4g_mutex_lock(&w->lock);
            if (w->closing || !w->active || w->generation != generation)
                break;
            if (has_timeout) {
                i64 elapsed = (i64)(after.tv_sec - before.tv_sec) * 1000 +
                              (after.tv_nsec - before.tv_nsec) / 1000000;
                u64 used = elapsed > 0 ? (u64)elapsed : slice;
                remaining = used >= remaining ? 0 : remaining - used;
            }
        } while (result == WAIT_TIMEOUT && (!has_timeout || remaining));
        if (w->closing || !w->active || w->generation != generation)
            continue;
        w->active = false; // consume this registration before invoking callback
        w->running = true;
        PoolWaitCallback cb = w->callback;
        void* param = w->param;
        mew4g_mutex_unlock(&w->lock);
        PoolCallbackInstance inst = {};
        cb(&inst, param, w, result);
        pool_call_done(&inst);
        mew4g_mutex_lock(&w->lock);
        w->running = false;
        mew4g_cond_broadcast(&w->cond);
    }
    mew4g_mutex_unlock(&w->lock);
    return nullptr;
}

struct WorkRun;
struct PoolWork {
    mew4g_mutex_t lock;
    mew4g_cond_t cond;
    PoolWorkCallback callback;
    void* param;
    u32 running;
    bool closing;
    WorkRun* runs;
};

struct WorkRun {
    PoolWork* work;
    PoolCallbackInstance inst;
    GuestThread thread;
    bool done;
    WorkRun* next;
};

static WorkRun* pool_work_take_done_locked(PoolWork* w) {
    WorkRun* dead = nullptr;
    WorkRun** link = &w->runs;
    while (*link) {
        WorkRun* r = *link;
        if (r->done) {
            *link = r->next;
            r->next = dead;
            dead = r;
        } else {
            link = &r->next;
        }
    }
    return dead;
}

static void pool_work_free_list(WorkRun* list) {
    while (list) {
        WorkRun* next = list->next;
        join_pool_guest(&list->thread);
        free(list);
        list = next;
    }
}

static void* pool_work_thread(void* arg) {
    WorkRun* run = (WorkRun*)arg;
    PoolWork* w = run->work;
    w->callback(&run->inst, w->param, w);
    pool_call_done(&run->inst);
    mew4g_mutex_lock(&w->lock);
    run->done = true;
    w->running--;
    mew4g_cond_broadcast(&w->cond);
    mew4g_mutex_unlock(&w->lock);
    return nullptr;
}

} // namespace

void* MEW4GAPI CreateThreadpoolTimer(PoolTimerCallback callback, void* param, void* env) {
    (void)env;
    if (!callback)
        return nullptr;
    PoolTimer* t = (PoolTimer*)calloc(1, sizeof(PoolTimer));
    if (!t)
        return nullptr;
    t->callback = callback;
    t->param = param;
    mew4g_mutex_init(&t->lock, 0);
    mew4g_cond_init(&t->cond);
    if (!guest_thread_create(128 * 1024, pool_timer_thread, t, &t->thread, false)) {
        mew4g_cond_destroy(&t->cond);
        mew4g_mutex_destroy(&t->lock);
        free(t);
        return nullptr;
    }
    return t;
}

void MEW4GAPI SetThreadpoolTimer(void* timer, const FILETIME* due, u32 period,
                                 u32 window_length) {
    (void)window_length;
    PoolTimer* t = (PoolTimer*)timer;
    if (!t)
        return;
    mew4g_mutex_lock(&t->lock);
    ++t->generation;
    if (!due) {
        t->active = false;
    } else {
        t->due_ms = pool_due_ms(due);
        t->period_ms = period;
        t->active = true;
    }
    mew4g_cond_broadcast(&t->cond);
    mew4g_mutex_unlock(&t->lock);
}

void MEW4GAPI WaitForThreadpoolTimerCallbacks(void* timer, BOOL cancel_pending) {
    PoolTimer* t = (PoolTimer*)timer;
    if (!t)
        return;
    mew4g_mutex_lock(&t->lock);
    if (cancel_pending) {
        t->active = false;
        mew4g_cond_broadcast(&t->cond);
    }
    while (t->running)
        mew4g_cond_wait(&t->cond, &t->lock);
    mew4g_mutex_unlock(&t->lock);
}

void MEW4GAPI CloseThreadpoolTimer(void* timer) {
    PoolTimer* t = (PoolTimer*)timer;
    if (!t)
        return;
    mew4g_mutex_lock(&t->lock);
    t->closing = true;
    t->active = false;
    mew4g_cond_broadcast(&t->cond);
    mew4g_mutex_unlock(&t->lock);
    join_pool_guest(&t->thread);
    mew4g_cond_destroy(&t->cond);
    mew4g_mutex_destroy(&t->lock);
    free(t);
}

void* MEW4GAPI CreateThreadpoolWait(PoolWaitCallback callback, void* param, void* env) {
    (void)env;
    if (!callback)
        return nullptr;
    PoolWait* w = (PoolWait*)calloc(1, sizeof(PoolWait));
    if (!w)
        return nullptr;
    w->callback = callback;
    w->param = param;
    mew4g_mutex_init(&w->lock, 0);
    mew4g_cond_init(&w->cond);
    if (!guest_thread_create(128 * 1024, pool_wait_thread, w, &w->thread, false)) {
        mew4g_cond_destroy(&w->cond);
        mew4g_mutex_destroy(&w->lock);
        free(w);
        return nullptr;
    }
    return w;
}

void MEW4GAPI SetThreadpoolWait(void* wait, u32 object, const FILETIME* timeout) {
    PoolWait* w = (PoolWait*)wait;
    if (!w)
        return;
    mew4g_mutex_lock(&w->lock);
    ++w->generation;
    if (!object) {
        w->active = false;
    } else {
        w->object = object;
        w->has_timeout = timeout != nullptr;
        w->timeout_ms = timeout ? pool_due_ms(timeout) : 0;
        w->active = true;
    }
    mew4g_cond_broadcast(&w->cond);
    mew4g_mutex_unlock(&w->lock);
}

void MEW4GAPI CloseThreadpoolWait(void* wait) {
    PoolWait* w = (PoolWait*)wait;
    if (!w)
        return;
    mew4g_mutex_lock(&w->lock);
    w->closing = true;
    w->active = false;
    mew4g_cond_broadcast(&w->cond);
    mew4g_mutex_unlock(&w->lock);
    join_pool_guest(&w->thread);
    mew4g_cond_destroy(&w->cond);
    mew4g_mutex_destroy(&w->lock);
    free(w);
}

void* MEW4GAPI CreateThreadpoolWork(PoolWorkCallback callback, void* param, void* env) {
    (void)env;
    if (!callback)
        return nullptr;
    PoolWork* w = (PoolWork*)calloc(1, sizeof(PoolWork));
    if (!w)
        return nullptr;
    w->callback = callback;
    w->param = param;
    mew4g_mutex_init(&w->lock, 0);
    mew4g_cond_init(&w->cond);
    return w;
}

void MEW4GAPI SubmitThreadpoolWork(void* work) {
    PoolWork* w = (PoolWork*)work;
    if (!w)
        return;
    WorkRun* run = (WorkRun*)calloc(1, sizeof(WorkRun));
    if (!run)
        return;
    run->work = w;
    mew4g_mutex_lock(&w->lock);
    WorkRun* dead = pool_work_take_done_locked(w);
    if (w->closing) {
        mew4g_mutex_unlock(&w->lock);
        pool_work_free_list(dead);
        free(run);
        return;
    }
    w->running++;
    if (!guest_thread_create(128 * 1024, pool_work_thread, run, &run->thread, false)) {
        w->running--;
        mew4g_mutex_unlock(&w->lock);
        pool_work_free_list(dead);
        free(run);
        return;
    }
    run->next = w->runs;
    w->runs = run;
    mew4g_mutex_unlock(&w->lock);
    pool_work_free_list(dead);
}

void MEW4GAPI CloseThreadpoolWork(void* work) {
    PoolWork* w = (PoolWork*)work;
    if (!w)
        return;
    mew4g_mutex_lock(&w->lock);
    w->closing = true;
    while (w->running)
        mew4g_cond_wait(&w->cond, &w->lock);
    WorkRun* run = w->runs;
    mew4g_mutex_unlock(&w->lock);
    while (run) {
        WorkRun* next = run->next;
        join_pool_guest(&run->thread);
        free(run);
        run = next;
    }
    mew4g_cond_destroy(&w->cond);
    mew4g_mutex_destroy(&w->lock);
    free(w);
}

void MEW4GAPI FreeLibraryWhenCallbackReturns(void* instance, u32 module) {
    // The callback trampolines call pool_call_done() once the guest callback
    // has returned, which is exactly the documented release point.
    if (instance)
        ((PoolCallbackInstance*)instance)->free_module = module;
}


void MEW4GAPI WaitForThreadpoolWaitCallbacks(void* wait, BOOL cancel_pending) {
    PoolWait* w = (PoolWait*)wait;
    if (!w)
        return;
    mew4g_mutex_lock(&w->lock);
    if (cancel_pending)
        w->active = false;
    mew4g_cond_broadcast(&w->cond);
    while (w->running)
        mew4g_cond_wait(&w->cond, &w->lock);
    mew4g_mutex_unlock(&w->lock);
}

} // extern "C"
