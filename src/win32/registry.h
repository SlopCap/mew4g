#pragma once

#include "core/common.h"

// In-memory Windows registry tree shared between advapi32.cpp (the Win32 PE
// side) and registry_yaml.cpp (persistence).
//
// The on-disk format is `<prefix>/registry.yaml`, written on every guest
// modification (all mutating entry points funnel through reg_save()) and read
// back at startup. Layout:
//
//   HKEY_CURRENT_USER:
//     - key: SOFTWARE\Mew4gTest
//       values:
//         Text:
//           type: REG_SZ
//           data: hello registry
//         Number:
//           type: REG_DWORD
//           data: 123456
//     - key: SOFTWARE\Mew4gTest\Child
//
// Notes:
// - One sequence entry per key, so keys without values survive the round-trip.
// - A key directly on the hive root uses "." as its path placeholder (a real
//   subkey named "." is hex-encoded instead).
// - A value with an empty (default) name uses "(Default)" as its name
//   placeholder (a real value named that is hex-encoded instead).
// - Any path/name that mini-yaml cannot round-trip as a plain scalar
//   (embedded `"`, leading/trailing whitespace, trailing `\`) is hex-encoded
//   (UTF-8 bytes) as `@hex:<HEX>`; literal `@hex:` prefixes are encoded too.
// - String data is UTF-8 text in `data`, unless it contains characters that
//   mini-yaml cannot round-trip (embedded `"`, leading/trailing whitespace,
//   newlines, trailing `\`); those go hex-encoded (raw stored bytes) in
//   `data_hex`. REG_MULTI_SZ uses a `data` sequence, or `data_hex`.
// - REG_DWORD/REG_QWORD use decimal `data`; everything else uses `data_hex`.

struct RegValue {
    RegValue* next;
    char* name; // UTF-8, empty for default
    u32 type;
    u32 size;
    u8* data;
};

struct RegKey {
    RegKey* parent;
    RegKey* first_child;
    RegKey* next_sibling;
    char* name;
    RegValue* values;
    u32 open_handles;
    bool deleted;
};

// Five live hives: 0 HKCR, 1 HKCU, 2 HKLM, 3 HKU, 4 HKCC. Owned by advapi32.
extern RegKey* g_registry_roots[8];

RegKey* reg_walk(RegKey* base, const char* path, bool create);
RegValue* reg_set_value(RegKey* k, const char* name, u32 type, const void* data, u32 size);
RegKey* reg_new_key(RegKey* parent, const char* name);

// persistence (registry_yaml.cpp; never throws across the boundary)
bool registry_yaml_save(const char* path);
bool registry_yaml_load(const char* path);
