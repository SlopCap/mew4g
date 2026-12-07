#include "core/sdl_thread.h"
#include "core/fp_state.h"
#include "core/log.h"

#include <stdlib.h>
#include <sys/prctl.h>

#ifdef MEW4G_STATIC_MUSL
#include <SDL3/SDL.h>
#include "bridge/host_thread.h"
#else
#include <pthread.h>
#endif

struct Mew4gThread {
    void* (*fn)(void*);
    void* arg;
    void* result;
    bool detached;
    // One ref for the creator (dropped by join/detach) and one for the worker
    // (dropped by thread_entry). With a plain free() in detach, a still-running
    // worker wrote t->result into freed memory.
    unsigned refs;
    const char* name;
    char name_storage[64];
#ifdef MEW4G_STATIC_MUSL
    SDL_Thread* thread;
#else
    pthread_t thread;
#endif
};

static void thread_release_ref(Mew4gThread* t) {
    if (__atomic_fetch_sub(&t->refs, 1u, __ATOMIC_ACQ_REL) == 1u)
        free(t);
}

#ifdef MEW4G_STATIC_MUSL
static const char* name_of(Mew4gThread* t) { return t->name; }
static int SDLCALL thread_entry(void* p) {
    Mew4gThread* t = (Mew4gThread*)p;
    // SDL created this thread with the host libc's TCB; runtime code needs a
    // musl TCB (and a TEB) on top of it. This must happen before anything
    // else: the child inherited the creator's %fs, so an SDL call here would
    // take the wrapper's leave path and switch %gs to the *creator's* musl
    // TCB instead of this thread's glibc TCB.
    mew4g_host_thread_enter();
    fp_reset_host_env();
    LOG_DEBUG("thread: '%s' starting", name_of(t));
    t->result = t->fn(t->arg);
    // Log and release our ref before the switch: after mew4g_host_thread_leave
    // %gs points at the host libc's TCB, and musl logging/free must not run there.
    LOG_DEBUG("thread: '%s' finished", name_of(t));
    thread_release_ref(t);
    mew4g_host_thread_leave();
    // This thread is exiting, so its TEB and TLS slot can be reused by the
    // next host thread.
    mew4g_host_thread_release();
    return 0;
}
#else
static void* thread_entry(void* p) {
    Mew4gThread* t = (Mew4gThread*)p;
    fp_reset_host_env();
    t->result = t->fn(t->arg);
    void* result = t->result;
    // The creator still owns a ref, so t stays alive even if it detaches while
    // we are running. Dropping the worker ref last frees the block.
    thread_release_ref(t);
    return result;
}
#endif

extern "C" Mew4gThread* mew4g_thread_create(const char* name, void* (*fn)(void*),
                                            void* arg, unsigned long stack_size,
                                            int detached) {
    if (!fn)
        return nullptr;
    Mew4gThread* t = (Mew4gThread*)calloc(1, sizeof(*t));
    if (!t)
        return nullptr;
    t->fn = fn;
    t->arg = arg;
    const char* thread_name = name ? name : "mew4g-thread";
    strncpy(t->name_storage, thread_name, sizeof(t->name_storage) - 1);
    t->name_storage[sizeof(t->name_storage) - 1] = 0;
    t->name = t->name_storage;
    t->detached = detached != 0;
    t->refs = 2;

#ifdef MEW4G_STATIC_MUSL
    (void)stack_size; // SDL picks the host stack; guests switch %esp themselves.
    t->thread = SDL_CreateThread(thread_entry, name ? name : "mew4g-thread", t);
    if (!t->thread) {
        LOG_ERROR("thread: SDL_CreateThread failed: %s", SDL_GetError());
        free(t);
        return nullptr;
    }
    if (t->detached) {
        SDL_DetachThread(t->thread);
        thread_release_ref(t);
        static Mew4gThread detached_sentinel;
        return &detached_sentinel;
    }
#else
    if (t->detached) {
        int rc = pthread_create(&t->thread, nullptr, thread_entry, t);
        if (rc != 0) {
            free(t);
            return nullptr;
        }
        pthread_detach(t->thread);
        thread_release_ref(t);
        static Mew4gThread detached_sentinel;
        return &detached_sentinel;
    } else if (stack_size) {
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setstacksize(&attr, stack_size);
        int rc = pthread_create(&t->thread, &attr, thread_entry, t);
        pthread_attr_destroy(&attr);
        if (rc != 0) {
            free(t);
            return nullptr;
        }
    } else if (pthread_create(&t->thread, nullptr, thread_entry, t) != 0) {
        free(t);
        return nullptr;
    }
#endif
    return t;
}

extern "C" bool mew4g_thread_join(Mew4gThread* t, void** result) {
    if (!t)
        return false;
#ifdef MEW4G_STATIC_MUSL
    SDL_WaitThread(t->thread, nullptr);
#else
    void* ret = nullptr;
    if (pthread_join(t->thread, &ret) != 0)
        return false;
    if (!t->result)
        t->result = ret;
#endif
    if (result)
        *result = t->result;
    // The join waited for thread_entry to drop the worker ref; drop the
    // creator ref now so the block is freed exactly once.
    thread_release_ref(t);
    return true;
}

extern "C" void mew4g_thread_detach(Mew4gThread* t) {
    if (!t || t->detached)
        return;
    t->detached = true;
#ifdef MEW4G_STATIC_MUSL
    SDL_DetachThread(t->thread);
#else
    pthread_detach(t->thread);
#endif
    // The worker still owns a ref and will free the block when it exits. Do
    // not free(t) here: thread_entry may still write t->result concurrently.
    thread_release_ref(t);
}

extern "C" void mew4g_thread_set_name(const char* name) {
#ifdef __linux__
    prctl(PR_SET_NAME, name, 0, 0, 0);
#else
    (void)name;
#endif
}

extern "C" unsigned long long mew4g_thread_current_id(void) {
#ifdef MEW4G_STATIC_MUSL
    return (unsigned long long)SDL_GetCurrentThreadID();
#else
    return (unsigned long long)pthread_self();
#endif
}

extern "C" unsigned long long mew4g_thread_id(const Mew4gThread* t) {
    if (!t)
        return 0;
#ifdef MEW4G_STATIC_MUSL
    return (unsigned long long)SDL_GetThreadID(t->thread);
#else
    return (unsigned long long)t->thread;
#endif
}
