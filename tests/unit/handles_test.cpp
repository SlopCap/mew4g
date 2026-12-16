#include "core/handles.h"
#include "core/log.h"
#include "core/sync.h"

#include <stdio.h>
#include <stdlib.h>

void log_printf(LogLevel, const char*, ...) {}
int mew4g_mutex_lock(mew4g_mutex_t*) { return 0; }
int mew4g_mutex_unlock(mew4g_mutex_t*) { return 0; }

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "handles_test failed at line %d\n", __LINE__); return 1; } } while (0)

struct TestObj {
    int refs;
};

static void retain_obj(void* p) {
    ((TestObj*)p)->refs++;
}

int main(void) {
    TestObj a = {1}, b = {1};

    // Basic alloc, alignment, positive 32-bit invariant, and lookup
    u32 h1 = handle_alloc(HANDLE_EVENT, &a, 1u);
    CHECK(h1 != 0);
    CHECK((h1 & 3u) == 0);
    CHECK((i32)h1 > 0);
    CHECK(handle_count() == 1);
    CHECK(handle_get(h1, HANDLE_EVENT) == &a);
    CHECK(handle_get(h1, HANDLE_MUTEX) == nullptr);

    // Invalid / bit-31 / zero-generation handles must be rejected
    CHECK(handle_get_any(0, nullptr) == nullptr);
    CHECK(handle_get_any(kInvalidHandleValue, nullptr) == nullptr);
    CHECK(handle_get_any(h1 | 1u, nullptr) == nullptr);
    CHECK(handle_get_any(h1 | 0x80000000u, nullptr) == nullptr);
    CHECK(handle_get_any(0x00000004u, nullptr) == nullptr); // gen == 0

    // handle_acquire atomically retains
    CHECK(handle_acquire(h1, HANDLE_EVENT, retain_obj) == &a);
    CHECK(a.refs == 2);
    CHECK(handle_acquire(h1, HANDLE_FILE, retain_obj) == nullptr);
    CHECK(a.refs == 2);

    // Flags & HANDLE_FLAG_PROTECT_FROM_CLOSE
    u32 flags = 0;
    CHECK(handle_flags_get(h1, &flags) && flags == 1u);
    CHECK(handle_flags_set(h1, 0x3u, 0x2u)); // protect from close, clear inherit
    CHECK(handle_flags_get(h1, &flags) && flags == 0x2u);
    CHECK(!handle_close(h1, nullptr, nullptr)); // protected
    CHECK(handle_get(h1, HANDLE_EVENT) == &a);

    // Duplication strips HANDLE_FLAG_PROTECT_FROM_CLOSE
    u32 h1_dup = 0;
    CHECK(handle_duplicate(h1, &h1_dup) && h1_dup != 0 && h1_dup != h1);
    CHECK(handle_flags_get(h1_dup, &flags) && flags == 0u);
    CHECK(handle_close(h1_dup, nullptr, nullptr));

    // Unprotect and close; stale handle must fail after close
    CHECK(handle_flags_set(h1, 0x2u, 0u));
    void* closed_ptr = nullptr;
    HandleType closed_type = HANDLE_NONE;
    CHECK(handle_close(h1, &closed_ptr, &closed_type));
    CHECK(closed_ptr == &a && closed_type == HANDLE_EVENT);
    CHECK(handle_get_any(h1, nullptr) == nullptr);
    CHECK(!handle_close(h1, nullptr, nullptr));
    CHECK(handle_count() == 0);

    // Table growth past initial 1024 capacity + FIFO reuse + generation bump
    constexpr u32 N = 1500;
    u32* handles = (u32*)calloc(N, sizeof(u32));
    CHECK(handles != nullptr);
    for (u32 i = 0; i < N; i++) {
        handles[i] = handle_alloc(HANDLE_FILE, &b);
        CHECK(handles[i] != 0 && (handles[i] & 3u) == 0 && (i32)handles[i] > 0);
    }
    CHECK(handle_count() == N);
    for (u32 i = 0; i < N; i++) {
        CHECK(handle_get(handles[i], HANDLE_FILE) == &b);
        CHECK(handle_close(handles[i], nullptr, nullptr));
        CHECK(handle_get(handles[i], HANDLE_FILE) == nullptr);
    }
    CHECK(handle_count() == 0);

    // Reallocating after closing must never reproduce an old handle value
    u32 reused = handle_alloc(HANDLE_FILE, &b);
    CHECK(reused != 0 && reused != h1 && reused != handles[0]);
    CHECK(handle_close(reused, nullptr, nullptr));
    free(handles);

    // Current process duplicate helper
    u32 proc_dup = handle_current_process_duplicate();
    CHECK(proc_dup != 0);
    CHECK(handle_is_current_process(kCurrentProcessHandle));
    CHECK(handle_is_current_process(proc_dup));
    CHECK(handle_close(proc_dup, nullptr, nullptr));
    CHECK(!handle_is_current_process(proc_dup));

    puts("handles ok");
    return 0;
}
