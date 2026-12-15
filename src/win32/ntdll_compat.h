#pragma once

#include "core/common.h"

struct Module;

void ntdll_compat_init(void);
void ntdll_notify_dll_load(const Module* m, bool loaded);
