#pragma once

#include "core/common.h"

void advapi32_init(void);
void advapi32_shutdown(void);
bool advapi32_duplicate_registry_handle(u32 hkey, u32* result);
// Reload the on-disk registry after the VFS prefix is known (advapi32_init
// runs before vfs_init, so the prefix registry file is not visible yet).
void advapi32_reload_registry(void);
