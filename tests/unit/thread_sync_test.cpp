#include "win32/win32.h"
#include "win32/thread.h"
#include "win32/kernel32.h"
#include "win32/kernel32/file_notify.h"
#include "core/guest_thread.h"
#include "core/handles.h"
#include "core/log.h"
#include "core/teb.h"
#include "core/time.h"
#include "core/profiler.h"
#include "core/sync.h"
#include "module/module.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

extern "C" {
void MEW4GAPI InitializeCriticalSection(CRITICAL_SECTION* cs);
void MEW4GAPI EnterCriticalSection(CRITICAL_SECTION* cs);
BOOL MEW4GAPI TryEnterCriticalSection(CRITICAL_SECTION* cs);
void MEW4GAPI LeaveCriticalSection(CRITICAL_SECTION* cs);
void MEW4GAPI DeleteCriticalSection(CRITICAL_SECTION* cs);
void MEW4GAPI InitializeSRWLock(void* lock);
void MEW4GAPI AcquireSRWLockExclusive(void* lock);
void MEW4GAPI AcquireSRWLockShared(void* lock);
void MEW4GAPI ReleaseSRWLockExclusive(void* lock);
void MEW4GAPI ReleaseSRWLockShared(void* lock);
BOOL MEW4GAPI TryAcquireSRWLockExclusive(void* lock);
BOOL MEW4GAPI TryAcquireSRWLockShared(void* lock);
BOOL MEW4GAPI SleepConditionVariableSRW(void* cv, void* srw, u32 ms, u32 flags);
BOOL MEW4GAPI SleepConditionVariableCS(void* cv, void* cs, u32 ms);
void thread_cv_signal(void* cv);
void thread_cv_broadcast(void* cv);
u32 MEW4GAPI CreateEventA(void* sa, BOOL manual, BOOL initial, const char* name);
BOOL MEW4GAPI SetEvent(u32 handle);
BOOL MEW4GAPI ResetEvent(u32 handle);
BOOL MEW4GAPI PulseEvent(u32 handle);
u32 MEW4GAPI CreateMutexA(void* sa, BOOL initial_owner, const char* name);
BOOL MEW4GAPI ReleaseMutex(u32 handle);
u32 MEW4GAPI CreateSemaphoreA(void* sa, i32 initial, i32 maximum, const char* name);
BOOL MEW4GAPI ReleaseSemaphore(u32 handle, i32 release, i32* previous);
u32 MEW4GAPI WaitForSingleObject(u32 handle, u32 ms);
u32 MEW4GAPI WaitForMultipleObjects(u32 count, const u32* handles, BOOL wait_all, u32 ms);
}

// --- Minimal runtime stubs for standalone unit testing --------------------
static __thread u32 g_test_tid = 1;
static __thread u32 g_test_last_error = 0;

u32 guest_thread_current_id(void) { return g_test_tid; }
u32 guest_thread_main_id(void) { return 1; }
TEB* guest_thread_main_teb(void) { return nullptr; }
bool guest_thread_create(usize, void* (*)(void*), void*, GuestThread*, bool,
                         void (*)(GuestThread*)) { return false; }
bool guest_thread_join(GuestThread*) { return false; }
void guest_thread_detach(GuestThread*) {}
void guest_thread_exit_current(u32) { abort(); }

void teb_set_last_error(u32 err) { g_test_last_error = err; }
u32 teb_get_last_error(void) { return g_test_last_error; }
TEB* teb_current(void) { return nullptr; }
u32 teb_alloc_tls_slot(void) { return 0xffffffffu; }
bool teb_free_tls_slot(u32) { return false; }
u32 teb_get_tls(u32) { return 0; }
bool teb_set_tls(u32, u32) { return false; }

