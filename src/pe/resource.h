#pragma once

#include "core/common.h"
#include "module/module.h"

struct ImageResourceDataEntry;

bool resource_find(Module* m, u32 type_id, const char* type_name, u32 name_id,
                   const char* name_name, const ImageResourceDataEntry** out);
// Resource tree walking used by the EnumResource* entry points. `child_off` is
// the directory offset of an entry that points at another directory.
bool resource_root_dir(Module* m, u32* root_off);
bool resource_enum_entry(Module* m, u32 dir_off, u32 index, u32* id, char* name,
                         u32 name_cap, u32* child_off, bool* is_dir);
bool resource_find_dir(Module* m, u32 dir_off, u32 id, const char* name, u32* child_off);
const void* resource_load(Module* m, u32 hrsrc);
u32 resource_size(Module* m, u32 hrsrc);
bool resource_load_string(Module* m, u32 id, u16* out, u32 cap, u32* out_len);
void resource_init(void);
