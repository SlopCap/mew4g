#include "config.h"
#include "core/frame_limit.h"
#include "core/sync.h"
#include "core/time.h"

// A single shared limiter serves both backends (only one is active at a time).
// Pacing is deadline based: each present advances the deadline by one frame
// interval, so render time does not accumulate into a drifting frame rate. If
// a frame is very late (alt-tab, loading), rebase instead of bursting frames.
#if MEW4G_FRAME_LIMIT > 0

namespace {

constexpr u64 kIntervalNs = 1000000000ull / (u64)MEW4G_FRAME_LIMIT;
constexpr u64 kRebaseNs = kIntervalNs * 2;

mew4g_mutex_t g_lock = MEW4G_MUTEX_INITIALIZER;
u64 g_deadline = 0;

// Read once at startup; this bypasses only mew4g's limiter, not vsync or
// any pacing requested by the guest or DXVK itself.
bool g_uncapped = false;

} // namespace

void frame_limit_init(void) {
    const char* value = getenv("MEW4G_UNCAP_FPS");
    g_uncapped = value && *value && strcmp(value, "0") != 0;
}

void frame_limit_wait(void) {
    if (g_uncapped) return;
    mew4g_mutex_lock(&g_lock);
    u64 now = time_monotonic_ns();
    u64 deadline = g_deadline;
    if (deadline == 0 || now >= deadline + kRebaseNs) {
        g_deadline = now + kIntervalNs;
        mew4g_mutex_unlock(&g_lock);
        return;
    }
    g_deadline = deadline + kIntervalNs;
    mew4g_mutex_unlock(&g_lock);

    if (deadline > now)
        time_sleep_ns(deadline - now);
}

#else // MEW4G_FRAME_LIMIT <= 0

void frame_limit_init(void) {}
void frame_limit_wait(void) {}

#endif
