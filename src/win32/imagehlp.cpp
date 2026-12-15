// imagehlp.dll: legacy crash-dump / stack-walk API.
//
// Ubiart titles (Rayman Origins) link imagehlp for the old dbghelp-style
// symbol walking API. mew4g has no symbol store, so every query reports "no
// symbol" and the walkers fail cleanly; UnDecorateSymbolName just echoes the
// input. The module has to exist for the executable to load at all.

#include "win32/win32.h"
#include "core/fp_state.h"
#include "core/log.h"
#include "core/strings.h"
#include "core/teb.h"
#include "module/module.h"

#include <string.h>

namespace {

u32 g_sym_options;

} // namespace

extern "C" u32 MEW4GAPI CreateDirectoryA(const char* path, void* sa);
extern "C" BOOL MEW4GAPI SymGetLineFromAddr64(u32 process, u64 address, u32* displacement,
                                              void* line);
extern "C" BOOL MEW4GAPI SymGetModuleInfo64(u32 process, u64 address, void* info);

extern "C" {

BOOL MEW4GAPI SymInitialize(u32 process, const char* search_path, BOOL invade) {
    (void)process;
    (void)search_path;
    (void)invade;
    return TRUE_;
}

BOOL MEW4GAPI SymInitializeW(u32 process, const u16* search_path, BOOL invade) {
    char path[1024];
    path[0] = 0;
    if (search_path)
        utf16_to_utf8(search_path, -1, path, sizeof(path));
    return SymInitialize(process, search_path ? path : nullptr, invade);
}

BOOL MEW4GAPI SymCleanup(u32 process) {
    (void)process;
    return TRUE_;
}

u32 MEW4GAPI SymSetOptions(u32 options) {
    g_sym_options = options;
    return g_sym_options;
}

u32 MEW4GAPI SymGetOptions(void) {
    return g_sym_options;
}

static char g_search_path[1024];

BOOL MEW4GAPI SymSetSearchPath(u32 process, const char* path) {
    (void)process;
    g_search_path[0] = 0;
    if (path)
        strncpy(g_search_path, path, sizeof(g_search_path) - 1);
    return TRUE_;
}

BOOL MEW4GAPI SymGetSearchPath(u32 process, char* path, u32 len) {
    (void)process;
    if (!path || !len) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    u32 n = (u32)strlen(g_search_path);
    if (n >= len) {
        memcpy(path, g_search_path, len - 1);
        path[len - 1] = 0;
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return FALSE_;
    }
    memcpy(path, g_search_path, n + 1);
    return TRUE_;
}

u32 MEW4GAPI SymLoadModule(u32 process, u32 file, const char* image_name,
                           const char* module_name, u32 base, u32 size) {
    (void)process;
    (void)file;
    (void)image_name;
    (void)module_name;
    (void)base;
    (void)size;
    return 0;
}

BOOL MEW4GAPI SymUnloadModule64(u32 process, u64 base) {
    (void)process;
    (void)base;
    return TRUE_;
}

BOOL MEW4GAPI SymGetLineFromAddrW64(u32 process, u64 address, u32* displacement,
                                    void* line) {
    return SymGetLineFromAddr64(process, address, displacement, line);
}

BOOL MEW4GAPI SymGetModuleInfoW64(u32 process, u64 address, void* info) {
    return SymGetModuleInfo64(process, address, info);
}

BOOL MEW4GAPI SymGetTypeInfo(u32 process, u64 module_base, u32 type_id, u32 info,
                             void* data) {
    (void)process;
    (void)module_base;
    (void)type_id;
    (void)info;
    (void)data;
    return FALSE_;
}

BOOL MEW4GAPI SymEnumSymbols(u32 process, u64 module_base, const char* mask,
                             void* callback, void* context) {
    (void)process;
    (void)module_base;
    (void)mask;
    (void)callback;
    (void)context;
    return FALSE_;
}

BOOL MEW4GAPI SymSetContext(u32 process, void* stack_frame, void* context) {
    (void)process;
    (void)stack_frame;
    (void)context;
    return TRUE_;
}

BOOL MEW4GAPI MakeSureDirectoryPathExists(const char* path) {
    if (!path)
        return FALSE_;
    // Create every directory in the guest path; an already existing one is
    // fine, matching the documented behaviour.
    char tmp[1024];
    strncpy(tmp, path, sizeof(tmp) - 1);
    tmp[sizeof(tmp) - 1] = 0;
    for (char* p = tmp + 1; *p; p++) {
        if (*p == '\\' || *p == '/') {
            char saved = *p;
            *p = 0;
            // A bare drive spec ("C:") is not a directory to create.
            bool is_drive = tmp[1] == ':' && tmp[2] == 0;
            if (!is_drive && !CreateDirectoryA(tmp, nullptr) &&
                teb_get_last_error() != 183 /* ERROR_ALREADY_EXISTS */) {
                *p = saved;
                return FALSE_;
            }
            *p = saved;
        }
    }
    return TRUE_;
}

typedef BOOL(MEW4GAPI* EnumLoadedModulesCallback)(const char* name, u64 base, u32 size,
                                                 void* context);

BOOL MEW4GAPI EnumerateLoadedModules64(u32 process, void* callback, void* context) {
    (void)process;
    EnumLoadedModulesCallback cb = (EnumLoadedModulesCallback)callback;
    if (!cb)
        return FALSE_;
    for (u32 i = 0; i < module_count(); i++) {
        Module* m = module_at(i);
        if (!m || !m->base)
            continue;
        BOOL cont;
        {
            GuestCallFp fp;
            cont = cb(m->name, (u64)m->base, m->size, context);
        }
        if (!cont)
            return TRUE_;
    }
    return TRUE_;
}

u32 MEW4GAPI SymGetModuleBase(u32 process, u32 address) {
    (void)process;
    (void)address;
    return 0;
}

void* MEW4GAPI SymFunctionTableAccess(u32 process, u32 address) {
    (void)process;
    (void)address;
    return nullptr;
}

BOOL MEW4GAPI StackWalk(u32 machine, u32 process, u32 thread, void* frame, void* context,
                        void* read_memory, void* function_table_access,
                        void* get_module_base, void* translate_address) {
    (void)machine; (void)process; (void)thread; (void)frame; (void)context;
    (void)read_memory; (void)function_table_access; (void)get_module_base;
    (void)translate_address;
    return FALSE_;
}

BOOL MEW4GAPI SymGetLineFromAddr(u32 process, u32 address, u32* displacement, void* line) {
    (void)process;
    (void)address;
    if (displacement)
        *displacement = 0;
    (void)line;
    return FALSE_;
}

BOOL MEW4GAPI SymGetSymFromAddr(u32 process, u32 address, u32* displacement, void* symbol) {
    (void)process;
    (void)address;
    if (displacement)
        *displacement = 0;
    (void)symbol;
    return FALSE_;
}

// dbghelp's newer symbol API. mew4g has no symbol store, so report "no
// symbol" the same way the legacy SymGetSymFromAddr variants do.
BOOL MEW4GAPI SymFromAddr(u32 process, u64 address, u64* displacement, void* symbol) {
    (void)process;
    (void)address;
    if (displacement)
        *displacement = 0;
    (void)symbol;
    return FALSE_;
}

BOOL MEW4GAPI SymFromAddrW(u32 process, u64 address, u64* displacement, void* symbol) {
    return SymFromAddr(process, address, displacement, symbol);
}

BOOL MEW4GAPI SymGetModuleInfo(u32 process, u32 address, void* info) {
    (void)process;
    (void)address;
    (void)info;
    return FALSE_;
}

u32 MEW4GAPI UnDecorateSymbolName(const char* name, char* output, u32 max_length,
                                 u32 flags) {
    (void)flags;
    if (!name || !output || max_length == 0)
        return 0;
    u32 n = (u32)strlen(name);
    if (n >= max_length)
        n = max_length - 1;
    memcpy(output, name, n);
    output[n] = 0;
    return n;
}

struct ApiVersion {
    u16 MajorVersion;
    u16 MinorVersion;
    u16 Revision;
    u16 Reserved;
};

static ApiVersion g_api_version = {4, 0, 0, 0};

ApiVersion* MEW4GAPI ImagehlpApiVersion(void) {
    return &g_api_version;
}

// dbghelp.dll 64-bit variants. Addresses are guest 32-bit values, but the
// DWORD64 parameters occupy two stack slots, so keep the wide prototypes.
u64 MEW4GAPI SymGetModuleBase64(u32 process, u64 address) {
    (void)process;
    (void)address;
    return 0;
}

void* MEW4GAPI SymFunctionTableAccess64(u32 process, u64 address) {
    (void)process;
    (void)address;
    return nullptr;
}

BOOL MEW4GAPI SymGetLineFromAddr64(u32 process, u64 address, u32* displacement,
                                   void* line) {
    (void)process;
    (void)address;
    (void)line;
    if (displacement)
        *displacement = 0;
    return FALSE_;
}

BOOL MEW4GAPI SymGetSymFromAddr64(u32 process, u64 address, u64* displacement,
                                  void* symbol) {
    (void)process;
    (void)address;
    (void)symbol;
    if (displacement)
        *displacement = 0;
    return FALSE_;
}

BOOL MEW4GAPI SymGetModuleInfo64(u32 process, u64 address, void* info) {
    (void)process;
    (void)address;
    (void)info;
    return FALSE_;
}

u64 MEW4GAPI SymLoadModule64(u32 process, u32 file, const char* image_name,
                             const char* module_name, u64 base, u32 size) {
    (void)process; (void)file; (void)image_name; (void)module_name; (void)base;
    (void)size;
    return 0;
}

BOOL MEW4GAPI StackWalk64(u32 machine, u32 process, u32 thread, void* frame,
                          void* context, void* read_memory, void* function_table_access,
                          void* get_module_base, void* translate_address) {
    (void)machine; (void)process; (void)thread; (void)frame; (void)context;
    (void)read_memory; (void)function_table_access; (void)get_module_base;
    (void)translate_address;
    return FALSE_;
}

BOOL MEW4GAPI MiniDumpWriteDump(u32 process, u32 pid, u32 file, u32 dump_type,
                                void* exception, void* user, void* callback) {
    (void)process; (void)pid; (void)file; (void)dump_type; (void)exception; (void)user;
    (void)callback;
    return FALSE_;
}

u32 MEW4GAPI ReportFault(void* exception_pointers, u32 options) {
    (void)exception_pointers;
    (void)options;
    return 0; // frrvOk: report handled, let the caller continue
}

BOOL MEW4GAPI ImageEnumerateCertificates(u32 file_handle, u16 type_filter,
                                         u32* cert_count, u32* indices, u32 index_count) {
    (void)file_handle;
    (void)type_filter;
    (void)indices;
    (void)index_count;
    if (cert_count)
        *cert_count = 0;
    return TRUE_;
}

BOOL MEW4GAPI ImageGetCertificateData(u32 file_handle, u32 cert_index,
                                      void* certificate, u32* required_length) {
    (void)file_handle;
    (void)cert_index;
    (void)certificate;
    if (required_length)
        *required_length = 0;
    teb_set_last_error(87); // ERROR_INVALID_PARAMETER
    return FALSE_;
}

BOOL MEW4GAPI ImageGetCertificateHeader(u32 file_handle, u32 cert_index, void* header) {
    (void)file_handle;
    (void)cert_index;
    (void)header;
    teb_set_last_error(87); // ERROR_INVALID_PARAMETER
    return FALSE_;
}

} // extern "C"

