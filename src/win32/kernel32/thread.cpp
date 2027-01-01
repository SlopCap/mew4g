#include "config.h"
#include "win32/thread.h"
#include "win32/kernel32.h"
#include "win32/win32.h"
#include "win32/user32.h"
#include "win32/kernel32/file_notify.h"
#include "core/fp_state.h"
#include "core/guest_thread.h"
#include "core/handles.h"
#include "core/log.h"
#include "core/teb.h"
#include "core/time.h"
#include "core/profiler.h"
#include "core/strings.h"
#include "core/wait_wake.h"
#include "module/module.h"

#include <pthread.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <sched.h>
#include <unistd.h>
#include <sys/syscall.h>
#include "core/sync.h"

extern "C" BOOL MEW4GAPI CloseHandle(u32 handle);
extern "C" BOOL MEW4GAPI SetEvent(u32 handle);
extern "C" BOOL MEW4GAPI ResetEvent(u32 handle);

// Startup/load diagnosis: report waits that park a guest thread for long.
// Enabled with MEW4G_DIAG_WAITS in config.h.
static bool diag_waits() {
    return MEW4G_DIAG_WAITS != 0;
}

struct ThreadObj {
    u32 handle;
    u32 start;
    u32 param;
    u32 exit_code;
    bool done;
    mew4g_mutex_t lock;
    mew4g_cond_t cond;
    // CREATE_SUSPENDED gate: the guest entry point does not run while
    // suspend_count > 0. The Win32 loader relies on this for ordered
    // thread startup (UE3 creates its game thread suspended and resumes it
    // after the engine is initialized; running it early makes the engine
    // tick before its world exists).
    mew4g_mutex_t gate_lock;
    mew4g_cond_t gate_cond;
    u32 suspend_count;
    u32 ideal_processor;
    i32 priority; // SetThreadPriority, THREAD_PRIORITY_NORMAL by default
    u32 affinity_mask; // guest CPU mask, inherited from the process
    u32 host_tid;      // Linux tid, set when the host thread starts
    bool priority_boost_disabled;
    u64 start_filetime; // FILETIME ticks, for GetThreadTimes
    volatile u32 terminating;
    u32 terminate_code;
    // Two owners: the thread handle and the running host thread. The object is
    // freed when the last one goes away, so closing a handle early cannot pull
    // the ThreadObj out from under a still-running thread.
    u32 refs;
    // Debug registers set through SetThreadContext. The emulated thread has no
    // hardware breakpoints, but GetThreadContext must report what the guest
    // last wrote so anti-debug code that clears DR7 observes the change.
    u32 debug_regs[6]; // Dr0..Dr3, Dr6, Dr7
    bool has_debug_regs;
    GuestThread gt;
};

// x86 CONTEXT layout for GetThreadContext/SetThreadContext.
struct GuestContext {
    u32 context_flags;                 // 0x00
    u32 dr0, dr1, dr2, dr3, dr6, dr7;  // 0x04..0x18
    u8 float_save[0x70];               // 0x1c
    u32 seg_gs, seg_fs, seg_es, seg_ds; // 0x8c
    u32 edi, esi, ebx, edx, ecx, eax;  // 0x9c
    u32 ebp, eip, seg_cs, eflags;      // 0xb4
    u32 esp, seg_ss;                   // 0xc4
    u8 extended_registers[0x200];      // 0xcc
};

static_assert(sizeof(GuestContext) == 0x2cc, "x86 CONTEXT size");
static_assert(offsetof(GuestContext, dr0) == 0x04, "x86 CONTEXT Dr0");
static_assert(offsetof(GuestContext, float_save) == 0x1c, "x86 CONTEXT FloatSave");
static_assert(offsetof(GuestContext, edi) == 0x9c, "x86 CONTEXT Edi");
static_assert(offsetof(GuestContext, eip) == 0xb8, "x86 CONTEXT Eip");
static_assert(offsetof(GuestContext, esp) == 0xc4, "x86 CONTEXT Esp");
static_assert(offsetof(GuestContext, extended_registers) == 0xcc,
              "x86 CONTEXT ExtendedRegisters");

constexpr u32 CONTEXT_i386 = 0x00010000;
constexpr u32 CONTEXT_CONTROL = CONTEXT_i386 | 0x00000001;
constexpr u32 CONTEXT_INTEGER = CONTEXT_i386 | 0x00000002;
constexpr u32 CONTEXT_SEGMENTS = CONTEXT_i386 | 0x00000004;
constexpr u32 CONTEXT_FLOATING_POINT = CONTEXT_i386 | 0x00000008;
constexpr u32 CONTEXT_DEBUG_REGISTERS = CONTEXT_i386 | 0x00000010;
constexpr u32 CONTEXT_EXTENDED_REGISTERS = CONTEXT_i386 | 0x00000020;
constexpr u32 CONTEXT_XSTATE = CONTEXT_i386 | 0x00000040;
constexpr u32 CONTEXT_ALL_GROUPS = CONTEXT_i386 | 0x0000003f;

struct SyncHeader {
    u32 refs;
    char* name;
    HandleType type;
    SyncHeader* next;
};

static mew4g_mutex_t g_named_sync_lock = MEW4G_MUTEX_INITIALIZER;
static SyncHeader* g_named_sync;

struct EventObj {
    SyncHeader header;
    mew4g_mutex_t lock;
    mew4g_cond_t cond;
    bool manual_reset;
    bool signaled;
    u32 pulse_count;
    u32 auto_pulse; // one-shot wake tokens consumed by a single waiter
    u32 waiters;
};

struct MutexObj {
    SyncHeader header;
    mew4g_mutex_t lock;
    mew4g_cond_t cond;
    u32 owner;
    u32 recursion;
    // Set when the owning thread exits while holding the mutex; the next
    // waiter acquires it and gets WAIT_ABANDONED.
    bool abandoned;
    MutexObj* all_next; // every live mutex, so thread exit can find them
};

struct SemObj {
    SyncHeader header;
    mew4g_mutex_t lock;
    mew4g_cond_t cond;
    u32 count;
    u32 maximum;
};

static MutexObj* g_all_mutexes; // protected by g_named_sync_lock

// Waitable timer: an auto-reset (or manual-reset) event that a worker thread
// signals on a schedule. FMOD's WASAPI output creates one as its mixer clock;
// leaving CreateWaitableTimerA/SetWaitableTimer unimplemented made its audio
// init fail right after IAudioClient::Initialize, so no sound was produced.
struct TimerObj {
    SyncHeader header; // named waitable timers live in the sync namespace
    EventObj* event;
    u32 event_handle;
    mew4g_mutex_t lock;
    mew4g_cond_t cond;
    i64 due_ms; // absolute CLOCK_REALTIME deadline, ms
    u32 period_ms;
    u32 completion;
    u32 completion_arg;
    u32 completion_thread;
    bool active;
    bool stop;
    bool worker_started;
    GuestThread worker;
};

struct CritObj {
    mew4g_mutex_t guard;
    mew4g_cond_t cond;
    u32 owner;
    i32 count;
    u32 waiters;
    u8 debug_info[64];
};

static SyncHeader* named_sync_find(const char* name) {
    // Kernel object names are case-insensitive, and an empty name denotes an
    // unnamed object rather than a shareable "" object.
    if (!name || !*name) return nullptr;
    for (SyncHeader* h = g_named_sync; h; h = h->next)
        if (h->name && strcasecmp(h->name, name) == 0) return h;
    return nullptr;
}

static u32 named_sync_existing(const char* name, HandleType type) {
    SyncHeader* h = named_sync_find(name);
    if (!h) return 0;
    if (h->type != type) { teb_set_last_error(ERROR_INVALID_HANDLE); return 0xffffffffu; }
    u32 handle = handle_alloc(type, h);
    if (!handle) { teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY); return 0xffffffffu; }
    ++h->refs;
    teb_set_last_error(183);
    return handle;
}

u32 thread_open_named_sync(const char* name, HandleType type) {
    if (!name || !*name) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    mew4g_mutex_lock(&g_named_sync_lock);
    SyncHeader* h = named_sync_find(name);
    if (!h || h->type != type) {
        mew4g_mutex_unlock(&g_named_sync_lock);
        teb_set_last_error(h ? ERROR_INVALID_HANDLE : ERROR_FILE_NOT_FOUND);
        return 0;
    }
    u32 result = handle_alloc(type, h);
    if (result) ++h->refs;
    mew4g_mutex_unlock(&g_named_sync_lock);
    if (!result) teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
    return result;
}

static bool named_sync_register(SyncHeader* h, const char* name, HandleType type) {
    h->refs = 1;
    h->type = type;
    if (!name || !*name) return true;
    h->name = strdup(name);
    if (!h->name) return false;
    h->next = g_named_sync;
    g_named_sync = h;
    return true;
}

static __thread ThreadObj* g_current_thread_obj = nullptr;
// Linux tid of the process's first thread; the main thread has no ThreadObj
// until one is created on demand, but affinity changes still need its tid.
static u32 g_main_host_tid;
static constexpr u32 kCritMagic = 0x43524954; // CRIT

// Threads reachable for Toolhelp snapshots. Handles can be closed while a
// thread is still alive, so the registry owns no references: a slot is reused
// once its thread has finished.
static constexpr u32 kThreadRegistryMax = 128;
static ThreadObj* g_thread_registry[kThreadRegistryMax];
static u32 g_thread_registry_count;
static mew4g_mutex_t g_thread_registry_lock = MEW4G_MUTEX_INITIALIZER;

static void thread_registry_add(ThreadObj* t) {
    mew4g_mutex_lock(&g_thread_registry_lock);
    i32 free_slot = -1;
    for (u32 i = 0; i < g_thread_registry_count; i++) {
        ThreadObj* slot = g_thread_registry[i];
        if (!slot) {
            free_slot = (i32)i;
            break;
        }
        mew4g_mutex_lock(&slot->lock);
        bool done = slot->done;
        mew4g_mutex_unlock(&slot->lock);
        if (done && free_slot < 0)
            free_slot = (i32)i;
    }
    if (free_slot >= 0) {
        g_thread_registry[free_slot] = t;
    } else if (g_thread_registry_count < kThreadRegistryMax) {
        g_thread_registry[g_thread_registry_count++] = t;
    }
    mew4g_mutex_unlock(&g_thread_registry_lock);
}

static void thread_registry_remove(ThreadObj* t) {
    mew4g_mutex_lock(&g_thread_registry_lock);
    for (u32 i = 0; i < g_thread_registry_count; i++) {
        if (g_thread_registry[i] == t) {
            g_thread_registry[i] = nullptr;
            break;
        }
    }
    mew4g_mutex_unlock(&g_thread_registry_lock);
}

static int cond_wait_remaining_ms(mew4g_cond_t* cond, mew4g_mutex_t* lock, u64 start_ms,
                                  i64 ms) {
    if (ms == (i64)INFINITE)
        return mew4g_cond_wait(cond, lock);
    if (ms <= 0)
        return ETIMEDOUT;
    u64 now_ms = time_monotonic_ns() / 1000000ull;
    if (now_ms - start_ms >= (u64)ms)
        return ETIMEDOUT;
    u64 rem = (u64)ms - (now_ms - start_ms);
    u32 rem_u32 = rem > 0x7fffffffu ? 0x7fffffffu : (u32)rem;
    return mew4g_cond_timedwait_ms(cond, lock, rem_u32);
}

static int cond_wait_ms(mew4g_cond_t* cond, mew4g_mutex_t* lock, i64 ms) {
    if (ms == (i64)INFINITE)
        return mew4g_cond_wait(cond, lock);
    if (ms <= 0)
        return ETIMEDOUT;
    u32 ms_u32 = (u64)ms > 0x7fffffffu ? 0x7fffffffu : (u32)ms;
    return mew4g_cond_timedwait_ms(cond, lock, ms_u32);
}

// A thread that exits while owning a mutex leaves it in the abandoned state,
// which the next waiter observes as WAIT_ABANDONED. Windows does this for
// ExitThread and TerminateThread alike.
static void abandon_mutexes_of(u32 thread_id) {
    if (!thread_id)
        return;
    mew4g_mutex_lock(&g_named_sync_lock);
    for (MutexObj* m = g_all_mutexes; m; m = m->all_next) {
        mew4g_mutex_lock(&m->lock);
        if (m->owner == thread_id) {
            m->abandoned = true;
            m->owner = 0;
            m->recursion = 0;
            mew4g_cond_broadcast(&m->cond);
        }
        mew4g_mutex_unlock(&m->lock);
    }
    mew4g_mutex_unlock(&g_named_sync_lock);
    wait_wake_signal();
}

static void thread_obj_ref(ThreadObj* t) {
    if (t)
        __atomic_add_fetch(&t->refs, 1, __ATOMIC_RELAXED);
}

static void thread_retain_cb(void* ptr) {
    thread_obj_ref((ThreadObj*)ptr);
}

static void thread_obj_unref(ThreadObj* t) {
    if (!t || __atomic_fetch_sub(&t->refs, 1, __ATOMIC_ACQ_REL) != 1)
        return;
    thread_registry_remove(t);
    mew4g_mutex_destroy(&t->lock);
    mew4g_cond_destroy(&t->cond);
    mew4g_mutex_destroy(&t->gate_lock);
    mew4g_cond_destroy(&t->gate_cond);
    free(t);
}

extern "C" ThreadObj* thread_obj_for_id_impl(u32 id, bool retain);

// Keeps a ThreadObj alive across handle operations so a concurrent CloseHandle
// on an exited thread cannot free it mid-call.
struct ThreadRef {
    ThreadObj* ptr = nullptr;
    bool retained = false;

    explicit ThreadRef(u32 handle, bool allow_pseudo = true) {
        if (allow_pseudo && handle == 0xfffffffeu) {
            if (g_current_thread_obj) {
                ptr = g_current_thread_obj;
                thread_obj_ref(ptr);
                retained = true;
            } else {
                ptr = thread_obj_for_id_impl(guest_thread_current_id(), true);
                retained = ptr != nullptr;
            }
            return;
        }
        ptr = (ThreadObj*)handle_acquire(handle, HANDLE_THREAD, thread_retain_cb);
        retained = ptr != nullptr;
    }
    ~ThreadRef() {
        if (retained && ptr)
            thread_obj_unref(ptr);
    }
    ThreadRef(const ThreadRef&) = delete;
    ThreadRef& operator=(const ThreadRef&) = delete;
};

static void thread_finish(ThreadObj* t, u32 code) {
    abandon_mutexes_of(t->gt.id);
    kernel32_apc_thread_exit(t->gt.id);
    mew4g_mutex_lock(&t->lock);
    t->exit_code = code;
    t->done = true;
    mew4g_cond_broadcast(&t->cond);
    mew4g_mutex_unlock(&t->lock);
    wait_wake_signal();
}

// Windows calls a thread's start routine with the stdcall convention. Some
// engine wrappers (and CRT thunks) hand CreateThread a plain cdecl function
// instead; on Windows the thunk that calls it restores the stack, so it works
// there. Calling such a routine as stdcall here leaves the argument on the
// stack, and when the thread finishes the corrupted stack sends control to a
// stack address. Save and restore ESP around the call so either convention is
// safe. This matters for UE3's DNS/online helper threads, which are cdecl and
// only return after the name lookup times out.
__attribute__((noinline)) static u32 invoke_guest_thread(u32 start, void* param) {
    u32 code;
    // esi is callee-saved in both the cdecl and stdcall ABIs, so it survives
    // the guest call. Restoring ESP from a stack slot would be read relative
    // to the possibly-shifted ESP instead.
    __asm__ __volatile__(
        "movl %%esp, %%esi\n\t"
        "pushl %%edx\n\t"
        "call *%%ecx\n\t"
        "movl %%esi, %%esp\n\t"
        : "=a"(code)
        : "d"((u32)(uptr)param), "c"(start)
        : "esi", "memory", "cc");
    return code;
}

