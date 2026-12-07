#include <windows.h>
#include <objbase.h>

#ifdef FAIL_AFTER_DEPENDENCY
// Supply a PE static TLS directory even in this no-CRT fixture.
static DWORD tls_index;
static char tls_template[4] = {1, 2, 3, 4};
const IMAGE_TLS_DIRECTORY32 _tls_used = {
    (DWORD)tls_template, (DWORD)(tls_template + sizeof(tls_template)),
    (DWORD)&tls_index, 0, 0, 0
};
#endif

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved) {
    (void)inst;
    (void)reserved;
#ifdef FAIL_AFTER_DEPENDENCY
    if (reason == DLL_PROCESS_ATTACH) {
        HMODULE dep = LoadLibraryA("plugin.dll");
        if (dep)
            FreeLibrary(dep);
        return FALSE;
    }
#else
    (void)reason;
#endif
    return TRUE;
}

__declspec(dllexport) int __cdecl add(int a, int b) {
    return a + b;
}

#ifndef FAIL_AFTER_DEPENDENCY
static HRESULT WINAPI factory_query(IClassFactory* self, REFIID iid, void** out) {
    (void)iid; if (!out) return E_POINTER; *out = self; return S_OK;
}
static ULONG WINAPI factory_ref(IClassFactory* self) { (void)self; return 1; }
static HRESULT WINAPI factory_create(IClassFactory* self, IUnknown* outer, REFIID iid, void** out) {
    (void)self; (void)iid; if (outer) return CLASS_E_NOAGGREGATION;
    if (!out) return E_POINTER; *out = self; return S_OK;
}
static HRESULT WINAPI factory_lock(IClassFactory* self, BOOL lock) { (void)self; (void)lock; return S_OK; }
static IClassFactoryVtbl factory_vtable = {factory_query, factory_ref, factory_ref, factory_create, factory_lock};
static IClassFactory factory = {&factory_vtable};
__declspec(dllexport) HRESULT WINAPI DllGetClassObject(REFCLSID clsid, REFIID iid, void** out) {
    (void)clsid; (void)iid; if (!out) return E_POINTER; *out = &factory; return S_OK;
}
#endif
