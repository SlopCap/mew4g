#pragma once

#include "core/common.h"

// Synchronization primitives for the runtime.
//
// The static-musl build must not use musl's pthread implementation: every
// primitive is an SDL_Mutex/SDL_Condition here. The ordinary build keeps the
// pthread implementation. SDL mutexes are recursive, so `recursive` only
// matters for the pthread build.
//
// Mutexes/conditions may be statically initialized (never touched) and are
// created on first use, so MEW4G_MUTEX_INITIALIZER is a constant.

struct timespec;

#ifdef MEW4G_STATIC_MUSL

typedef struct {
    void* p;
} mew4g_mutex_t;

typedef struct {
    void* p;
} mew4g_cond_t;

#define MEW4G_MUTEX_INITIALIZER { 0 }
#define MEW4G_COND_INITIALIZER { 0 }

#else

#include <pthread.h>

typedef struct {
    pthread_mutex_t m;
} mew4g_mutex_t;

typedef struct {
    pthread_cond_t c;
} mew4g_cond_t;

#define MEW4G_MUTEX_INITIALIZER { PTHREAD_MUTEX_INITIALIZER }
#define MEW4G_COND_INITIALIZER { PTHREAD_COND_INITIALIZER }

#endif

extern "C" {

int mew4g_mutex_init(mew4g_mutex_t* m, int recursive);
int mew4g_mutex_destroy(mew4g_mutex_t* m);
int mew4g_mutex_lock(mew4g_mutex_t* m);
int mew4g_mutex_trylock(mew4g_mutex_t* m);
int mew4g_mutex_unlock(mew4g_mutex_t* m);

int mew4g_cond_init(mew4g_cond_t* c);
int mew4g_cond_destroy(mew4g_cond_t* c);
int mew4g_cond_signal(mew4g_cond_t* c);
int mew4g_cond_broadcast(mew4g_cond_t* c);
int mew4g_cond_wait(mew4g_cond_t* c, mew4g_mutex_t* m);
// Absolute CLOCK_REALTIME deadline; returns ETIMEDOUT when it expires.
int mew4g_cond_timedwait(mew4g_cond_t* c, mew4g_mutex_t* m, const struct timespec* abs);
// Relative timeout in milliseconds (immune to CLOCK_REALTIME jumps).
int mew4g_cond_timedwait_ms(mew4g_cond_t* c, mew4g_mutex_t* m, u32 timeout_ms);

typedef struct {
    void* p;
} mew4g_once_t;

#define MEW4G_ONCE_INIT { 0 }

int mew4g_once(mew4g_once_t* o, void (*fn)(void));

// Thread-local storage keys (SDL_TLS in the static build).
typedef int mew4g_tls_key;
#define MEW4G_TLS_KEY_INVALID (-1)

int mew4g_tls_create(mew4g_tls_key* key, void (*dtor)(void*));
void* mew4g_tls_get(mew4g_tls_key key);
int mew4g_tls_set(mew4g_tls_key key, void* value);
int mew4g_tls_delete(mew4g_tls_key key);

} // extern "C"
