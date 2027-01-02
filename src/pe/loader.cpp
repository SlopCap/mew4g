#include "pe/loader.h"
#include "pe/image.h"
#include "pe/pe_path.h"
#include "config.h"
#include "core/arena.h"
#include "core/fp_state.h"
#include "core/guest_thread.h"
#include "core/log.h"
#include "core/teb.h"
#include "loader/asi_loader.h"
#include "win32/ntdll_compat.h"
#include "win32/ghost_storage.h"
#include "vfs/vfs.h"
#include "win32/kernel32.h"

#include <fcntl.h>
#include <limits.h>
#include <unistd.h>
#include <sys/stat.h>
#include <errno.h>
#include <strings.h>
#include <sys/mman.h>

#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000
#endif

constexpr u32 kDllProcessAttach = 1;
constexpr u32 kDllProcessDetach = 0;
constexpr u32 kDllThreadAttach = 2;
constexpr u32 kDllThreadDetach = 3;

struct DelayImportDescriptor {
    u32 grAttrs;
    u32 rvaDLLName;
    u32 rvaHmod;
    u32 rvaIAT;
    u32 rvaINT;
    u32 rvaBoundIAT;
    u32 rvaUnloadIAT;
    u32 dwTimeStamp;
};

static char g_search_dirs[32][512];
static u32 g_search_dir_count = 0;
static u32 g_import_depth = 0;

// Serializes explicit loads and unloads, like the Windows loader lock. It is
// recursive because DllMain can load or free other libraries, and because a
// dependency loaded inside a load re-enters the loader.
static mew4g_mutex_t g_loader_lock;
static mew4g_once_t g_loader_lock_once = MEW4G_ONCE_INIT;

static void loader_lock_init(void) {
    mew4g_mutex_init(&g_loader_lock, 1);
}

static void loader_lock(void) {
    mew4g_once(&g_loader_lock_once, loader_lock_init);
    mew4g_mutex_lock(&g_loader_lock);
}

static void loader_unlock(void) {
    mew4g_mutex_unlock(&g_loader_lock);
}

void loader_api_lock(void) {
    loader_lock();
}

void loader_api_unlock(void) {
    loader_unlock();
}

void loader_init(void) {
    g_search_dir_count = 0;
}

void loader_add_search_dir(const char* dir) {
    if (!dir || !*dir || g_search_dir_count >= ARRAY_SIZE(g_search_dirs))
        return;
    for (u32 i = 0; i < g_search_dir_count; i++) {
        if (strcmp(g_search_dirs[i], dir) == 0)
            return;
    }
    usize n = strlen(dir);
    if (n >= sizeof(g_search_dirs[0]))
        n = sizeof(g_search_dirs[0]) - 1;
    memcpy(g_search_dirs[g_search_dir_count], dir, n);
    g_search_dirs[g_search_dir_count][n] = 0;
    g_search_dir_count++;
    LOG_DEBUG("loader: search dir %s", dir);
}

static u8* read_file(const char* path, usize* out_size) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        LOG_DEBUG("loader: open %s failed: %s", path, strerror(errno));
        return nullptr;
    }
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size <= 0) {
        close(fd);
        return nullptr;
    }
    usize size = (usize)st.st_size;
    u8* data = (u8*)malloc(size);
    if (!data) {
        close(fd);
        return nullptr;
    }
    usize off = 0;
    while (off < size) {
        ssize_t n = read(fd, data + off, size - off);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            free(data);
            close(fd);
            return nullptr;
        }
        if (n == 0)
            break;
        off += (usize)n;
    }
    close(fd);
    if (off != size) {
        free(data);
        return nullptr;
    }
    *out_size = size;
    return data;
}


static Module* load_image(const char* path, u8* raw, usize raw_size, bool as_dll,
                          bool data_only, char* err, usize err_cap);
static Module* load_library_with_fallback(const char* name, bool data_only, bool add_ref);
static void notify_module(Module* m, u32 reason, u32 reserved = 0);
static bool unload_module(Module* m, int depth);
static void release_modules(Module** deps, u32 count, int depth);

// Resolve a module for an import or forwarder. A newly mapped module starts
// with no references; the caller records the import dependency, which takes
// that reference, or adds one itself for an ownerless lookup.
static Module* find_or_load_module(const char* name) {
    Module* m = module_find(name);
    if (m) {
        asi_loader_notify_loaded(m->name);
        return m;
    }
    if (g_import_depth > 64) {
        LOG_ERROR("loader: import recursion too deep at %s", name);
        return nullptr;
    }
    g_import_depth++;
    m = load_library_with_fallback(name, false, false);
    g_import_depth--;
    if (m)
        asi_loader_notify_loaded(m->name);
    return m;
}

static void* resolve_forwarder(const char* fwd, int depth, Module* importer);

static void* resolve_export(Module* m, const char* name, u16 ordinal, int depth,
                            Module* importer) {
    ModuleExport* e = module_find_export(m, name, ordinal);
    if (!e || !e->fn) {
        if (e && e->forwarder)
            return resolve_forwarder(e->forwarder, depth, importer);
        if (name)
            LOG_WARN("loader: unresolved export %s!%s", m->name, name);
        else
            LOG_WARN("loader: unresolved export %s!#%u", m->name, ordinal);
        return nullptr;
    }
    if (e->forwarder)
        return resolve_forwarder(e->forwarder, depth, importer);
    if (module_is_placeholder(e->fn)) {
        if (name)
            LOG_WARN("loader: unimplemented export %s!%s", m->name, name);
        else
            LOG_WARN("loader: unimplemented export %s!#%u%s%s%s", m->name, ordinal,
                     e->name ? " (" : "", e->name ? e->name : "", e->name ? ")" : "");
    }
    return e->fn;
}

static void release_module_ref(Module* m, int depth);

