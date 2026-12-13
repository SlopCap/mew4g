#pragma once

#include "core/common.h"
#include "win32/win32.h"

bool xact_is_clsid(const GUID* clsid);
i32 xact_create(const GUID* clsid, const GUID* iid, void** out);