extern void fibers_thread_detach(void);

// Called by the guest thread trampoline after its DLL detach notifications,
// so a joined thread can never be targeted by a later unload.
static void thread_finished_hook(GuestThread* gt) {
    ThreadObj* t = (ThreadObj*)((u8*)gt - offsetof(ThreadObj, gt));
    thread_finish(t, (u32)(uptr)gt->result);
    // The host thread is completely done now (state published and detach
    // notifications sent), so its reference can go away.
    thread_registry_remove(t);
    if (g_current_thread_obj == t)
        g_current_thread_obj = nullptr;
    thread_obj_unref(t);
}

static void* thread_start(void* p) {
    ThreadObj* t = (ThreadObj*)p;
    g_current_thread_obj = t;
    // Pthreads inherit the creator's host affinity, so a thread spawned by a
    // pinned guest thread would otherwise stay pinned to one CPU. Windows
    // gives every thread the process affinity until SetThreadAffinityMask is
    // called for it explicitly.
    mew4g_mutex_lock(&t->lock);
    t->host_tid = (u32)syscall(SYS_gettid);
    if (t->affinity_mask)
        mew4g_host_apply_affinity(t->affinity_mask);
    mew4g_mutex_unlock(&t->lock);
    // Honor CREATE_SUSPENDED: wait until the guest is resumed.
    mew4g_mutex_lock(&t->gate_lock);
    while (t->suspend_count > 0)
        mew4g_cond_wait(&t->gate_cond, &t->gate_lock);
    mew4g_mutex_unlock(&t->gate_lock);
    u32 code;
    {
        // Guest threads start with a clean FP environment, like Windows
        // threads, and the host never sees the guest's FP leftovers.
        GuestCallFp fp;
        code = invoke_guest_thread(t->start, (void*)(uptr)t->param);
    }
    fibers_thread_detach();
    // A thread's windows die with the thread on Windows.
    user32_detach_thread();
    // thread_finished_hook() reports completion once the trampoline has sent
    // the DLL detach notifications.
    return (void*)(uptr)code;
}

static u32 wait_thread(ThreadObj* t, i64 ms) {
    mew4g_mutex_lock(&t->lock);
    if (!t->done && ms == 0) {
        mew4g_mutex_unlock(&t->lock);
        return WAIT_TIMEOUT;
    }
    u64 start_ms = (ms == (i64)INFINITE) ? 0 : time_monotonic_ns() / 1000000ull;
    while (!t->done) {
        int rc = cond_wait_remaining_ms(&t->cond, &t->lock, start_ms, ms);
        if (rc == ETIMEDOUT && !t->done) {
            mew4g_mutex_unlock(&t->lock);
            return WAIT_TIMEOUT;
        }
    }
    mew4g_mutex_unlock(&t->lock);
    return WAIT_OBJECT_0;
}

// Event waits must re-check the flag after every wakeup: mew4g_cond_signal
// wakes an arbitrary waiter, so a fast timed poller on the same event can
// otherwise consume every wakeup and starve an INFINITE waiter forever
// (Windows wakes auto-reset event waiters FIFO). SetEvent broadcasts to all
// waiters, and each waiter loops until it observes the flag itself.
static u32 wait_event(EventObj* e, i64 ms) {
    mew4g_mutex_lock(&e->lock);
    u32 pulse = e->pulse_count;
    if (!e->signaled && e->auto_pulse == 0 && ms == 0) {
        mew4g_mutex_unlock(&e->lock);
        return WAIT_TIMEOUT;
    }
    u64 start_ms = (ms == (i64)INFINITE) ? 0 : time_monotonic_ns() / 1000000ull;
    while (!e->signaled && e->pulse_count == pulse && e->auto_pulse == 0) {
        e->waiters++;
        int rc = cond_wait_remaining_ms(&e->cond, &e->lock, start_ms, ms);
        e->waiters--;
        if (rc == ETIMEDOUT && !e->signaled && e->pulse_count == pulse &&
            e->auto_pulse == 0) {
            mew4g_mutex_unlock(&e->lock);
            return WAIT_TIMEOUT;
        }
    }
    if (!e->manual_reset && e->signaled)
        e->signaled = false;
    else if (e->auto_pulse)
        e->auto_pulse--;
    mew4g_mutex_unlock(&e->lock);
    return WAIT_OBJECT_0;
}

typedef void(MEW4GAPI* TimerApc)(u32 arg, u32 low, u32 high);

static void* timer_worker(void* arg) {
    TimerObj* t = (TimerObj*)arg;
    mew4g_mutex_lock(&t->lock);
    while (!t->stop) {
        if (!t->active) {
            mew4g_cond_wait(&t->cond, &t->lock);
            continue;
        }
        struct timespec now;
        clock_gettime(CLOCK_REALTIME, &now);
        i64 now_ms = (i64)now.tv_sec * 1000 + now.tv_nsec / 1000000;
        if (now_ms < t->due_ms) {
            i64 wait = t->due_ms - now_ms;
            u32 wait_u32 = wait > 0x7fffffffLL ? 0x7fffffffu : (u32)wait;
            mew4g_cond_timedwait_ms(&t->cond, &t->lock, wait_u32);
            continue;
        }
        u32 completion = t->completion;
        u32 completion_arg = t->completion_arg;
        u32 completion_thread = t->completion_thread;
        u32 event_handle = t->event_handle;
        u32 period = t->period_ms;
        if (period) {
            t->due_ms += period;
            if (t->due_ms <= now_ms)
                t->due_ms = now_ms + period;
        } else {
            t->active = false;
        }
        // Release t->lock before signalling the event or queueing the APC so a
        // woken waiter/APC that re-arms or cancels this timer cannot deadlock.
        mew4g_mutex_unlock(&t->lock);
        if (completion) {
            struct timespec fire_now;
            clock_gettime(CLOCK_REALTIME, &fire_now);
            u64 ticks = ((u64)fire_now.tv_sec + 11644473600ull) * 10000000ull +
                        (u64)fire_now.tv_nsec / 100;
            kernel32_queue_timer_apc(completion_thread, event_handle, completion, completion_arg,
                                     (u32)ticks, (u32)(ticks >> 32));
        }
        SetEvent(event_handle);
        mew4g_mutex_lock(&t->lock);
    }
    mew4g_mutex_unlock(&t->lock);
    return nullptr;
}

static void timer_stop(TimerObj* t) {
    if (!t)
        return;
    mew4g_mutex_lock(&t->lock);
    t->active = false;
    t->stop = true;
    bool started = t->worker_started;
    mew4g_cond_broadcast(&t->cond);
    mew4g_mutex_unlock(&t->lock);
    if (started)
        guest_thread_join(&t->worker);
    kernel32_cancel_timer_apc(t->event_handle);
}

static u32 wait_mutex(MutexObj* m, i64 ms) {
    u32 self = guest_thread_current_id();
    mew4g_mutex_lock(&m->lock);
    if (m->owner == self) {
        m->recursion++;
        mew4g_mutex_unlock(&m->lock);
        return WAIT_OBJECT_0;
    }
    if (m->owner != 0 && ms == 0) {
        mew4g_mutex_unlock(&m->lock);
        return WAIT_TIMEOUT;
    }
    u64 start_ms = (ms == (i64)INFINITE) ? 0 : time_monotonic_ns() / 1000000ull;
    while (m->owner != 0) {
        int rc = cond_wait_remaining_ms(&m->cond, &m->lock, start_ms, ms);
        if (rc == ETIMEDOUT && m->owner != 0) {
            mew4g_mutex_unlock(&m->lock);
            return WAIT_TIMEOUT;
        }
    }
    bool abandoned = m->abandoned;
    m->abandoned = false;
    m->owner = self;
    m->recursion = 1;
    mew4g_mutex_unlock(&m->lock);
    return abandoned ? WAIT_ABANDONED : WAIT_OBJECT_0;
}

static u32 wait_semaphore(SemObj* s, i64 ms) {
    mew4g_mutex_lock(&s->lock);
    if (s->count == 0 && ms == 0) {
        mew4g_mutex_unlock(&s->lock);
        return WAIT_TIMEOUT;
    }
    u64 start_ms = (ms == (i64)INFINITE) ? 0 : time_monotonic_ns() / 1000000ull;
    while (s->count == 0) {
        int rc = cond_wait_remaining_ms(&s->cond, &s->lock, start_ms, ms);
        if (rc == ETIMEDOUT && s->count == 0) {
            mew4g_mutex_unlock(&s->lock);
            return WAIT_TIMEOUT;
        }
    }
    s->count--;
    mew4g_mutex_unlock(&s->lock);
    return WAIT_OBJECT_0;
}

// SizeOfStackReserve of the main image: the stack size a Windows thread
// reserves when CreateThread is given a commit size instead of a reservation.
static usize image_stack_reserve(void) {
    constexpr usize kDefaultReserve = 1024 * 1024;
    Module* m = module_main();
    if (!m || !m->base)
        return kDefaultReserve;
    const u8* base = (const u8*)(uptr)m->base;
    u32 lfanew = 0;
    memcpy(&lfanew, base + 0x3c, sizeof(lfanew));
    // Optional header follows the 4-byte signature and the 20-byte COFF
    // header; PE32 stores SizeOfStackReserve at offset 0x48.
    const u8* opt = base + lfanew + 4 + 20;
    u16 magic = 0;
    memcpy(&magic, opt, sizeof(magic));
    u32 reserve = 0;
    if (magic == 0x10b)
        memcpy(&reserve, opt + 0x48, sizeof(reserve));
    return reserve >= 64 * 1024 ? (usize)reserve : kDefaultReserve;
}

template <typename T, HandleType Type>
struct SyncRef {
    T* ptr = nullptr;
    explicit SyncRef(u32 handle) {
        mew4g_mutex_lock(&g_named_sync_lock);
        ptr = (T*)handle_get(handle, Type);
        if (ptr)
            ++ptr->header.refs;
        mew4g_mutex_unlock(&g_named_sync_lock);
    }
    ~SyncRef() {
        if (ptr)
            thread_close_object(Type, ptr);
    }
    SyncRef(const SyncRef&) = delete;
    SyncRef& operator=(const SyncRef&) = delete;
};

extern "C" {

u32 MEW4GAPI CreateThread(void* sa, SIZE_T stack_size, u32 start, void* param, u32 flags,
                        u32* thread_id) {
    (void)sa;
    if (!start) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    ThreadObj* t = (ThreadObj*)calloc(1, sizeof(ThreadObj));
    if (!t) {
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return 0;
    }
    t->start = start;
    t->param = (u32)(uptr)param;
    t->affinity_mask = mew4g_process_affinity_mask();
    t->start_filetime = time_epoch_ns() / 100ull + 116444736000000000ull;
    mew4g_mutex_init(&t->lock, 0);
    mew4g_cond_init(&t->cond);
    mew4g_mutex_init(&t->gate_lock, 0);
    mew4g_cond_init(&t->gate_cond);
    t->suspend_count = (flags & CREATE_SUSPENDED) ? 1 : 0;
    t->refs = 2; // this handle and the host thread

    t->handle = handle_alloc(HANDLE_THREAD, t);
    if (!t->handle) {
        mew4g_mutex_destroy(&t->lock);
        mew4g_cond_destroy(&t->cond);
        mew4g_mutex_destroy(&t->gate_lock);
        mew4g_cond_destroy(&t->gate_cond);
        free(t);
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return 0;
    }
    // Windows takes dwStackSize as the initial *commit*: unless the caller
    // sets STACK_SIZE_PARAM_IS_A_RESERVATION, the thread still reserves the
    // image's SizeOfStackReserve and the stack grows into it on demand. The
    // arena hands out the whole region up front, so allocate the reserve here;
    // a thread created with a small commit otherwise overflows into whatever
    // the runtime placed below its stack and corrupts unrelated guest data.
    usize size = stack_size ? (usize)stack_size : 1024 * 1024;
    if (!(flags & STACK_SIZE_PARAM_IS_A_RESERVATION)) {
        usize reserve = image_stack_reserve();
        if (size < reserve)
            size = reserve;
    }
    // Hold gate_lock across guest_thread_create + thread_registry_add so the
    // new thread cannot run guest code or exit before its id is published, and
    // concurrent OpenThread/snapshot readers never observe an uninitialized gt.
    mew4g_mutex_lock(&t->gate_lock);
    if (!guest_thread_create(size, thread_start, t, &t->gt, false, thread_finished_hook)) {
        mew4g_mutex_unlock(&t->gate_lock);
        handle_close(t->handle, nullptr, nullptr);
        mew4g_mutex_destroy(&t->lock);
        mew4g_cond_destroy(&t->cond);
        mew4g_mutex_destroy(&t->gate_lock);
        mew4g_cond_destroy(&t->gate_cond);
        free(t);
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return 0;
    }
    thread_registry_add(t);
    u32 tid = t->gt.id;
    guest_thread_detach(&t->gt);
    mew4g_mutex_unlock(&t->gate_lock);
    if (thread_id)
        *thread_id = tid;
    LOG_DEBUG("thread: CreateThread handle=%08x id=%u start=%08x", t->handle, tid,
              start);
    return t->handle;
}

bool thread_get_start_filetime(u32 handle, u64* ticks) {
    ThreadRef ref(handle);
    ThreadObj* t = ref.ptr;
    if (!t || !ticks || !t->start_filetime)
        return false;
    *ticks = t->start_filetime;
    return true;
}

void thread_check_terminate(void) {
    ThreadObj* t = g_current_thread_obj;
    if (t && __atomic_load_n(&t->terminating, __ATOMIC_ACQUIRE))
        guest_thread_exit_current(t->terminate_code);
}

static ThreadObj* thread_obj_for_id(u32 id);

void MEW4GAPI ExitThread(u32 code);
u32 MEW4GAPI SetThreadIdealProcessor(u32 handle, u32 processor) {
    ThreadRef ref(handle);
    ThreadObj* t = ref.ptr;
    if (!t) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return 0xffffffffu;
    }
    constexpr u32 kMaxProcessors = 32; // MAXIMUM_PROCESSORS on x86
    if (processor > kMaxProcessors) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0xffffffffu;
    }
    u32 previous = t->ideal_processor;
    if (processor < kMaxProcessors)
        t->ideal_processor = processor;
    return previous;
}

BOOL MEW4GAPI TerminateThread(u32 handle, u32 code) {
    if (handle == 0xfffffffeu)
        ExitThread(code);
    ThreadRef ref(handle, false);
    ThreadObj* t = ref.ptr;
    if (!t) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    if (t == g_current_thread_obj)
        ExitThread(code);
    // Windows marks the thread object signaled immediately. The target unwinds
    // at its next blocking call; there is no way to abandon arbitrary x86
    // guest code from another host thread.
    t->terminate_code = code;
    __atomic_store_n(&t->terminating, 1, __ATOMIC_RELEASE);
    thread_finish(t, code);
    LOG_DEBUG("thread: TerminateThread handle=%08x id=%u code=%u", handle, t->gt.id, code);
    return TRUE_;
}

void MEW4GAPI ExitThread(u32 code) {
    fibers_thread_detach();
    // A thread's windows die with the thread on Windows.
    user32_detach_thread();
    // Do NOT call thread_finish() here: guest_thread_exit_current() runs
    // loader_thread_detach() (DLL_THREAD_DETACH) and then invokes
    // thread_finished_hook() to signal thread completion afterward.
    guest_thread_exit_current(code);
    __builtin_unreachable();
}