static void* resolve_forwarder(const char* fwd, int depth, Module* importer) {
    if (depth > 32 || !fwd) {
        LOG_ERROR("loader: forwarder recursion for %s", fwd ? fwd : "(null)");
        return nullptr;
    }
    const char* dot = strrchr(fwd, '.');
    if (!dot) {
        LOG_ERROR("loader: malformed forwarder '%s'", fwd);
        return nullptr;
    }
    char dll[128];
    usize dn = (usize)(dot - fwd);
    if (dn >= sizeof(dll))
        dn = sizeof(dll) - 1;
    memcpy(dll, fwd, dn);
    dll[dn] = 0;
    const char* fn = dot + 1;
    // The forward target must stay mapped for as long as the importing module
    // uses the resolved address. For GetProcAddress (importer == nullptr), only
    // take a reference if the target was freshly loaded so repeated lookups do
    // not leak refcounts.
    bool already_loaded = (module_find(dll) != nullptr);
    Module* target = find_or_load_module(dll);
    if (!target) {
        LOG_WARN("loader: unresolved forwarder %s", fwd);
        return nullptr;
    }
    if (importer) {
        if (!module_add_dependency(importer, target)) {
            LOG_ERROR("loader: cannot record forwarder dependency %s", dll);
            return nullptr;
        }
    } else if (!already_loaded) {
        module_addref(target);
    }
    void* result;
    if (*fn == '#') {
        u32 ord = (u32)strtoul(fn + 1, nullptr, 10);
        result = resolve_export(target, nullptr, (u16)ord, depth + 1, importer);
    } else {
        result = resolve_export(target, fn, 0, depth + 1, importer);
    }
    if (!result) {
        LOG_WARN("loader: unresolved forwarder %s", fwd);
        if (!importer && !already_loaded)
            release_module_ref(target, depth + 1);
    }
    return result;
}

// GOG Galaxy's GHOST_API.DLL goes inert without a running Galaxy client, so
// GhostRemoteStorage cannot see or write the game's savegames. Bind our
// VFS-backed implementation at import time when the Galaxy shim is enabled.
static void* resolve_import(Module* dll, const char* dll_name, const char* name,
                            u16 ordinal, Module* importer) {
    if (name && dll_name && strcasecmp(dll_name, "ghost_api.dll") == 0 &&
        strcasecmp(name, "GhostRemoteStorage") == 0) {
        if (void* shim = ghost_remote_storage_fn())
            return shim;
    }
    return resolve_export(dll, name, ordinal, 0, importer);
}

static bool resolve_imports(u8* image, const PeImage* pe, Module* self) {
    if (pe->opt->NumberOfRvaAndSizes <= kDirImport)
        return true;
    const DataDirectory& dd = pe->opt->DataDir[kDirImport];
    if (!dd.VirtualAddress)
        return true;
    if (dd.VirtualAddress >= pe->image_size || dd.Size > pe->image_size - dd.VirtualAddress) {
        LOG_ERROR("loader: import directory out of range");
        return false;
    }

    u32 limit = dd.Size ? dd.Size : (pe->image_size - dd.VirtualAddress);
    u32 pos = 0;
    u32 import_count = 0;
    while (pos + sizeof(ImportDescriptor) <= limit) {
        const ImportDescriptor* desc = (const ImportDescriptor*)(image + dd.VirtualAddress + pos);
        if (desc->Name == 0)
            break;
        if (desc->Name >= pe->image_size || desc->FirstThunk >= pe->image_size) {
            LOG_ERROR("loader: malformed import descriptor");
            return false;
        }
        const char* dll_name = (const char*)(image + desc->Name);
        Module* dll = find_or_load_module(dll_name);
        if (!dll) {
            LOG_ERROR("loader: cannot load import DLL '%s'", dll_name);
            return false;
        }
        if (!MEW4G_BUILTIN_MSVCRT && dll->builtin && strcasecmp(dll->name, "msvcrt.dll") == 0) {
            LOG_ERROR("loader: %s requires msvcrt.dll, but no real msvcrt.dll is present",
                      self ? self->name : "<module>");
            return false;
        }
        // Recorded before binding so a later failure rolls the reference (and
        // a freshly loaded dependency) back.
        if (self ? !module_add_dependency(self, dll) : false) {
            LOG_ERROR("loader: cannot record dependency on %s", dll_name);
            return false;
        }

        u32 oft = desc->OriginalFirstThunk ? desc->OriginalFirstThunk : desc->FirstThunk;
        if (oft >= pe->image_size) {
            LOG_ERROR("loader: import thunk out of range for %s", dll_name);
            return false;
        }
        u32* thunks = (u32*)(image + oft);
        u32* iat = (u32*)(image + desc->FirstThunk);
        for (u32 i = 0;; i++) {
            u32 limit = pe->image_size - oft;
            if (i * 4 + 4 > limit || desc->FirstThunk + i * 4 + 4 > pe->image_size)
                break;
            u32 thunk = thunks[i];
            if (!thunk)
                break;
            void* fn;
            if (thunk & 0x80000000u) {
                u16 ord = (u16)(thunk & 0xffff);
                fn = resolve_import(dll, dll_name, nullptr, ord, self);
            } else {
                u32 nrva = thunk & 0x7fffffffu;
                if (nrva + 2 >= pe->image_size) {
                    LOG_ERROR("loader: import name out of range");
                    return false;
                }
                const char* name = (const char*)(image + nrva + 2);
                fn = resolve_import(dll, dll_name, name, 0, self);
            }
            if (!fn) {
                LOG_ERROR("loader: required import from %s is missing", dll_name);
                return false;
            }
            iat[i] = (u32)(uptr)fn;
            import_count++;
        }
        pos += sizeof(ImportDescriptor);
    }

    if (pe->opt->NumberOfRvaAndSizes > kDirDelayImport) {
        const DataDirectory& ddd = pe->opt->DataDir[kDirDelayImport];
        if (ddd.VirtualAddress && ddd.Size)
            LOG_WARN("loader: delay-load imports present (not yet bound)");
    }
    LOG_DEBUG("loader: bound %u imports for %s", import_count,
              self ? self->name : "(image)");
    return true;
}

