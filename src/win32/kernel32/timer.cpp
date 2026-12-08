#include "win32/kernel32/internal.h"

extern "C" {

void join_pool_guest(GuestThread* thread) {
    u32 stack = thread->teb->stack_limit;
    TEB* teb = thread->teb;
    if (guest_thread_join(thread)) {
#ifndef MEW4G_STATIC_MUSL
        arena_free(&g_arena, (void*)(uptr)stack, 0);
#else
        (void)stack;
#endif
        arena_free(&g_arena, teb, 0);
    }
}

struct TimerQueueTimer {
    TimerQueueTimer* next;
    u32 queue;
    u32 handle;
    GuestThread thread;
    mew4g_mutex_t mutex;
    mew4g_cond_t cond;
    u32 due_ms;
    u32 period_ms;
    bool cancelled;
    bool in_callback;
    bool exited;
    bool async_delete;
    u32 completion_event;
    void* callback;
    void* param;
};

mew4g_mutex_t g_timer_queue_lock = MEW4G_MUTEX_INITIALIZER;
static TimerQueueTimer* g_timer_queue_timers;
struct TimerQueueObj_ { u32 magic; u32 handle; bool deleting; TimerQueueObj_* next; };
static TimerQueueObj_* g_timer_queues;
constexpr u32 kTimerQueueMagic = 0x54514f42;
static TimerQueueObj_* timer_queue_find(u32 queue) {
    for (TimerQueueObj_* q = g_timer_queues; q; q = q->next)
        if (q->handle == queue) return q;
    return nullptr;
}

void add_ms(struct timespec* ts, u32 ms) {
    ts->tv_sec += (time_t)(ms / 1000u);
    ts->tv_nsec += (long)(ms % 1000u) * 1000000L;
    if (ts->tv_nsec >= 1000000000L) {
        ts->tv_nsec -= 1000000000L;
        ts->tv_sec += 1;
    }
}

static void timer_queue_finished_hook(GuestThread* gt) {
    TimerQueueTimer* t =
        (TimerQueueTimer*)((u8*)gt - offsetof(TimerQueueTimer, thread));
    mew4g_cond_destroy(&t->cond);
    mew4g_mutex_destroy(&t->mutex);
    free(t);
}

static void* timer_queue_thread(void* arg) {
    TimerQueueTimer* t = (TimerQueueTimer*)arg;
    struct timespec deadline;
    clock_gettime(CLOCK_REALTIME, &deadline);
    add_ms(&deadline, t->due_ms);

    mew4g_mutex_lock(&t->mutex);
    for (;;) {
        if (t->cancelled)
            break;
        int rc = mew4g_cond_timedwait(&t->cond, &t->mutex, &deadline);
        if (t->cancelled)
            break;
        if (rc == 0) {
            clock_gettime(CLOCK_REALTIME, &deadline);
            add_ms(&deadline, t->due_ms);
            continue;
        }
        void* cb = t->callback;
        void* param = t->param;
        t->in_callback = true;
        mew4g_mutex_unlock(&t->mutex);
        if (cb) {
            GuestCallFp fp;
            ((void(MEW4GAPI*)(void*, u32))cb)(param, 1);
        }
        mew4g_mutex_lock(&t->mutex);
        t->in_callback = false;
        if (t->cancelled || t->period_ms == 0)
            break;
        add_ms(&deadline, t->period_ms);
    }
    t->exited = true;
    bool self_free = t->async_delete;
    u32 ev = t->completion_event;
    mew4g_mutex_unlock(&t->mutex);
    if (ev && ev != 0xffffffffu)
        SetEvent(ev);
    if (self_free) {
        guest_thread_detach(&t->thread);
        // Free t from guest_thread's finished hook after run_entry is done
        // dereferencing t->thread.
        t->thread.finished = timer_queue_finished_hook;
    }
    return nullptr;
}

BOOL MEW4GAPI CreateTimerQueueTimer(u32* new_timer, u32 queue, void* callback, void* param,
                                  u32 due_time, u32 period, u32 flags) {
    (void)flags;
    if (!new_timer || !callback) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    mew4g_mutex_lock(&g_timer_queue_lock);
    TimerQueueObj_* q = queue ? timer_queue_find(queue) : nullptr;
    if (queue && (!q || q->deleting)) {
        mew4g_mutex_unlock(&g_timer_queue_lock);
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    TimerQueueTimer* t = (TimerQueueTimer*)calloc(1, sizeof(TimerQueueTimer));
    if (!t) {
        mew4g_mutex_unlock(&g_timer_queue_lock);
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return FALSE_;
    }
    t->queue = queue;
    t->due_ms = due_time;
    t->period_ms = period;
    t->callback = callback;
    t->param = param;
    mew4g_mutex_init(&t->mutex, 0);
    mew4g_cond_init(&t->cond);
    if (!guest_thread_create(128 * 1024, timer_queue_thread, t, &t->thread, false)) {
        mew4g_cond_destroy(&t->cond);
        mew4g_mutex_destroy(&t->mutex);
        free(t);
        mew4g_mutex_unlock(&g_timer_queue_lock);
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return FALSE_;
    }
    t->handle = handle_alloc(HANDLE_OTHER, t);
    if (!t->handle) {
        mew4g_mutex_lock(&t->mutex);
        t->cancelled = true;
        mew4g_cond_signal(&t->cond);
        mew4g_mutex_unlock(&t->mutex);
        join_pool_guest(&t->thread);
        mew4g_cond_destroy(&t->cond);
        mew4g_mutex_destroy(&t->mutex);
        free(t);
        mew4g_mutex_unlock(&g_timer_queue_lock);
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return FALSE_;
    }
    t->next = g_timer_queue_timers;
    g_timer_queue_timers = t;
    mew4g_mutex_unlock(&g_timer_queue_lock);
    *new_timer = t->handle;
    return TRUE_;
}

BOOL MEW4GAPI DeleteTimerQueueTimer(u32 queue, u32 timer, u32 event_handle) {
    mew4g_mutex_lock(&g_timer_queue_lock);
    TimerQueueTimer** link = &g_timer_queue_timers;
    while (*link && ((*link)->handle != timer || (*link)->queue != queue)) link = &(*link)->next;
    TimerQueueTimer* t = *link;
    if (!t) {
        mew4g_mutex_unlock(&g_timer_queue_lock);
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    *link = t->next;
    mew4g_mutex_unlock(&g_timer_queue_lock);
    void* ptr = nullptr;
    HandleType type = HANDLE_NONE;
    handle_close(timer, &ptr, &type);

    mew4g_mutex_lock(&t->mutex);
    t->cancelled = true;
    bool self = t->thread.id != 0 && guest_thread_current_id() == t->thread.id;
    bool running = t->in_callback;
    bool want_async = self || event_handle == 0 ||
                      (event_handle != 0xffffffffu && running);
    if (!t->exited && want_async) {
        t->async_delete = true;
        t->completion_event = (event_handle && event_handle != 0xffffffffu) ? event_handle : 0;
        mew4g_cond_signal(&t->cond);
        mew4g_mutex_unlock(&t->mutex);
        if (running || self) {
            teb_set_last_error(ERROR_IO_PENDING);
            return FALSE_;
        }
        return TRUE_;
    }
    mew4g_cond_signal(&t->cond);
    mew4g_mutex_unlock(&t->mutex);
    join_pool_guest(&t->thread);
    mew4g_cond_destroy(&t->cond);
    mew4g_mutex_destroy(&t->mutex);
    free(t);
    if (event_handle && event_handle != 0xffffffffu)
        SetEvent(event_handle);
    return TRUE_;
}

// ---------------------------------------------------------------------------
// Registered waits (RegisterWaitForSingleObject / UnregisterWait / Ex)
// ---------------------------------------------------------------------------

struct RegisteredWait {
    RegisteredWait* next;
    u32 handle;
    u32 object;
    u32 cancel_event;
    u32 timeout_ms;
    u32 flags;
    GuestThread thread;
    mew4g_mutex_t mutex;
    bool cancelled;
    bool in_callback;
    bool exited;
    bool async_delete;
    u32 completion_event;
    void* callback;
    void* context;
};

static mew4g_mutex_t g_registered_wait_lock = MEW4G_MUTEX_INITIALIZER;
static RegisteredWait* g_registered_waits;

static void registered_wait_finished_hook(GuestThread* gt) {
    RegisteredWait* w =
        (RegisteredWait*)((u8*)gt - offsetof(RegisteredWait, thread));
    mew4g_mutex_destroy(&w->mutex);
    free(w);
}

static void* registered_wait_thread(void* arg) {
    RegisteredWait* w = (RegisteredWait*)arg;
    constexpr u32 kWtExecuteOnlyOnce = 0x00000008u;
    u32 handles[2] = {w->cancel_event, w->object};

    mew4g_mutex_lock(&w->mutex);
    for (;;) {
        if (w->cancelled)
            break;
        u32 timeout = w->timeout_ms;
        mew4g_mutex_unlock(&w->mutex);

        u32 rc = WaitForMultipleObjectsEx(2, handles, FALSE_, timeout, FALSE_);

        mew4g_mutex_lock(&w->mutex);
        if (w->cancelled || rc == WAIT_OBJECT_0 || rc == WAIT_FAILED)
            break;
        u32 timed_out = (rc == WAIT_TIMEOUT) ? 1u : 0u;
        void* cb = w->callback;
        void* ctx = w->context;
        w->in_callback = true;
        mew4g_mutex_unlock(&w->mutex);

        if (cb) {
            GuestCallFp fp;
            ((void(MEW4GAPI*)(void*, u32))cb)(ctx, timed_out);
        }

        mew4g_mutex_lock(&w->mutex);
        w->in_callback = false;
        if (w->cancelled || (w->flags & kWtExecuteOnlyOnce))
            break;
    }
    w->exited = true;
    bool self_free = w->async_delete;
    u32 ev = w->completion_event;
    u32 cancel_ev = w->cancel_event;
    mew4g_mutex_unlock(&w->mutex);
    if (ev && ev != 0xffffffffu)
        SetEvent(ev);
    if (self_free) {
        CloseHandle(cancel_ev);
        guest_thread_detach(&w->thread);
        w->thread.finished = registered_wait_finished_hook;
    }
    return nullptr;
}

BOOL MEW4GAPI RegisterWaitForSingleObject(u32* new_wait_object, u32 object, void* callback,
                                          void* context, u32 milliseconds, u32 flags) {
    if (!new_wait_object || !object || !callback) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    u32 cancel_ev = CreateEventExA(nullptr, nullptr, 1 /* CREATE_EVENT_MANUAL_RESET */, 0);
    if (!cancel_ev) {
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return FALSE_;
    }
    RegisteredWait* w = (RegisteredWait*)calloc(1, sizeof(RegisteredWait));
    if (!w) {
        CloseHandle(cancel_ev);
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return FALSE_;
    }
    w->object = object;
    w->cancel_event = cancel_ev;
    w->timeout_ms = milliseconds;
    w->flags = flags;
    w->callback = callback;
    w->context = context;
    mew4g_mutex_init(&w->mutex, 0);

    mew4g_mutex_lock(&g_registered_wait_lock);
    w->handle = handle_alloc(HANDLE_OTHER, w);
    if (!w->handle ||
        !guest_thread_create(128 * 1024, registered_wait_thread, w, &w->thread, false)) {
        if (w->handle)
            handle_close(w->handle, nullptr, nullptr);
        mew4g_mutex_unlock(&g_registered_wait_lock);
        mew4g_mutex_destroy(&w->mutex);
        CloseHandle(cancel_ev);
        free(w);
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return FALSE_;
    }
    w->next = g_registered_waits;
    g_registered_waits = w;
    mew4g_mutex_unlock(&g_registered_wait_lock);
    *new_wait_object = w->handle;
    return TRUE_;
}

BOOL MEW4GAPI UnregisterWaitEx(u32 wait_handle, u32 completion_event) {
    mew4g_mutex_lock(&g_registered_wait_lock);
    RegisteredWait** link = &g_registered_waits;
    while (*link && (*link)->handle != wait_handle)
        link = &(*link)->next;
    RegisteredWait* w = *link;
    if (!w) {
        mew4g_mutex_unlock(&g_registered_wait_lock);
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    *link = w->next;
    mew4g_mutex_unlock(&g_registered_wait_lock);

    void* ptr = nullptr;
    HandleType type = HANDLE_NONE;
    handle_close(wait_handle, &ptr, &type);

    mew4g_mutex_lock(&w->mutex);
    w->cancelled = true;
    SetEvent(w->cancel_event);
    bool self = w->thread.id != 0 && guest_thread_current_id() == w->thread.id;
    bool running = w->in_callback;
    bool want_async = self || completion_event == 0 ||
                      (completion_event != 0xffffffffu && running);
    if (!w->exited && want_async) {
        w->async_delete = true;
        w->completion_event =
            (completion_event && completion_event != 0xffffffffu) ? completion_event : 0;
        mew4g_mutex_unlock(&w->mutex);
        if (running || self) {
            teb_set_last_error(ERROR_IO_PENDING);
            return FALSE_;
        }
        return TRUE_;
    }
    u32 cancel_ev = w->cancel_event;
    mew4g_mutex_unlock(&w->mutex);

    join_pool_guest(&w->thread);
    CloseHandle(cancel_ev);
    mew4g_mutex_destroy(&w->mutex);
    free(w);
    if (completion_event && completion_event != 0xffffffffu)
        SetEvent(completion_event);
    return TRUE_;
}

BOOL MEW4GAPI UnregisterWait(u32 wait_handle) {
    return UnregisterWaitEx(wait_handle, 0);
}

// ---------------------------------------------------------------------------
// Timer queues and signal-and-wait
// ---------------------------------------------------------------------------

u32 MEW4GAPI CreateTimerQueue(void) {
    TimerQueueObj_* q = (TimerQueueObj_*)calloc(1, sizeof(TimerQueueObj_));
    if (!q) {
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return 0;
    }
    q->magic = kTimerQueueMagic;
    u32 queue = handle_alloc(HANDLE_OTHER, q);
    if (!queue) {
        free(q);
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return 0;
    }
    q->handle = queue;
    mew4g_mutex_lock(&g_timer_queue_lock);
    q->next = g_timer_queues;
    g_timer_queues = q;
    mew4g_mutex_unlock(&g_timer_queue_lock);
    return queue;
}

u32 MEW4GAPI SignalObjectAndWait(u32 signal, u32 wait_on, u32 ms, BOOL alertable) {
    HandleType type = HANDLE_NONE;
    if (!handle_get_any(signal, &type)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return (BOOL)WAIT_FAILED;
    }
    bool signaled = false;
    switch (type) {
    case HANDLE_EVENT: signaled = SetEvent(signal) != 0; break;
    case HANDLE_MUTEX: signaled = ReleaseMutex(signal) != 0; break;
    case HANDLE_SEMAPHORE: signaled = ReleaseSemaphore(signal, 1, nullptr) != 0; break;
    default:
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return (BOOL)WAIT_FAILED;
    }
    if (!signaled)
        return (BOOL)WAIT_FAILED;
    return WaitForSingleObjectEx(wait_on, ms, alertable);
}

// ── Resource enumeration ────────────────────────────────────────────────
// The PE resource tree is walked directly so FindResource and the EnumResource*
// entry points see the same namespace.

static bool res_key_a(u32 param, u32* id, char* name, usize cap) {
    name[0] = 0;
    if (param <= 0xffffu) {
        *id = param;
        return true;
    }
    const char* s = (const char*)(uptr)param;
    if (!is_guest_range(s, 1))
        return false;
    usize n = 0;
    while (n + 1 < cap && s[n]) {
        name[n] = s[n];
        n++;
    }
    name[n] = 0;
    *id = 0;
    return true;
}

static bool res_key_w(u32 param, u32* id, char* name, usize cap) {
    name[0] = 0;
    if (param <= 0xffffu) {
        *id = param;
        return true;
    }
    const u16* s = (const u16*)(uptr)param;
    if (!is_guest_range(s, 2))
        return false;
    if (utf16_to_utf8(s, -1, name, (i32)cap) < 0)
        return false;
    *id = 0;
    return true;
}

static void res_name_to_a(const u16* name, u32 id, char* out, usize cap) {
    out[0] = 0;
    if (name && name[0])
        utf16_to_utf8(name, -1, out, (i32)cap);
    else
        snprintf(out, cap, "#%u", id);
}

BOOL MEW4GAPI EnumResourceTypesA(u32 module, u32 proc, i32 lparam) {
    Module* m = module ? module_find_by_base(module) : module_main();
    u32 root = 0;
    if (!m || !proc || !resource_root_dir(m, &root))
        return FALSE_;
    typedef BOOL(MEW4GAPI* Cb)(u32, const char*, i32);
    Cb cb = (Cb)(uptr)proc;
    for (u32 i = 0;; i++) {
        u32 id = 0, child = 0;
        u16 wname[256] = {};
        bool is_dir = false;
        if (!resource_enum_entry(m, root, i, &id, (char*)wname, ARRAY_SIZE(wname), &child,
                                 &is_dir))
            break;
        char name_a[512];
        res_name_to_a(wname, id, name_a, sizeof(name_a));
        const char* param = id <= 0xffffu ? (const char*)(uptr)id : name_a;
        if (!cb(module, param, lparam))
            return FALSE_;
    }
    return TRUE_;
}

BOOL MEW4GAPI EnumResourceTypesW(u32 module, u32 proc, i32 lparam) {
    Module* m = module ? module_find_by_base(module) : module_main();
    u32 root = 0;
    if (!m || !proc || !resource_root_dir(m, &root))
        return FALSE_;
    typedef BOOL(MEW4GAPI* Cb)(u32, const u16*, i32);
    Cb cb = (Cb)(uptr)proc;
    for (u32 i = 0;; i++) {
        u32 id = 0, child = 0;
        u16 wname[256] = {};
        bool is_dir = false;
        if (!resource_enum_entry(m, root, i, &id, (char*)wname, ARRAY_SIZE(wname), &child,
                                 &is_dir))
            break;
        const u16* param = id <= 0xffffu ? (const u16*)(uptr)id : wname;
        if (!cb(module, param, lparam))
            return FALSE_;
    }
    return TRUE_;
}

BOOL MEW4GAPI EnumResourceNamesA(u32 module, u32 type, u32 proc, i32 lparam) {
    Module* m = module ? module_find_by_base(module) : module_main();
    if (!m || !proc)
        return FALSE_;
    typedef BOOL(MEW4GAPI* Cb)(u32, const char*, const char*, i32);
    Cb cb = (Cb)(uptr)proc;
    u32 root = 0;
    if (!resource_root_dir(m, &root))
        return FALSE_;
    u32 type_id = 0, type_dir = 0;
    char type_a[256];
    if (!res_key_a(type, &type_id, type_a, sizeof(type_a)))
        return FALSE_;
    if (!resource_find_dir(m, root, type_id, type_id ? nullptr : type_a, &type_dir)) {
        teb_set_last_error(1813); // ERROR_RESOURCE_TYPE_NOT_FOUND
        return FALSE_;
    }
    for (u32 i = 0;; i++) {
        u32 id = 0, child = 0;
        char name_a[512];
        u16 name_w[256] = {};
        bool is_dir = false;
        if (!resource_enum_entry(m, type_dir, i, &id, (char*)name_w, ARRAY_SIZE(name_w), &child,
                                 &is_dir))
            break;
        res_name_to_a(name_w, id, name_a, sizeof(name_a));
        const char* name_param = id <= 0xffffu ? (const char*)(uptr)id : name_a;
        if (!cb(module, type <= 0xffffu ? (const char*)(uptr)type : type_a, name_param, lparam))
            return FALSE_;
    }
    return TRUE_;
}

BOOL MEW4GAPI EnumResourceNamesW(u32 module, const u16* type, u32 proc, i32 lparam) {
    Module* m = module ? module_find_by_base(module) : module_main();
    if (!m || !proc)
        return FALSE_;
    typedef BOOL(MEW4GAPI* Cb)(u32, const u16*, const u16*, i32);
    Cb cb = (Cb)(uptr)proc;
    u32 root = 0;
    if (!resource_root_dir(m, &root))
        return FALSE_;
    u32 type_id = 0, type_dir = 0;
    char type_a[256];
    if (!res_key_w((u32)(uptr)type, &type_id, type_a, sizeof(type_a)))
        return FALSE_;
    if (!resource_find_dir(m, root, type_id, type_id ? nullptr : type_a, &type_dir)) {
        teb_set_last_error(1813);
        return FALSE_;
    }
    for (u32 i = 0;; i++) {
        u32 id = 0, child = 0;
        u16 name_w[256] = {};
        bool is_dir = false;
        if (!resource_enum_entry(m, type_dir, i, &id, (char*)name_w, ARRAY_SIZE(name_w), &child,
                                 &is_dir))
            break;
        const u16* name_param = id <= 0xffffu ? (const u16*)(uptr)id : name_w;
        if (!cb(module, type, name_param, lparam))
            return FALSE_;
    }
    return TRUE_;
}

BOOL MEW4GAPI EnumResourceLanguagesA(u32 module, const char* type, const char* name, u32 proc,
                                     i32 lparam) {
    Module* m = module ? module_find_by_base(module) : module_main();
    if (!m || !proc)
        return FALSE_;
    typedef BOOL(MEW4GAPI* Cb)(u32, const char*, const char*, u16, i32);
    Cb cb = (Cb)(uptr)proc;
    u32 root = 0, type_id = 0, type_dir = 0, name_id = 0, lang_dir = 0;
    char type_a[256], name_a[512];
    if (!resource_root_dir(m, &root) || !res_key_a((u32)(uptr)type, &type_id, type_a, sizeof(type_a)) ||
        !res_key_a((u32)(uptr)name, &name_id, name_a, sizeof(name_a)))
        return FALSE_;
    if (!resource_find_dir(m, root, type_id, type_id ? nullptr : type_a, &type_dir) ||
        !resource_find_dir(m, type_dir, name_id, name_id ? nullptr : name_a, &lang_dir))
        return FALSE_;
    for (u32 i = 0;; i++) {
        u32 lang = 0, child = 0;
        bool is_dir = false;
        if (!resource_enum_entry(m, lang_dir, i, &lang, (char*)nullptr, 0, &child, &is_dir))
            break;
        if (!cb(module, type, name, (u16)lang, lparam))
            return FALSE_;
    }
    return TRUE_;
}

BOOL MEW4GAPI EnumResourceLanguagesExA(u32 module, const char* type, const char* name, u32 proc,
                                       i32 lparam, u32 flags, u32 lang_filter) {
    (void)flags;
    (void)lang_filter;
    return EnumResourceLanguagesA(module, type, name, proc, lparam);
}

BOOL MEW4GAPI EnumResourceLanguagesExW(u32 module, const u16* type, const u16* name, u32 proc,
                                       i32 lparam, u32 flags, u32 lang_filter) {
    (void)flags;
    (void)lang_filter;
    return EnumResourceLanguagesW(module, type, name, proc, lparam);
}

BOOL MEW4GAPI EnumResourceTypesExA(u32 module, u32 proc, i32 lparam, u32 flags, u32 lang_filter) {
    (void)flags;
    (void)lang_filter;
    return EnumResourceTypesA(module, proc, lparam);
}

BOOL MEW4GAPI EnumResourceTypesExW(u32 module, u32 proc, i32 lparam, u32 flags, u32 lang_filter) {
    (void)flags;
    (void)lang_filter;
    return EnumResourceTypesW(module, proc, lparam);
}

BOOL MEW4GAPI EnumResourceNamesExA(u32 module, const char* type, u32 proc, i32 lparam,
                                   u32 flags, u32 lang_filter) {
    (void)flags;
    (void)lang_filter;
    return EnumResourceNamesA(module, (u32)(uptr)type, proc, lparam);
}

BOOL MEW4GAPI EnumResourceNamesExW(u32 module, const u16* type, u32 proc, i32 lparam,
                                   u32 flags, u32 lang_filter) {
    (void)flags;
    (void)lang_filter;
    return EnumResourceNamesW(module, type, proc, lparam);
}

// ── Remaining kernel32 entry points ─────────────────────────────────────

void MEW4GAPI RtlCopyMemory(void* dst, const void* src, SIZE_T len) {
    if (dst && src && len)
        memcpy(dst, src, len);
}

void MEW4GAPI RtlZeroMemory(void* dst, SIZE_T len) {
    if (dst && len)
        memset(dst, 0, len);
}

static u32 g_console_screen_buffer_serial = 100;

u32 MEW4GAPI CreateConsoleScreenBuffer(u32 access, u32 share, const void* sa, u32 flags,
                                       void* reserved) {
    (void)access;
    (void)share;
    (void)sa;
    (void)flags;
    (void)reserved;
    // Console screen buffers have no drawable backing; a distinct pseudo-handle
    // keeps GetStdHandle/SetConsoleActiveScreenBuffer consistent.
    return ++g_console_screen_buffer_serial;
}

BOOL MEW4GAPI SetConsoleActiveScreenBuffer(u32 buffer) {
    (void)buffer;
    return TRUE_;
}

BOOL MEW4GAPI ReadFileScatter(u32 file, const u64* segments, u32 bytes, u32* reserved,
                              void* overlapped) {
    Overlapped32* ov = (Overlapped32*)overlapped;
    FileObject* f = file_from_handle(file);
    if (!f || !segments || !ov || reserved || !bytes) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    u64 offset = ((u64)ov->offset_high << 32) | ov->offset;
    u32 got = 0;
    bool ok = true;
    while (got < bytes) {
        u32 page = got / kPageSize;
        u32 chunk = bytes - got < kPageSize ? bytes - got : kPageSize;
        u64 raw_segment;
        memcpy(&raw_segment, (const u8*)segments + (usize)page * sizeof(u64), sizeof(raw_segment));
        void* dest = (void*)(uptr)(u32)raw_segment;
        if (!dest) { ok = false; break; }
        ssize_t n = pread(f->fd, dest, chunk, (off_t)(offset + got));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { ok = false; break; }
        got += (u32)n;
        if ((u32)n != chunk) { ok = false; break; }
    }
    ov->internal = ok ? 0 : 0xc0000011u;
    ov->internal_high = got;
    iocp_complete(file, ov, got, ok ? 0 : 38 /* ERROR_HANDLE_EOF */);
    if (u32 ev = ov->event & ~1u)
        SetEvent(ev);
    if (!ok) teb_set_last_error(38 /* ERROR_HANDLE_EOF */);
    return ok ? TRUE_ : FALSE_;
}

BOOL MEW4GAPI WriteFileEx(u32 file, const void* buf, u32 size, void* overlapped,
                          void* completion) {
    Overlapped32* ov = (Overlapped32*)overlapped;
    FileObject* f = file_from_handle(file);
    if (!f || !ov || !completion || (!buf && size)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    if (f->is_pipe) {
        if (!f->overlapped || !pending_pipe_submit(file, f->fd, ov, (void*)buf, size, true, (u32)(uptr)completion)) {
            teb_set_last_error(ERROR_INVALID_PARAMETER); return FALSE_;
        }
        return TRUE_;
    }
    u64 off = ((u64)ov->offset_high << 32) | ov->offset;
    usize done = 0;
    bool ok = true;
    while (done < size) {
        ssize_t n = pwrite(f->fd, (const u8*)buf + done, size - done, (off_t)(off + done));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { ok = false; break; }
        done += (usize)n;
    }
    ov->internal = ok ? 0 : 0xc0000001u;
    ov->internal_high = (u32)done;
    if (!apc_push((u32)(uptr)completion, ok ? 0 : ERROR_ACCESS_DENIED,
                  (u32)done, (u32)(uptr)ov)) {
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return FALSE_;
    }
    return TRUE_;
}

u32 MEW4GAPI OpenFileById(u32 volume, void* file_id, u32 access, u32 share,
                          void* sa, u32 flags) {
    (void)volume;
    (void)file_id;
    (void)access;
    (void)share;
    (void)sa;
    (void)flags;
    teb_set_last_error(ERROR_CALL_NOT_IMPLEMENTED);
    return 0xffffffffu; // INVALID_HANDLE_VALUE
}

// Deprecated CRT file aliases exported by kernel32.
i32 MEW4GAPI _lcreat(const char* path, i32 attr) {
    (void)attr;
    u32 h = CreateFileA(path, 0x40000000u /*GENERIC_WRITE*/, 0, nullptr, 2 /*CREATE_ALWAYS*/,
                        0x80 /*NORMAL*/, 0);
    return h == 0xffffffffu ? -1 : (i32)h;
}

i32 MEW4GAPI _lopen(const char* path, i32 mode) {
    u32 rw = (u32)mode & 3u;
    u32 access = rw == 0 ? 0x80000000u : rw == 1 ? 0x40000000u : 0xc0000000u;
    u32 h = CreateFileA(path, access, 1 /*FILE_SHARE_READ*/, nullptr, 3 /*OPEN_EXISTING*/,
                        0x80, 0);
    return h == 0xffffffffu ? -1 : (i32)h;
}

i32 MEW4GAPI _lclose(i32 file) {
    return CloseHandle((u32)file) ? 0 : -1;
}

i32 MEW4GAPI _llseek(i32 file, i32 offset, i32 origin) {
    return (i32)SetFilePointer((u32)file, offset, nullptr, (u32)origin);
}

i32 MEW4GAPI _lread(i32 file, void* buf, u32 count) {
    u32 read = 0;
    return ReadFile((u32)file, buf, count, &read, nullptr) ? (i32)read : -1;
}

i32 MEW4GAPI _lwrite(i32 file, const void* buf, u32 count) {
    u32 written = 0;
    return WriteFile((u32)file, buf, count, &written, nullptr) ? (i32)written : -1;
}

BOOL MEW4GAPI CreateSymbolicLinkA(const char* link, const char* target, u32 flags) {
    if (!link || !target) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    u16 link_w[1024], target_w[1024];
    if (utf8_to_utf16(link, -1, link_w, ARRAY_SIZE(link_w)) < 0 ||
        utf8_to_utf16(target, -1, target_w, ARRAY_SIZE(target_w)) < 0) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    return CreateSymbolicLinkW(link_w, target_w, flags);
}

BOOL MEW4GAPI SetVolumeLabelA(const char* root, const char* label) {
    (void)root;
    (void)label;
    return TRUE_;
}

BOOL MEW4GAPI SetVolumeLabelW(const u16* root, const u16* label) {
    (void)root;
    (void)label;
    return TRUE_;
}

u32 MEW4GAPI QueryDosDeviceA(const char* name, char* target, u32 size) {
    if (!name || !target || !size) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    if ((name[0] == 'C' || name[0] == 'c') && name[1] == ':' && !name[2]) {
        const char* device = "\\Device\\HarddiskVolume1";
        usize len = strlen(device);
        if (len + 2 > size) {
            teb_set_last_error(ERROR_INSUFFICIENT_BUFFER);
            return 0;
        }
        memcpy(target, device, len + 1);
        target[len + 1] = 0;
        return (u32)(len + 2);
    }
    teb_set_last_error(ERROR_FILE_NOT_FOUND);
    return 0;
}

u32 MEW4GAPI QueryDosDeviceW(const u16* name, u16* target, u32 size) {
    char name_a[64];
    char target_a[256];
    if (!name || !target || !size) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    if (utf16_to_utf8(name, -1, name_a, sizeof(name_a)) < 0)
        return 0;
    u32 n = QueryDosDeviceA(name_a, target_a, sizeof(target_a));
    if (!n)
        return 0;
    i32 need = utf8_to_utf16(target_a, -1, nullptr, 0);
    if (need < 0 || (u32)need + 2 > size) {
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return 0;
    }
    utf8_to_utf16(target_a, -1, target, (i32)size);
    target[need] = 0;
    target[need + 1] = 0;
    return (u32)need + 2;
}

void* MEW4GAPI VirtualAllocEx(u32 process, void* addr, SIZE_T size, u32 type, u32 protect) {
    if (!handle_is_current_process(process)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return nullptr;
    }
    return VirtualAlloc(addr, size, type, protect);
}

BOOL MEW4GAPI VirtualFreeEx(u32 process, void* addr, SIZE_T size, u32 type) {
    if (!handle_is_current_process(process)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    return VirtualFree(addr, size, type);
}

u32 MEW4GAPI GetProcessHeaps(u32 count, u32* heaps) {
    if (count && !heaps) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    mew4g_mutex_lock(&g_private_heaps_lock);
    u32 total = 1;
    if (count)
        heaps[0] = g_default_heap;
    for (PrivateHeap* h = g_private_heaps; h; h = h->next) {
        if (total < count)
            heaps[total] = h->handle;
        ++total;
    }
    mew4g_mutex_unlock(&g_private_heaps_lock);
    return total;
}

BOOL MEW4GAPI EnumSystemCodePagesA(u32 proc, u32 flags) {
    (void)flags;
    if (!proc)
        return FALSE_;
    typedef BOOL(MEW4GAPI* Cb)(const char*);
    Cb cb = (Cb)(uptr)proc;
    GuestCallFp fp;
    if (!cb("1252"))
        return TRUE_;
    cb("65001");
    return TRUE_;
}

BOOL MEW4GAPI EnumSystemCodePagesW(u32 proc, u32 flags) {
    (void)flags;
    if (!proc)
        return FALSE_;
    typedef BOOL(MEW4GAPI* Cb)(const u16*);
    Cb cb = (Cb)(uptr)proc;
    GuestCallFp fp;
    u16 page[16];
    utf8_to_utf16("1252", -1, page, ARRAY_SIZE(page));
    if (!cb(page))
        return TRUE_;
    utf8_to_utf16("65001", -1, page, ARRAY_SIZE(page));
    cb(page);
    return TRUE_;
}

static i32 format_number_text(const char* value, char* out, i32 cap, bool currency) {
    if (!value || cap < 0 || (cap > 0 && !out)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    // Echo the numeric text, adding a currency symbol in front when asked.
    i32 need = (i32)strlen(value) + (currency ? 2 : 1);
    if (cap == 0)
        return need;
    if (cap < need) {
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return 0;
    }
    if (currency)
        snprintf(out, (usize)cap, "$%s", value);
    else
        snprintf(out, (usize)cap, "%s", value);
    return need;
}

i32 MEW4GAPI GetNumberFormatA(u32 locale, u32 flags, const char* value, const void* fmt,
                              char* out, i32 cap) {
    (void)locale;
    (void)flags;
    (void)fmt;
    return format_number_text(value, out, cap, false);
}

i32 MEW4GAPI GetNumberFormatW(u32 locale, u32 flags, const u16* value, const void* fmt,
                              u16* out, i32 cap) {
    if (!value || cap < 0 || (cap > 0 && !out)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    char value_a[256], out_a[512];
    if (utf16_to_utf8(value, -1, value_a, sizeof(value_a)) < 0)
        return 0;
    i32 n = GetNumberFormatA(locale, flags, value_a, fmt, out_a, sizeof(out_a));
    if (n <= 0)
        return 0;
    i32 need = utf8_to_utf16(out_a, -1, nullptr, 0) + 1;
    if (cap == 0)
        return need;
    if (cap < need) {
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return 0;
    }
    utf8_to_utf16(out_a, -1, out, cap);
    return need;
}

i32 MEW4GAPI GetCurrencyFormatA(u32 locale, u32 flags, const char* value, const void* fmt,
                                char* out, i32 cap) {
    (void)locale;
    (void)flags;
    (void)fmt;
    return format_number_text(value, out, cap, true);
}

i32 MEW4GAPI GetCurrencyFormatW(u32 locale, u32 flags, const u16* value, const void* fmt,
                                u16* out, i32 cap) {
    if (!value || cap < 0 || (cap > 0 && !out)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    char value_a[256], out_a[512];
    if (utf16_to_utf8(value, -1, value_a, sizeof(value_a)) < 0)
        return 0;
    i32 n = GetCurrencyFormatA(locale, flags, value_a, fmt, out_a, sizeof(out_a));
    if (n <= 0)
        return 0;
    i32 need = utf8_to_utf16(out_a, -1, nullptr, 0) + 1;
    if (cap == 0)
        return need;
    if (cap < need) {
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return 0;
    }
    utf8_to_utf16(out_a, -1, out, cap);
    return need;
}

extern "C" void MEW4GAPI GetLocalTime(SYSTEMTIME* out);
extern "C" u32 MEW4GAPI CreateThread(void* sa, SIZE_T stack, LPTHREAD_START_ROUTINE fn,
                                     void* param, u32 flags, u32* id);
extern "C" void MEW4GAPI RaiseException(u32 code, u32 flags, u32 nargs, const u32* args);
extern "C" void MEW4GAPI DebugBreak(void);

static void calendar_text(char* out, usize cap) {
    SYSTEMTIME st = {};
    GetLocalTime(&st);
    snprintf(out, cap, "%s, %s %u, %u", k_days[st.wDayOfWeek % 7],
             k_months[(st.wMonth ? st.wMonth - 1 : 0) % 12], st.wDay, st.wYear);
}

BOOL MEW4GAPI EnumCalendarInfoA(u32 proc, u32 locale, u32 calendar, u32 type) {
    (void)locale;
    (void)calendar;
    (void)type;
    if (!proc)
        return FALSE_;
    char text[128];
    calendar_text(text, sizeof(text));
    typedef BOOL(MEW4GAPI* Cb)(const char*);
    (void)((Cb)(uptr)proc)(text);
    return TRUE_;
}

BOOL MEW4GAPI EnumCalendarInfoW(u32 proc, u32 locale, u32 calendar, u32 type) {
    (void)locale;
    (void)calendar;
    (void)type;
    if (!proc)
        return FALSE_;
    char text[128];
    u16 wide[128];
    calendar_text(text, sizeof(text));
    utf8_to_utf16(text, -1, wide, ARRAY_SIZE(wide));
    typedef BOOL(MEW4GAPI* Cb)(const u16*);
    (void)((Cb)(uptr)proc)(wide);
    return TRUE_;
}

BOOL MEW4GAPI EnumCalendarInfoExA(u32 proc, u32 locale, u32 calendar, u32 type) {
    (void)locale;
    (void)type;
    if (!proc)
        return FALSE_;
    char text[128];
    calendar_text(text, sizeof(text));
    u32 calid = (calendar == 0xffffffffu || calendar == 0) ? 1u : calendar; // CAL_GREGORIAN
    typedef BOOL(MEW4GAPI* Cb)(const char*, u32);
    GuestCallFp fp;
    (void)((Cb)(uptr)proc)(text, calid);
    return TRUE_;
}

BOOL MEW4GAPI EnumCalendarInfoExW(u32 proc, u32 locale, u32 calendar, u32 type) {
    (void)locale;
    (void)type;
    if (!proc)
        return FALSE_;
    char text[128];
    u16 wide[128];
    calendar_text(text, sizeof(text));
    utf8_to_utf16(text, -1, wide, ARRAY_SIZE(wide));
    u32 calid = (calendar == 0xffffffffu || calendar == 0) ? 1u : calendar; // CAL_GREGORIAN
    typedef BOOL(MEW4GAPI* Cb)(const u16*, u32);
    GuestCallFp fp;
    (void)((Cb)(uptr)proc)(wide, calid);
    return TRUE_;
}

static const char* geo_name_for(u32 location) {
    switch (location) {
    case 244: return "United States";
    case 124: return "Canada";
    case 250: return "France";
    case 276: return "Germany";
    case 826: return "United Kingdom";
    default: return nullptr;
    }
}

static i32 geo_info_a(u32 location, u32 type, char* out, i32 cap) {
    if (cap < 0 || (cap > 0 && !out)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    if (type == 16 || type == 1) { // GEO_NAME / GEO_OFFICIAL_NAME
        const char* name = geo_name_for(location);
        if (!name) {
            teb_set_last_error(ERROR_INVALID_PARAMETER);
            return 0;
        }
        i32 n = (i32)strlen(name) + 1;
        if (cap == 0)
            return n;
        if (cap < n) {
            teb_set_last_error(ERROR_INSUFFICIENT_BUFFER);
            return 0;
        }
        memcpy(out, name, (usize)n);
        return n;
    }
    if (type == 9) { // GEO_ISO_UN_NUMBER
        return 0;
    }
    return 0;
}

i32 MEW4GAPI GetGeoInfoA(i32 location, u32 type, char* out, i32 cap, u16 lang) {
    (void)lang;
    return geo_info_a((u32)location, type, out, cap);
}

i32 MEW4GAPI GetGeoInfoW(i32 location, u32 type, u16* out, i32 cap, u16 lang) {
    (void)lang;
    if (cap < 0 || (cap > 0 && !out)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    char text[256];
    i32 n = geo_info_a((u32)location, type, text, sizeof(text));
    if (n <= 0)
        return 0;
    i32 need = utf8_to_utf16(text, -1, nullptr, 0) + 1;
    if (cap == 0)
        return need;
    if (cap < need) {
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return 0;
    }
    utf8_to_utf16(text, -1, out, cap);
    return need;
}

static u32 g_user_geo_id = 244;

i32 MEW4GAPI GetUserGeoID(u32 geo_class) {
    (void)geo_class;
    return (i32)g_user_geo_id;
}

BOOL MEW4GAPI SetUserGeoID(i32 location) {
    g_user_geo_id = (u32)location;
    return TRUE_;
}

BOOL MEW4GAPI EnumSystemGeoID(u32 geo_class, i32 parent_id, u32 proc) {
    (void)geo_class;
    (void)parent_id;
    if (!proc)
        return FALSE_;
    typedef BOOL(MEW4GAPI* Cb)(i32);
    (void)((Cb)(uptr)proc)((i32)g_user_geo_id);
    return TRUE_;
}

BOOL MEW4GAPI GetStringTypeExA(u32 locale, u32 info, const char* src, i32 count, u16* out) {
    return GetStringTypeA(locale, info, src, count, out);
}

BOOL MEW4GAPI GetStringTypeExW(u32 locale, u32 info, const u16* src, i32 count, u16* out) {
    (void)locale;
    return GetStringTypeW(info, src, count, out);
}

i32 MEW4GAPI FoldStringA(u32 flags, const char* src, i32 count, char* dst, i32 cap) {
    (void)flags;
    if (!src || count == 0 || cap < 0 || (cap > 0 && !dst)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    bool nul_term = count < 0;
    if (nul_term)
        count = (i32)strlen(src);
    i32 total = count + (nul_term ? 1 : 0);
    if (cap == 0)
        return total;
    if (cap < total) {
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return 0;
    }
    if (count > 0)
        memcpy(dst, src, (usize)count);
    if (nul_term)
        dst[count] = 0;
    return total;
}

i32 MEW4GAPI FoldStringW(u32 flags, const u16* src, i32 count, u16* dst, i32 cap) {
    if (!src || count == 0 || cap < 0 || (cap > 0 && !dst)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    bool nul_term = count < 0;
    if (nul_term) {
        count = 0;
        while (src[count])
            count++;
    }
    u32 map_flags = 0;
    if (flags & 0x0020) map_flags |= unicode::kCompose;   // MAP_PRECOMPOSED
    if (flags & 0x0040) map_flags |= unicode::kDecompose; // MAP_COMPOSITE
    if (flags & 0x2000) map_flags |= unicode::kCompat;    // MAP_EXPAND_LIGATURES
    i32 need = unicode::map(src, count, nullptr, 0, map_flags);
    if (need < 0) {
        teb_set_last_error(1113); // ERROR_NO_UNICODE_TRANSLATION
        return 0;
    }
    i32 total = need + (nul_term ? 1 : 0);
    if (cap == 0)
        return total;
    if (cap < total) {
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return 0;
    }
    unicode::map(src, count, dst, cap, map_flags);
    if (nul_term)
        dst[need] = 0;
    return total;
}

BOOL MEW4GAPI QueueUserAPC(void* fn, u32 thread, u32 param) {
    if (!fn) { teb_set_last_error(ERROR_INVALID_PARAMETER); return FALSE_; }
    u32 target = 0;
    if (thread == 0xfffffffeu) target = guest_thread_current_id();
    else if (!thread_get_id(thread, &target)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    if (!apc_push_to(target, (u32)(uptr)fn, param, 0, 0, 0, false, 0x80000000u)) {
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return FALSE_;
    }
    return TRUE_;
}

static BOOL delete_timer_queue_impl(u32 queue, u32 completion_event) {
    mew4g_mutex_lock(&g_timer_queue_lock);
    TimerQueueObj_* q = timer_queue_find(queue);
    if (!q || q->deleting) {
        mew4g_mutex_unlock(&g_timer_queue_lock);
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    q->deleting = true;
    mew4g_mutex_unlock(&g_timer_queue_lock);
    u32 wait_mode = completion_event ? 0xffffffffu : 0u;
    for (;;) {
        mew4g_mutex_lock(&g_timer_queue_lock);
        TimerQueueTimer* t = g_timer_queue_timers;
        while (t && t->queue != queue) t = t->next;
        u32 timer = t ? t->handle : 0;
        mew4g_mutex_unlock(&g_timer_queue_lock);
        if (!timer) break;
        if (!DeleteTimerQueueTimer(queue, timer, wait_mode) &&
            teb_get_last_error() != ERROR_IO_PENDING)
            return FALSE_;
    }
    mew4g_mutex_lock(&g_timer_queue_lock);
    TimerQueueObj_** link = &g_timer_queues;
    while (*link && *link != q) link = &(*link)->next;
    if (*link) *link = q->next;
    mew4g_mutex_unlock(&g_timer_queue_lock);
    void* ptr = nullptr;
    HandleType type = HANDLE_NONE;
    if (!handle_close(queue, &ptr, &type)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    free(ptr);
    if (completion_event && completion_event != 0xffffffffu)
        SetEvent(completion_event);
    return TRUE_;
}

BOOL MEW4GAPI DeleteTimerQueue(u32 queue) {
    return delete_timer_queue_impl(queue, 0);
}

BOOL MEW4GAPI DeleteTimerQueueEx(u32 queue, u32 completion_event) {
    return delete_timer_queue_impl(queue, completion_event);
}

BOOL MEW4GAPI ChangeTimerQueueTimer(u32 queue, u32 timer, u32 due_time, u32 period) {
    mew4g_mutex_lock(&g_timer_queue_lock);
    TimerQueueTimer* t = g_timer_queue_timers;
    while (t && (t->handle != timer || t->queue != queue)) t = t->next;
    if (!t) {
        mew4g_mutex_unlock(&g_timer_queue_lock);
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    mew4g_mutex_lock(&t->mutex);
    t->due_ms = due_time;
    t->period_ms = period;
    mew4g_cond_signal(&t->cond);
    mew4g_mutex_unlock(&t->mutex);
    mew4g_mutex_unlock(&g_timer_queue_lock);
    return TRUE_;
}

BOOL MEW4GAPI WaitCommEvent(u32 file, u32* events, void* overlapped) {
    (void)file;
    (void)overlapped;
    if (events)
        *events = 0;
    teb_set_last_error(ERROR_INVALID_HANDLE);
    return FALSE_;
}

BOOL MEW4GAPI SetCommMask(u32 file, u32 mask) {
    (void)file;
    (void)mask;
    teb_set_last_error(ERROR_INVALID_HANDLE);
    return FALSE_;
}

BOOL MEW4GAPI PurgeComm(u32 file, u32 flags) {
    (void)file;
    (void)flags;
    teb_set_last_error(ERROR_INVALID_HANDLE);
    return FALSE_;
}

BOOL MEW4GAPI SetCommState(u32 file, const void* dcb) {
    (void)file;
    (void)dcb;
    teb_set_last_error(ERROR_INVALID_HANDLE);
    return FALSE_;
}

BOOL MEW4GAPI GetCommState(u32 file, void* dcb) {
    (void)file;
    if (dcb)
        memset(dcb, 0, 28);
    teb_set_last_error(ERROR_INVALID_HANDLE);
    return FALSE_;
}

BOOL MEW4GAPI SetCommConfig(u32 file, const void* config, u32 size) {
    (void)file;
    (void)config;
    (void)size;
    teb_set_last_error(ERROR_INVALID_HANDLE);
    return FALSE_;
}

BOOL MEW4GAPI GetCommConfig(u32 file, void* config, u32* size) {
    (void)file;
    (void)config;
    if (size)
        *size = 0;
    teb_set_last_error(ERROR_INVALID_HANDLE);
    return FALSE_;
}

BOOL MEW4GAPI SetCommTimeouts(u32 file, const void* timeouts) {
    (void)file;
    (void)timeouts;
    teb_set_last_error(ERROR_INVALID_HANDLE);
    return FALSE_;
}

BOOL MEW4GAPI SetupComm(u32 file, u32 in_queue, u32 out_queue) {
    (void)file;
    (void)in_queue;
    (void)out_queue;
    teb_set_last_error(ERROR_INVALID_HANDLE);
    return FALSE_;
}

BOOL MEW4GAPI SetDefaultDllDirectories(u32 directory_flags) {
    (void)directory_flags;
    teb_set_last_error(ERROR_CALL_NOT_IMPLEMENTED);
    return FALSE_;
}

void MEW4GAPI FatalExit(i32 code) {
    ExitProcess((u32)code);
}

static bool process_memory_accessible(const void* ptr, SIZE_T size, bool write) {
    if (!size)
        return true;
    if (!is_guest_range(ptr, size))
        return false;
    if (arena_contains(&g_arena, ptr, size)) {
        if (!arena_readable(&g_arena, ptr, size))
            return false;
        if (write) {
            uptr cur = (uptr)ptr;
            uptr end = cur + size;
            while (cur < end) {
                void* reg = nullptr;
                usize rsize = 0;
                bool committed = false;
                int prot = 0;
                if (arena_query(&g_arena, (const void*)cur, nullptr, &reg, &rsize,
                                &committed, &prot, nullptr)) {
                    if (!committed || !(prot & PROT_WRITE))
                        return false;
                    uptr next = (uptr)reg + rsize;
                    if (next <= cur)
                        break;
                    cur = next;
                } else {
                    break;
                }
            }
        }
    }
    return true;
}

BOOL MEW4GAPI ReadProcessMemory(u32 process, const void* base, void* buffer, SIZE_T size,
                                SIZE_T* read) {
    if (read)
        *read = 0;
    if (!handle_is_current_process(process)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    if (!size)
        return TRUE_;
    if (!base || !buffer) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    if (!process_memory_accessible(base, size, false)) {
        teb_set_last_error(299); // ERROR_PARTIAL_COPY
        return FALSE_;
    }
    memcpy(buffer, base, size);
    if (read)
        *read = size;
    return TRUE_;
}

BOOL MEW4GAPI WriteProcessMemory(u32 process, void* base, const void* buffer, SIZE_T size,
                                 SIZE_T* written) {
    if (written)
        *written = 0;
    if (!handle_is_current_process(process)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    if (!size)
        return TRUE_;
    if (!base || !buffer) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    if (!process_memory_accessible(base, size, true)) {
        teb_set_last_error(299); // ERROR_PARTIAL_COPY
        return FALSE_;
    }
    memcpy(base, buffer, size);
    if (written)
        *written = size;
    return TRUE_;
}

u32 MEW4GAPI WinExec(const char* cmdline, u32 show) {
    (void)show;
    if (!cmdline) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    // No child process support; report the same failure CreateProcess does.
    teb_set_last_error(ERROR_CALL_NOT_IMPLEMENTED);
    return 0;
}

BOOL MEW4GAPI QueueUserWorkItem(void* fn, void* param, u32 flags) {
    (void)flags;
    if (!fn) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    u32 id = 0;
    u32 handle = CreateThread(nullptr, 0, (LPTHREAD_START_ROUTINE)fn, param, 0, &id);
    if (!handle)
        return FALSE_;
    CloseHandle(handle);
    return TRUE_;
}

BOOL MEW4GAPI GetThreadSelectorEntry(u32 thread, u32 selector, void* entry) {
    (void)thread;
    (void)selector;
    if (entry)
        memset(entry, 0, 8);
    teb_set_last_error(ERROR_CALL_NOT_IMPLEMENTED);
    return FALSE_;
}

u32 MEW4GAPI BeginUpdateResourceA(const char* file, BOOL delete_existing) {
    (void)file;
    (void)delete_existing;
    teb_set_last_error(ERROR_CALL_NOT_IMPLEMENTED);
    return 0;
}

u32 MEW4GAPI BeginUpdateResourceW(const u16* file, BOOL delete_existing) {
    (void)file;
    (void)delete_existing;
    teb_set_last_error(ERROR_CALL_NOT_IMPLEMENTED);
    return 0;
}

BOOL MEW4GAPI EndUpdateResourceA(u32 update, BOOL discard) {
    (void)update;
    (void)discard;
    return FALSE_;
}

BOOL MEW4GAPI EndUpdateResourceW(u32 update, BOOL discard) {
    (void)update;
    (void)discard;
    return FALSE_;
}

// ── NUMA ────────────────────────────────────────────────────────────────

BOOL MEW4GAPI GetNumaAvailableMemoryNode(u8 node, u64* available_bytes) {
    if (node != 0) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    if (available_bytes)
        *available_bytes = 512ull * 1024 * 1024;
    return TRUE_;
}

BOOL MEW4GAPI GetNumaHighestNodeNumber(u32* highest) {
    if (!highest)
        return FALSE_;
    *highest = 0;
    return TRUE_;
}

BOOL MEW4GAPI GetNumaNodeProcessorMask(u8 node, u64* mask) {
    if (node != 0)
        return FALSE_;
    if (mask)
        *mask = 1;
    return TRUE_;
}

BOOL MEW4GAPI GetNumaProcessorNode(u8 processor, u8* node) {
    if (!node)
        return FALSE_;
    *node = 0;
    (void)processor;
    return TRUE_;
}

BOOL MEW4GAPI AllocateUserPhysicalPagesNuma(u32 process, u32* num_pages, u32* page_array,
                                             u32 node) {
    (void)process;
    (void)page_array;
    (void)node;
    if (num_pages)
        *num_pages = 0;
    teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
    return FALSE_;
}

void* MEW4GAPI VirtualAllocExNuma(u32 process, void* addr, SIZE_T size, u32 type, u32 protect,
                                  u32 node) {
    (void)node;
    return VirtualAllocEx(process, addr, size, type, protect);
}

BOOL MEW4GAPI GetNumaProximityNode(u32 proximity, u8* node) {
    if (!node)
        return FALSE_;
    *node = 0;
    (void)proximity;
    return TRUE_;
}

u32 MEW4GAPI CreateFileMappingNumaA(u32 file, void* sa, u32 protect, u32 max_high,
                                    u32 max_low, const char* name, u32 preferred) {
    (void)preferred;
    return CreateFileMappingA(file, sa, protect, max_high, max_low, name);
}

u32 MEW4GAPI CreateFileMappingNumaW(u32 file, void* sa, u32 protect, u32 max_high,
                                    u32 max_low, const u16* name, u32 preferred) {
    (void)preferred;
    return CreateFileMappingW(file, sa, protect, max_high, max_low, name);
}

void* MEW4GAPI MapViewOfFileExNuma(u32 mapping, u32 access, u32 offset_high, u32 offset_low,
                                   SIZE_T size, void* base, u32 preferred) {
    (void)preferred;
    (void)offset_high;
    (void)offset_low;
    return MapViewOfFileEx(mapping, access, offset_high, offset_low, size, base);
}

void MEW4GAPI RtlRaiseException(void* record) {
    if (!record) {
        RaiseException(0xc0000005u, 0, 0, nullptr);
        return;
    }
    u32* r = (u32*)record;
    RaiseException(r[0], r[1], r[4] > 15 ? 15 : r[4], &r[5]);
}

extern "C" void MEW4GAPI RtlCaptureContext(void* context);
extern "C" u16 MEW4GAPI RtlCaptureStackBackTrace(u32 frames_to_skip, u32 frames_to_capture,
                                                void** back_trace, u32* hash);

static void* g_vectored_continue_handler;

void* MEW4GAPI AddVectoredContinueHandler(u32 first, void* handler) {
    (void)first;
    g_vectored_continue_handler = handler;
    return &g_vectored_continue_handler;
}

u32 MEW4GAPI RemoveVectoredContinueHandler(void* handle) {
    (void)handle;
    g_vectored_continue_handler = nullptr;
    return 1;
}

void MEW4GAPI DbgUiRemoteBreakin(void* param) {
    (void)param;
    DebugBreak();
}

u32 MEW4GAPI Borland32(void) {
    return 0;
}

u32 MEW4GAPI FT_Thunk(void) {
    return 0;
}
u32 MEW4GAPI IsTNT(void) {
    return 0;
}


} // extern "C"
