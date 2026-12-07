#pragma once

#include "core/common.h"

void security_init(void);

// Frees a token object when its last handle is closed through CloseHandle.
void token_close_object(void* ptr);

// DuplicateHandle support: tokens are reference counted, so a duplicate gets
// its own object copy instead of sharing the pointer.
bool token_duplicate_handle(u32 source, u32* out);