static bool resolve_delay_imports(u8* image, const PeImage* pe, Module* self) {
    if (pe->opt->NumberOfRvaAndSizes <= kDirDelayImport)
        return true;
    const DataDirectory& dd = pe->opt->DataDir[kDirDelayImport];
    if (!dd.VirtualAddress || dd.Size < sizeof(DelayImportDescriptor))
        return true;
    if (dd.VirtualAddress >= pe->image_size || dd.Size > pe->image_size - dd.VirtualAddress) {
        LOG_ERROR("loader: delay import directory out of range");
        return false;
    }
    u32 base = (u32)(uptr)image;
    u32 pos = 0;
    u32 bound = 0;
    u32 failed = 0;
    while (pos <= dd.Size - sizeof(DelayImportDescriptor)) {
        const DelayImportDescriptor* desc =
            (const DelayImportDescriptor*)(image + dd.VirtualAddress + pos);
        if (!desc->grAttrs && !desc->rvaDLLName && !desc->rvaIAT && !desc->rvaINT)
            break;
        bool rva = (desc->grAttrs & 1) != 0;
        auto to_rva = [&](u32 v) -> u32 {
            if (!v)
                return 0;
            if (rva)
                return v;
            if (v >= base && v - base < pe->image_size)
                return v - base;
            if (v >= pe->image_base && v - pe->image_base < pe->image_size)
                return v - pe->image_base;
            return 0xffffffffu;
        };
        u32 name_rva = to_rva(desc->rvaDLLName);
        u32 iat_rva = to_rva(desc->rvaIAT);
        u32 int_rva = to_rva(desc->rvaINT);
        u32 hmod_rva = to_rva(desc->rvaHmod);
        if (!int_rva)
            int_rva = iat_rva;
        if (name_rva >= pe->image_size || iat_rva >= pe->image_size ||
            int_rva >= pe->image_size) {
            LOG_WARN("loader: malformed delay import descriptor");
            failed++;
            pos += sizeof(DelayImportDescriptor);
            continue;
        }
        const char* dll_name = (const char*)(image + name_rva);
        Module* dll = find_or_load_module(dll_name);
        if (!dll) {
            LOG_WARN("loader: delay-load DLL '%s' not found; leaving unbound", dll_name);
            failed++;
            pos += sizeof(DelayImportDescriptor);
            continue;
        }
        if (!MEW4G_BUILTIN_MSVCRT && dll->builtin && strcasecmp(dll->name, "msvcrt.dll") == 0) {
            LOG_WARN("loader: %s delay-loads msvcrt.dll, but no real msvcrt.dll is present; leaving unbound",
                     self ? self->name : "<module>");
            failed++;
            pos += sizeof(DelayImportDescriptor);
            continue;
        }
        if (self ? !module_add_dependency(self, dll) : false) {
            LOG_ERROR("loader: cannot record delay dependency on %s", dll_name);
            return false;
        }
        if (desc->rvaHmod && hmod_rva <= pe->image_size - 4)
            *(u32*)(image + hmod_rva) = dll->base;
        u32* thunks = (u32*)(image + int_rva);
        u32* iat = (u32*)(image + iat_rva);
        for (u32 i = 0;; i++) {
            if (int_rva + i * 4 + 4 > pe->image_size ||
                iat_rva + i * 4 + 4 > pe->image_size)
                break;
            u32 thunk = thunks[i];
            if (!thunk)
                break;
            void* fn = nullptr;
            if (thunk & 0x80000000u) {
                fn = resolve_import(dll, dll_name, nullptr, (u16)(thunk & 0xffff), self);
            } else {
                u32 nrva = rva ? (thunk & 0x7fffffffu) : to_rva(thunk);
                if (nrva >= pe->image_size || pe->image_size - nrva <= 2)
                    break;
                fn = resolve_import(dll, dll_name, (const char*)(image + nrva + 2), 0, self);
            }
            if (fn) {
                iat[i] = (u32)(uptr)fn;
                bound++;
            }
        }
        pos += sizeof(DelayImportDescriptor);
    }
    if (bound || failed)
        LOG_DEBUG("loader: bound %u delay imports (%u descriptors failed) for %s", bound,
                  failed, self ? self->name : "(image)");
    return true;
}

// Images are mapped either inside the guest arena or at their preferred base
// outside it, so TLS directory addresses must be validated against the module
// extent instead of the arena range.
static bool in_image(u32 base, u32 size, u32 addr, u32 len) {
    if (addr < base)
        return false;
    u32 off = addr - base;
    return off < size && len <= size - off;
}

// Give a module with an IMAGE_TLS_DIRECTORY a static TLS index and a
// per-thread block slot. The PE linker normally emits base relocations for the
// directory's VAs; the fixup fallback handles images mapped away from their
// preferred base by runtimes that do not.
static void register_module_tls(u32 base, const PeImage* pe) {
    if (pe->opt->NumberOfRvaAndSizes <= kDirTls)
        return;
    u32 tls_rva = pe->opt->DataDir[kDirTls].VirtualAddress;
    if (!tls_rva)
        return;
    if (tls_rva >= pe->image_size || sizeof(TlsDirectory32) > pe->image_size - tls_rva)
        return;
    TlsDirectory32* tls = (TlsDirectory32*)(uptr)(base + tls_rva);

    u32 delta = base - pe->image_base;
    u32 start = tls->StartAddressOfRawData;
    u32 end = tls->EndAddressOfRawData;
    if (start && end && end > start) {
        u32 raw_len = end - start;
        if (!in_image(base, pe->image_size, start, raw_len)) {
            if (delta && in_image(base, pe->image_size, start + delta, raw_len)) {
                start += delta;
                end += delta;
            } else {
                return;
            }
        }
    } else {
        start = 0;
        end = 0;
    }

    u32 index_ptr = tls->AddressOfIndex;
    if (index_ptr && !in_image(base, pe->image_size, index_ptr, 4)) {
        if (delta && in_image(base, pe->image_size, index_ptr + delta, 4))
            index_ptr += delta;
        else
            index_ptr = 0;
    }

    if (teb_register_tls_module(base, start, end, tls->SizeOfZeroFill,
                                tls->Characteristics, index_ptr, !pe->is_dll))
        LOG_DEBUG("loader: static TLS registered for %08x", base);
}

static void run_tls_callbacks(u32 base, u32 size, u32 tls_rva, u32 reason, u32 reserved = 0) {
    if (tls_rva >= size || sizeof(TlsDirectory32) > size - tls_rva)
        return;
    TlsDirectory32* tls = (TlsDirectory32*)(uptr)(base + tls_rva);
    u32 cb = tls->AddressOfCallBacks;
    if (!in_image(base, size, cb, 4))
        return;
    u32* p = (u32*)(uptr)cb;
    for (u32 i = 0; i < 64 && in_image(base, size, (u32)(uptr)p, 4) && *p; i++, p++) {
        u32 fn = *p;
        if (!in_image(base, size, fn, 1))
            continue;
        typedef u32(MEW4GAPI *TlsCallback)(u32, u32, u32);
        LOG_DEBUG("loader: TLS callback %08x reason=%u", fn, reason);
        GuestCallFp fp;
        ((TlsCallback)(uptr)fn)(base, reason, reserved);
    }
}