void log_printf(LogLevel, const char*, ...) {}
bool profiler_active(void) { return false; }
void prof_note(const char*, u64) {}
Module* module_main(void) { return nullptr; }
Module* module_find(const char*) { return nullptr; }
Module* module_register_builtin(const char*, const ModuleExport*, u32, u16, void*) { return nullptr; }
bool module_set_export_fn(Module*, const char*, void*) { return false; }
bool module_add_export(Module*, const char*, void*) { return false; }
void fibers_thread_detach(void) {}
extern "C" void user32_detach_thread(void) {}
u64 time_monotonic_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (u64)ts.tv_sec * 1000000000ull + (u64)ts.tv_nsec;
}
u64 time_epoch_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (u64)ts.tv_sec * 1000000000ull + (u64)ts.tv_nsec;
}
i32 utf16_to_utf8(const u16*, i32, char* dst, i32 cap) {
    if (dst && cap > 0) dst[0] = 0;
    return 0;
}
u32 mew4g_process_affinity_mask(void) { return 1; }
bool mew4g_host_apply_affinity(u32) { return true; }
bool mew4g_host_apply_affinity_tid(u32, u32) { return true; }
void kernel32_apc_thread_exit(u32) {}
bool kernel32_queue_timer_apc(u32, u32, u32, u32, u32, u32) { return true; }
void kernel32_cancel_timer_apc(u32) {}
bool file_notify_watch_probe(ChangeWatch*) { return false; }
u32 file_notify_watch_wait(ChangeWatch*, u32) { return WAIT_TIMEOUT; }
void file_notify_watch_retain(ChangeWatch*) {}
void file_notify_watch_free(ChangeWatch*) {}

// Minimal pthread-backed mew4g_mutex / mew4g_cond so the test runs with real
// multi-threaded contention under both glibc and musl toolchains.
int mew4g_mutex_init(mew4g_mutex_t* m, int recursive) {
    if (!recursive) return pthread_mutex_init(&m->m, nullptr);
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
    int rc = pthread_mutex_init(&m->m, &a);
    pthread_mutexattr_destroy(&a);
    return rc;
}
int mew4g_mutex_destroy(mew4g_mutex_t* m) { return pthread_mutex_destroy(&m->m); }
int mew4g_mutex_lock(mew4g_mutex_t* m) { return pthread_mutex_lock(&m->m); }
int mew4g_mutex_trylock(mew4g_mutex_t* m) { return pthread_mutex_trylock(&m->m); }
int mew4g_mutex_unlock(mew4g_mutex_t* m) { return pthread_mutex_unlock(&m->m); }
int mew4g_cond_init(mew4g_cond_t* c) { return pthread_cond_init(&c->c, nullptr); }
int mew4g_cond_destroy(mew4g_cond_t* c) { return pthread_cond_destroy(&c->c); }
int mew4g_cond_signal(mew4g_cond_t* c) { return pthread_cond_signal(&c->c); }
int mew4g_cond_broadcast(mew4g_cond_t* c) { return pthread_cond_broadcast(&c->c); }
int mew4g_cond_wait(mew4g_cond_t* c, mew4g_mutex_t* m) { return pthread_cond_wait(&c->c, &m->m); }
int mew4g_cond_timedwait(mew4g_cond_t* c, mew4g_mutex_t* m, const struct timespec* abs) {
    return pthread_cond_timedwait(&c->c, &m->m, abs);
}
int mew4g_cond_timedwait_ms(mew4g_cond_t* c, mew4g_mutex_t* m, u32 timeout_ms) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += timeout_ms / 1000u;
    ts.tv_nsec += (long)(timeout_ms % 1000u) * 1000000L;
    if (ts.tv_nsec >= 1000000000L) {
        ts.tv_sec++;
        ts.tv_nsec -= 1000000000L;
    }
    return pthread_cond_timedwait(&c->c, &m->m, &ts);
}

extern "C" BOOL MEW4GAPI CloseHandle(u32 handle) {
    HandleType type = HANDLE_NONE;
    void* ptr = nullptr;
    if (!handle_close(handle, &ptr, &type))
        return FALSE_;
    thread_close_object(type, ptr);
    return TRUE_;
}

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "thread_sync_test failed at line %d\n", __LINE__); return 1; } } while (0)

// --- Cross-thread LeaveCriticalSection (970e722f) -------------------------
struct CrossLeaveCtx {
    CRITICAL_SECTION* cs;
    u32 tid;
};