BOOL MEW4GAPI GetExitCodeThread(u32 handle, u32* code) {
    // A pseudo-handle always names the calling thread, which is still running.
    if (handle == 0xfffffffeu) {
        if (!code) {
            teb_set_last_error(ERROR_INVALID_PARAMETER);
            return FALSE_;
        }
        *code = 259; // STILL_ACTIVE
        return TRUE_;
    }
    ThreadRef ref(handle, false);
    ThreadObj* t = ref.ptr;
    if (!t) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    if (!code) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    mew4g_mutex_lock(&t->lock);
    *code = t->done ? t->exit_code : 259; // STILL_ACTIVE
    mew4g_mutex_unlock(&t->lock);
    return TRUE_;
}

// The calling process and calling thread remain unsignaled for as long as
// this wait can execute. Other wakeups only prompt a termination check.
static u32 wait_current_object(u32 ms) {
    u64 start = time_monotonic_ns() / 1000000ull;
    for (;;) {
        u64 generation = wait_wake_generation();
        thread_check_terminate();
        u32 remaining = INFINITE;
        if (ms != INFINITE) {
            u64 elapsed = time_monotonic_ns() / 1000000ull - start;
            if (elapsed >= ms)
                return WAIT_TIMEOUT;
            remaining = (u32)(ms - elapsed);
        }
        wait_wake_wait(generation, remaining);
    }
}

// Keep sync objects alive after the handle-table lookup. CloseHandle removes
// the handle first, then takes this same lock to drop its object reference.
struct WaitObject {
    HandleType type = HANDLE_NONE;
    void* ptr = nullptr;
    bool retained = false;

    static void retain_thread_cb(void* p) {
        thread_obj_ref((ThreadObj*)p);
    }

    bool acquire(u32 handle) {
        if (handle == 0xffffffffu || handle == 0xfffffffeu) {
            type = HANDLE_PROCESS;
            return true;
        }
        mew4g_mutex_lock(&g_named_sync_lock);
        ptr = handle_get_any(handle, &type);
        if (ptr && (type == HANDLE_EVENT || type == HANDLE_MUTEX ||
                    type == HANDLE_SEMAPHORE || type == HANDLE_TIMER)) {
            if (type == HANDLE_TIMER) ++((TimerObj*)ptr)->header.refs;
            else ++((SyncHeader*)ptr)->refs;
            retained = true;
        }
        mew4g_mutex_unlock(&g_named_sync_lock);
        if (ptr && type == HANDLE_THREAD) {
            ptr = handle_acquire(handle, HANDLE_THREAD, retain_thread_cb);
            if (ptr)
                retained = true;
        } else if (ptr && type == HANDLE_CHANGE) {
            ptr = handle_acquire(handle, HANDLE_CHANGE,
                                 [](void* p) { file_notify_watch_retain((ChangeWatch*)p); });
            if (ptr)
                retained = true;
        }
        return ptr != nullptr;
    }
    ~WaitObject() {
        if (!retained) return;
        if (type == HANDLE_CHANGE)
            file_notify_watch_free((ChangeWatch*)ptr);
        else
            thread_close_object(type, ptr);
    }
    WaitObject() = default;
    WaitObject(const WaitObject&) = delete;
    WaitObject& operator=(const WaitObject&) = delete;
};

static u32 wait_object(WaitObject& object, u32 ms) {
    switch (object.type) {
    case HANDLE_PROCESS: return wait_current_object(ms);
    case HANDLE_THREAD: return wait_thread((ThreadObj*)object.ptr, ms);
    case HANDLE_EVENT: return wait_event((EventObj*)object.ptr, ms);
    case HANDLE_MUTEX: return wait_mutex((MutexObj*)object.ptr, ms);
    case HANDLE_SEMAPHORE: return wait_semaphore((SemObj*)object.ptr, ms);
    case HANDLE_TIMER: return wait_event(((TimerObj*)object.ptr)->event, ms);
    case HANDLE_CHANGE: return file_notify_watch_wait((ChangeWatch*)object.ptr, ms);
    default: teb_set_last_error(ERROR_INVALID_HANDLE); return WAIT_FAILED;
    }
}

u32 MEW4GAPI WaitForSingleObject(u32 handle, u32 ms) {
    thread_check_terminate();
    u64 prof_start = profiler_active() ? time_monotonic_ns() : 0;
    struct ProfExit {
        u64 t;
        ~ProfExit() {
            if (t)
                prof_note("WaitForSingleObject", time_monotonic_ns() - t);
        }
    } prof_exit{prof_start};
    u32 guest_ecx = 0;
    __asm__ volatile("movl %%ecx, %0" : "=r"(guest_ecx));
    (void)guest_ecx;
    u64 diag_start = diag_waits() ? time_monotonic_ns() : 0;
    WaitObject object;
    u32 result;
    if (!object.acquire(handle)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        result = WAIT_FAILED;
    } else {
        result = wait_object(object, ms);
    }
    if (diag_start) {
        u64 d = time_monotonic_ns() - diag_start;
        if (d > 40000000ull)
            LOG_DEBUG("DIAGWAIT WaitForSingleObject type=%u h=%08x ms=%u res=%u took=%llums "
                     "thread=%u caller=%08x",
                     (u32)object.type, handle, ms, result, (unsigned long long)(d / 1000000),
                     guest_thread_current_id(), (u32)(uptr)__builtin_return_address(0));
    }
    return result;
}

// Non-destructive "is this object signaled?" check. WaitForMultipleObjects
// must not probe with WaitForSingleObject(...,0): that acquires mutexes and
// consumes auto-reset events as a side effect, so a poll that returns another
// object (or keeps looping) would leave them permanently taken. On Windows a
// waiting thread only takes the object(s) the wait actually completes on.
static u32 wait_probe(const WaitObject& object) {
    HandleType type = object.type;
    void* p = object.ptr;
    switch (type) {
    case HANDLE_PROCESS:
        return WAIT_TIMEOUT;
    case HANDLE_THREAD: {
        ThreadObj* t = (ThreadObj*)p;
        mew4g_mutex_lock(&t->lock);
        bool done = t->done;
        mew4g_mutex_unlock(&t->lock);
        return done ? WAIT_OBJECT_0 : WAIT_TIMEOUT;
    }
    case HANDLE_EVENT: {
        EventObj* e = (EventObj*)p;
        mew4g_mutex_lock(&e->lock);
        bool sig = e->signaled;
        mew4g_mutex_unlock(&e->lock);
        return sig ? WAIT_OBJECT_0 : WAIT_TIMEOUT;
    }
    case HANDLE_MUTEX: {
        MutexObj* m = (MutexObj*)p;
        u32 self = guest_thread_current_id();
        mew4g_mutex_lock(&m->lock);
        bool ok = (m->owner == 0 || m->owner == self);
        mew4g_mutex_unlock(&m->lock);
        return ok ? WAIT_OBJECT_0 : WAIT_TIMEOUT;
    }
    case HANDLE_SEMAPHORE: {
        SemObj* s = (SemObj*)p;
        mew4g_mutex_lock(&s->lock);
        bool ok = s->count > 0;
        mew4g_mutex_unlock(&s->lock);
        return ok ? WAIT_OBJECT_0 : WAIT_TIMEOUT;
    }
    case HANDLE_TIMER: {
        EventObj* e = ((TimerObj*)p)->event;
        mew4g_mutex_lock(&e->lock);
        bool signaled = e->signaled;
        mew4g_mutex_unlock(&e->lock);
        return signaled ? WAIT_OBJECT_0 : WAIT_TIMEOUT;
    }
    case HANDLE_CHANGE:
        return file_notify_watch_probe((ChangeWatch*)p) ? WAIT_OBJECT_0 : WAIT_TIMEOUT;
    default:
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return WAIT_FAILED;
    }
}

// Hold every participating object lock while testing and acquiring the set.
// Lock ordering by address prevents two wait-all callers from deadlocking.
static u32 wait_all_atomic(u32 count, const u32* handles, const WaitObject* objects,
                           u32* initial_pulses, u32* initial_auto) {
    struct Item { HandleType type; void* object; mew4g_mutex_t* lock; } items[64];
    mew4g_mutex_t* locks[64];
    u32 lock_count = 0;
    for (u32 i = 0; i < count; ++i) {
        for (u32 j = 0; j < i; ++j)
            if (handles[i] == handles[j]) {
                teb_set_last_error(ERROR_INVALID_PARAMETER); return WAIT_FAILED;
            }
        if (handles[i] == 0xffffffffu || handles[i] == 0xfffffffeu) {
            items[i] = {HANDLE_PROCESS, nullptr, nullptr};
            continue;
        }
        HandleType type = objects[i].type;
        void* p = objects[i].ptr;
        mew4g_mutex_t* lock = nullptr;
        switch (type) {
        case HANDLE_PROCESS: break;
        case HANDLE_THREAD: lock = &((ThreadObj*)p)->lock; break;
        case HANDLE_EVENT: lock = &((EventObj*)p)->lock; break;
        case HANDLE_MUTEX: lock = &((MutexObj*)p)->lock; break;
        case HANDLE_SEMAPHORE: lock = &((SemObj*)p)->lock; break;
        case HANDLE_TIMER: p = ((TimerObj*)p)->event; type = HANDLE_EVENT;
            lock = &((EventObj*)p)->lock; break;
        case HANDLE_CHANGE: break;
        default: teb_set_last_error(ERROR_INVALID_HANDLE); return WAIT_FAILED;
        }
        items[i] = {type, p, lock};
        if (lock) {
            u32 j = 0;
            while (j < lock_count && (uptr)locks[j] < (uptr)lock) ++j;
            if (j < lock_count && locks[j] == lock) {
                teb_set_last_error(ERROR_INVALID_PARAMETER); return WAIT_FAILED;
            }
            for (u32 k = lock_count; k > j; --k) locks[k] = locks[k - 1];
            locks[j] = lock;
            ++lock_count;
        }
    }
    for (u32 i = 0; i < lock_count; ++i) mew4g_mutex_lock(locks[i]);
    u32 self = guest_thread_current_id();
    bool ready = true;
    bool pulsed_manual[64] = {};
    bool pulsed_auto[64] = {};
    for (u32 i = 0; i < count && ready; ++i) {
        Item& item = items[i];
        switch (item.type) {
        case HANDLE_THREAD: ready = ((ThreadObj*)item.object)->done; break;
        case HANDLE_EVENT: {
            EventObj* e = (EventObj*)item.object;
            pulsed_manual[i] = e->manual_reset && initial_pulses &&
                               e->pulse_count != initial_pulses[i];
            pulsed_auto[i] = !e->manual_reset && initial_auto &&
                             e->auto_pulse != initial_auto[i];
            ready = e->signaled || pulsed_manual[i] || pulsed_auto[i];
            break;
        }
        case HANDLE_MUTEX: {
            u32 owner = ((MutexObj*)item.object)->owner;
            ready = !owner || owner == self; break;
        }
        case HANDLE_SEMAPHORE: ready = ((SemObj*)item.object)->count != 0; break;
        case HANDLE_CHANGE: ready = file_notify_watch_probe((ChangeWatch*)item.object); break;
        default: ready = false; break;
        }
    }
    bool abandoned_any = false;
    if (ready) {
        for (u32 i = 0; i < count; ++i) {
            Item& item = items[i];
            if (item.type == HANDLE_EVENT) {
                EventObj* e = (EventObj*)item.object;
                if (!e->manual_reset) {
                    if (e->signaled)
                        e->signaled = false;
                    else if (e->auto_pulse)
                        e->auto_pulse--;
                }
            } else if (item.type == HANDLE_MUTEX) {
                MutexObj* m = (MutexObj*)item.object;
                if (m->abandoned) {
                    m->abandoned = false;
                    abandoned_any = true;
                }
                m->owner = self; ++m->recursion;
            } else if (item.type == HANDLE_SEMAPHORE) {
                --((SemObj*)item.object)->count;
            }
        }
    }
    if (!ready) {
        // A pulse is only delivered to waiters blocked at that instant. If the
        // wait-all set was not fully satisfied, Windows resets the event and
        // the wait block is not released, so this waiter must forget the pulse
        // instead of treating it as latched until the other handles become
        // ready.
        for (u32 i = 0; i < count; ++i) {
            Item& item = items[i];
            if (item.type != HANDLE_EVENT)
                continue;
            EventObj* e = (EventObj*)item.object;
            if (pulsed_manual[i])
                initial_pulses[i] = e->pulse_count;
            if (pulsed_auto[i])
                initial_auto[i] = e->auto_pulse;
        }
    }
    for (u32 i = lock_count; i > 0; --i) mew4g_mutex_unlock(locks[i - 1]);
    if (!ready)
        return WAIT_TIMEOUT;
    return abandoned_any ? WAIT_ABANDONED_0 : WAIT_OBJECT_0;
}

static bool event_try_consume_pulse(EventObj* e, u32 initial_pulse) {
    mew4g_mutex_lock(&e->lock);
    bool woken = false;
    if (e->manual_reset) {
        woken = (e->pulse_count != initial_pulse);
    } else if (e->auto_pulse > 0) {
        e->auto_pulse--;
        woken = true;
    }
    mew4g_mutex_unlock(&e->lock);
    return woken;
}

u32 MEW4GAPI WaitForMultipleObjects(u32 count, const u32* handles, BOOL wait_all, u32 ms) {
    thread_check_terminate();
    u64 prof_start = profiler_active() ? time_monotonic_ns() : 0;
    struct ProfExit {
        u64 t;
        ~ProfExit() {
            if (t)
                prof_note("WaitForMultipleObjects", time_monotonic_ns() - t);
        }
    } prof_exit{prof_start};
    if (!handles || count == 0 || count > 64) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return WAIT_FAILED;
    }

    // Validate all handles upfront and register as a waiter on any event
    // objects so PulseEvent() sees and wakes this WaitForMultipleObjects call.
    WaitObject objects[64];
    EventObj* watched_events[64] = {};
    u32 initial_pulses[64] = {};
    u32 initial_auto[64] = {};
    u32 watched_count = 0;
    struct EventWaiterGuard {
        EventObj** events;
        u32* n;
        ~EventWaiterGuard() {
            for (u32 i = 0; i < *n; i++) {
                mew4g_mutex_lock(&events[i]->lock);
                events[i]->waiters--;
                // A pulse token is only meaningful while some waiter is around
                // to consume it. Drop tokens this wait-all had to forget so a
                // later, unrelated wait cannot consume a stale pulse.
                if (events[i]->auto_pulse > events[i]->waiters)
                    events[i]->auto_pulse = events[i]->waiters;
                mew4g_mutex_unlock(&events[i]->lock);
            }
        }
    } waiter_guard{watched_events, &watched_count};

    for (u32 i = 0; i < count; i++) {
        if (!objects[i].acquire(handles[i])) {
            teb_set_last_error(ERROR_INVALID_HANDLE);
            return WAIT_FAILED;
        }
        HandleType type = objects[i].type;
        void* p = objects[i].ptr;
        EventObj* ev = nullptr;
        if (type == HANDLE_EVENT)
            ev = (EventObj*)p;
        else if (type == HANDLE_TIMER)
            ev = ((TimerObj*)p)->event;
        if (ev) {
            mew4g_mutex_lock(&ev->lock);
            initial_pulses[i] = ev->pulse_count;
            initial_auto[i] = ev->auto_pulse;
            ev->waiters++;
            mew4g_mutex_unlock(&ev->lock);
            watched_events[watched_count++] = ev;
        }
    }

    u64 start = time_monotonic_ns() / 1000000ull;
    for (;;) {
        u64 generation = wait_wake_generation();
        thread_check_terminate();

        if (!wait_all) {
            for (u32 i = 0; i < count; i++) {
                HandleType type = objects[i].type;
                void* p = objects[i].ptr;
                if (p && (type == HANDLE_EVENT || type == HANDLE_TIMER)) {
                    EventObj* ev = type == HANDLE_EVENT ? (EventObj*)p : ((TimerObj*)p)->event;
                    if (event_try_consume_pulse(ev, initial_pulses[i]))
                        return WAIT_OBJECT_0 + i;
                }
                u32 probe = wait_probe(objects[i]);
                if (probe == WAIT_FAILED)
                    return WAIT_FAILED;
                if (probe != WAIT_OBJECT_0)
                    continue;
                // Acquire the object we are about to report.
                u32 rc = wait_object(objects[i], 0);
                if (rc == WAIT_OBJECT_0 || rc == WAIT_ABANDONED)
                    return (rc == WAIT_ABANDONED ? WAIT_ABANDONED_0 : WAIT_OBJECT_0) + i;
                if (rc == WAIT_FAILED)
                    return WAIT_FAILED;
                continue; // raced with another thread; keep scanning remaining handles
            }
        } else {
            u32 rc = wait_all_atomic(count, handles, objects, initial_pulses, initial_auto);
            if (rc != WAIT_TIMEOUT)
                return rc;
        }

        u32 remaining = INFINITE;
        if (ms != INFINITE) {
            u64 now = time_monotonic_ns() / 1000000ull;
            if (now - start >= ms)
                return WAIT_TIMEOUT;
            remaining = (u32)(ms - (now - start));
        }
        // Change notifications have no wake source of their own, so a wait that
        // includes one rescans the directory at a short interval.
        for (u32 i = 0; i < count; i++) {
            if (objects[i].type == HANDLE_CHANGE) {
                if (remaining == INFINITE || remaining > 20)
                    remaining = 20;
                break;
            }
        }
        wait_wake_wait(generation, remaining);
    }
}

