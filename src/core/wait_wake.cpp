#include "core/wait_wake.h"

#include <pthread.h>
#include <time.h>
#include "core/sync.h"

static mew4g_mutex_t g_wait_lock = MEW4G_MUTEX_INITIALIZER;
static mew4g_cond_t g_wait_cond = MEW4G_COND_INITIALIZER;
static u64 g_wait_generation = 0;

u64 wait_wake_generation(void) {
    mew4g_mutex_lock(&g_wait_lock);
    u64 generation = g_wait_generation;
    mew4g_mutex_unlock(&g_wait_lock);
    return generation;
}

void wait_wake_signal(void) {
    mew4g_mutex_lock(&g_wait_lock);
    g_wait_generation++;
    mew4g_cond_broadcast(&g_wait_cond);
    mew4g_mutex_unlock(&g_wait_lock);
}

void wait_wake_wait(u64 generation, u32 timeout_ms) {
    mew4g_mutex_lock(&g_wait_lock);
    if (g_wait_generation == generation) {
        if (timeout_ms == 0xffffffffu)
            mew4g_cond_wait(&g_wait_cond, &g_wait_lock);
        else
            mew4g_cond_timedwait_ms(&g_wait_cond, &g_wait_lock, timeout_ms);
    }
    mew4g_mutex_unlock(&g_wait_lock);
}
