#include "core/time.h"

#include <time.h>
#include <errno.h>
#include <sched.h>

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

void time_sleep_ns(u64 ns) {
    struct timespec ts;
    ts.tv_sec = (time_t)(ns / 1000000000ull);
    ts.tv_nsec = (long)(ns % 1000000000ull);
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {
    }
}

void time_sleep_ms(u32 ms) {
    if (ms == 0) {
        // Windows Sleep(0) relinquishes the rest of the time slice. nanosleep
        // with a zero interval does not yield, which starves producer threads.
        sched_yield();
        return;
    }
    time_sleep_ns((u64)ms * 1000000ull);
}

u32 time_get_tick_count(void) {
    return (u32)(time_monotonic_ns() / 1000000ull);
}

u64 time_get_tick_count64(void) {
    return time_monotonic_ns() / 1000000ull;
}