static const ModuleExport g_imagehlp_exports[] = {
    {"SymInitialize", 0, (void*)(uptr)&SymInitialize, nullptr},
    {"SymCleanup", 0, (void*)(uptr)&SymCleanup, nullptr},
    {"SymSetOptions", 0, (void*)(uptr)&SymSetOptions, nullptr},
    {"SymGetOptions", 0, (void*)(uptr)&SymGetOptions, nullptr},
    {"SymGetModuleBase", 0, (void*)(uptr)&SymGetModuleBase, nullptr},
    {"SymFunctionTableAccess", 0, (void*)(uptr)&SymFunctionTableAccess, nullptr},
    {"StackWalk", 0, (void*)(uptr)&StackWalk, nullptr},
    {"SymGetLineFromAddr", 0, (void*)(uptr)&SymGetLineFromAddr, nullptr},
    {"SymGetSymFromAddr", 0, (void*)(uptr)&SymGetSymFromAddr, nullptr},
    {"SymGetModuleInfo", 0, (void*)(uptr)&SymGetModuleInfo, nullptr},
    {"UnDecorateSymbolName", 0, (void*)(uptr)&UnDecorateSymbolName, nullptr},
    {"ImagehlpApiVersion", 0, (void*)(uptr)&ImagehlpApiVersion, nullptr},
    {"ImageEnumerateCertificates", 0, (void*)(uptr)&ImageEnumerateCertificates, nullptr},
    {"ImageGetCertificateData", 0, (void*)(uptr)&ImageGetCertificateData, nullptr},
    {"ImageGetCertificateHeader", 0, (void*)(uptr)&ImageGetCertificateHeader, nullptr},
};