static void* cross_leave_worker(void* arg) {
    CrossLeaveCtx* ctx = (CrossLeaveCtx*)arg;
    g_test_tid = ctx->tid;
    LeaveCriticalSection(ctx->cs);
    return nullptr;
}

static int test_critical_section(void) {
    CRITICAL_SECTION cs;
    InitializeCriticalSection(&cs);
    g_test_tid = 1;

    // Recursive enter/leave + TryEnter
    EnterCriticalSection(&cs);
    CHECK(TryEnterCriticalSection(&cs) == TRUE_);
    CHECK(cs.RecursionCount == 2);
    LeaveCriticalSection(&cs);
    CHECK(cs.RecursionCount == 1);

    // Cross-thread LeaveCriticalSection must release ownership so another
    // thread can enter without deadlocking (RAGE worker-pool pattern).
    CrossLeaveCtx ctx = {&cs, 2};
    pthread_t th;
    CHECK(pthread_create(&th, nullptr, cross_leave_worker, &ctx) == 0);
    pthread_join(th, nullptr);
    CHECK(cs.RecursionCount == 0);
    CHECK(cs.OwningThread == 0);

    // Zero guest_thread_current_id() must still enforce mutual exclusion
    g_test_tid = 0;
    EnterCriticalSection(&cs);
    CHECK(cs.RecursionCount == 1);
    CHECK(cs.OwningThread != 0);
    LeaveCriticalSection(&cs);
    CHECK(cs.RecursionCount == 0);
    g_test_tid = 1;

    DeleteCriticalSection(&cs);
    return 0;
}

// --- SleepConditionVariableCS with recursion > 1 --------------------------
struct CvCsCtx {
    CRITICAL_SECTION* cs;
    u32* cv;
    bool ready;
};

static void* cv_cs_waker(void* arg) {
    CvCsCtx* ctx = (CvCsCtx*)arg;
    g_test_tid = 3;
    usleep(5000);
    EnterCriticalSection(ctx->cs);
    ctx->ready = true;
    thread_cv_signal(ctx->cv);
    LeaveCriticalSection(ctx->cs);
    return nullptr;
}

static int test_cv_cs(void) {
    CRITICAL_SECTION cs;
    u32 cv = 0;
    InitializeCriticalSection(&cs);
    CvCsCtx ctx = {&cs, &cv, false};

    EnterCriticalSection(&cs);
    EnterCriticalSection(&cs);
    CHECK(cs.RecursionCount == 2);

    pthread_t th;
    CHECK(pthread_create(&th, nullptr, cv_cs_waker, &ctx) == 0);
    while (!ctx.ready)
        CHECK(SleepConditionVariableCS(&cv, &cs, 2000) == TRUE_);
    CHECK(cs.RecursionCount == 2);
    pthread_join(th, nullptr);

    LeaveCriticalSection(&cs);
    LeaveCriticalSection(&cs);
    DeleteCriticalSection(&cs);
    return 0;
}

// --- Contended SRWLOCK (exclusive + shared + CV) --------------------------
struct SrwStressCtx {
    u32* srw;
    u32* counter;
    u32 tid;
};

static void* srw_writer_worker(void* arg) {
    SrwStressCtx* ctx = (SrwStressCtx*)arg;
    g_test_tid = ctx->tid;
    for (int i = 0; i < 2000; i++) {
        AcquireSRWLockExclusive(ctx->srw);
        (*ctx->counter)++;
        ReleaseSRWLockExclusive(ctx->srw);
    }
    return nullptr;
}

static void* srw_reader_worker(void* arg) {
    SrwStressCtx* ctx = (SrwStressCtx*)arg;
    g_test_tid = ctx->tid;
    for (int i = 0; i < 2000; i++) {
        AcquireSRWLockShared(ctx->srw);
        volatile u32 v = *ctx->counter;
        (void)v;
        ReleaseSRWLockShared(ctx->srw);
    }
    return nullptr;
}

