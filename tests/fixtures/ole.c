#define _WIN32_WINNT 0x0600
#include <windows.h>
#include <objbase.h>
#include <shlobj.h>
#include <knownfolders.h>

static int guid_eq(const GUID* a, const GUID* b) {
    const unsigned char* pa = (const unsigned char*)a;
    const unsigned char* pb = (const unsigned char*)b;
    for (unsigned int i = 0; i < sizeof(GUID); i++)
        if (pa[i] != pb[i])
            return 0;
    return 1;
}

static void out(const char* s) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, 0);
}

void entry(void) {
    if (FAILED(CoInitialize(0))) { out("ole init failed\n"); ExitProcess(1); }

    GUID guid;
    if (FAILED(CoCreateGuid(&guid)) || guid.Data1 == 0 && guid.Data2 == 0 && guid.Data3 == 0) {
        out("ole guid failed\n"); ExitProcess(2);
    }
    if (UuidCreate(0) != ERROR_INVALID_PARAMETER) {
        out("ole uuid null status\n"); ExitProcess(42);
    }
    WCHAR text[64];
    if (StringFromGUID2(&guid, text, 64) <= 0) { out("ole string failed\n"); ExitProcess(3); }
    GUID back;
    if (FAILED(CLSIDFromString(text, &back)) || !guid_eq(&guid, &back)) {
        out("ole parse failed\n"); ExitProcess(4);
    }
    if (CLSIDFromString(L"{1234567-1234-1234-1234-123456789012}", &back) != CO_E_CLASSSTRING ||
        CLSIDFromString(L"{12345678-1234-1234-1234-12345678901}", &back) != CO_E_CLASSSTRING ||
        CLSIDFromString(L"{12345678-1234-1234-1234-123456789012}x", &back) != CO_E_CLASSSTRING ||
        CLSIDFromString(L"{12345678-1234-1234-1234-123456789012", &back) != CO_E_CLASSSTRING ||
        CLSIDFromString(L"12345678-1234-1234-1234-123456789012}", &back) != CO_E_CLASSSTRING ||
        IIDFromString(L"{1234567-1234-1234-1234-123456789012}", &back) != E_INVALIDARG ||
        CLSIDFromString(L"12345678-1234-1234-1234-123456789012", &back) != S_OK) {
        out("ole malformed guid accepted\n"); ExitProcess(41);
    }

    {
        typedef RPC_STATUS (WINAPI *ParseUuid)(RPC_WSTR, UUID*);
        typedef RPC_STATUS (WINAPI *UuidString)(UUID*, RPC_WSTR*);
        typedef RPC_STATUS (WINAPI *FreeRpcString)(RPC_WSTR*);
        HMODULE rpc = LoadLibraryA("rpcrt4.dll");
        ParseUuid parse = rpc ? (ParseUuid)GetProcAddress(rpc, "UuidFromStringW") : 0;
        UuidString format = rpc ? (UuidString)GetProcAddress(rpc, "UuidToStringW") : 0;
        FreeRpcString free_string = rpc ? (FreeRpcString)GetProcAddress(rpc, "RpcStringFreeW") : 0;
        UUID parsed, nil = {0}; RPC_WSTR str = 0;
        if (!parse || !format || !free_string || format(&guid, &str) || !str ||
            parse(str, &parsed) || !guid_eq(&guid, &parsed) || free_string(&str) || str ||
            parse(NULL, &parsed) || !guid_eq(&parsed, &nil) ||
            parse((RPC_WSTR)L"00112233445566778899aabbccddeeff", &parsed) != RPC_S_INVALID_STRING_UUID ||
            parse((RPC_WSTR)L"00112233-4455-6677-8899-aabbccddeeffextra", &parsed) != RPC_S_INVALID_STRING_UUID ||
            parse((RPC_WSTR)L"00112233-4455-6677-8899-aabbccddee\u0166f", &parsed) != RPC_S_INVALID_STRING_UUID) {
            out("ole rpc uuid failed\n"); ExitProcess(7);
        }
    }
    void* mem = CoTaskMemAlloc(32);
    if (!mem) { out("ole alloc failed\n"); ExitProcess(5); }
    CoTaskMemFree(mem);
    {
        static const GUID iid_unknown = {0, 0, 0, {0xc0,0,0,0,0,0,0,0x46}};
        static const GUID iid_malloc = {2, 0, 0, {0xc0,0,0,0,0,0,0,0x46}};
        IMalloc* allocator = 0;
        IUnknown* unknown = 0;
        IMalloc* again = 0;
        if (FAILED(CoGetMalloc(1, &allocator)) || !allocator ||
            FAILED(allocator->lpVtbl->QueryInterface(allocator, &iid_unknown, (void**)&unknown)) ||
            !unknown || FAILED(unknown->lpVtbl->QueryInterface(unknown, &iid_malloc, (void**)&again)) ||
            again != allocator) {
            out("ole malloc QueryInterface failed\n"); ExitProcess(8);
        }
        again->lpVtbl->Release(again); unknown->lpVtbl->Release(unknown);
        allocator->lpVtbl->Release(allocator);
    }

    PWSTR path = 0;
    if (FAILED(SHGetKnownFolderPath(&FOLDERID_RoamingAppData, 0, 0, &path)) || !path ||
        path[0] != L'C' || path[1] != L':') {
        out("ole known folder failed\n"); ExitProcess(6);
    }
    CoTaskMemFree(path);

    CoUninitialize();
    out("ole ok\n");
    ExitProcess(0);
}
