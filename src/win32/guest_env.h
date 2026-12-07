#pragma once

#include "core/common.h"

// Guest environment initialized with synthetic Windows defaults. Host
// variables are never read or modified. Names are case-insensitive, as on
// Windows. Returned narrow pointers stay valid until the entry is rewritten.
enum class GuestEnvSetResult { Ok, Invalid, NotFound };
GuestEnvSetResult guest_env_set(const char* name, const char* value); // nullptr unsets
const char* guest_env_get(const char* name);
// Snapshot of NAME=VALUE entries, double-NUL terminated; caller frees.
char* guest_env_snapshot(void);
// Wide lookup uses a thread-local buffer; nullptr when the name is unset.
const u16* guest_env_get_w(const u16* name);
