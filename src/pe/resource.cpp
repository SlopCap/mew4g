#include "pe/resource.h"
#include "pe/image.h"
#include "win32/win32.h"
#include "core/log.h"
#include "core/strings.h"
#include "core/teb.h"
#include "core/unicode.h"
#include "module/module.h"

#include <strings.h>

constexpr u32 kResourceDir = 2;

struct ImageResourceDirectory {
    u32 Characteristics;
    u32 TimeDateStamp;
    u16 MajorVersion;
    u16 MinorVersion;
    u16 NumberOfNamedEntries;
    u16 NumberOfIdEntries;
};

struct ImageResourceDirectoryEntry {
    u32 Name;
    u32 OffsetToData;
};

struct ImageResourceDataEntry {
    u32 OffsetToData;
    u32 Size;
    u32 CodePage;
    u32 Reserved;
};

struct ResourceDirString {
    u16 Length;
    u16 Name[1];
};

static bool range_ok(Module* m, u32 offset, u32 size) {
    return m && offset < m->size && size <= m->size - offset;
}

static bool add_in_image(Module* m, u32 base_off, u32 rel, u32* out) {
    if (!m || rel > m->size || base_off > m->size - rel)
        return false;
    *out = base_off + rel;
    return true;
}

static bool name_matches(Module* m, u32 root, const ImageResourceDirectoryEntry* e,
                         u32 id, const char* name) {
    bool entry_is_string = (e->Name & 0x80000000u) != 0;
    if (name) {
        if (!entry_is_string)
            return false;
        u32 off = e->Name & 0x7fffffffu;
        // root + off can wrap, so check the pieces before adding them.
        if (off > m->size || root > m->size - off)
            return false;
        u32 name_off = root + off;
        if (!range_ok(m, name_off, sizeof(u16)))
            return false;
        const ResourceDirString* rs =
            (const ResourceDirString*)((const u8*)(uptr)m->base + name_off);
        // rs->Length is attacker-controlled: make sure the whole string lies
        // inside the image before converting it.
        if (!range_ok(m, name_off + sizeof(u16), (u32)rs->Length * 2u))
            return false;
        char tmp[256];
        i32 n = utf16_to_utf8(rs->Name, rs->Length, tmp, sizeof(tmp) - 1);
        if (n < 0 || (usize)n >= sizeof(tmp))
            return false;
        tmp[n] = '\0';
        return strcasecmp(tmp, name) == 0;
    }
    if (entry_is_string)
        return false;
    return (e->Name & 0xffff) == (id & 0xffff);
}

static bool find_in_dir(Module* m, u32 root, u32 dir_off, u32 id, const char* name,
                        u32* out_entry_off, bool* out_is_dir) {
    if (!range_ok(m, dir_off, sizeof(ImageResourceDirectory)))
        return false;
    const ImageResourceDirectory* dir =
        (const ImageResourceDirectory*)((const u8*)(uptr)m->base + dir_off);
    u32 total = (u32)dir->NumberOfNamedEntries + dir->NumberOfIdEntries;
    if (total > 4096)
        return false;
    // The directory header alone was checked above; the entry array that
    // follows it must fit too (resource_enum_entry already does this).
    if (!range_ok(m, dir_off + sizeof(ImageResourceDirectory),
                  total * (u32)sizeof(ImageResourceDirectoryEntry)))
        return false;
    const ImageResourceDirectoryEntry* entries =
        (const ImageResourceDirectoryEntry*)((const u8*)(uptr)m->base + dir_off +
                                             sizeof(ImageResourceDirectory));
    for (u32 i = 0; i < total; i++) {
        if (name_matches(m, root, &entries[i], id, name)) {
            *out_entry_off = entries[i].OffsetToData;
            *out_is_dir = (entries[i].OffsetToData & 0x80000000u) != 0;
            return true;
        }
    }
    return false;
}

