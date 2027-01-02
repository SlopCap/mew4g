#pragma once

#include "core/common.h"

// Look up a PE load name (ending in .dll or .exe, case-insensitive) in the
// host directory named by MEW4G_PE_PATH. On success, writes the matching host
// path to host_out and returns true. The lookup is case-insensitive and tries
// both the requested relative path and its basename, so a flat PE directory
// can override DLLs referenced through subdirectories or guest paths.
bool pe_path_lookup(const char* name, char* host_out, usize host_cap);