// Run the module's TLS callbacks followed by DllMain (for DLLs) with the same
// reason. Executables have no DllMain, but their TLS callbacks still receive
// thread attach/detach and process detach notifications.
static void notify_module(Module* m, u32 reason, u32 reserved) {
    if (!m || !m->loaded || m->builtin || !m->base || m->data_only)
        return;
    const DosHeader* dos = (const DosHeader*)(uptr)m->base;
    if (dos->e_magic != kDosMagic)
        return;
    const OptionalHeader32* opt =
        (const OptionalHeader32*)((const u8*)dos + dos->e_lfanew + 4 + sizeof(FileHeader));
    if (opt->Magic != kPe32Magic)
        return;
    if (opt->NumberOfRvaAndSizes > kDirTls) {
        u32 tls_rva = opt->DataDir[kDirTls].VirtualAddress;
        if (tls_rva)
            run_tls_callbacks(m->base, m->size, tls_rva, reason, reserved);
    }
    if (m->is_dll && m->entry_rva && m->entry_rva < m->size) {
        typedef u32(MEW4GAPI *DllMain)(u32, u32, u32);
        DllMain dllmain = (DllMain)(uptr)(m->base + m->entry_rva);
        LOG_DEBUG("loader: DllMain(%s) reason=%u", m->name, reason);
        GuestCallFp fp;
        dllmain(m->base, reason, reserved);
    }
}

// Modules are notified in load order on attach and reverse load order on
// detach, as on Windows. The snapshot keeps the order stable when a DllMain
// loads or frees another library.
static Module** snapshot_modules(u32* count_out) {
    u32 count = module_count();
    *count_out = 0;
    if (!count)
        return nullptr;
    Module** mods = (Module**)malloc((usize)count * sizeof(Module*));
    if (!mods)
        return nullptr;
    for (u32 i = 0; i < count; i++)
        mods[i] = module_at(i);
    *count_out = count;
    return mods;
}

static void notify_thread_detach_for(TEB* target, void* arg) {
    Module* m = (Module*)arg;
    TEB* current = teb_current();
    if (!m || !current || !target || target == current)
        return;
    u32 saved_slots[64];
    u32 saved_exp = current->tls_expansion_slots;
    u32 saved_ptr = current->tls_pointer;
    memcpy(saved_slots, current->tls_slots, sizeof(saved_slots));
    memcpy(current->tls_slots, target->tls_slots, sizeof(saved_slots));
    current->tls_expansion_slots = target->tls_expansion_slots;
    current->tls_pointer = target->tls_pointer;
    notify_module(m, kDllThreadDetach);
    // Propagate any TlsSetValue(slot, 0) / expansion writes back to target
    // before restoring the calling thread's own TLS state.
    memcpy(target->tls_slots, current->tls_slots, sizeof(saved_slots));
    target->tls_expansion_slots = current->tls_expansion_slots;
    memcpy(current->tls_slots, saved_slots, sizeof(saved_slots));
    current->tls_expansion_slots = saved_exp;
    current->tls_pointer = saved_ptr;
}

// Drop the last reference: detach, retire static TLS, unregister, unmap, and
// then release the modules this one imported. Called without any loader lock
// held, because DllMain can load or free other libraries.
static bool unload_module(Module* m, int depth) {
    if (!m || depth > 32) {
        LOG_ERROR("loader: dependency recursion too deep while unloading");
        return false;
    }
    u32 dep_count = 0;
    Module** deps = module_take_dependencies(m, &dep_count);
    notify_module(m, kDllThreadDetach);
    teb_for_each_bound_thread(notify_thread_detach_for, m);
    ntdll_notify_dll_load(m, false);
    notify_module(m, kDllProcessDetach);
    teb_unregister_tls_module(m->base);
    u32 base = m->base;
    u32 size = m->size;
    bool external = m->external_map;
    char name[128];
    memcpy(name, m->name, sizeof(name));
    module_unregister(m);
    if (external)
        munmap((void*)(uptr)base, size);
    else
        arena_free(&g_arena, (void*)(uptr)base, size);
    LOG_DEBUG("loader: unloaded %s (%08x, %u dependencies)", name, base, dep_count);
    release_modules(deps, dep_count, depth + 1);
    free(deps);
    return true;
}

static void release_module_ref(Module* m, int depth) {
    if (!m)
        return;
    if (module_release(m) != 0)
        return;
    if (!m->is_dll || m->builtin || m->pinned)
        return;
    unload_module(m, depth);
}

static void release_modules(Module** deps, u32 count, int depth) {
    for (u32 i = 0; i < count; i++)
        release_module_ref(deps[i], depth);
}

// Undo a partially loaded image: it never got a successful DllMain, so it
// only needs its TLS registration, registry entry and mapping removed. Its
// import references are released last, which can unload dependencies.
static void rollback_image(Module* m, u8* image, bool external, const PeImage* pe) {
    u32 dep_count = 0;
    Module** deps = module_take_dependencies(m, &dep_count);
    teb_unregister_tls_module(m->base);
    module_unregister(m);
    if (external)
        munmap(image, pe->image_size);
    else
        arena_free(&g_arena, image, pe->image_size);
    release_modules(deps, dep_count, 1);
    free(deps);
}

bool loader_free_library(Module* m) {
    if (!m)
        return false;
    loader_lock();
    int left = module_release(m);
    if (left < 0) {
        loader_unlock();
        return false;
    }
    if (left > 0) {
        loader_unlock();
        return true;
    }
    // Builtins and pinned modules stay resident even at zero references.
    if (!m->is_dll || m->builtin || m->pinned) {
        loader_unlock();
        return true;
    }
    bool ok = unload_module(m, 0);
    loader_unlock();
    return ok;
}

static u32 g_process_detaching;

void loader_thread_attach(void) {
    if (__atomic_load_n(&g_process_detaching, __ATOMIC_ACQUIRE))
        return;
    loader_lock();
    u32 count = 0;
    Module** mods = snapshot_modules(&count);
    for (u32 i = 0; i < count; i++) {
        Module* m = mods[i];
        if (m && !module_is_unloading(m))
            notify_module(m, kDllThreadAttach);
    }
    free(mods);
    loader_unlock();
}