u32 MEW4GAPI CreateEventA(void* sa, BOOL manual, BOOL initial, const char* name) {
    (void)sa;
    mew4g_mutex_lock(&g_named_sync_lock);
    u32 existing = named_sync_existing(name, HANDLE_EVENT);
    if (existing) { mew4g_mutex_unlock(&g_named_sync_lock); return existing == 0xffffffffu ? 0 : existing; }
    EventObj* e = (EventObj*)calloc(1, sizeof(EventObj));
    if (!e || !named_sync_register(&e->header, name, HANDLE_EVENT)) {
        free(e); mew4g_mutex_unlock(&g_named_sync_lock);
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return 0;
    }
    mew4g_mutex_init(&e->lock, 0);
    mew4g_cond_init(&e->cond);
    e->manual_reset = manual != 0;
    e->signaled = initial != 0;
    u32 h = handle_alloc(HANDLE_EVENT, e);
    if (!h) {
        if (e->header.name) g_named_sync = e->header.next;
        free(e->header.name); mew4g_mutex_destroy(&e->lock); mew4g_cond_destroy(&e->cond); free(e);
        mew4g_mutex_unlock(&g_named_sync_lock);
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY); return 0;
    }
    mew4g_mutex_unlock(&g_named_sync_lock);
    teb_set_last_error(0);
    return h;
}

u32 MEW4GAPI CreateEventW(void* sa, BOOL manual, BOOL initial, const u16* name) {
    char buffer[1024];
    if (name) utf16_to_utf8(name, -1, buffer, sizeof(buffer));
    return CreateEventA(sa, manual, initial, name ? buffer : nullptr);
}

// --- SLIST (interlocked singly linked lists) ------------------------------
//
// Ubiart's job system uses InterlockedPush/PopEntrySList to hand work to its
// worker threads. The generic unimplemented stubs returned NULL for every pop,
// so queued jobs were never executed.
struct SlistEntry32 {
    SlistEntry32* next;
};

struct SlistHeader32 {
    SlistEntry32* next;
    u16 depth;
    u16 sequence;
};

// Serialize all exported SLIST operations, including reading an entry's next
// pointer. A pointer-only CAS is vulnerable to ABA and lets a concurrent pop
// remove or free the entry before another pop dereferences it.
static mew4g_mutex_t g_slist_lock = MEW4G_MUTEX_INITIALIZER;

static void* slist_push(SlistHeader32* head, SlistEntry32* entry) {
    mew4g_mutex_lock(&g_slist_lock);
    SlistEntry32* old = head->next;
    entry->next = old;
    head->next = entry;
    ++head->depth;
    ++head->sequence;
    mew4g_mutex_unlock(&g_slist_lock);
    return old;
}

static void* slist_pop(SlistHeader32* head) {
    mew4g_mutex_lock(&g_slist_lock);
    SlistEntry32* old = head->next;
    if (old) {
        head->next = old->next;
        --head->depth;
        ++head->sequence;
    }
    mew4g_mutex_unlock(&g_slist_lock);
    return old;
}

void* MEW4GAPI InterlockedPushEntrySList(void* list, void* entry) {
    if (!list || !entry)
        return nullptr;
    return slist_push((SlistHeader32*)list, (SlistEntry32*)entry);
}

void* MEW4GAPI InterlockedPopEntrySList(void* list) {
    if (!list)
        return nullptr;
    return slist_pop((SlistHeader32*)list);
}

void* MEW4GAPI InterlockedFlushSList(void* list) {
    if (!list)
        return nullptr;
    SlistHeader32* head = (SlistHeader32*)list;
    mew4g_mutex_lock(&g_slist_lock);
    SlistEntry32* old = head->next;
    head->next = nullptr;
    head->depth = 0;
    if (old) ++head->sequence;
    mew4g_mutex_unlock(&g_slist_lock);
    return old;
}

u16 MEW4GAPI QueryDepthSList(void* list) {
    if (!list) return 0;
    mew4g_mutex_lock(&g_slist_lock);
    u16 depth = ((SlistHeader32*)list)->depth;
    mew4g_mutex_unlock(&g_slist_lock);
    return depth;
}

// Push a whole chain [list, list_end] onto the head of another SLIST in one
// atomic operation, as the kernel32 contract requires.
static void* slist_push_list(void* list_head, void* list, void* list_end, u32 count) {
    if (!list_head || !list || !list_end)
        return nullptr;
    SlistHeader32* head = (SlistHeader32*)list_head;
    SlistEntry32* first = (SlistEntry32*)list;
    SlistEntry32* last = (SlistEntry32*)list_end;
    mew4g_mutex_lock(&g_slist_lock);
    SlistEntry32* old = head->next;
    last->next = old;
    head->next = first;
    head->depth = (u16)(head->depth + count);
    ++head->sequence;
    mew4g_mutex_unlock(&g_slist_lock);
    return old;
}

void* MEW4GFASTCALL InterlockedPushListSList(void* list_head, void* list, void* list_end,
                                             u32 count) {
    return slist_push_list(list_head, list, list_end, count);
}

void* MEW4GAPI InterlockedPushListSListEx(void* list_head, void* list, void* list_end,
                                          u32 count) {
    return slist_push_list(list_head, list, list_end, count);
}

// --- Waitable timers ------------------------------------------------------

static void named_sync_unlink_locked(SyncHeader* h) {
    if (!h->name)
        return;
    SyncHeader** link = &g_named_sync;
    while (*link && *link != h)
        link = &(*link)->next;
    if (*link)
        *link = h->next;
    free(h->name);
    h->name = nullptr;
    h->next = nullptr;
}

static u32 waitable_timer_create(BOOL manual, const char* name) {
    mew4g_mutex_lock(&g_named_sync_lock);
    u32 existing = named_sync_existing(name, HANDLE_TIMER);
    if (existing) {
        mew4g_mutex_unlock(&g_named_sync_lock);
        return existing == 0xffffffffu ? 0 : existing;
    }
    TimerObj* t = (TimerObj*)calloc(1, sizeof(TimerObj));
    EventObj* e = (EventObj*)calloc(1, sizeof(EventObj));
    if (!t || !e) {
        free(t);
        free(e);
        mew4g_mutex_unlock(&g_named_sync_lock);
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return 0;
    }
    mew4g_mutex_init(&t->lock, 0);
    mew4g_cond_init(&t->cond);
    mew4g_mutex_init(&e->lock, 0);
    mew4g_cond_init(&e->cond);
    e->header.refs = 1;
    e->header.type = HANDLE_EVENT;
    e->manual_reset = manual != 0;
    if (!named_sync_register(&t->header, name, HANDLE_TIMER)) {
        mew4g_cond_destroy(&e->cond);
        mew4g_mutex_destroy(&e->lock);
        mew4g_cond_destroy(&t->cond);
        mew4g_mutex_destroy(&t->lock);
        free(e);
        free(t);
        mew4g_mutex_unlock(&g_named_sync_lock);
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return 0;
    }
    u32 eh = handle_alloc(HANDLE_EVENT, e);
    if (!eh) {
        named_sync_unlink_locked(&t->header);
        mew4g_cond_destroy(&e->cond);
        mew4g_mutex_destroy(&e->lock);
        mew4g_cond_destroy(&t->cond);
        mew4g_mutex_destroy(&t->lock);
        free(e);
        free(t);
        mew4g_mutex_unlock(&g_named_sync_lock);
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return 0;
    }
    t->event = e;
    t->event_handle = eh;
    u32 th = handle_alloc(HANDLE_TIMER, t);
    if (!th) {
        named_sync_unlink_locked(&t->header);
        handle_close(eh, nullptr, nullptr);
        mew4g_cond_destroy(&e->cond);
        mew4g_mutex_destroy(&e->lock);
        mew4g_cond_destroy(&t->cond);
        mew4g_mutex_destroy(&t->lock);
        free(e);
        free(t);
        mew4g_mutex_unlock(&g_named_sync_lock);
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return 0;
    }
    mew4g_mutex_unlock(&g_named_sync_lock);
    teb_set_last_error(0);
    return th;
}

u32 MEW4GAPI CreateWaitableTimerA(void* sa, BOOL manual, const char* name) {
    (void)sa;
    return waitable_timer_create(manual, name);
}

u32 MEW4GAPI CreateWaitableTimerW(void* sa, BOOL manual, const u16* name) {
    char tmp[1024];
    const char* narrow = nullptr;
    if (name) {
        if (utf16_to_utf8(name, -1, tmp, sizeof(tmp)) >= (i32)sizeof(tmp)) {
            teb_set_last_error(206); // ERROR_FILENAME_EXCED_RANGE
            return 0;
        }
        narrow = tmp;
    }
    return waitable_timer_create(manual, narrow);
}

u32 MEW4GAPI CreateWaitableTimerExA(void* sa, const char* name, u32 flags, u32 access) {
    (void)sa;
    (void)access;
    return waitable_timer_create((flags & 0x1) ? TRUE_ : FALSE_, name); // CREATE_WAITABLE_TIMER_MANUAL_RESET
}

u32 MEW4GAPI CreateWaitableTimerExW(void* sa, const u16* name, u32 flags, u32 access) {
    char tmp[1024];
    const char* narrow = nullptr;
    if (name) {
        if (utf16_to_utf8(name, -1, tmp, sizeof(tmp)) >= (i32)sizeof(tmp)) {
            teb_set_last_error(206); // ERROR_FILENAME_EXCED_RANGE
            return 0;
        }
        narrow = tmp;
    }
    return CreateWaitableTimerExA(sa, narrow, flags, access);
}

u32 MEW4GAPI OpenWaitableTimerA(u32 access, BOOL inherit, const char* name) {
    (void)access;
    (void)inherit;
    return thread_open_named_sync(name, HANDLE_TIMER);
}

u32 MEW4GAPI OpenWaitableTimerW(u32 access, BOOL inherit, const u16* name) {
    char tmp[1024];
    if (!name || utf16_to_utf8(name, -1, tmp, sizeof(tmp)) >= (i32)sizeof(tmp)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    return OpenWaitableTimerA(access, inherit, tmp);
}

static BOOL timer_set(u32 handle, const i64* due_time, i32 period, u32 completion,
                      u32 completion_arg) {
    SyncRef<TimerObj, HANDLE_TIMER> ref(handle);
    TimerObj* t = ref.ptr;
    if (!t) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    if (!due_time || period < 0) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    i64 due;
    memcpy(&due, due_time, sizeof(due));

    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    i64 now_ms = (i64)now.tv_sec * 1000 + now.tv_nsec / 1000000;

    mew4g_mutex_lock(&t->lock);
    if (due < 0) {
        // Relative: negative 100 ns units.
        i64 rel_ms = (i64)((0u - (u64)due) / 10000u);
        t->due_ms = now_ms + (rel_ms > 0 ? rel_ms : 1);
    } else {
        // Absolute FILETIME (100 ns since 1601).
        i64 unix_ms = due / 10000 - 11644473600000LL;
        t->due_ms = unix_ms > now_ms ? unix_ms : now_ms;
    }
    t->period_ms = (u32)period;
    // Rearming makes both synchronization and manual-reset timers nonsignaled.
    ResetEvent(t->event_handle);
    kernel32_cancel_timer_apc(t->event_handle);
    t->completion = completion;
    t->completion_arg = completion_arg;
    t->completion_thread = guest_thread_current_id();
    t->active = true;
    bool start = !t->worker_started;
    if (start) {
        t->stop = false;
        if (guest_thread_create(128 * 1024, timer_worker, t, &t->worker, false))
            t->worker_started = true;
    }
    bool started = t->worker_started;
    mew4g_cond_broadcast(&t->cond);
    mew4g_mutex_unlock(&t->lock);

    if (!started) {
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return FALSE_;
    }
    return TRUE_;
}

BOOL MEW4GAPI SetWaitableTimer(u32 handle, const i64* due_time, i32 period, u32 completion,
                              u32 completion_arg, BOOL resume) {
    (void)resume;
    return timer_set(handle, due_time, period, completion, completion_arg);
}

BOOL MEW4GAPI SetWaitableTimerEx(u32 handle, const i64* due_time, i32 period, u32 completion,
                                u32 completion_arg, u32 wake_context, u32 flags) {
    (void)wake_context;
    (void)flags;
    return timer_set(handle, due_time, period, completion, completion_arg);
}

BOOL MEW4GAPI CancelWaitableTimer(u32 handle) {
    SyncRef<TimerObj, HANDLE_TIMER> ref(handle);
    TimerObj* t = ref.ptr;
    if (!t) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    mew4g_mutex_lock(&t->lock);
    t->active = false;
    kernel32_cancel_timer_apc(t->event_handle);
    mew4g_mutex_unlock(&t->lock);
    return TRUE_;
}

BOOL MEW4GAPI SetEvent(u32 handle) {
    SyncRef<EventObj, HANDLE_EVENT> ref(handle);
    EventObj* e = ref.ptr;
    if (!e) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    mew4g_mutex_lock(&e->lock);
    e->signaled = true;
    mew4g_cond_broadcast(&e->cond);
    mew4g_mutex_unlock(&e->lock);
    wait_wake_signal();
    return TRUE_;
}

BOOL MEW4GAPI ResetEvent(u32 handle) {
    SyncRef<EventObj, HANDLE_EVENT> ref(handle);
    EventObj* e = ref.ptr;
    if (!e) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    mew4g_mutex_lock(&e->lock);
    e->signaled = false;
    mew4g_mutex_unlock(&e->lock);
    wait_wake_signal();
    return TRUE_;
}

BOOL MEW4GAPI PulseEvent(u32 handle) {
    SyncRef<EventObj, HANDLE_EVENT> ref(handle);
    EventObj* e = ref.ptr;
    if (!e) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }

    // PulseEvent wakes only the threads waiting at this moment and leaves the
    // event non-signaled afterwards, so a later wait cannot consume the pulse.
    // Manual-reset events use a generation counter (all current waiters wake);
    // auto-reset events hand out exactly one token that one waiter consumes.
    mew4g_mutex_lock(&e->lock);
    if (e->waiters) {
        if (e->manual_reset)
            e->pulse_count++;
        else
            e->auto_pulse++;
        e->signaled = false;
        mew4g_cond_broadcast(&e->cond);
    } else {
        // Windows sets and resets the event even with no waiters.
        e->signaled = false;
    }
    mew4g_mutex_unlock(&e->lock);
    wait_wake_signal();
    return TRUE_;
}