static const ModuleExport g_dbghelp_exports[] = {
    {"SymInitialize", 0, (void*)(uptr)&SymInitialize, nullptr},
    {"SymCleanup", 0, (void*)(uptr)&SymCleanup, nullptr},
    {"SymGetOptions", 0, (void*)(uptr)&SymGetOptions, nullptr},
    {"SymSetOptions", 0, (void*)(uptr)&SymSetOptions, nullptr},
    {"SymFromAddr", 0, (void*)(uptr)&SymFromAddr, nullptr},
    {"SymFromAddrW", 0, (void*)(uptr)&SymFromAddrW, nullptr},
    {"SymGetModuleBase64", 0, (void*)(uptr)&SymGetModuleBase64, nullptr},
    {"SymFunctionTableAccess64", 0, (void*)(uptr)&SymFunctionTableAccess64, nullptr},
    {"SymGetLineFromAddr64", 0, (void*)(uptr)&SymGetLineFromAddr64, nullptr},
    {"SymGetSymFromAddr64", 0, (void*)(uptr)&SymGetSymFromAddr64, nullptr},
    {"SymGetModuleInfo64", 0, (void*)(uptr)&SymGetModuleInfo64, nullptr},
    {"SymLoadModule64", 0, (void*)(uptr)&SymLoadModule64, nullptr},
    {"StackWalk64", 0, (void*)(uptr)&StackWalk64, nullptr},
    {"MiniDumpWriteDump", 0, (void*)(uptr)&MiniDumpWriteDump, nullptr},
    {"SymInitializeW", 0, (void*)(uptr)&SymInitializeW, nullptr},
    {"SymSetSearchPath", 0, (void*)(uptr)&SymSetSearchPath, nullptr},
    {"SymGetSearchPath", 0, (void*)(uptr)&SymGetSearchPath, nullptr},
    {"SymLoadModule", 0, (void*)(uptr)&SymLoadModule, nullptr},
    {"SymUnloadModule64", 0, (void*)(uptr)&SymUnloadModule64, nullptr},
    {"SymGetLineFromAddrW64", 0, (void*)(uptr)&SymGetLineFromAddrW64, nullptr},
    {"SymGetModuleInfoW64", 0, (void*)(uptr)&SymGetModuleInfoW64, nullptr},
    {"SymGetTypeInfo", 0, (void*)(uptr)&SymGetTypeInfo, nullptr},
    {"SymEnumSymbols", 0, (void*)(uptr)&SymEnumSymbols, nullptr},
    {"SymSetContext", 0, (void*)(uptr)&SymSetContext, nullptr},
    {"MakeSureDirectoryPathExists", 0, (void*)(uptr)&MakeSureDirectoryPathExists, nullptr},
    {"EnumerateLoadedModules64", 0, (void*)(uptr)&EnumerateLoadedModules64, nullptr},
};

static void install_module_exports(const char* module_name, const ModuleExport* exports,
                                  u32 count) {
    Module* m = module_find(module_name);
    if (!m)
        return;
    for (u32 i = 0; i < count; i++) {
        if (!module_set_export_fn(m, exports[i].name, exports[i].fn))
            module_add_export(m, exports[i].name, exports[i].fn);
    }
}

void imagehlp_init(void) {
    module_register_builtin("imagehlp.dll", g_imagehlp_exports,
                            (u32)ARRAY_SIZE(g_imagehlp_exports), 0, nullptr);
    install_module_exports("dbghelp.dll", g_dbghelp_exports,
                           (u32)ARRAY_SIZE(g_dbghelp_exports));
}

void faultrep_init(void) {
    static const ModuleExport exports[] = {
        {"ReportFault", 0, (void*)(uptr)&ReportFault, nullptr},
    };
    install_module_exports("faultrep.dll", exports, (u32)ARRAY_SIZE(exports));
}
