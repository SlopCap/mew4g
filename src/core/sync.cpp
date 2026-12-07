#include "core/sync.h"

#include <errno.h>
#include <stdlib.h>
#include <unistd.h>
#include <time.h>

#ifdef MEW4G_STATIC_MUSL

#include <SDL3/SDL.h>

#include "bridge/sdl_dlopen.h"
#include <sched.h>
#include <sys/syscall.h>

// musl puts this function and pthread affinity in the same archive object.
extern "C" int __wrap_sched_getaffinity(pid_t pid, size_t size, cpu_set_t* set) {
    long result = syscall(SYS_sched_getaffinity, pid, size, set);
    if (result < 0) return -1;
    if ((size_t)result < size) memset((char*)set + result, 0, size - (size_t)result);
    return 0;
}

// These layouts are mirrored by src/bridge/libcxx-external/__external_threading
// (libc++'s __libcpp_mutex_t/__libcpp_cond_t/__libcpp_exec_once_flag).
static_assert(sizeof(mew4g_mutex_t) == sizeof(void*), "mutex ABI");
static_assert(sizeof(mew4g_cond_t) == sizeof(void*), "cond ABI");
static_assert(sizeof(mew4g_once_t) == sizeof(void*), "once ABI");
static_assert(sizeof(mew4g_tls_key) == sizeof(int), "tls key ABI");

// --- SDL primitives -------------------------------------------------------

static void sync_fail(const char* what) {
    size_t len = 0;
    while (what[len])
        len++;
    (void)!write(2, what, len);
    (void)!write(2, "\n", 1);
    abort();
}