u32 MEW4GAPI CreateMutexA(void* sa, BOOL initial_owner, const char* name) {
    (void)sa;
    mew4g_mutex_lock(&g_named_sync_lock);
    u32 existing = named_sync_existing(name, HANDLE_MUTEX);
    if (existing) { mew4g_mutex_unlock(&g_named_sync_lock); return existing == 0xffffffffu ? 0 : existing; }
    MutexObj* m = (MutexObj*)calloc(1, sizeof(MutexObj));
    if (!m || !named_sync_register(&m->header, name, HANDLE_MUTEX)) {
        free(m); mew4g_mutex_unlock(&g_named_sync_lock);
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return 0;
    }
    mew4g_mutex_init(&m->lock, 0);
    mew4g_cond_init(&m->cond);
    if (initial_owner) {
        m->owner = guest_thread_current_id();
        m->recursion = 1;
    }
    u32 h = handle_alloc(HANDLE_MUTEX, m);
    if (!h) {
        if (m->header.name) g_named_sync = m->header.next;
        free(m->header.name); mew4g_mutex_destroy(&m->lock); mew4g_cond_destroy(&m->cond); free(m);
        mew4g_mutex_unlock(&g_named_sync_lock);
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY); return 0;
    }
    // Publish only once the handle exists, so the thread-exit scan never sees a
    // mutex that is about to be freed by the error path above.
    m->all_next = g_all_mutexes;
    g_all_mutexes = m;
    mew4g_mutex_unlock(&g_named_sync_lock);
    teb_set_last_error(0);
    return h;
}

u32 MEW4GAPI CreateMutexW(void* sa, BOOL initial_owner, const u16* name) {
    char buffer[1024];
    if (name) utf16_to_utf8(name, -1, buffer, sizeof(buffer));
    return CreateMutexA(sa, initial_owner, name ? buffer : nullptr);
}

BOOL MEW4GAPI ReleaseMutex(u32 handle) {
    SyncRef<MutexObj, HANDLE_MUTEX> ref(handle);
    MutexObj* m = ref.ptr;
    if (!m) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    u32 self = guest_thread_current_id();
    mew4g_mutex_lock(&m->lock);
    if (m->owner != self) {
        mew4g_mutex_unlock(&m->lock);
        teb_set_last_error(288 /* ERROR_NOT_OWNER */);
        return FALSE_;
    }
    if (--m->recursion == 0) {
        m->owner = 0;
        mew4g_cond_broadcast(&m->cond);
    }
    mew4g_mutex_unlock(&m->lock);
    wait_wake_signal();
    return TRUE_;
}

u32 MEW4GAPI CreateSemaphoreA(void* sa, i32 initial, i32 maximum, const char* name) {
    (void)sa;
    mew4g_mutex_lock(&g_named_sync_lock);
    u32 existing = named_sync_existing(name, HANDLE_SEMAPHORE);
    if (existing) { mew4g_mutex_unlock(&g_named_sync_lock); return existing == 0xffffffffu ? 0 : existing; }
    if (initial < 0 || maximum <= 0 || initial > maximum) {
        mew4g_mutex_unlock(&g_named_sync_lock);
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    SemObj* s = (SemObj*)calloc(1, sizeof(SemObj));
    if (!s || !named_sync_register(&s->header, name, HANDLE_SEMAPHORE)) {
        free(s); mew4g_mutex_unlock(&g_named_sync_lock);
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return 0;
    }
    mew4g_mutex_init(&s->lock, 0);
    mew4g_cond_init(&s->cond);
    s->count = (u32)initial;
    s->maximum = (u32)maximum;
    u32 h = handle_alloc(HANDLE_SEMAPHORE, s);
    if (!h) {
        if (s->header.name) g_named_sync = s->header.next;
        free(s->header.name); mew4g_mutex_destroy(&s->lock); mew4g_cond_destroy(&s->cond); free(s);
        mew4g_mutex_unlock(&g_named_sync_lock);
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY); return 0;
    }
    mew4g_mutex_unlock(&g_named_sync_lock);
    teb_set_last_error(0);
    return h;
}

u32 MEW4GAPI CreateSemaphoreW(void* sa, i32 initial, i32 maximum, const u16* name) {
    char buffer[1024];
    if (name) utf16_to_utf8(name, -1, buffer, sizeof(buffer));
    return CreateSemaphoreA(sa, initial, maximum, name ? buffer : nullptr);
}

BOOL MEW4GAPI ReleaseSemaphore(u32 handle, i32 release, i32* previous) {
    SyncRef<SemObj, HANDLE_SEMAPHORE> ref(handle);
    SemObj* s = ref.ptr;
    if (!s) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    if (release <= 0) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    mew4g_mutex_lock(&s->lock);
    if ((u32)release > s->maximum - s->count) {
        mew4g_mutex_unlock(&s->lock);
        teb_set_last_error(298 /* ERROR_TOO_MANY_POSTS */);
        return FALSE_;
    }
    if (previous)
        *previous = (i32)s->count;
    s->count += (u32)release;
    mew4g_cond_broadcast(&s->cond);
    mew4g_mutex_unlock(&s->lock);
    wait_wake_signal();
    return TRUE_;
}

void MEW4GAPI InitializeCriticalSection(CRITICAL_SECTION* cs) {
    if (!cs)
        return;
    CritObj* c = (CritObj*)calloc(1, sizeof(CritObj));
    if (!c)
        return;
    mew4g_mutex_init(&c->guard, 0);
    mew4g_cond_init(&c->cond);
    memset(cs, 0, sizeof(*cs));
    cs->DebugInfo = (u32)(uptr)c->debug_info;
    cs->LockCount = -1;
    cs->LockSemaphore = (u32)(uptr)c;
    cs->SpinCount = kCritMagic;
}

BOOL MEW4GAPI InitializeCriticalSectionAndSpinCount(CRITICAL_SECTION* cs, u32 spin) {
    (void)spin;
    InitializeCriticalSection(cs);
    return TRUE_;
}

BOOL MEW4GAPI InitializeCriticalSectionEx(CRITICAL_SECTION* cs, u32 spin, u32 flags) {
    (void)spin;
    (void)flags;
    InitializeCriticalSection(cs);
    return TRUE_;
}

// SRWLOCK state stored directly in the 32-bit guest SRWLOCK word:
//   0            = unlocked
//   0x80000000   = exclusively locked (writer)
//   0x40000000   = writer waiting (blocks new readers for fairness)
//   0x20000000   = at least one thread sleeping on the lock's wait bucket
//   1..0x1ffffff = shared locked with that many active readers
static constexpr u32 kSrwExclusive = 0x80000000u;
static constexpr u32 kSrwWriterWaiting = 0x40000000u;
static constexpr u32 kSrwHasWaiters = 0x20000000u;
static constexpr u32 kSrwWaitMask = kSrwWriterWaiting | kSrwHasWaiters;
static constexpr u32 kSrwReaderMask = 0x1fffffffu;
static constexpr u32 kConditionVariableLockModeShared = 0x1u;

struct SrwWaitBucket {
    mew4g_mutex_t lock = MEW4G_MUTEX_INITIALIZER;
    mew4g_cond_t cond = MEW4G_COND_INITIALIZER;
};
static constexpr u32 kSrwBucketCount = 64; // power of two
static SrwWaitBucket g_srw_buckets[kSrwBucketCount];

static SrwWaitBucket* srw_bucket_for(void* lock) {
    u32 idx = (u32)((((uptr)lock >> 2) * 2654435761u) & (kSrwBucketCount - 1));
    return &g_srw_buckets[idx];
}

static void srw_wake_bucket(void* lock) {
    SrwWaitBucket* b = srw_bucket_for(lock);
    mew4g_mutex_lock(&b->lock);
    mew4g_cond_broadcast(&b->cond);
    mew4g_mutex_unlock(&b->lock);
}

void MEW4GAPI InitializeSRWLock(void* lock) {
    if (lock)
        __atomic_store_n((u32*)lock, 0, __ATOMIC_RELEASE);
}

