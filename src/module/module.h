#pragma once

#include "core/common.h"
#include "core/symtab.h"
#include "pe/image.h"

struct ModuleExport {
    const char* name;
    u16 ordinal;
    void* fn;
    const char* forwarder; // "DLL.Func" or "DLL.#123"
};

// Authoritative export ordinal for one named export. The generated manifests
// carry sequential placeholder numbers; per-DLL init functions install the
// real table so imports by ordinal bind to the same function Windows uses.
struct ModuleOrdinal {
    u16 ordinal;
    const char* name;
};

struct ModuleOrdinalEntry {
    u16 ordinal;
    u32 index; // index into Module::exports
};

struct ModuleOrdinalTable {
    ModuleOrdinalEntry* entries;
    u32 count;
};

struct Module {
    char name[128];      // normalized basename, e.g. kernel32.dll
    char path[512];
    u32 base;
    u32 preferred_base; // PE ImageBase before relocation
    u32 size;
    u32 entry_rva;
    bool is_dll;
    bool builtin;
    bool loaded;
    int refcount;
    ModuleExport* exports;
    u32 export_count;
    u32 export_cap;
    // Export name -> index into `exports` (FNV-1a open-addressing hashtable),
    // built on first lookup/mutation and maintained incrementally on add.
    Mew4gSymMap* export_names;
    // Sorted (ordinal -> index) table searched via binary search. Built lazily
    // only when `has_ordinals` is true.
    ModuleOrdinalTable* export_ordinals;
    u16 ordinal_base;
    bool owns_exports;
    // Only modules with a real ordinal table (PE exports, or a builtin that
    // called module_install_ordinals) resolve by ordinal; the placeholders in
    // the generated manifests are not Windows ordinals.
    bool has_ordinals;
    bool external_map;
    bool data_only;      // loaded with LOAD_LIBRARY_AS_DATAFILE / DONT_RESOLVE
    bool pinned;         // GET_MODULE_HANDLE_EX_FLAG_PIN: never unload
    bool unloading;      // last reference dropped; detach/unmap in progress
    // Modules imported by this one, each holding one reference owned by it.
    // Detached with module_take_dependencies() before the module is unloaded.
    Module** deps;
    u32 dep_count;
    u32 dep_cap;
    void* dllmain;
};

void module_init(void);
Module* module_register_builtin(const char* name, const ModuleExport* exports, u32 count,
                                u16 ordinal_base, void* dllmain);
// A new PE module starts with no references: the caller takes one for the
// load, or records it as an import dependency.
Module* module_register_pe(const char* path, u32 base, u32 size, u32 entry_rva, bool is_dll);
void module_unregister(Module* m);
bool module_parse_exports(Module* m, const u8* image, u32 image_size);

// Reference counting for explicitly loaded and imported DLLs. A module with
// no references is marked `unloading` and must be detached and unmapped by the
// loader; further LoadLibrary calls fail until it leaves the registry.
void module_addref(Module* m);
// Drops one reference. Returns the remaining count, or -1 when the module
// already had none (an extra FreeLibrary).
int module_release(Module* m);
void module_pin(Module* m);
bool module_is_pinned(Module* m);
bool module_is_unloading(Module* m);
// Record `dep` as imported by `owner` and take one reference on it. Calling
// this again for the same dependency is a no-op.
bool module_add_dependency(Module* owner, Module* dep);
// Detach the owned dependency list so the owner can release those references
// without holding the module lock across DllMain. Returns a malloc'd array the
// caller frees.
Module** module_take_dependencies(Module* m, u32* count_out);

Module* module_find(const char* name);
Module* module_find_by_base(u32 base);
Module* module_find_containing(u32 addr);
Module* module_main(void);
void module_set_main(Module* m);
// Mark a PE loaded with LOAD_LIBRARY_AS_DATAFILE / DONT_RESOLVE: module_find
// only falls back to such a module when no loaded module matches.
void module_set_data_only(Module* m, bool data_only);

ModuleExport* module_find_export(Module* m, const char* name, u16 ordinal);
// Make `alias` resolve to an already-loaded module. Used for versioned system
// components such as d3dcompiler_XX.dll, where one available file can satisfy
// imports for other versions.
bool module_register_alias(const char* alias, Module* target);
// Force `name` (e.g. "d3d9") to resolve as a real PE from the game search
// path instead of the builtin implementation. Used by the graphics backend
// when it picks the WineD3D DLLs next to the executable.
void module_add_native_override(const char* name);
// Point api-ms-win-* exports at the same-named kernel32/kernelbase/ntdll
// implementation. The generated API-set manifests are identity stubs; real
// Windows API sets forward to those DLLs.
void module_forward_api_sets(void);
void* module_get_proc(Module* m, const char* name, u16 ordinal);
bool module_set_export_fn(Module* m, const char* name, void* fn);
bool module_add_export(Module* m, const char* name, void* fn);
// Replace placeholder ordinals with `table`. Named exports absent from the
// table lose their ordinal, matching DLLs that export those functions by name
// only (or export them at an ordinal this runtime does not implement).
void module_install_ordinals(Module* m, const ModuleOrdinal* table, u32 count);

// Declare that `m`'s export array already carries real ordinals (used by
// builtin modules whose hand-written table was taken from Windows).
void module_mark_ordinals(Module* m);

extern "C" void MEW4GAPI mew4g_unimplemented_stub(void);
// True for the generated ABI-correct placeholders, including forwarded ones.
bool module_is_placeholder(const void* fn);

u32 module_count(void);
Module* module_at(u32 index);

void module_normalize_name(const char* in, char* out, usize out_cap);
