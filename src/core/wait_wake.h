#pragma once

#include "core/common.h"

// A single process-wide wakeup point used by the guest wait APIs. Waiters take
// a generation snapshot before scanning their objects, then sleep until the
// generation changes or the timeout expires. This avoids the lost-wakeup race
// without polling.
u64 wait_wake_generation(void);
void wait_wake_signal(void);
void wait_wake_wait(u64 generation, u32 timeout_ms);
