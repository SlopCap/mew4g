#pragma once

#include "core/common.h"

void services_init(void);

// Frees an SCM or service object when its handle is closed through CloseHandle.
void services_close_object(void* ptr, u32 type);