static bool resource_find_ex(Module* m, u32 type_id, const char* type_name, u32 name_id,
                             const char* name_name, u16 lang,
                             const ImageResourceDataEntry** out) {
    if (!m || !out) {
        teb_set_last_error(6); // ERROR_INVALID_HANDLE
        return false;
    }
    const u8* base = (const u8*)(uptr)m->base;
    if (!base || m->builtin) {
        teb_set_last_error(1812); // ERROR_RESOURCE_DATA_NOT_FOUND
        return false;
    }
    if (!range_ok(m, 0, sizeof(DosHeader))) {
        teb_set_last_error(1812);
        return false;
    }
    const DosHeader* dos = (const DosHeader*)base;
    if (dos->e_magic != kDosMagic ||
        !range_ok(m, dos->e_lfanew, 4 + sizeof(FileHeader) + 0x60 + (kResourceDir + 1) * sizeof(DataDirectory))) {
        teb_set_last_error(1812);
        return false;
    }
    const OptionalHeader32* opt =
        (const OptionalHeader32*)(base + dos->e_lfanew + 4 + sizeof(FileHeader));
    if (opt->Magic != kPe32Magic || opt->NumberOfRvaAndSizes <= kResourceDir) {
        teb_set_last_error(1812);
        return false;
    }
    const DataDirectory& dd = opt->DataDir[kResourceDir];
    if (!dd.VirtualAddress) {
        teb_set_last_error(1812);
        return false;
    }
    u32 root = dd.VirtualAddress;

    u32 entry = 0;
    bool is_dir = false;
    if (!find_in_dir(m, root, root, type_id, type_name, &entry, &is_dir) || !is_dir) {
        teb_set_last_error(1813); // ERROR_RESOURCE_TYPE_NOT_FOUND
        return false;
    }
    u32 type_dir = 0;
    if (!add_in_image(m, root, entry & 0x7fffffffu, &type_dir)) {
        teb_set_last_error(1813);
        return false;
    }
    if (!find_in_dir(m, root, type_dir, name_id, name_name, &entry, &is_dir) || !is_dir) {
        teb_set_last_error(1814); // ERROR_RESOURCE_NAME_NOT_FOUND
        return false;
    }
    u32 name_dir = 0;
    if (!add_in_image(m, root, entry & 0x7fffffffu, &name_dir)) {
        teb_set_last_error(1814);
        return false;
    }
    if (!range_ok(m, name_dir, sizeof(ImageResourceDirectory))) {
        teb_set_last_error(1815); // ERROR_RESOURCE_LANG_NOT_FOUND
        return false;
    }
    const ImageResourceDirectory* dir =
        (const ImageResourceDirectory*)(base + name_dir);
    u32 total = (u32)dir->NumberOfNamedEntries + dir->NumberOfIdEntries;
    if (total == 0 || total > 4096 ||
        !range_ok(m, name_dir + sizeof(ImageResourceDirectory),
                  total * (u32)sizeof(ImageResourceDirectoryEntry))) {
        teb_set_last_error(1815);
        return false;
    }
    const ImageResourceDirectoryEntry* entries =
        (const ImageResourceDirectoryEntry*)(base + name_dir + sizeof(*dir));
    const ImageResourceDirectoryEntry* chosen = nullptr;
    if (lang != 0) {
        for (u32 i = 0; i < total; i++) {
            if (!(entries[i].Name & 0x80000000u) && (entries[i].Name & 0xffffu) == lang) {
                chosen = &entries[i];
                break;
            }
        }
        if (!chosen) {
            teb_set_last_error(1815); // ERROR_RESOURCE_LANG_NOT_FOUND
            return false;
        }
    } else {
        // LANG_NEUTRAL (0) first, then en-US (0x0409), then first entry.
        for (u32 i = 0; i < total; i++) {
            if (!(entries[i].Name & 0x80000000u) && (entries[i].Name & 0xffffu) == 0u) {
                chosen = &entries[i];
                break;
            }
        }
        if (!chosen) {
            for (u32 i = 0; i < total; i++) {
                if (!(entries[i].Name & 0x80000000u) && (entries[i].Name & 0xffffu) == 0x0409u) {
                    chosen = &entries[i];
                    break;
                }
            }
        }
        if (!chosen)
            chosen = &entries[0];
    }
    if (chosen->OffsetToData & 0x80000000u) {
        teb_set_last_error(1815);
        return false;
    }
    u32 data_off = 0;
    if (!add_in_image(m, root, chosen->OffsetToData, &data_off) ||
        !range_ok(m, data_off, sizeof(ImageResourceDataEntry))) {
        teb_set_last_error(1812);
        return false;
    }
    *out = (const ImageResourceDataEntry*)(base + data_off);
    return true;
}

bool resource_find(Module* m, u32 type_id, const char* type_name, u32 name_id,
                   const char* name_name, const ImageResourceDataEntry** out) {
    return resource_find_ex(m, type_id, type_name, name_id, name_name, 0, out);
}

