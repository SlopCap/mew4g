// Forwarders for the D3DCompiler entry points that DXVK's D3D10 layer needs.
//
// DXVK's D3D10 implementation delegates HLSL compilation and shader reflection
// to the external d3dcompiler DLL: the game reflects several thousand
// precompiled DXBC blobs (input layouts, constant buffers) and compiles a
// handful of shaders at runtime. mew4g does not ship a compiler, so load the
// user-provided native Microsoft d3dcompiler_47.dll from the prefix and call
// its exports. Wine's builtin d3dcompiler cannot be used: it depends on
// wined3d/vkd3d-shader internals and Wine's ucrtbase.
//
// If the DLL is missing every entry point reports E_NOTIMPL, which keeps titles
// that never touch the compiler working as before. The loader treats
// d3dcompiler_<ver>.dll as a versioned family and satisfies a missing
// d3dcompiler_47.dll from another installed release; the forwarders reject
// that substitute and stay disabled unless the actual PE was loaded.

#include "win32/crt_extras.h"
#include "core/common.h"
#include "core/fp_state.h"
#include "core/log.h"
#include "core/sync.h"
#include "module/module.h"
#include "pe/loader.h"

namespace {

constexpr i32 kNotImpl = (i32)0x80004001;

// kernel32 builtins (defined in win32/kernel32.cpp).
extern "C" void* MEW4GAPI GetProcAddress(u32 module, const char* name);

const char* const kCompilerPaths[] = {
    "C:\\windows\\system32\\d3dcompiler_47.dll",
    "d3dcompiler_47.dll",
};

// Bypass the family fallback and its aliases when searching for the native PE.
u32 load_actual(const char* path) {
    Module* m = loader_load_library_exact(path);
    return m && !m->builtin ? m->base : 0;
}

mew4g_mutex_t g_compiler_lock = MEW4G_MUTEX_INITIALIZER;

void* compiler_proc(const char* name) {
    static u32 module = 0;
    static bool attempted = false;
    mew4g_mutex_lock(&g_compiler_lock);
    if (!attempted) {
        crt_extras_install();
        for (const char* path : kCompilerPaths) {
            module = load_actual(path);
            if (module) {
                LOG_DEBUG("d3dcompiler: loaded %s at %08x", path, module);
                break;
            }
        }
        if (!module)
            LOG_WARN("d3dcompiler: no native d3dcompiler_47.dll; shader compile/reflect disabled");
        attempted = true;
    }
    u32 mod = module;
    mew4g_mutex_unlock(&g_compiler_lock);
    if (!mod)
        return nullptr;
    return (void*)(uptr)GetProcAddress(mod, name);
}

typedef i32(MEW4GAPI* CompileFn)(const char*, usize, const char*, const void*, void*,
                                 const char*, const char*, u32, u32, void**, void**);
typedef i32(MEW4GAPI* ReflectFn)(const void*, usize, const void*, void**);
typedef i32(MEW4GAPI* CreateBlobFn)(usize, void**);
typedef i32(MEW4GAPI* SignatureBlobFn)(const void*, usize, void**);
typedef i32(MEW4GAPI* DisassembleFn)(const void*, usize, u32, const char*, void**);
typedef i32(MEW4GAPI* PreprocessFn)(const char*, usize, const char*, const void*, void*,
                                    void**, void**);

template <typename Fn>
Fn resolve(const char* name) {
    return (Fn)compiler_proc(name);
}

} // namespace

extern "C" {

i32 MEW4GAPI D3DCompile(const char* src, usize src_size, const char* name,
                        const void* defines, void* include, const char* entry,
                        const char* target, u32 flags1, u32 flags2,
                        void** code, void** errors) {
    CompileFn fn = resolve<CompileFn>("D3DCompile");
    if (!fn) {
        if (code) *code = nullptr;
        if (errors) *errors = nullptr;
        return kNotImpl;
    }
    GuestCallFp fp;
    return fn(src, src_size, name, defines, include, entry, target, flags1, flags2,
              code, errors);
}

i32 MEW4GAPI D3DReflect(const void* data, usize size, const void* iid,
                        void** reflector) {
    ReflectFn fn = resolve<ReflectFn>("D3DReflect");
    if (!fn) {
        if (reflector) *reflector = nullptr;
        return kNotImpl;
    }
    if (reflector)
        *reflector = nullptr;
    GuestCallFp fp;
    return fn(data, size, iid, reflector);
}

i32 MEW4GAPI D3DCreateBlob(usize size, void** blob) {
    CreateBlobFn fn = resolve<CreateBlobFn>("D3DCreateBlob");
    if (!fn) {
        if (blob) *blob = nullptr;
        return kNotImpl;
    }
    GuestCallFp fp;
    return fn(size, blob);
}

i32 MEW4GAPI D3DGetInputSignatureBlob(const void* data, usize size, void** blob) {
    SignatureBlobFn fn = resolve<SignatureBlobFn>("D3DGetInputSignatureBlob");
    if (!fn) {
        if (blob) *blob = nullptr;
        return kNotImpl;
    }
    GuestCallFp fp;
    return fn(data, size, blob);
}

i32 MEW4GAPI D3DGetOutputSignatureBlob(const void* data, usize size, void** blob) {
    SignatureBlobFn fn = resolve<SignatureBlobFn>("D3DGetOutputSignatureBlob");
    if (!fn) {
        if (blob) *blob = nullptr;
        return kNotImpl;
    }
    GuestCallFp fp;
    return fn(data, size, blob);
}

i32 MEW4GAPI D3DDisassemble(const void* data, usize size, u32 flags,
                            const char* comments, void** disassembly) {
    DisassembleFn fn = resolve<DisassembleFn>("D3DDisassemble");
    if (!fn) {
        if (disassembly) *disassembly = nullptr;
        return kNotImpl;
    }
    GuestCallFp fp;
    return fn(data, size, flags, comments, disassembly);
}

i32 MEW4GAPI D3DPreprocess(const char* src, usize src_size, const char* name,
                           const void* defines, void* include, void** text,
                           void** errors) {
    PreprocessFn fn = resolve<PreprocessFn>("D3DPreprocess");
    if (!fn) {
        if (text) *text = nullptr;
        if (errors) *errors = nullptr;
        return kNotImpl;
    }
    GuestCallFp fp;
    return fn(src, src_size, name, defines, include, text, errors);
}

} // extern "C"
