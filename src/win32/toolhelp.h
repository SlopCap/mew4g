#pragma once

#include "core/common.h"

void toolhelp_init(void);
// Frees a snapshot object when its handle is closed through CloseHandle.
void toolhelp_close_object(void* ptr);