static void* create_once(void** slot, void* (*create)(void), void (*destroy)(void*)) {
    void* p = __atomic_load_n(slot, __ATOMIC_ACQUIRE);
    if (p)
        return p;
    // Until the host SDL is resolved (the static-dlopen bootstrap and our
    // early constructor) the runtime is single-threaded and cannot call SDL.
    // Lock/wait operations in that window are no-ops.
    if (!mew4g_sdl_loaded())
        return nullptr;
    void* created = create();
    if (!created)
        sync_fail("mew4g: cannot create an SDL synchronization object");
    void* expected = nullptr;
    if (!__atomic_compare_exchange_n(slot, &expected, created, false,
                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        destroy(created);
        return expected;
    }
    return created;
}

static void* create_mutex(void) { return SDL_CreateMutex(); }
static void destroy_mutex(void* p) { SDL_DestroyMutex((SDL_Mutex*)p); }
static void* create_cond(void) { return SDL_CreateCondition(); }
static void destroy_cond(void* p) { SDL_DestroyCondition((SDL_Condition*)p); }

static SDL_Mutex* mutex_of(mew4g_mutex_t* m) {
    return (SDL_Mutex*)create_once(&m->p, create_mutex, destroy_mutex);
}

static SDL_Condition* cond_of(mew4g_cond_t* c) {
    return (SDL_Condition*)create_once(&c->p, create_cond, destroy_cond);
}

int mew4g_mutex_init(mew4g_mutex_t* m, int recursive) {
    (void)recursive; // SDL mutexes are recursive
    if (!m)
        return EINVAL;
    m->p = nullptr;
    return 0;
}

int mew4g_mutex_destroy(mew4g_mutex_t* m) {
    if (!m)
        return EINVAL;
    void* p = __atomic_exchange_n(&m->p, nullptr, __ATOMIC_ACQ_REL);
    if (p)
        SDL_DestroyMutex((SDL_Mutex*)p);
    return 0;
}

int mew4g_mutex_lock(mew4g_mutex_t* m) {
    if (!m)
        return EINVAL;
    SDL_Mutex* mu = mutex_of(m);
    if (!mu)
        return 0; // startup window, single-threaded
    SDL_LockMutex(mu);
    return 0;
}

int mew4g_mutex_trylock(mew4g_mutex_t* m) {
    if (!m)
        return EINVAL;
    SDL_Mutex* mu = mutex_of(m);
    if (!mu)
        return 0;
    return SDL_TryLockMutex(mu) ? 0 : EBUSY;
}

int mew4g_mutex_unlock(mew4g_mutex_t* m) {
    if (!m)
        return EINVAL;
    SDL_Mutex* mu = mutex_of(m);
    if (!mu)
        return 0;
    SDL_UnlockMutex(mu);
    return 0;
}

int mew4g_cond_init(mew4g_cond_t* c) {
    if (!c)
        return EINVAL;
    c->p = nullptr;
    return 0;
}

int mew4g_cond_destroy(mew4g_cond_t* c) {
    if (!c)
        return EINVAL;
    void* p = __atomic_exchange_n(&c->p, nullptr, __ATOMIC_ACQ_REL);
    if (p)
        SDL_DestroyCondition((SDL_Condition*)p);
    return 0;
}

int mew4g_cond_signal(mew4g_cond_t* c) {
    if (!c)
        return EINVAL;
    SDL_Condition* cv = cond_of(c);
    if (cv)
        SDL_SignalCondition(cv);
    return 0;
}

int mew4g_cond_broadcast(mew4g_cond_t* c) {
    if (!c)
        return EINVAL;
    SDL_Condition* cv = cond_of(c);
    if (cv)
        SDL_BroadcastCondition(cv);
    return 0;
}

int mew4g_cond_wait(mew4g_cond_t* c, mew4g_mutex_t* m) {
    if (!c || !m)
        return EINVAL;
    SDL_Condition* cv = cond_of(c);
    SDL_Mutex* mu = mutex_of(m);
    if (!cv || !mu)
        return 0;
    SDL_WaitCondition(cv, mu);
    return 0;
}

int mew4g_cond_timedwait(mew4g_cond_t* c, mew4g_mutex_t* m, const struct timespec* abs) {
    if (!c || !m || !abs)
        return EINVAL;
    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    long long ms = (long long)(abs->tv_sec - now.tv_sec) * 1000LL +
                   (long long)(abs->tv_nsec - now.tv_nsec + 999999LL) / 1000000LL;
    if (ms < 0)
        ms = 0;
    if (ms > 0x7fffffffLL)
        ms = 0x7fffffffLL;
    SDL_Condition* cv = cond_of(c);
    SDL_Mutex* mu = mutex_of(m);
    if (!cv || !mu)
        return 0;
    if (SDL_WaitConditionTimeout(cv, mu, (Sint32)ms))
        return 0;
    return ETIMEDOUT;
}

int mew4g_cond_timedwait_ms(mew4g_cond_t* c, mew4g_mutex_t* m, u32 timeout_ms) {
    if (!c || !m)
        return EINVAL;
    SDL_Condition* cv = cond_of(c);
    SDL_Mutex* mu = mutex_of(m);
    if (!cv || !mu)
        return 0;
    Sint32 ms = timeout_ms > 0x7fffffffu ? 0x7fffffff : (Sint32)timeout_ms;
    if (SDL_WaitConditionTimeout(cv, mu, ms))
        return 0;
    return ETIMEDOUT;
}

// --- once -----------------------------------------------------------------

struct Mew4gOnce {
    mew4g_mutex_t m;
    int done;
};

int mew4g_once(mew4g_once_t* o, void (*fn)(void)) {
    if (!o || !fn)
        return EINVAL;
    Mew4gOnce* s = (Mew4gOnce*)__atomic_load_n(&o->p, __ATOMIC_ACQUIRE);
    if (!s) {
        Mew4gOnce* created = (Mew4gOnce*)calloc(1, sizeof(*created));
        if (!created)
            return ENOMEM;
        void* expected = nullptr;
        if (!__atomic_compare_exchange_n(&o->p, &expected, created, false,
                                         __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            free(created);
            s = (Mew4gOnce*)expected;
        } else {
            s = created;
        }
    }
    mew4g_mutex_lock(&s->m);
    if (!s->done) {
        fn();
        s->done = 1;
    }
    mew4g_mutex_unlock(&s->m);
    return 0;
}

// --- thread-local storage -------------------------------------------------

#define MEW4G_MAX_TLS_KEYS 256

static SDL_TLSID g_tls_ids[MEW4G_MAX_TLS_KEYS];
static void (*g_tls_dtors[MEW4G_MAX_TLS_KEYS])(void*);
static unsigned char g_tls_used[MEW4G_MAX_TLS_KEYS];

int mew4g_tls_create(mew4g_tls_key* key, void (*dtor)(void*)) {
    if (!key)
        return EINVAL;
    if (!mew4g_sdl_loaded())
        return EAGAIN;
    for (int k = 0; k < MEW4G_MAX_TLS_KEYS; k++) {
        unsigned char expected = 0;
        if (__atomic_compare_exchange_n(&g_tls_used[k], &expected, 1, false,
                                        __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
            g_tls_ids[k] = {};
            g_tls_dtors[k] = dtor;
            *key = k;
            return 0;
        }
    }
    return EAGAIN;
}

void* mew4g_tls_get(mew4g_tls_key key) {
    if ((unsigned)key >= MEW4G_MAX_TLS_KEYS || !mew4g_sdl_loaded())
        return nullptr;
    return SDL_GetTLS(&g_tls_ids[key]);
}

int mew4g_tls_set(mew4g_tls_key key, void* value) {
    if ((unsigned)key >= MEW4G_MAX_TLS_KEYS || !mew4g_sdl_loaded())
        return EINVAL;
    return SDL_SetTLS(&g_tls_ids[key], value, g_tls_dtors[key]) ? 0 : EINVAL;
}

int mew4g_tls_delete(mew4g_tls_key key) {
    if ((unsigned)key >= MEW4G_MAX_TLS_KEYS)
        return EINVAL;
    g_tls_dtors[key] = nullptr;
    g_tls_ids[key] = {};
    __atomic_store_n(&g_tls_used[key], 0, __ATOMIC_RELEASE);
    return 0;
}

#else // !MEW4G_STATIC_MUSL

int mew4g_mutex_init(mew4g_mutex_t* m, int recursive) {
    if (!m)
        return EINVAL;
    if (!recursive)
        return pthread_mutex_init(&m->m, nullptr);
    pthread_mutexattr_t attr;
    int rc = pthread_mutexattr_init(&attr);
    if (rc)
        return rc;
    pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
    rc = pthread_mutex_init(&m->m, &attr);
    pthread_mutexattr_destroy(&attr);
    return rc;
}

int mew4g_mutex_destroy(mew4g_mutex_t* m) { return m ? pthread_mutex_destroy(&m->m) : EINVAL; }
int mew4g_mutex_lock(mew4g_mutex_t* m) { return m ? pthread_mutex_lock(&m->m) : EINVAL; }
int mew4g_mutex_trylock(mew4g_mutex_t* m) { return m ? pthread_mutex_trylock(&m->m) : EINVAL; }
int mew4g_mutex_unlock(mew4g_mutex_t* m) { return m ? pthread_mutex_unlock(&m->m) : EINVAL; }

int mew4g_cond_init(mew4g_cond_t* c) { return c ? pthread_cond_init(&c->c, nullptr) : EINVAL; }
int mew4g_cond_destroy(mew4g_cond_t* c) { return c ? pthread_cond_destroy(&c->c) : EINVAL; }
int mew4g_cond_signal(mew4g_cond_t* c) { return c ? pthread_cond_signal(&c->c) : EINVAL; }
int mew4g_cond_broadcast(mew4g_cond_t* c) { return c ? pthread_cond_broadcast(&c->c) : EINVAL; }

int mew4g_cond_wait(mew4g_cond_t* c, mew4g_mutex_t* m) {
    return (c && m) ? pthread_cond_wait(&c->c, &m->m) : EINVAL;
}

int mew4g_cond_timedwait(mew4g_cond_t* c, mew4g_mutex_t* m, const struct timespec* abs) {
    return (c && m && abs) ? pthread_cond_timedwait(&c->c, &m->m, abs) : EINVAL;
}

int mew4g_cond_timedwait_ms(mew4g_cond_t* c, mew4g_mutex_t* m, u32 timeout_ms) {
    if (!c || !m)
        return EINVAL;
    struct timespec deadline;
    clock_gettime(CLOCK_MONOTONIC, &deadline);
    deadline.tv_sec += timeout_ms / 1000u;
    deadline.tv_nsec += (long)(timeout_ms % 1000u) * 1000000L;
    if (deadline.tv_nsec >= 1000000000L) {
        deadline.tv_sec++;
        deadline.tv_nsec -= 1000000000L;
    }
    return pthread_cond_clockwait(&c->c, &m->m, CLOCK_MONOTONIC, &deadline);
}

int mew4g_once(mew4g_once_t* o, void (*fn)(void)) {
    if (!o || !fn)
        return EINVAL;
    static_assert(sizeof(mew4g_once_t) == sizeof(pthread_once_t), "once size");
    return pthread_once((pthread_once_t*)&o->p, fn);
}

int mew4g_tls_create(mew4g_tls_key* key, void (*dtor)(void*)) {
    if (!key)
        return EINVAL;
    pthread_key_t k;
    int rc = pthread_key_create(&k, dtor);
    if (!rc)
        *key = (int)k;
    return rc;
}

void* mew4g_tls_get(mew4g_tls_key key) { return pthread_getspecific((pthread_key_t)key); }

int mew4g_tls_set(mew4g_tls_key key, void* value) {
    return pthread_setspecific((pthread_key_t)key, value);
}

int mew4g_tls_delete(mew4g_tls_key key) {
    return pthread_key_delete((pthread_key_t)key);
}

#endif