void loader_thread_detach(void) {
    if (__atomic_load_n(&g_process_detaching, __ATOMIC_ACQUIRE))
        return;
    loader_lock();
    u32 count = 0;
    Module** mods = snapshot_modules(&count);
    for (u32 i = count; i-- > 0;) {
        Module* m = mods[i];
        if (m && !module_is_unloading(m))
            notify_module(m, kDllThreadDetach);
    }
    free(mods);
    loader_unlock();
}

void loader_process_detach(void) {
    if (__atomic_exchange_n(&g_process_detaching, 1u, __ATOMIC_ACQ_REL))
        return;
    // DllMain needs a bound TEB; a host thread that never entered the runtime
    // has no guest context to notify.
    if (!teb_current()) {
        LOG_DEBUG("loader: process detach without a guest thread");
        return;
    }
    // Snapshot under the loader lock, then release it before invoking
    // DLL_PROCESS_DETACH: a DLL whose detach waits on a worker thread would
    // otherwise AB-BA deadlock if that thread tries to enter the loader.
    loader_lock();
    u32 count = 0;
    Module** mods = snapshot_modules(&count);
    loader_unlock();
    for (u32 i = count; i-- > 0;) {
        Module* m = mods[i];
        if (!m || module_is_unloading(m))
            continue;
        notify_module(m, kDllProcessDetach, 1);
    }
    free(mods);
    LOG_DEBUG("loader: process detach complete");
}

bool loader_run_exe(Module* m, int argc, char** argv) {
    (void)argc;
    (void)argv;
    if (!m || m->is_dll)
        return false;
    PEB* peb = teb_peb();
    if (peb)
        peb->image_base_address = m->base;

    const PeImage* pe = nullptr;
    (void)pe;
    // TLS callbacks need the image headers. They are still mapped at m->base.
    const DosHeader* dos = (const DosHeader*)(uptr)m->base;
    if (dos->e_magic == kDosMagic) {
        const OptionalHeader32* opt =
            (const OptionalHeader32*)((const u8*)dos + dos->e_lfanew + 4 + sizeof(FileHeader));
        if (opt->Magic == kPe32Magic && opt->NumberOfRvaAndSizes > kDirTls) {
            u32 tls_rva = opt->DataDir[kDirTls].VirtualAddress;
            if (tls_rva)
                run_tls_callbacks(m->base, m->size, tls_rva,
                                  kDllProcessAttach);
        }
    }

    if (!m->entry_rva) {
        LOG_WARN("loader: %s has no entry point", m->name);
        return true;
    }
    u32 entry = m->base + m->entry_rva;
    LOG_DEBUG("loader: entering %s at %08x", m->name, entry);
    typedef int(MEW4GCDECL *GuestEntry)(void);
    int rc;
    {
        GuestCallFp fp;
        rc = ((GuestEntry)(uptr)entry)();
    }
    LOG_DEBUG("loader: %s entry returned %d", m->name, rc);
    return true;
}

