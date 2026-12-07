#pragma once

#include "core/common.h"

u64 time_monotonic_ns(void);
u64 time_epoch_ns(void);
void time_sleep_ns(u64 ns);
void time_sleep_ms(u32 ms);
u32 time_get_tick_count(void);
u64 time_get_tick_count64(void);