static int test_srwlock(void) {
    u32 srw = 0;
    InitializeSRWLock(&srw);
    CHECK(TryAcquireSRWLockShared(&srw) == TRUE_);
    CHECK(TryAcquireSRWLockShared(&srw) == TRUE_);
    CHECK(TryAcquireSRWLockExclusive(&srw) == FALSE_);
    ReleaseSRWLockShared(&srw);
    ReleaseSRWLockShared(&srw);
    CHECK(TryAcquireSRWLockExclusive(&srw) == TRUE_);
    CHECK(TryAcquireSRWLockShared(&srw) == FALSE_);
    ReleaseSRWLockExclusive(&srw);

    u32 counter = 0;
    pthread_t threads[4];
    SrwStressCtx ctx[4] = {
        {&srw, &counter, 10},
        {&srw, &counter, 11},
        {&srw, &counter, 12},
        {&srw, &counter, 13},
    };
    CHECK(pthread_create(&threads[0], nullptr, srw_writer_worker, &ctx[0]) == 0);
    CHECK(pthread_create(&threads[1], nullptr, srw_writer_worker, &ctx[1]) == 0);
    CHECK(pthread_create(&threads[2], nullptr, srw_reader_worker, &ctx[2]) == 0);
    CHECK(pthread_create(&threads[3], nullptr, srw_reader_worker, &ctx[3]) == 0);
    for (int i = 0; i < 4; i++)
        pthread_join(threads[i], nullptr);
    CHECK(counter == 4000);
    return 0;
}

// --- Events, Mutexes, Semaphores, WaitForMultipleObjects ------------------
static int test_wait_primitives(void) {
    u32 ev = CreateEventA(nullptr, FALSE_, FALSE_, nullptr);
    CHECK(ev != 0);
    // ms == 0 poll must immediately time out and not leave PulseEvent confused
    CHECK(WaitForSingleObject(ev, 0) == WAIT_TIMEOUT);
    CHECK(PulseEvent(ev) == TRUE_);
    CHECK(WaitForSingleObject(ev, 0) == WAIT_TIMEOUT);
    CHECK(SetEvent(ev) == TRUE_);
    CHECK(WaitForSingleObject(ev, 0) == WAIT_OBJECT_0);
    CHECK(WaitForSingleObject(ev, 0) == WAIT_TIMEOUT);

    u32 sem = CreateSemaphoreA(nullptr, 1, 2, nullptr);
    CHECK(sem != 0);
    CHECK(WaitForSingleObject(sem, 0) == WAIT_OBJECT_0);
    CHECK(WaitForSingleObject(sem, 0) == WAIT_TIMEOUT);
    i32 prev = -1;
    CHECK(ReleaseSemaphore(sem, 2, &prev) == TRUE_ && prev == 0);
    CHECK(ReleaseSemaphore(sem, 1, &prev) == FALSE_); // ERROR_TOO_MANY_POSTS

    u32 mut = CreateMutexA(nullptr, FALSE_, nullptr);
    CHECK(mut != 0);
    CHECK(ReleaseMutex(mut) == FALSE_); // not owner
    CHECK(WaitForSingleObject(mut, 0) == WAIT_OBJECT_0);
    CHECK(WaitForSingleObject(mut, 0) == WAIT_OBJECT_0); // recursive
    CHECK(ReleaseMutex(mut) == TRUE_);
    CHECK(ReleaseMutex(mut) == TRUE_);
    CHECK(ReleaseMutex(mut) == FALSE_);

    // WaitForMultipleObjects(wait_all = TRUE) must be atomic
    u32 handles[2] = {ev, sem};
    CHECK(WaitForMultipleObjects(2, handles, TRUE_, 0) == WAIT_TIMEOUT);
    // sem must NOT have been decremented by the failed wait_all
    CHECK(SetEvent(ev) == TRUE_);
    CHECK(WaitForMultipleObjects(2, handles, TRUE_, 0) == WAIT_OBJECT_0);
    CHECK(WaitForSingleObject(sem, 0) == WAIT_OBJECT_0);
    CHECK(WaitForSingleObject(sem, 0) == WAIT_TIMEOUT);

    CloseHandle(ev);
    CloseHandle(sem);
    CloseHandle(mut);
    return 0;
}

int main(void) {
    if (test_critical_section()) return 1;
    if (test_cv_cs()) return 1;
    if (test_srwlock()) return 1;
    if (test_wait_primitives()) return 1;
    puts("thread_sync ok");
    return 0;
}
