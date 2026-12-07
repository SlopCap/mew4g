#pragma once

#include "core/common.h"

// Optional SIGPROF-based sampler (MEW4G_PROFILE=1) used to find runtime
// stalls: it records the interrupted guest EIP and dumps a histogram on
// SIGUSR2.
void profiler_init(void);

// Records one call of a named runtime primitive (count + total nanoseconds).
// No-op unless MEW4G_PROFILE is set; use profiler_active() to skip the
// timestamp collection entirely on hot paths.
void prof_note(const char* name, u64 ns);
bool profiler_active(void);
