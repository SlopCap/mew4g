#pragma once

#include "core/common.h"

// One registry value from src/static_registry.txt. The table is generated at
// configure time by tools/static_registry.py and applied after every registry
// load, so the values are present at every start even when the game rewrote
// them in the prefix.
struct Mew4gStaticRegValue {
    const char* key;   // "HKEY_LOCAL_MACHINE\\SOFTWARE\\Maxis\\SimCity 4"
    const char* name;  // value name, "" for the key's default value
    const char* type;  // REG_SZ, REG_EXPAND_SZ, REG_DWORD, REG_QWORD, REG_BINARY
    const char* value; // text form: the string itself, a number, or hex bytes
};

extern const Mew4gStaticRegValue g_mew4g_static_registry[];
extern const u32 g_mew4g_static_registry_count;