bool resource_root_dir(Module* m, u32* root_off) {
    if (!m || !root_off)
        return false;
    const u8* base = (const u8*)(uptr)m->base;
    if (!base || !range_ok(m, 0, sizeof(DosHeader)))
        return false;
    const DosHeader* dos = (const DosHeader*)base;
    if (dos->e_magic != kDosMagic ||
        !range_ok(m, dos->e_lfanew, 4 + sizeof(FileHeader) + 0x60 + (kResourceDir + 1) * sizeof(DataDirectory)))
        return false;
    const OptionalHeader32* opt =
        (const OptionalHeader32*)(base + dos->e_lfanew + 4 + sizeof(FileHeader));
    if (opt->Magic != kPe32Magic || opt->NumberOfRvaAndSizes <= kResourceDir)
        return false;
    const DataDirectory& dd = opt->DataDir[kResourceDir];
    if (!dd.VirtualAddress)
        return false;
    *root_off = dd.VirtualAddress;
    return true;
}

bool resource_enum_entry(Module* m, u32 dir_off, u32 index, u32* id, char* name,
                         u32 name_cap, u32* child_off, bool* is_dir) {
    u32 root = 0;
    if (!resource_root_dir(m, &root) || !range_ok(m, dir_off, sizeof(ImageResourceDirectory)))
        return false;
    const ImageResourceDirectory* dir =
        (const ImageResourceDirectory*)((const u8*)(uptr)m->base + dir_off);
    u32 total = (u32)dir->NumberOfNamedEntries + dir->NumberOfIdEntries;
    if (index >= total || total > 4096 ||
        !range_ok(m, dir_off + sizeof(ImageResourceDirectory), total * sizeof(ImageResourceDirectoryEntry)))
        return false;
    const ImageResourceDirectoryEntry* entries =
        (const ImageResourceDirectoryEntry*)((const u8*)(uptr)m->base + dir_off +
                                             sizeof(ImageResourceDirectory));
    const ImageResourceDirectoryEntry* e = &entries[index];
    bool named = (e->Name & 0x80000000u) != 0;
    if (named) {
        u32 off = e->Name & 0x7fffffffu;
        u32 name_off = 0;
        if (!add_in_image(m, root, off, &name_off) || !range_ok(m, name_off, sizeof(u16)))
            return false;
        const ResourceDirString* rs =
            (const ResourceDirString*)((const u8*)(uptr)m->base + name_off);
        if (name && name_cap) {
            u32 n = rs->Length < name_cap - 1 ? rs->Length : name_cap - 1;
            if (!range_ok(m, name_off + sizeof(u16), n * sizeof(u16)))
                return false;
            memcpy(name, rs->Name, n * sizeof(u16));
            ((u16*)name)[n] = 0;
        }
        if (id)
            *id = 0x10000u;
    } else {
        if (id)
            *id = e->Name & 0xffff;
        if (name && name_cap)
            name[0] = 0;
    }
    if (child_off)
        *child_off = e->OffsetToData & 0x7fffffffu;
    if (is_dir)
        *is_dir = (e->OffsetToData & 0x80000000u) != 0;
    return true;
}

bool resource_find_dir(Module* m, u32 dir_off, u32 id, const char* name, u32* child_off) {
    u32 root = 0;
    if (!resource_root_dir(m, &root))
        return false;
    u32 entry = 0;
    bool is_dir = false;
    if (!find_in_dir(m, root, dir_off, id, name, &entry, &is_dir) || !is_dir)
        return false;
    if (child_off) {
        if (!add_in_image(m, root, entry & 0x7fffffffu, child_off))
            return false;
    }
    return true;
}

static bool ptr_in_module(Module* m, const void* p, u32 size) {
    uptr v = (uptr)p;
    uptr base = (uptr)m->base;
    return v >= base && v - base <= m->size && size <= m->size - (u32)(v - base);
}

const void* resource_load(Module* m, u32 hrsrc) {
    if (!m || !hrsrc)
        return nullptr;
    const ImageResourceDataEntry* entry = (const ImageResourceDataEntry*)(uptr)hrsrc;
    if (!ptr_in_module(m, entry, sizeof(ImageResourceDataEntry)))
        return nullptr;
    if (!range_ok(m, entry->OffsetToData, entry->Size))
        return nullptr;
    return (const u8*)(uptr)m->base + entry->OffsetToData;
}