static Module* load_image(const char* path, u8* raw, usize raw_size, bool as_dll,
                          bool data_only, char* err, usize err_cap) {
    PeImage pe;
    if (!pe_parse(raw, raw_size, &pe, err, err_cap)) {
        LOG_ERROR("loader: %s: %s", path, err);
        return nullptr;
    }
    if (pe.is_dll != as_dll)
        LOG_DEBUG("loader: %s header says dll=%d (requested %d)", path, pe.is_dll, as_dll);

    u32 preferred = pe.image_base;
    u32 preferred_in_arena = 0;
    bool external = false;
    uptr arena_limit = arena_end();
    if (preferred >= kArenaBase && preferred <= arena_limit &&
        pe.image_size <= arena_limit - preferred)
        preferred_in_arena = preferred;

    u8* image = nullptr;
    if (preferred_in_arena) {
        image = (u8*)arena_alloc(&g_arena, pe.image_size, 0x10000, preferred_in_arena,
                                 PROT_READ | PROT_WRITE | PROT_EXEC);
    }
    if (!image && preferred && !preferred_in_arena) {
        void* p = mmap((void*)(uptr)preferred, pe.image_size,
                       PROT_READ | PROT_WRITE | PROT_EXEC,
                       MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
        if (p != MAP_FAILED) {
            if ((uptr)p == (uptr)preferred) {
                image = (u8*)p;
                external = true;
            } else {
                munmap(p, pe.image_size);
            }
        }
    }
    if (!image) {
        image = (u8*)arena_alloc(&g_arena, pe.image_size, 0x10000, 0,
                                 PROT_READ | PROT_WRITE | PROT_EXEC);
    }
    if (!image) {
        LOG_ERROR("loader: cannot map %s (size %08x)", path, pe.image_size);
        return nullptr;
    }
    u32 base = (u32)(uptr)image;
    LOG_DEBUG("loader: mapped %s at %08x (preferred %08x, size %08x%s)", path, base,
             pe.image_base, pe.image_size, external ? ", external" : "");

    memset(image, 0, pe.image_size);
    u32 hdr_copy = pe.headers_size;
    if (hdr_copy > raw_size)
        hdr_copy = (u32)raw_size;
    memcpy(image, raw, hdr_copy);

    for (u32 i = 0; i < pe.section_count; i++) {
        const SectionHeader* s = &pe.sections[i];
        if (s->VirtualAddress >= pe.image_size) {
            LOG_WARN("loader: section %u exceeds SizeOfImage; skipping", i);
            continue;
        }
        // The file-backed portion includes FileAlignment padding beyond
        // SizeOfRawData / VirtualSize. Windows maps file-backed sections in
        // FileAlignment-rounded chunks, and some executables place code in
        // that trailing slack (e.g. GTAIV.exe entry point).
        u32 available = pe.image_size - s->VirtualAddress;
        for (u32 j = 0; j < pe.section_count; j++) {
            u32 next = pe.sections[j].VirtualAddress;
            if (next > s->VirtualAddress && next - s->VirtualAddress < available)
                available = next - s->VirtualAddress;
        }
        u32 file_align = (pe.opt && pe.opt->FileAlignment >= 0x200 &&
                          (pe.opt->FileAlignment & (pe.opt->FileAlignment - 1)) == 0)
                             ? pe.opt->FileAlignment
                             : 0x200u;
        u32 copy = s->SizeOfRawData;
        if (copy > 0) {
            u64 aligned = ((u64)copy + file_align - 1u) & ~(u64)(file_align - 1u);
            copy = aligned > available ? available : (u32)aligned;
        }
        if (copy > available)
            copy = available;
        if (s->PointerToRawData < raw_size) {
            usize file_available = raw_size - s->PointerToRawData;
            if (copy > file_available)
                copy = (u32)file_available;
            if (copy)
                memcpy(image + s->VirtualAddress, raw + s->PointerToRawData, copy);
        }
    }

    if (!pe_apply_relocations(image, &pe, base)) {
        LOG_ERROR("loader: %s cannot be relocated to %08x", path, base);
        if (external) munmap(image, pe.image_size);
        else arena_free(&g_arena, image, pe.image_size);
        return nullptr;
    }

    Module* m = module_register_pe(path, base, pe.image_size, pe.entry_rva, pe.is_dll);
    if (!m) {
        if (external) munmap(image, pe.image_size);
        else arena_free(&g_arena, image, pe.image_size);
        return nullptr;
    }
    m->external_map = external;
    m->preferred_base = pe.image_base;
    module_set_data_only(m, data_only);
    // Publish the exe as main before resolving imports so GetModuleHandleA(NULL)
    // returns the exe base inside dependency DllMains. The Juiced DFEngine
    // DllMain warns about ASLR (and shows a MessageBox) when this returns 0.
    if (!as_dll && !data_only) {
        module_set_main(m);
        if (PEB* peb = teb_peb())
            peb->image_base_address = base;
    }
    if (!module_parse_exports(m, image, pe.image_size)) {
        LOG_ERROR("loader: failed to parse exports for %s", path);
        rollback_image(m, image, external, &pe);
        return nullptr;
    }

    // Windows allocates a module's static TLS index when the image is mapped,
    // before its imports (and their DllMain/TlsAlloc calls) are processed.
    // Registering after import resolution handed index 0 to the CRT and the
    // executable got index 7, while the exe's own switched TLS access is
    // compiled against index 0.
    if (!data_only)
        register_module_tls(base, &pe);

    if (!data_only) {
        if (!resolve_imports(image, &pe, m)) {
            LOG_ERROR("loader: failed to resolve imports for %s", path);
            rollback_image(m, image, external, &pe);
            return nullptr;
        }
        if (!resolve_delay_imports(image, &pe, m)) {
            LOG_WARN("loader: delay-load binding incomplete for %s", path);
        }
    }

    if (!data_only && pe.is_dll) {
        if (pe.opt->NumberOfRvaAndSizes > kDirTls) {
            u32 tls_rva = pe.opt->DataDir[kDirTls].VirtualAddress;
            if (tls_rva)
                run_tls_callbacks(base, pe.image_size, tls_rva,
                                  kDllProcessAttach, 0);
        }
        if (pe.entry_rva && pe.entry_rva < pe.image_size) {
            typedef u32(MEW4GAPI *DllMain)(u32, u32, u32);
            DllMain dllmain = (DllMain)(uptr)(base + pe.entry_rva);
            LOG_DEBUG("loader: DllMain %s", path);
            u32 ok;
            {
                GuestCallFp fp;
                ok = dllmain(base, 1, 0);
            }
            if (!ok) {
                if (strcasecmp(m->name, "fmodex.dll") == 0 ||
                    strcasecmp(m->name, "fmod_event.dll") == 0
#ifndef MEW4G_NO_GALAXY
                    // The optional GOG Galaxy overlay/social SDK expects a full
                    // Crypt32/HTTP stack and fails DllMain under mew4g; the game
                    // itself is DRM-free and continues without Galaxy, so keep
                    // the module mapped for ghost_api.dll and its importers.
                    || strcasecmp(m->name, "galaxy.dll") == 0 ||
                    strcasecmp(m->name, "ghost_api.dll") == 0
#endif
                    ) {
                    LOG_WARN("loader: ignoring %s DllMain failure (optional component)", m->name);
                } else {
                    LOG_ERROR("loader: DllMain failed for %s", path);
                    notify_module(m, kDllProcessDetach);
                    rollback_image(m, image, external, &pe);
                    return nullptr;
                }
            }
        }
        ntdll_notify_dll_load(m, true);
    }
    return m;
}

static bool pe_path_lookup_module(const char* name, char* out, usize cap) {
    if (pe_path_lookup(name, out, cap))
        return true;
    const char* base = name;
    for (const char* p = name; *p; p++) {
        if (*p == '/' || *p == '\\')
            base = p + 1;
    }
    if (strchr(base, '.'))
        return false;
    char with_ext[1024];
    int n = snprintf(with_ext, sizeof(with_ext), "%s.dll", name);
    if (n <= 0 || (usize)n >= sizeof(with_ext))
        return false;
    return pe_path_lookup(with_ext, out, cap);
}

Module* loader_load_exe(const char* path) {
    // VS2015+ CRT startup (used by the Juiced DFEngine) reads
    // PEB->ProcessParameters->Flags during DllMain. Allocate it before
    // any guest code runs; kernel32_set_command_line fills in the
    // real command line afterwards.
    kernel32_ensure_process_params();
    usize size = 0;
    u8* raw = read_file(path, &size);
    if (!raw) {
        LOG_ERROR("loader: cannot read executable '%s'", path);
        return nullptr;
    }
    char err[256] = {};
    Module* m = load_image(path, raw, size, false, false, err, sizeof(err));
    free(raw);
    if (m) {
        module_addref(m);
        module_set_main(m);
        PEB* peb = teb_peb();
        if (peb)
            peb->image_base_address = m->base;
        asi_loader_process_ready();
    }
    return m;
}

static bool path_exists(const char* p) {
    return access(p, R_OK) == 0;
}

// `add_ref` distinguishes an explicit load from import resolution: imports get
// their reference from the importing module's dependency list instead.
static Module* load_library_internal(const char* name, bool data_only, bool exact,
                                     bool add_ref) {
    if (!name || !*name)
        return nullptr;
    char norm[128];
    module_normalize_name(name, norm, sizeof(norm));
    Module* m = module_find(name);
    if (m && (!exact || strcasecmp(m->name, norm) == 0)) {
        if (module_is_unloading(m))
            return nullptr;
        if (!m->data_only || data_only) {
            if (add_ref)
                module_addref(m);
            return m;
        }
    }

    // MEW4G_PE_PATH is queried first for every DLL/EXE load, regardless of
    // whether the caller passed a bare name, a relative path or an absolute
    // Windows path. Only when it does not contain the file do we fall back to
    // the VFS and the normal DLL search order.
    char pe_file[PATH_MAX];
    bool pe_found = pe_path_lookup_module(name, pe_file, sizeof(pe_file));
    if (!pe_found && strcmp(norm, name) != 0)
        pe_found = pe_path_lookup(norm, pe_file, sizeof(pe_file));
    if (pe_found) {
        usize pe_size = 0;
        u8* pe_raw = read_file(pe_file, &pe_size);
        if (pe_raw) {
            char err[256] = {};
            Module* pe_mod = load_image(pe_file, pe_raw, pe_size, true,
                                        data_only, err, sizeof(err));
            free(pe_raw);
            if (pe_mod) {
                if (add_ref)
                    module_addref(pe_mod);
                LOG_DEBUG("loader: %s loaded from MEW4G_PE_PATH (%s)", name, pe_file);
                return pe_mod;
            }
        }
        LOG_DEBUG("loader: MEW4G_PE_PATH candidate %s failed; falling back", pe_file);
    }

    bool has_sep = strchr(name, '/') != nullptr || strchr(name, '\\') != nullptr;
    bool is_abs = name[0] == '/' || (name[0] && name[1] == ':') || name[0] == '\\';
    if (is_abs || has_sep) {
        char host[1024];
        if (vfs_resolve(name, host, sizeof(host), false)) {
            usize size = 0;
            u8* raw = read_file(host, &size);
            if (raw) {
                char err[256] = {};
                Module* nm = load_image(host, raw, size, true, data_only, err, sizeof(err));
                free(raw);
                if (nm && add_ref)
                    module_addref(nm);
                return nm;
            }
        }
        if (is_abs)
            return nullptr;
    }

    char rel_name[512];
    usize rlen = strlen(name);
    if (rlen >= sizeof(rel_name))
        rlen = sizeof(rel_name) - 1;
    for (usize k = 0; k < rlen; k++)
        rel_name[k] = name[k] == '\\' ? '/' : name[k];
    rel_name[rlen] = 0;

    char path[1024];
    for (u32 i = 0; i < g_search_dir_count; i++) {
        const char* variants[4] = {rel_name, norm, nullptr, nullptr};
        char alt[512];
        char upper[512];
        // Also try the original name with .dll appended if it has no extension.
        const char* base_part = strrchr(rel_name, '/');
        base_part = base_part ? base_part + 1 : rel_name;
        bool has_dot = strchr(base_part, '.') != nullptr;
        if (!has_dot && rlen + 4 < sizeof(alt)) {
            memcpy(alt, rel_name, rlen);
            memcpy(alt + rlen, ".dll", 5);
            variants[2] = alt;
        }
        const char* src_upper = variants[2] ? variants[2] : rel_name;
        usize un = strlen(src_upper);
        if (un < sizeof(upper)) {
            for (usize k = 0; k < un; k++) {
                char c = src_upper[k];
                upper[k] = (c >= 'a' && c <= 'z') ? (char)(c - 'a' + 'A') : c;
            }
            upper[un] = 0;
            variants[3] = upper;
        }
        for (u32 v = 0; v < 4; v++) {
            if (!variants[v])
                continue;
            snprintf(path, sizeof(path), "%s/%s", g_search_dirs[i], variants[v]);
            if (!path_exists(path)) {
                char ci[1024];
                if (vfs_case_insensitive_lookup(path, ci, sizeof(ci)) && path_exists(ci)) {
                    usize clen = strlen(ci);
                    if (clen >= sizeof(path))
                        continue;
                    memcpy(path, ci, clen + 1);
                } else {
                    continue;
                }
            }
            usize size = 0;
            u8* raw = read_file(path, &size);
            if (!raw)
                continue;
            char err[256] = {};
            Module* nm = load_image(path, raw, size, true, data_only, err, sizeof(err));
            free(raw);
            if (nm) {
                if (add_ref)
                    module_addref(nm);
                return nm;
            }
        }
    }
#ifndef MEW4G_NO_GALAXY
    // The GOG Galaxy shim also provides ghost_api.dll itself. Use it when
    // the game's own GHOST_API.DLL is absent or failed to load.
    if (strcasecmp(norm, "ghost_api.dll") == 0) {
        ghost_api_register_builtin();
        Module* fb = module_find(norm);
        if (fb) {
            if (add_ref)
                module_addref(fb);
            LOG_INFO("loader: using builtin ghost_api.dll shim");
            return fb;
        }
    }
#endif
    LOG_DEBUG("loader: library '%s' not found", name);
    return nullptr;
}

// Versioned system components such as d3dcompiler_XX.dll are interchangeable
// for import resolution: one available build can satisfy another version's
// imports. Prefer the exact version, then the newest available one.
static bool d3dcompiler_version_of(const char* norm, int* out) {
    static const char prefix[] = "d3dcompiler_";
    const usize plen = sizeof(prefix) - 1;
    if (strncasecmp(norm, prefix, plen) != 0)
        return false;
    const char* p = norm + plen;
    int value = 0;
    int digits = 0;
    while (*p >= '0' && *p <= '9') {
        value = value * 10 + (*p - '0');
        p++;
        digits++;
    }
    if (digits < 2 || strcasecmp(p, ".dll") != 0)
        return false;
    *out = value;
    return true;
}

// Windows API sets are versioned: api-ms-win-<component>-l1-<contract>-<ver>.
// mew4g only registers a subset of contract versions. Resolve an unknown API
// set to any registered module with the same component (ignoring the
// "-obsolete-" marker), then to kernelbase/kernel32. This mirrors the API-set
// redirection the Windows loader performs and keeps dynamically loaded
// modern components (MSVC 2015+ CRT, GOG Galaxy, etc.) working.
static bool api_set_component(const char* name, char* out, usize cap) {
    static const char prefix[] = "api-ms-win-";
    const usize plen = sizeof(prefix) - 1;
    if (strncasecmp(name, prefix, plen) != 0)
        return false;
    const char* p = name + plen;
    const char* end = nullptr;
    for (const char* q = p; *q; q++) {
        if ((q[0] == '-') && ((q[1] == 'l' && q[2] >= '0' && q[2] <= '9') ||
                              (q[1] == 'L' && q[2] >= '0' && q[2] <= '9'))) {
            if (q[3] == '-') {
                end = q;
                break;
            }
        }
    }
    if (!end)
        return false;
    usize n = (usize)(end - p);
    if (n >= cap)
        n = cap - 1;
    usize w = 0;
    for (usize i = 0; i < n; i++) {
        if (strncasecmp(p + i, "-obsolete", 9) == 0 && (i + 9 == n || p[i + 9] == '-')) {
            i += 9;
            if (i < n && p[i] == '-')
                continue;
            if (i >= n)
                break;
        }
        out[w++] = p[i];
    }
    out[w] = 0;
    return w != 0;
}

static Module* api_set_fallback(const char* norm) {
    char want[128];
    if (!api_set_component(norm, want, sizeof(want)))
        return nullptr;

    Module* best = nullptr;
    for (u32 i = 0; i < module_count(); i++) {
        Module* m = module_at(i);
        if (!m || !m->name[0])
            continue;
        char have[128];
        if (!api_set_component(m->name, have, sizeof(have)))
            continue;
        if (strcasecmp(have, want) != 0)
            continue;
        if (!best || strcasecmp(m->name, best->name) > 0)
            best = m;
    }
    if (!best)
        best = module_find("kernelbase.dll");
    if (!best)
        best = module_find("kernel32.dll");
    if (!best)
        return nullptr;
    module_register_alias(norm, best);
    LOG_DEBUG("loader: %s resolved via API-set fallback to %s", norm, best->name);
    return best;
}

static bool warn_missing_once(const char* norm) {
    static char warned[64][128];
    static u32 warned_count = 0;
    for (u32 i = 0; i < warned_count; i++) {
        if (strcasecmp(warned[i], norm) == 0)
            return false;
    }
    if (warned_count < 64) {
        usize n = strlen(norm);
        if (n >= sizeof(warned[0]))
            n = sizeof(warned[0]) - 1;
        memcpy(warned[warned_count], norm, n);
        warned[warned_count][n] = 0;
        warned_count++;
    }
    return true;
}

static Module* load_library_with_fallback(const char* name, bool data_only, bool add_ref) {
    if (!name)
        return nullptr;
    Module* m = load_library_internal(name, data_only, false, add_ref);
    if (m)
        return m;

    char norm[128] = {0};
    module_normalize_name(name, norm, sizeof(norm));
    int requested = 0;
    if (!d3dcompiler_version_of(norm, &requested)) {
        if (strncasecmp(norm, "api-ms-win-", 11) == 0) {
            Module* fb = api_set_fallback(norm);
            if (fb && add_ref)
                module_addref(fb);
            return fb;
        }
        if (!data_only && warn_missing_once(norm))
            LOG_WARN("loader: LoadLibrary('%s') not found", name);
        return nullptr;
    }

    for (int v = 47; v >= 33; v--) {
        if (v == requested)
            continue;
        char cand[64];
        snprintf(cand, sizeof(cand), "d3dcompiler_%d.dll", v);
        Module* alt = load_library_internal(cand, data_only, false, add_ref);
        if (alt) {
            module_register_alias(norm, alt);
            LOG_DEBUG("loader: %s satisfied by %s", norm, alt->name);
            return alt;
        }
    }
    if (warn_missing_once(norm)) {
        LOG_WARN("loader: %s not found (no d3dcompiler_33..47.dll available); "
                 "HLSL shader compilation will fail",
                 norm);
    }
    return nullptr;
}

Module* loader_load_library(const char* name) {
    loader_lock();
    Module* m = load_library_with_fallback(name, false, true);
    loader_unlock();
    if (m)
        asi_loader_notify_loaded(m->name);
    return m;
}

Module* loader_load_library_exact(const char* name) {
    loader_lock();
    Module* m = load_library_internal(name, false, true, true);
    loader_unlock();
    if (m)
        asi_loader_notify_loaded(m->name);
    return m;
}

Module* loader_load_library_ex(const char* name, u32 flags) {
    // DONT_RESOLVE_DLL_REFERENCES (0x1), LOAD_LIBRARY_AS_DATAFILE (0x2),
    // LOAD_LIBRARY_AS_IMAGE_RESOURCE (0x20), LOAD_LIBRARY_AS_DATAFILE_EXCLUSIVE (0x40)
    bool data_only = (flags & (1u | 2u | 0x20u | 0x40u)) != 0;
    loader_lock();
    Module* m = load_library_with_fallback(name, data_only, true);
    loader_unlock();
    if (m && !data_only)
        asi_loader_notify_loaded(m->name);
    return m;
}

void* loader_get_proc(const char* module_name, const char* name, u16 ordinal) {
    loader_lock();
    Module* m = module_find(module_name);
    if (!m)
        m = load_library_with_fallback(module_name, false, true);
    void* fn = m ? resolve_export(m, name, ordinal, 0, nullptr) : nullptr;
    loader_unlock();
    return fn;
}

const void* loader_rebase_image_pointer(const void* ptr) {
    if (!ptr)
        return ptr;
    u32 addr = (u32)(uptr)ptr;
    // A pointer in a live guest mapping is already relocated; a mapped host
    // pointer (for example a loader string literal) is not an image address.
    if (arena_readable(&g_arena, ptr, 1) || module_find_containing(addr))
        return ptr;
    void* page = (void*)(uptr)(addr & ~0xfffu);
    if (msync(page, 0x1000, MS_ASYNC) == 0)
        return ptr;
    for (u32 i = 0; i < module_count(); i++) {
        Module* m = module_at(i);
        if (!m || !m->preferred_base || m->preferred_base == m->base)
            continue;
        if (addr < m->preferred_base || addr - m->preferred_base >= m->size)
            continue;
        u32 rebased = m->base + (addr - m->preferred_base);
        if (arena_readable(&g_arena, (const void*)(uptr)rebased, 1) ||
            module_find_containing(rebased))
            return (const void*)(uptr)rebased;
    }
    return ptr;
}

void loader_dump_modules(void) {
    LOG_INFO("modules (%u):", module_count());
    for (u32 i = 0; i < module_count(); i++) {
        Module* m = module_at(i);
        LOG_INFO("  %-24s base=%08x size=%08x %s", m->name, m->base, m->size,
                 m->builtin ? "builtin" : "pe");
    }
}