void MEW4GAPI AcquireSRWLockExclusive(void* lock) {
    if (!lock)
        return;
    u32* p = (u32*)lock;
    for (;;) {
        for (u32 spins = 0; spins < 64; ++spins) {
            u32 cur = __atomic_load_n(p, __ATOMIC_RELAXED);
            if ((cur & ~kSrwWaitMask) == 0) {
                if (__atomic_compare_exchange_n(p, &cur, kSrwExclusive, false,
                                                __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
                    return;
                continue;
            }
            if (!(cur & kSrwWriterWaiting))
                __atomic_compare_exchange_n(p, &cur, cur | kSrwWriterWaiting, false,
                                              __ATOMIC_RELAXED, __ATOMIC_RELAXED);
            __asm__ __volatile__("pause");
        }
        SrwWaitBucket* b = srw_bucket_for(lock);
        mew4g_mutex_lock(&b->lock);
        for (;;) {
            u32 cur = __atomic_load_n(p, __ATOMIC_RELAXED);
            if ((cur & ~kSrwWaitMask) == 0) {
                if (__atomic_compare_exchange_n(p, &cur, kSrwExclusive, false,
                                                __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
                    mew4g_mutex_unlock(&b->lock);
                    return;
                }
                continue;
            }
            if ((cur & kSrwWaitMask) != kSrwWaitMask) {
                __atomic_compare_exchange_n(p, &cur, cur | kSrwWaitMask, false,
                                              __ATOMIC_RELAXED, __ATOMIC_RELAXED);
                continue;
            }
            mew4g_cond_wait(&b->cond, &b->lock);
            break;
        }
        mew4g_mutex_unlock(&b->lock);
    }
}

void MEW4GAPI AcquireSRWLockShared(void* lock) {
    if (!lock)
        return;
    u32* p = (u32*)lock;
    for (;;) {
        for (u32 spins = 0; spins < 64; ++spins) {
            u32 cur = __atomic_load_n(p, __ATOMIC_RELAXED);
            if (!(cur & (kSrwExclusive | kSrwWriterWaiting)) &&
                (cur & kSrwReaderMask) < kSrwReaderMask) {
                if (__atomic_compare_exchange_n(p, &cur, cur + 1, false,
                                                __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
                    return;
                continue;
            }
            __asm__ __volatile__("pause");
        }
        SrwWaitBucket* b = srw_bucket_for(lock);
        mew4g_mutex_lock(&b->lock);
        for (;;) {
            u32 cur = __atomic_load_n(p, __ATOMIC_RELAXED);
            if (!(cur & (kSrwExclusive | kSrwWriterWaiting)) &&
                (cur & kSrwReaderMask) < kSrwReaderMask) {
                if (__atomic_compare_exchange_n(p, &cur, cur + 1, false,
                                                __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
                    mew4g_mutex_unlock(&b->lock);
                    return;
                }
                continue;
            }
            if (!(cur & kSrwHasWaiters)) {
                __atomic_compare_exchange_n(p, &cur, cur | kSrwHasWaiters, false,
                                              __ATOMIC_RELAXED, __ATOMIC_RELAXED);
                continue;
            }
            mew4g_cond_wait(&b->cond, &b->lock);
            break;
        }
        mew4g_mutex_unlock(&b->lock);
    }
}

void MEW4GAPI ReleaseSRWLockExclusive(void* lock) {
    if (!lock)
        return;
    u32 prev = __atomic_exchange_n((u32*)lock, 0, __ATOMIC_ACQ_REL);
    if (prev & kSrwHasWaiters)
        srw_wake_bucket(lock);
}

void MEW4GAPI ReleaseSRWLockShared(void* lock) {
    if (!lock)
        return;
    u32 prev = __atomic_fetch_sub((u32*)lock, 1, __ATOMIC_ACQ_REL);
    if ((prev & kSrwReaderMask) == 1 && (prev & kSrwHasWaiters))
        srw_wake_bucket(lock);
}

BOOL MEW4GAPI TryAcquireSRWLockExclusive(void* lock) {
    if (!lock)
        return FALSE_;
    u32* p = (u32*)lock;
    for (;;) {
        u32 cur = __atomic_load_n(p, __ATOMIC_RELAXED);
        if ((cur & ~kSrwWaitMask) != 0)
            return FALSE_;
        if (__atomic_compare_exchange_n(p, &cur, kSrwExclusive, false,
                                        __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
            return TRUE_;
    }
}

BOOL MEW4GAPI TryAcquireSRWLockShared(void* lock) {
    if (!lock)
        return FALSE_;
    u32* p = (u32*)lock;
    for (;;) {
        u32 cur = __atomic_load_n(p, __ATOMIC_RELAXED);
        if ((cur & (kSrwExclusive | kSrwWriterWaiting)) ||
            (cur & kSrwReaderMask) == kSrwReaderMask)
            return FALSE_;
        if (__atomic_compare_exchange_n(p, &cur, cur + 1, false,
                                        __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
            return TRUE_;
    }
}

// VS2015+ CRT (used by the Juiced DFEngine) implements std::mutex /
// std::condition_variable on top of SRWLOCK + CONDITION_VARIABLE.
// The generated stubs returned FALSE without waiting, which the CRT
// treats as a fatal synchronization failure and aborts (fastfail 7).
// Blocking waits need host condvars keyed by guest address; for startup
// a spurious wakeup is safe (callers re-check predicates in a loop),
// so release the lock, yield briefly, and reacquire.
extern "C" void MEW4GAPI Sleep(u32 ms);
void MEW4GAPI EnterCriticalSection(CRITICAL_SECTION* cs);
void MEW4GAPI LeaveCriticalSection(CRITICAL_SECTION* cs);

// Host wait objects backing guest CONDITION_VARIABLE waits, one per guest
// CV. A single shared host condvar (the previous design) cannot implement
// WakeConditionVariable: that is a notify_one, and on a shared condvar the
// wake can be handed to a thread waiting on an unrelated CV, which then
// finds its own predicate false and sleeps again -- the intended waiter stays
// asleep with its predicate already true. That is what wedged Saints Row 2
// with the Juiced patch: its shadow workers (std::condition_variable over
// SRWLOCK + CONDITION_VARIABLE, Render/Shadows.cpp) slept with g_HasWork set
// while the render thread spun on shadows_jobs_working and the sim thread on
// the frame flag, because a notify_one was consumed by another CV waiter.
//
// Each object carries a generation counter (same pattern as
// core/wait_wake.cpp) so a waiter that released the guest lock cannot sleep
// through a wake that arrived before it reached the host wait.
struct CvWaitObj {
    void* cv; // guest CONDITION_VARIABLE pointer; also the slot's claim flag
    mew4g_mutex_t lock;
    mew4g_cond_t cond;
    u64 generation;
};

static constexpr u32 kCvTableSize = 1024; // power of two
static CvWaitObj g_cv_table[kCvTableSize];
static CvWaitObj g_cv_fallback; // shared object when the table is exhausted
static mew4g_mutex_t g_cv_table_mutex = MEW4G_MUTEX_INITIALIZER;

static u32 cv_hash(void* cv) {
    return (u32)((((uptr)cv >> 2) * 2654435761u) & (kCvTableSize - 1));
}

// Lock-free lookup: slots are claimed once and never released, so a reader
// only needs an acquire load of the cv field.
static CvWaitObj* cv_lookup(void* cv) {
    u32 start = cv_hash(cv);
    for (u32 probe = 0; probe < kCvTableSize; probe++) {
        CvWaitObj* e = &g_cv_table[(start + probe) & (kCvTableSize - 1)];
        void* owner = __atomic_load_n(&e->cv, __ATOMIC_ACQUIRE);
        if (owner == cv)
            return e;
        if (!owner)
            return nullptr;
    }
    return nullptr;
}

static void cv_wait_obj_init(CvWaitObj* e) {
    mew4g_mutex_init(&e->lock, 0);
    mew4g_cond_init(&e->cond);
    e->generation = 0;
}

static CvWaitObj* cv_wait_obj(void* cv) {
    if (!cv) {
        mew4g_mutex_lock(&g_cv_table_mutex);
        if (!g_cv_fallback.cv) {
            cv_wait_obj_init(&g_cv_fallback);
            g_cv_fallback.cv = (void*)1;
        }
        mew4g_mutex_unlock(&g_cv_table_mutex);
        return &g_cv_fallback;
    }
    if (CvWaitObj* found = cv_lookup(cv))
        return found;

    mew4g_mutex_lock(&g_cv_table_mutex);
    CvWaitObj* result = nullptr;
    u32 start = cv_hash(cv);
    for (u32 probe = 0; probe < kCvTableSize && !result; probe++) {
        CvWaitObj* e = &g_cv_table[(start + probe) & (kCvTableSize - 1)];
        void* owner = __atomic_load_n(&e->cv, __ATOMIC_ACQUIRE);
        if (owner == cv) {
            result = e;
            break;
        }
        if (!owner) {
            cv_wait_obj_init(e);
            __atomic_store_n(&e->cv, cv, __ATOMIC_RELEASE);
            result = e;
        }
    }
    if (!result) {
        if (!g_cv_fallback.cv) {
            cv_wait_obj_init(&g_cv_fallback);
            g_cv_fallback.cv = (void*)1;
        }
        result = &g_cv_fallback;
    }
    mew4g_mutex_unlock(&g_cv_table_mutex);
    return result;
}

extern "C" void thread_cv_signal(void* cv) {
    CvWaitObj* w = cv_wait_obj(cv);
    mew4g_mutex_lock(&w->lock);
    __atomic_add_fetch(&w->generation, 1, __ATOMIC_RELEASE);
    // The fallback object is shared by every condition variable that missed a
    // table slot; signalling one waiter could wake a waiter of another CV and
    // leave ours asleep, so wake all of them there.
    if (w == &g_cv_fallback)
        mew4g_cond_broadcast(&w->cond);
    else
        mew4g_cond_signal(&w->cond);
    mew4g_mutex_unlock(&w->lock);
}

extern "C" void thread_cv_broadcast(void* cv) {
    CvWaitObj* w = cv_wait_obj(cv);
    mew4g_mutex_lock(&w->lock);
    __atomic_add_fetch(&w->generation, 1, __ATOMIC_RELEASE);
    mew4g_cond_broadcast(&w->cond);
    mew4g_mutex_unlock(&w->lock);
}

BOOL MEW4GAPI SleepConditionVariableSRW(void* cv, void* srw, u32 ms, u32 flags) {
    bool shared = (flags & kConditionVariableLockModeShared) != 0;
    auto release_srw = [&]() {
        if (!srw) return;
        if (shared) ReleaseSRWLockShared(srw);
        else ReleaseSRWLockExclusive(srw);
    };
    auto acquire_srw = [&]() {
        if (!srw) return;
        if (shared) AcquireSRWLockShared(srw);
        else AcquireSRWLockExclusive(srw);
    };

    if (ms == 0) {
        release_srw();
        sched_yield();
        acquire_srw();
        teb_set_last_error(1460); // ERROR_TIMEOUT
        return FALSE_;
    }

    int rc = 0;
    // Take the wait object before releasing the guest lock: a wake that
    // arrives in between bumps the generation, so the wait below is
    // skipped instead of sleeping through it.
    CvWaitObj* w = cv_wait_obj(cv);
    mew4g_mutex_lock(&w->lock);
    u64 generation = __atomic_load_n(&w->generation, __ATOMIC_ACQUIRE);
    release_srw();
    if (__atomic_load_n(&w->generation, __ATOMIC_ACQUIRE) == generation)
        rc = cond_wait_ms(&w->cond, &w->lock, (i64)ms);
    mew4g_mutex_unlock(&w->lock);
    acquire_srw();
    if (rc != 0) {
        teb_set_last_error(1460); // ERROR_TIMEOUT
        return FALSE_;
    }
    return TRUE_;
}

// Windows releases the critical section entirely while sleeping, including
// every recursive entry, and restores the recursion count before returning.
// Releasing only one level leaves the host mutex held and deadlocks any other
// thread that tries to enter it during the wait.
static u32 current_crit_owner_id(void) {
    u32 id = guest_thread_current_id();
    if (id)
        return id;
    u32 tid = (u32)syscall(SYS_gettid);
    return tid ? (tid | 0x80000000u) : 0xffffffffu;
}

static u32 crit_release_all(CRITICAL_SECTION* cs) {
    if (!cs || cs->SpinCount != kCritMagic)
        return 0;
    CritObj* c = (CritObj*)(uptr)cs->LockSemaphore;
    if (!c)
        return 0;
    mew4g_mutex_lock(&c->guard);
    u32 depth = c->count > 0 ? (u32)c->count : 0;
    if (depth > 0) {
        c->count = 0;
        c->owner = 0;
        cs->RecursionCount = 0;
        cs->OwningThread = 0;
        cs->LockCount = -1;
        if (c->waiters > 0)
            mew4g_cond_signal(&c->cond);
    }
    mew4g_mutex_unlock(&c->guard);
    return depth;
}

static void crit_reacquire_all(CRITICAL_SECTION* cs, u32 depth) {
    for (u32 i = 0; i < depth; i++)
        EnterCriticalSection(cs);
}

BOOL MEW4GAPI SleepConditionVariableCS(void* cv, void* cs, u32 ms) {
    if (ms == 0) {
        u32 depth = crit_release_all((CRITICAL_SECTION*)cs);
        sched_yield();
        crit_reacquire_all((CRITICAL_SECTION*)cs, depth);
        teb_set_last_error(1460); // ERROR_TIMEOUT
        return FALSE_;
    }

    int rc = 0;
    // Same generation guard as SleepConditionVariableSRW, but read the
    // generation before leaving the critical section: LeaveCriticalSection
    // takes the section's own mutex, and a guest that wakes while holding
    // that section would then be waiting for our wait-object lock. A
    // generation bump that happened before the read still leaves the
    // comparison below unequal only if the wake came later, which is the
    // case that must not be slept through.
    CvWaitObj* w = cv_wait_obj(cv);
    u64 generation = __atomic_load_n(&w->generation, __ATOMIC_ACQUIRE);
    u32 depth = crit_release_all((CRITICAL_SECTION*)cs);
    mew4g_mutex_lock(&w->lock);
    if (__atomic_load_n(&w->generation, __ATOMIC_ACQUIRE) == generation)
        rc = cond_wait_ms(&w->cond, &w->lock, (i64)ms);
    mew4g_mutex_unlock(&w->lock);
    crit_reacquire_all((CRITICAL_SECTION*)cs, depth);
    if (rc != 0) {
        teb_set_last_error(1460); // ERROR_TIMEOUT
        return FALSE_;
    }
    return TRUE_;
}

void MEW4GAPI EnterCriticalSection(CRITICAL_SECTION* cs) {
    if (!cs || cs->SpinCount != kCritMagic)
        return;
    CritObj* c = (CritObj*)(uptr)cs->LockSemaphore;
    if (!c)
        return;
    u32 self = current_crit_owner_id();
    mew4g_mutex_lock(&c->guard);
    if (c->count > 0 && c->owner == self) {
        c->count++;
        cs->RecursionCount = c->count;
        mew4g_mutex_unlock(&c->guard);
        return;
    }
    while (c->count > 0) {
        c->waiters++;
        mew4g_cond_wait(&c->cond, &c->guard);
        c->waiters--;
    }
    c->owner = self;
    c->count = 1;
    cs->OwningThread = self;
    cs->RecursionCount = 1;
    cs->LockCount = (i32)c->waiters;
    mew4g_mutex_unlock(&c->guard);
}

BOOL MEW4GAPI TryEnterCriticalSection(CRITICAL_SECTION* cs) {
    if (!cs || cs->SpinCount != kCritMagic)
        return FALSE_;
    CritObj* c = (CritObj*)(uptr)cs->LockSemaphore;
    if (!c)
        return FALSE_;
    u32 self = current_crit_owner_id();
    mew4g_mutex_lock(&c->guard);
    if (c->count > 0 && c->owner != self) {
        mew4g_mutex_unlock(&c->guard);
        return FALSE_;
    }
    c->owner = self;
    c->count++;
    cs->OwningThread = self;
    cs->RecursionCount = c->count;
    cs->LockCount = (i32)c->waiters;
    mew4g_mutex_unlock(&c->guard);
    return TRUE_;
}

void MEW4GAPI LeaveCriticalSection(CRITICAL_SECTION* cs) {
    if (!cs || cs->SpinCount != kCritMagic)
        return;
    CritObj* c = (CritObj*)(uptr)cs->LockSemaphore;
    if (!c)
        return;
    mew4g_mutex_lock(&c->guard);
    // Windows' RtlLeaveCriticalSection does not require the leaving thread to
    // match OwningThread: some engines (e.g. RAGE's ref-counted worker pool)
    // enter on the first worker and leave on the last worker to finish.
    if (c->count <= 0) {
        mew4g_mutex_unlock(&c->guard);
        return;
    }
    c->count--;
    cs->RecursionCount = c->count;
    if (c->count == 0) {
        c->owner = 0;
        cs->OwningThread = 0;
        cs->LockCount = -1;
        if (c->waiters > 0)
            mew4g_cond_signal(&c->cond);
    }
    mew4g_mutex_unlock(&c->guard);
}

void MEW4GAPI DeleteCriticalSection(CRITICAL_SECTION* cs) {
    if (!cs || cs->SpinCount != kCritMagic)
        return;
    CritObj* c = (CritObj*)(uptr)cs->LockSemaphore;
    if (c) {
        mew4g_cond_destroy(&c->cond);
        mew4g_mutex_destroy(&c->guard);
        free(c);
    }
    memset(cs, 0, sizeof(*cs));
}

BOOL MEW4GAPI SwitchToThread(void) {
    sched_yield();
    return TRUE_;
}

// The process's first thread has no ThreadObj, so its priority lives here.
static __thread i32 g_current_thread_priority = THREAD_PRIORITY_NORMAL;
static __thread bool g_current_thread_boost_disabled = false;

i32 MEW4GAPI SetThreadPriority(u32 handle, i32 priority) {
    ThreadRef ref(handle);
    ThreadObj* t = ref.ptr;
    if (!t && handle != 0xfffffffeu) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    switch (priority) {
    case -15: // THREAD_PRIORITY_IDLE
    case -2:  // THREAD_PRIORITY_LOWEST
    case -1:  // THREAD_PRIORITY_BELOW_NORMAL
    case 0:   // THREAD_PRIORITY_NORMAL
    case 1:   // THREAD_PRIORITY_ABOVE_NORMAL
    case 2:   // THREAD_PRIORITY_HIGHEST
    case 15:  // THREAD_PRIORITY_TIME_CRITICAL
        break;
    default:
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    // Linux has no equivalent per-thread priority; remember the request so
    // GetThreadPriority and NtQueryInformationThread report it back.
    if (t)
        t->priority = priority;
    else
        g_current_thread_priority = priority;
    return TRUE_;
}

i32 MEW4GAPI GetThreadPriority(u32 handle) {
    ThreadRef ref(handle);
    ThreadObj* t = ref.ptr;
    if (!t) {
        if (handle == 0xfffffffeu)
            return g_current_thread_priority;
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return 0x7fffffff; // THREAD_PRIORITY_ERROR_RETURN
    }
    return t->priority;
}

u32 MEW4GAPI TlsAlloc(void) {
    u32 slot = teb_alloc_tls_slot();
    if (slot == 0xffffffffu)
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
    return slot;
}

BOOL MEW4GAPI TlsFree(u32 index) {
    if (teb_free_tls_slot(index))
        return TRUE_;
    teb_set_last_error(ERROR_INVALID_PARAMETER);
    return FALSE_;
}

void* MEW4GAPI TlsGetValue(u32 index) {
    if (index >= 1088 || !teb_current()) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return nullptr;
    }
    // Unlike most Win32 calls, success must clear last error so callers can
    // distinguish a stored NULL from a failed lookup.
    teb_set_last_error(0);
    return (void*)(uptr)teb_get_tls(index);
}

BOOL MEW4GAPI TlsSetValue(u32 index, void* value) {
    if (teb_set_tls(index, (u32)(uptr)value))
        return TRUE_;
    teb_set_last_error(ERROR_INVALID_PARAMETER);
    return FALSE_;
}

i32 MEW4GAPI SetThreadPriorityBoost(u32 handle, BOOL disable) {
    ThreadRef ref(handle);
    ThreadObj* t = ref.ptr;
    if (!t) {
        if (handle == 0xfffffffeu) {
            g_current_thread_boost_disabled = disable != 0;
            return TRUE_;
        }
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    t->priority_boost_disabled = disable != 0;
    return TRUE_;
}

i32 MEW4GAPI GetThreadPriorityBoost(u32 handle, BOOL* disabled) {
    ThreadRef ref(handle);
    ThreadObj* t = ref.ptr;
    if (!t && handle != 0xfffffffeu) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    if (!disabled) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    *disabled = (t ? t->priority_boost_disabled : g_current_thread_boost_disabled)
                    ? TRUE_ : FALSE_;
    return TRUE_;
}

u32 MEW4GAPI ResumeThread(u32 handle) {
    ThreadRef ref(handle);
    ThreadObj* t = ref.ptr;
    if (!t) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return 0xffffffffu;
    }
    mew4g_mutex_lock(&t->gate_lock);
    u32 previous = t->suspend_count;
    if (t->suspend_count > 0) {
        t->suspend_count--;
        if (t->suspend_count == 0)
            mew4g_cond_broadcast(&t->gate_cond);
    }
    mew4g_mutex_unlock(&t->gate_lock);
    return previous;
}

// Threads the guest can open by id: CreateThread-created ones (the registry
// keeps finished threads until their slot is reused) and the main thread,
// which has no ThreadObj of its own. The main thread's object is created on
// demand so OpenThread(GetCurrentThreadId()) works like it does on Windows.
ThreadObj* thread_obj_for_id_impl(u32 id, bool retain) {
    if (!id)
        return nullptr;
    mew4g_mutex_lock(&g_thread_registry_lock);
    ThreadObj* found = nullptr;
    for (u32 i = 0; i < g_thread_registry_count; i++) {
        ThreadObj* t = g_thread_registry[i];
        if (t && t->gt.id == id) {
            found = t;
            if (retain)
                thread_obj_ref(found);
            break;
        }
    }
    mew4g_mutex_unlock(&g_thread_registry_lock);
    if (found || id != guest_thread_main_id())
        return found;
    static ThreadObj main_obj;
    static bool main_ready;
    static mew4g_mutex_t main_lock = MEW4G_MUTEX_INITIALIZER;
    mew4g_mutex_lock(&main_lock);
    if (!main_ready) {
        memset(&main_obj, 0, sizeof(main_obj));
        mew4g_mutex_init(&main_obj.lock, 0);
        mew4g_cond_init(&main_obj.cond);
        mew4g_mutex_init(&main_obj.gate_lock, 0);
        mew4g_cond_init(&main_obj.gate_cond);
        main_obj.gt.id = guest_thread_main_id();
        main_obj.gt.teb = guest_thread_main_teb();
        if (!main_obj.gt.teb)
            main_obj.gt.teb = teb_current();
        main_obj.affinity_mask = mew4g_process_affinity_mask();
        main_obj.host_tid = g_main_host_tid;
        main_obj.handle = 0xfffffffeu;
        main_obj.refs = 1; // static storage: never freed by thread_obj_unref
        main_ready = true;
    }
    if (retain)
        thread_obj_ref(&main_obj);
    mew4g_mutex_unlock(&main_lock);
    return &main_obj;
}

static ThreadObj* thread_obj_for_id(u32 id) {
    return thread_obj_for_id_impl(id, false);
}

bool thread_duplicate_current(u32* out) {
    ThreadObj* t = g_current_thread_obj ? g_current_thread_obj
                                        : thread_obj_for_id(guest_thread_current_id());
    if (!t || !out) return false;
    thread_obj_ref(t);
    *out = handle_alloc(HANDLE_THREAD, t);
    if (!*out) {
        thread_obj_unref(t);
        return false;
    }
    return true;
}

bool thread_duplicate_handle(u32 source, u32* out) {
    if (!out)
        return false;
    ThreadObj* t = (ThreadObj*)handle_acquire(source, HANDLE_THREAD, thread_retain_cb);
    if (!t)
        return false;
    u32 dup = handle_alloc(HANDLE_THREAD, t);
    if (!dup) {
        thread_obj_unref(t);
        return false;
    }
    *out = dup;
    return true;
}

void thread_main_finished(u32 code) {
    ThreadObj* t = thread_obj_for_id(guest_thread_main_id());
    if (t) thread_finish(t, code);
}

u32 MEW4GAPI OpenThread(u32 access, BOOL inherit, u32 id) {
    (void)access;
    (void)inherit;
    ThreadObj* t = thread_obj_for_id_impl(id, true);
    if (!t) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    u32 handle = handle_alloc(HANDLE_THREAD, t);
    if (!handle) {
        thread_obj_unref(t);
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return 0;
    }
    LOG_DEBUG("thread: OpenThread id=%u handle=%08x", id, handle);
    return handle;
}

// THREAD_BASIC_INFORMATION.Priority/BasePriority are KPRIORITY values (1-31),
// not the relative THREAD_PRIORITY_* numbers SetThreadPriority takes. With the
// fixed NORMAL_PRIORITY_CLASS this codebase reports, the mapping is
// 8 + relative, except for the two special idle/time-critical levels.
static u32 kpriority_from_relative(i32 relative) {
    if (relative == -15)
        return 1;
    if (relative == 15)
        return 15;
    return (u32)(8 + relative);
}

// ntdll!NtQueryInformationThread. Games use ThreadBasicInformation for the
// TEB and ids, and ThreadQuerySetWin32StartAddress to identify threads. An
// unimplemented stub returned success without filling the caller's buffer,
// which made those queries look like a zero TEB / zero start address.
u32 MEW4GAPI NtQueryInformationThread(u32 handle, u32 info_class, void* info,
                                      u32 info_len, u32* return_len) {
    constexpr u32 kStatusSuccess = 0;
    constexpr u32 kStatusInvalidInfoClass = 0xC0000003u;
    constexpr u32 kStatusInfoLengthMismatch = 0xC0000004u;
    constexpr u32 kStatusInvalidHandle = 0xC0000008u;
    constexpr u32 kStatusInvalidParameter = 0xC000000Du;
    constexpr u32 kStatusPending = 0x00000103u;

    // NtCurrentThread() is the pseudo-handle -2, which OpenThread-style ids
    // never collide with.
    ThreadRef ref(handle);
    ThreadObj* t = ref.ptr;
    if (!t) {
        if (return_len)
            *return_len = 0;
        return kStatusInvalidHandle;
    }

    u32 required = 0;
    switch (info_class) {
    case 0: required = 28; break; // ThreadBasicInformation
    case 1: required = 32; break; // ThreadTimes: four FILETIMEs
    case 2:  // ThreadPriority
    case 3:  // ThreadBasePriority
    case 4:  // ThreadAffinityMask
    case 9:  // ThreadQuerySetWin32StartAddress
    case 12: // ThreadAmILastThread
    case 13: // ThreadIdealProcessor
    case 16: // ThreadIsIoPending
        required = 4;
        break;
    default:
        if (return_len)
            *return_len = 0;
        LOG_DEBUG("ntdll: NtQueryInformationThread class %u not supported",
                  info_class);
        return kStatusInvalidInfoClass;
    }

    if (!info) {
        // NULL/0 is the usual way to ask for the required size.
        if (info_len != 0)
            return kStatusInvalidParameter;
        if (return_len)
            *return_len = required;
        return kStatusInfoLengthMismatch;
    }
    if (info_len < required) {
        if (return_len)
            *return_len = required;
        return kStatusInfoLengthMismatch;
    }
    if (return_len)
        *return_len = required;

    u32 teb = t->gt.teb ? (u32)(uptr)t->gt.teb : 0;
    switch (info_class) {
    case 0: {
        struct ThreadBasicInformation {
            u32 exit_status;
            u32 teb_base;
            u32 unique_process;
            u32 unique_thread;
            u32 affinity_mask;
            u32 priority;
            u32 base_priority;
        } basic;
        static_assert(sizeof(basic) == 28, "THREAD_BASIC_INFORMATION layout");
        basic.exit_status = t->done ? (u32)t->exit_code : kStatusPending;
        basic.teb_base = teb;
        basic.unique_process = t->gt.teb ? t->gt.teb->unique_process : 1;
        basic.unique_thread = t->gt.id;
        basic.affinity_mask = t->affinity_mask ? t->affinity_mask
                                                : mew4g_process_affinity_mask();
        i32 rel_prio = ((i32)handle == -2 && !g_current_thread_obj)
                           ? g_current_thread_priority
                           : t->priority;
        basic.priority = kpriority_from_relative(rel_prio);
        basic.base_priority = basic.priority;
        memcpy(info, &basic, sizeof(basic));
        break;
    }
    case 1:
        // Nowhere tracks per-thread scheduling time yet; zeroes are the same
        // values an idle thread reports for kernel and user time.
        memset(info, 0, required);
        break;
    case 2: {
        i32 rel_prio = ((i32)handle == -2 && !g_current_thread_obj)
                           ? g_current_thread_priority
                           : t->priority;
        i32 priority = (i32)kpriority_from_relative(rel_prio);
        memcpy(info, &priority, sizeof(priority));
        break;
    }
    case 3: {
        i32 rel_prio = ((i32)handle == -2 && !g_current_thread_obj)
                           ? g_current_thread_priority
                           : t->priority;
        u32 priority = kpriority_from_relative(rel_prio);
        memcpy(info, &priority, sizeof(priority));
        break;
    }
    case 4: {
        u32 affinity = t->affinity_mask ? t->affinity_mask
                                        : mew4g_process_affinity_mask();
        memcpy(info, &affinity, sizeof(affinity));
        break;
    }
    case 9: {
        u32 start = t->start;
        memcpy(info, &start, sizeof(start));
        break;
    }
    case 12: {
        u32 ids[128];
        u32 count = thread_snapshot_ids(ids, ARRAY_SIZE(ids));
        u32 last = count <= 1 ? 1 : 0;
        memcpy(info, &last, sizeof(last));
        break;
    }
    case 13: {
        u32 ideal = t->ideal_processor;
        memcpy(info, &ideal, sizeof(ideal));
        break;
    }
    case 16: {
        u32 pending = 0;
        memcpy(info, &pending, sizeof(pending));
        break;
    }
    }
    return kStatusSuccess;
}

u32 MEW4GAPI SuspendThread(u32 handle) {
    ThreadRef ref(handle);
    ThreadObj* t = ref.ptr;
    if (!t) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return 0xffffffffu;
    }
    // Only an already-suspended startup thread can be safely suspended again.
    // Never claim to stop an actively running thread when we cannot do so.
    mew4g_mutex_lock(&t->gate_lock);
    u32 previous = t->suspend_count;
    if (!previous) {
        mew4g_mutex_unlock(&t->gate_lock);
        teb_set_last_error(ERROR_CALL_NOT_IMPLEMENTED);
        return 0xffffffffu;
    }
    t->suspend_count++;
    mew4g_mutex_unlock(&t->gate_lock);
    return previous;
}

// --- GetThreadContext / SetThreadContext --------------------------------

static void thread_context_debug_regs(const ThreadObj* t, u32 out[6]) {
    if (t->has_debug_regs) {
        memcpy(out, t->debug_regs, sizeof(t->debug_regs));
        return;
    }
    out[0] = out[1] = out[2] = out[3] = 0;
    out[4] = 0xffff0ff0u; // DR6: power-on state
    out[5] = 0x00000400u; // DR7: L0/G0/L1/G1 clear
}

static MEW4GALIGN void guest_context_capture_fp(GuestContext* c) {
    FpState fx;
    fp_save(&fx);
    memcpy(c->extended_registers, fx.image, sizeof(c->extended_registers));
    memset(c->float_save, 0, sizeof(c->float_save));
    *(u32*)(c->float_save + 0) = 0x037f; // ControlWord
    *(u32*)(c->float_save + 8) = 0xffff; // TagWord: all registers empty
}

static void guest_context_copy(GuestContext* dst, const GuestContext* src, u32 flags) {
    if ((flags & CONTEXT_DEBUG_REGISTERS) == CONTEXT_DEBUG_REGISTERS) {
        dst->dr0 = src->dr0;
        dst->dr1 = src->dr1;
        dst->dr2 = src->dr2;
        dst->dr3 = src->dr3;
        dst->dr6 = src->dr6;
        dst->dr7 = src->dr7;
    }
    if ((flags & CONTEXT_FLOATING_POINT) == CONTEXT_FLOATING_POINT)
        memcpy(dst->float_save, src->float_save, sizeof(dst->float_save));
    if ((flags & CONTEXT_SEGMENTS) == CONTEXT_SEGMENTS) {
        dst->seg_gs = src->seg_gs;
        dst->seg_fs = src->seg_fs;
        dst->seg_es = src->seg_es;
        dst->seg_ds = src->seg_ds;
    }
    if ((flags & CONTEXT_INTEGER) == CONTEXT_INTEGER) {
        dst->edi = src->edi;
        dst->esi = src->esi;
        dst->ebx = src->ebx;
        dst->edx = src->edx;
        dst->ecx = src->ecx;
        dst->eax = src->eax;
    }
    if ((flags & CONTEXT_CONTROL) == CONTEXT_CONTROL) {
        dst->ebp = src->ebp;
        dst->eip = src->eip;
        dst->seg_cs = src->seg_cs;
        dst->eflags = src->eflags;
        dst->esp = src->esp;
        dst->seg_ss = src->seg_ss;
    }
    if ((flags & CONTEXT_EXTENDED_REGISTERS) == CONTEXT_EXTENDED_REGISTERS)
        memcpy(dst->extended_registers, src->extended_registers,
               sizeof(dst->extended_registers));
}

// Naked because the guest's volatile and callee-saved registers have to be
// sampled before the C++ prologue can reuse them. The snapshot lives on the
// guest stack; the helper validates the handle and copies the requested
// groups, so an invalid call leaves the caller's CONTEXT untouched.
extern "C" BOOL MEW4GALIGN MEW4GCDECL get_thread_context_impl(u32 handle,
                                                              GuestContext* context,
                                                              const GuestContext* snapshot);

extern "C" __attribute__((naked)) BOOL GetThreadContext(u32 handle, GuestContext* context) {
    (void)handle;
    (void)context;
    __asm__ __volatile__(
        "pushl %%ebp\n\t"
        "movl %%esp, %%ebp\n\t"
        "pushfl\n\t"            // save entry EFLAGS before subl clobbers them
        "subl $0x2d0, %%esp\n\t" // GuestContext snapshot
        "movl %%eax, 0xb0(%%esp)\n\t"
        "movl %%ecx, 0xac(%%esp)\n\t"
        "movl %%edx, 0xa8(%%esp)\n\t"
        "movl %%ebx, 0xa4(%%esp)\n\t"
        "movl %%esi, 0xa0(%%esp)\n\t"
        "movl %%edi, 0x9c(%%esp)\n\t"
        "movl (%%ebp), %%eax\n\t"
        "movl %%eax, 0xb4(%%esp)\n\t"
        "leal 16(%%ebp), %%eax\n\t" // ESP after the stdcall return
        "movl %%eax, 0xc4(%%esp)\n\t"
        "movl 4(%%ebp), %%eax\n\t" // resume address
        "movl %%eax, 0xb8(%%esp)\n\t"
        "movl -4(%%ebp), %%eax\n\t"
        "movl %%eax, 0xc0(%%esp)\n\t"
        "xorl %%eax, %%eax\n\t"
        "movw %%cs, %%ax\n\t"
        "movl %%eax, 0xbc(%%esp)\n\t"
        "xorl %%eax, %%eax\n\t"
        "movw %%ss, %%ax\n\t"
        "movl %%eax, 0xc8(%%esp)\n\t"
        "xorl %%eax, %%eax\n\t"
        "movw %%ds, %%ax\n\t"
        "movl %%eax, 0x98(%%esp)\n\t"
        "xorl %%eax, %%eax\n\t"
        "movw %%es, %%ax\n\t"
        "movl %%eax, 0x94(%%esp)\n\t"
        "xorl %%eax, %%eax\n\t"
        "movw %%fs, %%ax\n\t"
        "movl %%eax, 0x90(%%esp)\n\t"
        "xorl %%eax, %%eax\n\t"
        "movw %%gs, %%ax\n\t"
        "movl %%eax, 0x8c(%%esp)\n\t"
        "pushl %%esp\n\t" // snapshot
        "pushl 12(%%ebp)\n\t" // context
        "pushl 8(%%ebp)\n\t" // handle
        "call get_thread_context_impl\n\t"
        "addl $12, %%esp\n\t"
        "movl %%ebp, %%esp\n\t"
        "popl %%ebp\n\t"
        "ret $8\n\t"
        ::: "memory");
}

extern "C" BOOL MEW4GALIGN MEW4GCDECL get_thread_context_impl(u32 handle,
                                                              GuestContext* context,
                                                              const GuestContext* snapshot) {
    if (!context) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    u32 flags = context->context_flags;
    if (!(flags & CONTEXT_i386) || (flags & ~(CONTEXT_ALL_GROUPS | CONTEXT_XSTATE))) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    ThreadRef ref(handle);
    ThreadObj* t = ref.ptr;
    if (!t) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    if (t->gt.id != guest_thread_current_id()) {
        // SuspendThread cannot stop a running guest thread, so there is no
        // safe point at which another thread's context could be sampled.
        teb_set_last_error(ERROR_CALL_NOT_IMPLEMENTED);
        return FALSE_;
    }
    flags &= CONTEXT_ALL_GROUPS;
    context->context_flags = flags;

    guest_context_copy(context, snapshot, flags);
    if ((flags & CONTEXT_DEBUG_REGISTERS) == CONTEXT_DEBUG_REGISTERS) {
        u32 dr[6];
        thread_context_debug_regs(t, dr);
        context->dr0 = dr[0];
        context->dr1 = dr[1];
        context->dr2 = dr[2];
        context->dr3 = dr[3];
        context->dr6 = dr[4];
        context->dr7 = dr[5];
    }
    if ((flags & (CONTEXT_FLOATING_POINT | CONTEXT_EXTENDED_REGISTERS) & ~CONTEXT_i386) != 0) {
        GuestContext fp = {};
        guest_context_capture_fp(&fp);
        if ((flags & CONTEXT_FLOATING_POINT) == CONTEXT_FLOATING_POINT)
            memcpy(context->float_save, fp.float_save, sizeof(fp.float_save));
        if ((flags & CONTEXT_EXTENDED_REGISTERS) == CONTEXT_EXTENDED_REGISTERS)
            memcpy(context->extended_registers, fp.extended_registers,
                   sizeof(fp.extended_registers));
    }
    return TRUE_;
}

BOOL MEW4GAPI SetThreadContext(u32 handle, const GuestContext* context) {
    if (!context) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    u32 flags = context->context_flags;
    if (!(flags & CONTEXT_i386) || (flags & ~(CONTEXT_ALL_GROUPS | CONTEXT_XSTATE))) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    ThreadRef ref(handle);
    ThreadObj* t = ref.ptr;
    if (!t) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    if (t->gt.id != guest_thread_current_id()) {
        teb_set_last_error(ERROR_CALL_NOT_IMPLEMENTED);
        return FALSE_;
    }
    // The live CPU context cannot be replaced from the host. Do not claim
    // success for groups we cannot apply, or partially apply a mixed request.
    if (flags & (CONTEXT_ALL_GROUPS & ~(CONTEXT_i386 | CONTEXT_DEBUG_REGISTERS))) {
        teb_set_last_error(ERROR_CALL_NOT_IMPLEMENTED);
        return FALSE_;
    }
    // The debug register values are emulated; hardware breakpoints are not.
    if ((flags & CONTEXT_DEBUG_REGISTERS) == CONTEXT_DEBUG_REGISTERS) {
        t->debug_regs[0] = context->dr0;
        t->debug_regs[1] = context->dr1;
        t->debug_regs[2] = context->dr2;
        t->debug_regs[3] = context->dr3;
        t->debug_regs[4] = context->dr6;
        t->debug_regs[5] = context->dr7;
        t->has_debug_regs = true;
    }
    return TRUE_;
}

} // extern "C"

bool thread_get_id(u32 handle, u32* id) {
    ThreadRef ref(handle, false);
    ThreadObj* t = ref.ptr;
    if (!t || !id)
        return false;
    *id = t->gt.id;
    return true;
}

bool thread_set_process_affinity(u32 mask) {
    ThreadObj* main = thread_obj_for_id(guest_thread_main_id());
    if (!main)
        return false;
    mew4g_mutex_lock(&g_thread_registry_lock);
    mew4g_mutex_lock(&main->lock);
    bool ok = mew4g_host_apply_affinity_tid(mask, main->host_tid);
    if (ok)
        main->affinity_mask = mask;
    mew4g_mutex_unlock(&main->lock);
    for (u32 i = 0; i < g_thread_registry_count; i++) {
        ThreadObj* t = g_thread_registry[i];
        if (!t || t == main) continue;
        mew4g_mutex_lock(&t->lock);
        if (!t->done) {
            if (t->host_tid && !mew4g_host_apply_affinity_tid(mask, t->host_tid))
                ok = false;
            else
                t->affinity_mask = mask;
        }
        mew4g_mutex_unlock(&t->lock);
    }
    mew4g_mutex_unlock(&g_thread_registry_lock);
    return ok;
}

bool thread_get_affinity(u32 handle, u32* mask) {
    ThreadRef ref(handle);
    ThreadObj* t = ref.ptr;
    if (!t || !mask)
        return false;
    mew4g_mutex_lock(&t->lock);
    *mask = t->affinity_mask ? t->affinity_mask : mew4g_process_affinity_mask();
    mew4g_mutex_unlock(&t->lock);
    return true;
}

bool thread_set_affinity(u32 handle, u32 mask, u32* previous) {
    ThreadRef ref(handle);
    ThreadObj* t = ref.ptr;
    if (!t || !previous)
        return false;
    mew4g_mutex_lock(&t->lock);
    u32 prev = t->affinity_mask ? t->affinity_mask : mew4g_process_affinity_mask();
    if (t->done || (t->host_tid && !mew4g_host_apply_affinity_tid(mask, t->host_tid))) {
        mew4g_mutex_unlock(&t->lock);
        return false;
    }
    t->affinity_mask = mask;
    mew4g_mutex_unlock(&t->lock);
    *previous = prev;
    return true;
}

u32 thread_snapshot_ids(u32* out, u32 cap) {
    u32 n = 0;
    u32 main_id = guest_thread_main_id();
    if (main_id && n < cap)
        out[n++] = main_id;
    mew4g_mutex_lock(&g_thread_registry_lock);
    for (u32 i = 0; i < g_thread_registry_count && n < cap; i++) {
        ThreadObj* t = g_thread_registry[i];
        if (!t)
            continue;
        mew4g_mutex_lock(&t->lock);
        bool done = t->done;
        u32 id = t->gt.id;
        mew4g_mutex_unlock(&t->lock);
        if (done || !id || id == main_id)
            continue;
        out[n++] = id;
    }
    mew4g_mutex_unlock(&g_thread_registry_lock);
    return n;
}

bool thread_duplicate_sync_handle(u32 handle, u32* out) {
    mew4g_mutex_lock(&g_named_sync_lock);
    HandleType type = HANDLE_NONE;
    void* object = handle_get_any(handle, &type);
    bool ok = object && (type == HANDLE_EVENT || type == HANDLE_MUTEX ||
                         type == HANDLE_SEMAPHORE || type == HANDLE_TIMER);
    if (ok) {
        *out = handle_alloc(type, object);
        ok = *out != 0;
        if (ok) {
            if (type == HANDLE_TIMER)
                ++((TimerObj*)object)->header.refs;
            else
                ++((SyncHeader*)object)->refs;
        }
    }
    mew4g_mutex_unlock(&g_named_sync_lock);
    return ok;
}

void thread_close_object(HandleType type, void* ptr) {
    if (!ptr)
        return;
    if (type == HANDLE_EVENT || type == HANDLE_MUTEX || type == HANDLE_SEMAPHORE) {
        SyncHeader* h = (SyncHeader*)ptr;
        mew4g_mutex_lock(&g_named_sync_lock);
        if (--h->refs) { mew4g_mutex_unlock(&g_named_sync_lock); return; }
        if (type == HANDLE_MUTEX) {
            MutexObj* m = (MutexObj*)ptr;
            MutexObj** link = &g_all_mutexes;
            while (*link && *link != m) link = &(*link)->all_next;
            if (*link) *link = m->all_next;
        }
        if (h->name) {
            SyncHeader** link = &g_named_sync;
            while (*link && *link != h) link = &(*link)->next;
            if (*link) *link = h->next;
            free(h->name);
        }
        mew4g_mutex_unlock(&g_named_sync_lock);
    }
    switch (type) {
    case HANDLE_EVENT: {
        EventObj* e = (EventObj*)ptr;
        mew4g_mutex_destroy(&e->lock);
        mew4g_cond_destroy(&e->cond);
        free(e);
        break;
    }
    case HANDLE_MUTEX: {
        MutexObj* m = (MutexObj*)ptr;
        mew4g_mutex_destroy(&m->lock);
        mew4g_cond_destroy(&m->cond);
        free(m);
        break;
    }
    case HANDLE_SEMAPHORE: {
        SemObj* s = (SemObj*)ptr;
        mew4g_mutex_destroy(&s->lock);
        mew4g_cond_destroy(&s->cond);
        free(s);
        break;
    }
    case HANDLE_THREAD: {
        ThreadObj* t = (ThreadObj*)ptr;
        thread_obj_unref(t);
        break;
    }
    case HANDLE_TIMER: {
        TimerObj* t = (TimerObj*)ptr;
        mew4g_mutex_lock(&g_named_sync_lock);
        bool last = --t->header.refs == 0;
        if (last)
            named_sync_unlink_locked(&t->header);
        mew4g_mutex_unlock(&g_named_sync_lock);
        if (!last) return;
        timer_stop(t);
        if (t->event_handle)
            CloseHandle(t->event_handle);
        mew4g_mutex_destroy(&t->lock);
        mew4g_cond_destroy(&t->cond);
        free(t);
        break;
    }
    default:
        break;
    }
}

static const ModuleExport g_thread_exports[] = {
    {"CreateThread", 0, (void*)(uptr)&CreateThread, nullptr},
    {"ExitThread", 0, (void*)(uptr)&ExitThread, nullptr},
    {"TerminateThread", 0, (void*)(uptr)&TerminateThread, nullptr},
    {"SetThreadIdealProcessor", 0, (void*)(uptr)&SetThreadIdealProcessor, nullptr},
    {"GetExitCodeThread", 0, (void*)(uptr)&GetExitCodeThread, nullptr},
    {"WaitForSingleObject", 0, (void*)(uptr)&WaitForSingleObject, nullptr},
    {"WaitForMultipleObjects", 0, (void*)(uptr)&WaitForMultipleObjects, nullptr},
    {"CreateEventA", 0, (void*)(uptr)&CreateEventA, nullptr},
    {"CreateEventW", 0, (void*)(uptr)&CreateEventW, nullptr},
    {"SetEvent", 0, (void*)(uptr)&SetEvent, nullptr},
    {"ResetEvent", 0, (void*)(uptr)&ResetEvent, nullptr},
    {"PulseEvent", 0, (void*)(uptr)&PulseEvent, nullptr},
    {"CreateMutexA", 0, (void*)(uptr)&CreateMutexA, nullptr},
    {"CreateMutexW", 0, (void*)(uptr)&CreateMutexW, nullptr},
    {"ReleaseMutex", 0, (void*)(uptr)&ReleaseMutex, nullptr},
    {"CreateSemaphoreA", 0, (void*)(uptr)&CreateSemaphoreA, nullptr},
    {"CreateSemaphoreW", 0, (void*)(uptr)&CreateSemaphoreW, nullptr},
    {"ReleaseSemaphore", 0, (void*)(uptr)&ReleaseSemaphore, nullptr},
    {"InitializeCriticalSection", 0, (void*)(uptr)&InitializeCriticalSection, nullptr},
    {"InitializeCriticalSectionAndSpinCount", 0,
     (void*)(uptr)&InitializeCriticalSectionAndSpinCount, nullptr},
    {"InitializeCriticalSectionEx", 0, (void*)(uptr)&InitializeCriticalSectionEx, nullptr},
    {"InitializeSRWLock", 0, (void*)(uptr)&InitializeSRWLock, nullptr},
    {"AcquireSRWLockExclusive", 0, (void*)(uptr)&AcquireSRWLockExclusive, nullptr},
    {"AcquireSRWLockShared", 0, (void*)(uptr)&AcquireSRWLockShared, nullptr},
    {"ReleaseSRWLockExclusive", 0, (void*)(uptr)&ReleaseSRWLockExclusive, nullptr},
    {"ReleaseSRWLockShared", 0, (void*)(uptr)&ReleaseSRWLockShared, nullptr},
    {"TryAcquireSRWLockExclusive", 0, (void*)(uptr)&TryAcquireSRWLockExclusive, nullptr},
    {"SleepConditionVariableSRW", 0, (void*)(uptr)&SleepConditionVariableSRW, nullptr},
    {"SleepConditionVariableCS", 0, (void*)(uptr)&SleepConditionVariableCS, nullptr},
    {"EnterCriticalSection", 0, (void*)(uptr)&EnterCriticalSection, nullptr},
    {"TryEnterCriticalSection", 0, (void*)(uptr)&TryEnterCriticalSection, nullptr},
    {"LeaveCriticalSection", 0, (void*)(uptr)&LeaveCriticalSection, nullptr},
    {"DeleteCriticalSection", 0, (void*)(uptr)&DeleteCriticalSection, nullptr},
    {"SwitchToThread", 0, (void*)(uptr)&SwitchToThread, nullptr},
    {"SetThreadPriority", 0, (void*)(uptr)&SetThreadPriority, nullptr},
    {"SetThreadPriorityBoost", 0, (void*)(uptr)&SetThreadPriorityBoost, nullptr},
    {"GetThreadPriorityBoost", 0, (void*)(uptr)&GetThreadPriorityBoost, nullptr},
    {"TlsAlloc", 0, (void*)(uptr)&TlsAlloc, nullptr},
    {"TlsFree", 0, (void*)(uptr)&TlsFree, nullptr},
    {"TlsGetValue", 0, (void*)(uptr)&TlsGetValue, nullptr},
    {"TlsSetValue", 0, (void*)(uptr)&TlsSetValue, nullptr},
    {"GetThreadPriority", 0, (void*)(uptr)&GetThreadPriority, nullptr},
    {"ResumeThread", 0, (void*)(uptr)&ResumeThread, nullptr},
    {"CreateWaitableTimerA", 0, (void*)(uptr)&CreateWaitableTimerA, nullptr},
    {"CreateWaitableTimerW", 0, (void*)(uptr)&CreateWaitableTimerW, nullptr},
    {"CreateWaitableTimerExA", 0, (void*)(uptr)&CreateWaitableTimerExA, nullptr},
    {"CreateWaitableTimerExW", 0, (void*)(uptr)&CreateWaitableTimerExW, nullptr},
    {"OpenWaitableTimerA", 0, (void*)(uptr)&OpenWaitableTimerA, nullptr},
    {"OpenWaitableTimerW", 0, (void*)(uptr)&OpenWaitableTimerW, nullptr},
    {"SetWaitableTimer", 0, (void*)(uptr)&SetWaitableTimer, nullptr},
    {"SetWaitableTimerEx", 0, (void*)(uptr)&SetWaitableTimerEx, nullptr},
    {"CancelWaitableTimer", 0, (void*)(uptr)&CancelWaitableTimer, nullptr},
    {"InterlockedPushEntrySList", 0, (void*)(uptr)&InterlockedPushEntrySList, nullptr},
    {"InterlockedPopEntrySList", 0, (void*)(uptr)&InterlockedPopEntrySList, nullptr},
    {"InterlockedFlushSList", 0, (void*)(uptr)&InterlockedFlushSList, nullptr},
    {"InterlockedPushListSList", 0, (void*)(uptr)&InterlockedPushListSList, nullptr},
    {"InterlockedPushListSListEx", 0, (void*)(uptr)&InterlockedPushListSListEx, nullptr},
    {"QueryDepthSList", 0, (void*)(uptr)&QueryDepthSList, nullptr},
    {"SuspendThread", 0, (void*)(uptr)&SuspendThread, nullptr},
    {"OpenThread", 0, (void*)(uptr)&OpenThread, nullptr},
    {"GetThreadContext", 0, (void*)(uptr)&GetThreadContext, nullptr},
    {"SetThreadContext", 0, (void*)(uptr)&SetThreadContext, nullptr},
};

void thread_main_started(void) {
    g_main_host_tid = (u32)syscall(SYS_gettid);
}

void thread_init(void) {
    Module* m = module_find("kernel32.dll");
    if (!m) {
        module_register_builtin("kernel32.dll", g_thread_exports,
                                (u32)ARRAY_SIZE(g_thread_exports), 0, nullptr);
        return;
    }
    u32 installed = 0;
    u32 missing = 0;
    for (u32 i = 0; i < (u32)ARRAY_SIZE(g_thread_exports); i++) {
        const ModuleExport* e = &g_thread_exports[i];
        if (module_set_export_fn(m, e->name, e->fn))
            installed++;
        else if (module_add_export(m, e->name, e->fn))
            installed++;
        else {
            missing++;
            LOG_WARN("thread: mew4g manifest has no export '%s'", e->name);
        }
    }
    installed += module_add_export(m, "TryAcquireSRWLockShared",
                                   (void*)(uptr)&TryAcquireSRWLockShared) ? 1 : 0;
    LOG_DEBUG("thread: installed %u implemented exports (%u not in manifest)", installed,
             missing);
}