u32 resource_size(Module* m, u32 hrsrc) {
    if (!m || !hrsrc)
        return 0;
    const ImageResourceDataEntry* entry = (const ImageResourceDataEntry*)(uptr)hrsrc;
    if (!ptr_in_module(m, entry, sizeof(ImageResourceDataEntry)))
        return 0;
    return entry->Size;
}

static bool resource_find_string(Module* m, u32 id, const u16** out_ptr, u32* out_len) {
    if (!m || !out_ptr || !out_len)
        return false;
    u32 block = (id >> 4) + 1;
    const ImageResourceDataEntry* entry = nullptr;
    if (!resource_find(m, 6, nullptr, block, nullptr, &entry) || !entry)
        return false;
    const u8* data = (const u8*)resource_load(m, (u32)(uptr)entry);
    if (!data)
        return false;
    const u8* end = data + entry->Size;
    u32 index = id & 0xf;
    for (u32 i = 0; i < 16; i++) {
        if (data + 2 > end)
            return false;
        u16 len = *(const u16*)data;
        data += 2;
        if (data + (usize)len * 2 > end)
            return false;
        if (i == index) {
            if (len == 0) {
                teb_set_last_error(1814); // ERROR_RESOURCE_NAME_NOT_FOUND
                return false;
            }
            *out_ptr = (const u16*)data;
            *out_len = len;
            return true;
        }
        data += (usize)len * 2;
    }
    return false;
}

bool resource_load_string(Module* m, u32 id, u16* out, u32 cap, u32* out_len) {
    if (!m || !out || cap == 0)
        return false;
    const u16* ptr = nullptr;
    u32 len = 0;
    if (!resource_find_string(m, id, &ptr, &len))
        return false;
    u32 n = len < cap - 1 ? len : cap - 1;
    memcpy(out, ptr, (usize)n * 2);
    out[n] = 0;
    if (out_len)
        *out_len = n;
    return true;
}

static Module* resolve_module(u32 hmodule) {
    if (!hmodule)
        return module_main();
    return module_find_by_base(hmodule);
}

static void parse_res_id_str(const char* s, u32* id_out, const char** name_out) {
    if (s && s[0] == '#' && s[1] >= '0' && s[1] <= '9') {
        char* end = nullptr;
        unsigned long parsed = strtoul(s + 1, &end, 10);
        if (end && *end == 0 && parsed <= 0xfffful) {
            *id_out = (u32)parsed;
            *name_out = nullptr;
            return;
        }
    }
    *id_out = 0;
    *name_out = s;
}

static void parse_res_id_a(const char* p, u32* id_out, const char** name_out) {
    u32 v = (u32)(uptr)p;
    if (v <= 0xffffu) {
        *id_out = v;
        *name_out = nullptr;
        return;
    }
    parse_res_id_str(p, id_out, name_out);
}

