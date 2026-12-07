#pragma once

#include "core/common.h"

bool vfs_init(const char* prefix, const char* game_dir);
bool vfs_resolve(const char* win_path, char* host_path, usize host_cap, bool for_write);
bool vfs_guest_path(const char* host_path, char* win_path, usize win_cap);
void vfs_add_guest_alias(const char* host_dir, const char* win_dir);
bool vfs_ensure_dir(const char* win_path);

const char* vfs_prefix(void);
const char* vfs_cwd(void);
bool vfs_set_cwd(const char* win_path);
bool vfs_case_insensitive_lookup(const char* host_path, char* out, usize out_cap);