extern "C" {

u32 MEW4GAPI FindResourceExA(u32 hModule, const char* type, const char* name, u16 lang) {
    Module* m = resolve_module(hModule);
    u32 name_id = 0, type_id = 0;
    const char* name_str = nullptr;
    const char* type_str = nullptr;
    parse_res_id_a(name, &name_id, &name_str);
    parse_res_id_a(type, &type_id, &type_str);
    const ImageResourceDataEntry* entry = nullptr;
    if (!resource_find_ex(m, type_id, type_str, name_id, name_str, lang, &entry))
        return 0;
    return (u32)(uptr)entry;
}

u32 MEW4GAPI FindResourceExW(u32 hModule, const u16* type, const u16* name, u16 lang) {
    char n[256] = "", t[256] = "";
    u32 name_id = 0, type_id = 0;
    const char* name_str = nullptr;
    const char* type_str = nullptr;
    if ((u32)(uptr)name > 0xffffu) {
        utf16_to_utf8(name, -1, n, sizeof(n));
        parse_res_id_str(n, &name_id, &name_str);
    } else {
        name_id = (u32)(uptr)name;
    }
    if ((u32)(uptr)type > 0xffffu) {
        utf16_to_utf8(type, -1, t, sizeof(t));
        parse_res_id_str(t, &type_id, &type_str);
    } else {
        type_id = (u32)(uptr)type;
    }
    Module* m = resolve_module(hModule);
    const ImageResourceDataEntry* entry = nullptr;
    if (!resource_find_ex(m, type_id, type_str, name_id, name_str, lang, &entry))
        return 0;
    return (u32)(uptr)entry;
}

u32 MEW4GAPI FindResourceA(u32 hModule, const char* name, const char* type) {
    return FindResourceExA(hModule, type, name, 0);
}

u32 MEW4GAPI FindResourceW(u32 hModule, const u16* name, const u16* type) {
    return FindResourceExW(hModule, type, name, 0);
}

u32 MEW4GAPI LoadResource(u32 hModule, u32 hResInfo) {
    Module* m = resolve_module(hModule);
    const void* p = resource_load(m, hResInfo);
    if (!p)
        teb_set_last_error(6); // ERROR_INVALID_HANDLE
    return (u32)(uptr)p;
}

u32 MEW4GAPI LockResource(u32 hResData) {
    return hResData;
}

u32 MEW4GAPI SizeofResource(u32 hModule, u32 hResInfo) {
    return resource_size(resolve_module(hModule), hResInfo);
}

BOOL MEW4GAPI FreeResource(u32 hResData) {
    (void)hResData;
    return FALSE_;
}

i32 MEW4GAPI LoadStringA(u32 hInstance, u32 id, char* buffer, i32 cap) {
    if (!buffer || cap <= 0)
        return 0;
    u16 wide[1024];
    u32 len = 0;
    if (!resource_load_string(resolve_module(hInstance), id, wide, ARRAY_SIZE(wide), &len)) {
        teb_set_last_error(1814); // ERROR_RESOURCE_NAME_NOT_FOUND
        return 0;
    }
    // The ANSI entry point returns CP_ACP bytes, not UTF-8. In this runtime
    // the active ANSI code page is Windows-1252. Windows truncates to cap-1
    // bytes, always NUL-terminates, and returns the byte count.
    i32 written = 0;
    for (u32 i = 0; i < len && written < cap - 1; ++i) {
        i32 c = unicode::wide_to_codepage(1252, wide[i]);
        buffer[written++] = c < 0 ? '?' : (char)c;
    }
    buffer[written] = 0;
    return written;
}

i32 MEW4GAPI LoadStringW(u32 hInstance, u32 id, u16* buffer, i32 cap) {
    if (!buffer || cap < 0)
        return 0;
    if (cap == 0) {
        const u16* ptr = nullptr;
        u32 len = 0;
        if (!resource_find_string(resolve_module(hInstance), id, &ptr, &len)) {
            teb_set_last_error(1814); // ERROR_RESOURCE_NAME_NOT_FOUND
            return 0;
        }
        *(const u16**)buffer = ptr;
        return (i32)len;
    }
    u32 len = 0;
    if (!resource_load_string(resolve_module(hInstance), id, buffer, (u32)cap, &len)) {
        teb_set_last_error(1814); // ERROR_RESOURCE_NAME_NOT_FOUND
        return 0;
    }
    return (i32)len;
}

} // extern "C"

static const ModuleExport g_resource_exports[] = {
    {"FindResourceA", 0, (void*)(uptr)&FindResourceA, nullptr},
    {"FindResourceW", 0, (void*)(uptr)&FindResourceW, nullptr},
    {"FindResourceExA", 0, (void*)(uptr)&FindResourceExA, nullptr},
    {"FindResourceExW", 0, (void*)(uptr)&FindResourceExW, nullptr},
    {"LoadResource", 0, (void*)(uptr)&LoadResource, nullptr},
    {"LockResource", 0, (void*)(uptr)&LockResource, nullptr},
    {"SizeofResource", 0, (void*)(uptr)&SizeofResource, nullptr},
    {"FreeResource", 0, (void*)(uptr)&FreeResource, nullptr},
};

void resource_init(void) {
    Module* m = module_find("kernel32.dll");
    if (!m)
        return;
    u32 installed = 0;
    for (u32 i = 0; i < ARRAY_SIZE(g_resource_exports); i++)
        installed += module_set_export_fn(m, g_resource_exports[i].name,
                                          g_resource_exports[i].fn);
    Module* u = module_find("user32.dll");
    if (u) {
        installed += module_set_export_fn(u, "LoadStringA", (void*)(uptr)&LoadStringA);
        installed += module_set_export_fn(u, "LoadStringW", (void*)(uptr)&LoadStringW);
    }
    LOG_DEBUG("kernel32/user32: installed %u resource exports", installed);
}
