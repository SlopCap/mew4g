// Minimal Windows SDK surface for compiling the vendored dsoal sources as
// native code inside mew4g.
//
// dsoal implements the DirectSound COM interfaces and talks to a handful of
// Win32 APIs (heap, critical sections, events, threads, TLS, file mapping and
// MMDevice enumeration). Everything here is ABI-compatible with 32-bit
// Windows: stdcall entry points, 16-bit WCHAR, 4-byte LONG, 16-byte
// PROPVARIANT. The Win32 calls resolve to the runtime's own implementations in
// src/win32, which are already exported with the Windows ABI.
//
// This header is only used for the dsoal translation units; it is not part of
// the runtime's public headers.

#pragma once

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define WIN32_LEAN_AND_MEAN 1
#define CONST const
#define VOID void
#define FALSE 0
#define TRUE 1
// Windows x86 callers only guarantee 4-byte stack alignment, but the host
// OpenAL Soft build is compiled for the SysV ABI and uses aligned SSE moves on
// its frame. force_align_arg_pointer makes every entry point realign, which
// also covers the internal stdcall methods that call into OpenAL.
#define CALLBACK __attribute__((stdcall, force_align_arg_pointer))
#define WINAPI __attribute__((stdcall, force_align_arg_pointer))
#define WINAPIV __attribute__((cdecl))
#define APIENTRY WINAPI
#define NTAPI __attribute__((stdcall))
#define STDAPICALLTYPE __attribute__((stdcall))
#define EXTERN_C extern
#define DECLSPEC_IMPORT
#define DECLSPEC_EXPORT
#define DECLSPEC_NOVTABLE
#define DECLSPEC_UUID(x)
#define DECLSPEC_ALIGN(x) __attribute__((aligned(x)))
#define DECLSPEC_SELECTANY
#define __declspec(x)
#define __cdecl __attribute__((cdecl))
#define __stdcall __attribute__((stdcall))
#define __fastcall __attribute__((fastcall))
#define __int64 long long
#define __int32 int
#define __int16 short
#define __int8 char
#define PACKED __attribute__((packed))
#define NORETURN __attribute__((noreturn))

typedef unsigned char BYTE;
typedef unsigned char UCHAR;
typedef unsigned char *PBYTE, *LPBYTE;
typedef unsigned short WORD;
typedef unsigned short *PWORD, *LPWORD;
typedef unsigned int DWORD;
typedef unsigned int *PDWORD, *LPDWORD;
typedef int INT;
typedef int *PINT, *LPINT;
typedef unsigned int UINT;
typedef unsigned int *PUINT;
typedef char CHAR;
typedef char *PCHAR, *LPSTR, *PCH;
typedef const char *LPCSTR, *PCSTR;
typedef signed char SCHAR;
typedef short SHORT;
typedef unsigned short USHORT;
typedef short *PSHORT;
typedef int BOOL;
typedef int WINBOOL, *PWINBOOL, *LPWINBOOL;
typedef int *PBOOL, *LPBOOL;
typedef unsigned char BOOLEAN;
typedef unsigned char *PBOOLEAN;
typedef int LONG;
typedef int *PLONG, *LPLONG;
typedef unsigned int ULONG;
typedef unsigned int *PULONG;
typedef long long LONGLONG;
typedef unsigned long long ULONGLONG, DWORDLONG;
typedef unsigned long long DWORD64, QWORD;
typedef long long LONG64;
typedef long long LONGLONG, *PLONGLONG;
typedef uintptr_t ULONG_PTR, DWORD_PTR, UINT_PTR, INT_PTR, LONG_PTR;
typedef uintptr_t SIZE_T;
typedef intptr_t SSIZE_T;
typedef float FLOAT;
typedef double DOUBLE;
typedef int HRESULT;
typedef unsigned int MMRESULT;
typedef unsigned int FOURCC;
typedef unsigned short WCHAR;
typedef WCHAR *PWCHAR, *LPWSTR, *PWCH;
typedef const WCHAR *LPCWSTR, *PCWSTR;
typedef WCHAR *BSTR;
typedef WCHAR *LPOLESTR;
typedef const WCHAR *LPCOLESTR;
typedef WCHAR OLECHAR;
typedef char *LPOLESTR_A;
typedef void *PVOID, *LPVOID;
typedef const void *PCVOID, *LPCVOID;
typedef void *HANDLE;
typedef void *HMODULE;
typedef void *HINSTANCE;
typedef void *HWND;
typedef void *HICON;
typedef void *HMENU;
typedef void *HBRUSH;
typedef void *HDC;
typedef void *HKEY;
typedef void *HGLOBAL;
typedef void *HLOCAL;
typedef void *LPSECURITY_ATTRIBUTES;
typedef void *PSECURITY_ATTRIBUTES;
typedef unsigned int FLAG32;
typedef unsigned int ACCESS_MASK;
typedef unsigned int REGSAM;
typedef void *FARPROC;
typedef void *NEARPROC;
typedef int (*PROC)(void);
typedef int (*FARPROC_)(void);
typedef unsigned short VARIANT_BOOL;

#ifndef NULL
#define NULL 0
#endif
#define MAX_PATH 260
#define ANYSIZE_ARRAY 1
#define DUPLICATE_SAME_ACCESS 0x00000002
#define INVALID_HANDLE_VALUE ((HANDLE)(intptr_t)-1)
#define FALSE_ 0

// ---------------------------------------------------------------------------
// HRESULT helpers
// ---------------------------------------------------------------------------
#define S_OK ((HRESULT)0)
#define S_FALSE ((HRESULT)1)
#define E_NOTIMPL ((HRESULT)0x80004001)
#define E_NOINTERFACE ((HRESULT)0x80004002)
#define E_POINTER ((HRESULT)0x80004003)
#define E_ABORT ((HRESULT)0x80004004)
#define E_FAIL ((HRESULT)0x80004005)
#define E_UNEXPECTED ((HRESULT)0x8000FFFF)
#define E_ACCESSDENIED ((HRESULT)0x80070005)
#define E_OUTOFMEMORY ((HRESULT)0x8007000E)
#define E_INVALIDARG ((HRESULT)0x80070057)
#define E_NOINTERFACE_ ((HRESULT)0x80004002)
#define CLASS_E_NOAGGREGATION ((HRESULT)0x80040110)
#define CLASS_E_CLASSNOTAVAILABLE ((HRESULT)0x80040111)
#define REGDB_E_CLASSNOTREG ((HRESULT)0x80040154)
#define CO_E_NOTINITIALIZED ((HRESULT)0x800401F0)
#define MAKE_HRESULT(sev, fac, code) \
    ((HRESULT)(((unsigned int)(sev) << 31) | ((unsigned int)(fac) << 16) | (unsigned int)(code)))
#define MAKE_HRESULT_SEVERITY(hr) (((unsigned int)(hr) >> 31) & 0x1)
#define HRESULT_FROM_WIN32(x) \
    ((HRESULT)(x) <= 0 ? ((HRESULT)(x)) \
                       : ((HRESULT)(((unsigned int)(x) & 0x0000FFFF) | (7u << 16) | 0x80000000u)))
#define SUCCEEDED(hr) (((HRESULT)(hr)) >= 0)
#define FAILED(hr) (((HRESULT)(hr)) < 0)
#define IS_ERROR(hr) (((unsigned int)(hr)) >> 31)

#define ERROR_SUCCESS 0
#define ERROR_FILE_NOT_FOUND 2
#define ERROR_PATH_NOT_FOUND 3
#define ERROR_ACCESS_DENIED 5
#define ERROR_INVALID_HANDLE 6
#define ERROR_NOT_ENOUGH_MEMORY 8
#define ERROR_INVALID_PARAMETER 87
#define ERROR_CALL_NOT_IMPLEMENTED 120
#define ERROR_INSUFFICIENT_BUFFER 122
#define ERROR_MOD_NOT_FOUND 126
#define ERROR_PROC_NOT_FOUND 127

// ---------------------------------------------------------------------------
// GUID / COM
// ---------------------------------------------------------------------------
typedef struct _GUID {
    uint32_t Data1;
    uint16_t Data2;
    uint16_t Data3;
    uint8_t Data4[8];
} GUID, *LPGUID, *LPIID, *LPCLSID, IID, CLSID, FMTID;
typedef const GUID *REFGUID, *REFIID, *REFCLSID, *REFFMTID;
typedef const GUID *LPCGUID;
#define __LPCGUID_DEFINED__ 1

/* Windows headers only emit GUID storage in the translation unit that defines
 * INITGUID; every other unit sees an extern declaration. Mirroring that keeps
 * the vendored dsoal sources linkable without duplicate definitions.
 *
 * The EAX property-set GUIDs are also defined by the OpenAL library, and both
 * live in the same binary now that OpenAL is linked statically. The values are
 * identical, so emit weak definitions and let the linker pick either one. */
#ifdef INITGUID
#define DEFINE_GUID(name, l, w1, w2, b1, b2, b3, b4, b5, b6, b7, b8)  \
    const GUID name __attribute__((unused, weak)) = {                 \
        (uint32_t)(l), (uint16_t)(w1), (uint16_t)(w2),                \
        {(uint8_t)(b1), (uint8_t)(b2), (uint8_t)(b3), (uint8_t)(b4),  \
         (uint8_t)(b5), (uint8_t)(b6), (uint8_t)(b7), (uint8_t)(b8)}}
#else
#define DEFINE_GUID(name, l, w1, w2, b1, b2, b3, b4, b5, b6, b7, b8) extern const GUID name
#endif

#define DEFINE_DEVPROPKEY(name, l, w1, w2, b1, b2, b3, b4, b5, b6, b7, b8, pid) \
    DEFINE_PROPERTYKEY(name, l, w1, w2, b1, b2, b3, b4, b5, b6, b7, b8, pid)

static inline BOOL IsEqualGUID(REFGUID a, REFGUID b) {
    return memcmp(a, b, sizeof(GUID)) == 0;
}
static inline BOOL IsEqualIID(REFGUID a, REFGUID b) {
    return memcmp(a, b, sizeof(GUID)) == 0;
}
static inline BOOL IsEqualCLSID(REFGUID a, REFGUID b) {
    return memcmp(a, b, sizeof(GUID)) == 0;
}

typedef struct IUnknown IUnknown;
typedef struct IStream IStream;
typedef struct IPersist IPersist;
typedef struct IPersistStream IPersistStream;
typedef IUnknown *LPUNKNOWN;

#define STDMETHODCALLTYPE __attribute__((stdcall, force_align_arg_pointer))
#define STDMETHOD(m) HRESULT(STDMETHODCALLTYPE *m)
#define STDMETHOD_(t, m) t(STDMETHODCALLTYPE *m)
#define STDMETHODIMP HRESULT STDMETHODCALLTYPE
#define STDMETHODIMP_(t) t STDMETHODCALLTYPE
#define PURE
#define THIS_ struct INTERFACE *This,
#define THIS struct INTERFACE *This
#define interface struct
#define CONST_VTBL const
#define DECLARE_INTERFACE_(iface, base)    \
    typedef struct iface##Vtbl iface##Vtbl; \
    typedef struct iface { iface##Vtbl *lpVtbl; } iface; \
    struct iface##Vtbl
#define DECLARE_INTERFACE(iface) DECLARE_INTERFACE_(iface, IUnknown)
#define MIDL_INTERFACE(x) struct

typedef struct IUnknown IUnknown;
typedef struct IUnknownVtbl IUnknownVtbl;
struct IUnknownVtbl {
    HRESULT(STDMETHODCALLTYPE *QueryInterface)(IUnknown *This, REFIID riid, void **ppvObject);
    ULONG(STDMETHODCALLTYPE *AddRef)(IUnknown *This);
    ULONG(STDMETHODCALLTYPE *Release)(IUnknown *This);
};
struct IUnknown {
    IUnknownVtbl *lpVtbl;
};

DEFINE_GUID(IID_IUnknown, 0x00000000, 0x0000, 0x0000, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46);
DEFINE_GUID(IID_IClassFactory, 0x00000001, 0x0000, 0x0000, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46);

#define DLL_PROCESS_DETACH 0
#define DLL_PROCESS_ATTACH 1
#define DLL_THREAD_ATTACH 2
#define DLL_THREAD_DETACH 3
#define DISABLE_THREAD_LIBRARY_CALLS 0x0001

typedef struct IClassFactory IClassFactory;
typedef struct IClassFactoryVtbl IClassFactoryVtbl;
struct IClassFactoryVtbl {
    HRESULT(STDMETHODCALLTYPE *QueryInterface)(IClassFactory *This, REFIID riid, void **ppv);
    ULONG(STDMETHODCALLTYPE *AddRef)(IClassFactory *This);
    ULONG(STDMETHODCALLTYPE *Release)(IClassFactory *This);
    HRESULT(STDMETHODCALLTYPE *CreateInstance)(IClassFactory *This, IUnknown *outer, REFIID iid,
                                               void **ppv);
    HRESULT(STDMETHODCALLTYPE *LockServer)(IClassFactory *This, BOOL lock);
};
struct IClassFactory {
    IClassFactoryVtbl *lpVtbl;
};
typedef IClassFactory *LPCLASSFACTORY;

#define IClassFactory_QueryInterface(p, a, b) ((p)->lpVtbl->QueryInterface(p, a, b))
#define IClassFactory_AddRef(p) ((p)->lpVtbl->AddRef(p))
#define IClassFactory_Release(p) ((p)->lpVtbl->Release(p))
#define IClassFactory_CreateInstance(p, a, b, c) ((p)->lpVtbl->CreateInstance(p, a, b, c))
#define IClassFactory_LockServer(p, a) ((p)->lpVtbl->LockServer(p, a))

#define IUnknown_QueryInterface(p, a, b) ((p)->lpVtbl->QueryInterface(p, a, b))
#define IUnknown_AddRef(p) ((p)->lpVtbl->AddRef(p))
#define IUnknown_Release(p) ((p)->lpVtbl->Release(p))

// ---------------------------------------------------------------------------
// PROPVARIANT / PROPERTYKEY
// ---------------------------------------------------------------------------
typedef unsigned short VARTYPE;

#define VT_EMPTY 0
#define VT_NULL 1
#define VT_I2 2
#define VT_I4 3
#define VT_R4 4
#define VT_R8 5
#define VT_CY 6
#define VT_DATE 7
#define VT_BSTR 8
#define VT_DISPATCH 9
#define VT_ERROR 10
#define VT_BOOL 11
#define VT_VARIANT 12
#define VT_UNKNOWN 13
#define VT_DECIMAL 14
#define VT_I1 16
#define VT_UI1 17
#define VT_UI2 18
#define VT_UI4 19
#define VT_I8 20
#define VT_UI8 21
#define VT_INT 22
#define VT_UINT 23
#define VT_VOID 24
#define VT_HRESULT 25
#define VT_PTR 26
#define VT_SAFEARRAY 27
#define VT_CARRAY 28
#define VT_USERDEFINED 29
#define VT_LPSTR 30
#define VT_LPWSTR 31
#define VT_FILETIME 64
#define VT_BLOB 65
#define VT_STREAM 66
#define VT_CLSID 72
#define VT_VECTOR 0x1000
#define VT_ARRAY 0x2000

typedef struct tagPROPVARIANT {
    VARTYPE vt;
    WORD wReserved1;
    WORD wReserved2;
    WORD wReserved3;
    union {
        CHAR cVal;
        UCHAR bVal;
        SHORT iVal;
        USHORT uiVal;
        LONG lVal;
        ULONG ulVal;
        INT intVal;
        UINT uintVal;
        LONGLONG hVal;
        ULONGLONG uhVal;
        FLOAT fltVal;
        DOUBLE dblVal;
        VARIANT_BOOL boolVal;
        HRESULT scode;
        CLSID *puuid;
        void *p;
        CHAR *pszVal;
        WCHAR *pwszVal;
        IUnknown *punkVal;
        struct {
            ULONG cElems;
            void *pElems;
        };
        struct {
            ULONG cElems;
            CHAR *pElems;
        } capropvar_a;
        struct {
            ULONG cElems;
            WCHAR *pElems;
        } capropvar_w;
    };
} PROPVARIANT, *LPPROPVARIANT;
typedef const PROPVARIANT *REFPROPVARIANT;
typedef struct tagPROPVARIANT VARIANT, *LPVARIANT;

#define PropVariantInit(pvar) memset((pvar), 0, sizeof(PROPVARIANT))

typedef struct _tagpropertykey {
    GUID fmtid;
    DWORD pid;
} PROPERTYKEY, *LPPROPERTYKEY, DEVPROPKEY;
typedef const PROPERTYKEY *REFPROPERTYKEY;

#ifdef INITGUID
#define DEFINE_PROPERTYKEY(name, l, w1, w2, b1, b2, b3, b4, b5, b6, b7, b8, pid) \
    const PROPERTYKEY name __attribute__((unused)) = {                           \
        {(uint32_t)(l), (uint16_t)(w1), (uint16_t)(w2),                          \
         {(uint8_t)(b1), (uint8_t)(b2), (uint8_t)(b3), (uint8_t)(b4),            \
          (uint8_t)(b5), (uint8_t)(b6), (uint8_t)(b7), (uint8_t)(b8)}},          \
        (pid)}
#else
#define DEFINE_PROPERTYKEY(name, l, w1, w2, b1, b2, b3, b4, b5, b6, b7, b8, pid) \
    extern const PROPERTYKEY name
#endif

// ---------------------------------------------------------------------------
// Critical sections, events, threads
// ---------------------------------------------------------------------------
#define HEAP_NO_SERIALIZE 0x00000001
#define HEAP_GROWABLE 0x00000002
#define HEAP_ZERO_MEMORY 0x00000008
#define HEAP_REALLOC_IN_PLACE_ONLY 0x00000010

typedef struct _RTL_CRITICAL_SECTION {
    void *DebugInfo;
    LONG LockCount;
    LONG RecursionCount;
    HANDLE OwningThread;
    HANDLE LockSemaphore;
    ULONG_PTR SpinCount;
} CRITICAL_SECTION, *LPCRITICAL_SECTION;

#define INFINITE 0xFFFFFFFFu
#define WAIT_OBJECT_0 0
#define WAIT_ABANDONED 0x80
#define WAIT_TIMEOUT 258
#define WAIT_FAILED 0xFFFFFFFFu
#define MAXIMUM_WAIT_OBJECTS 64

#define CREATE_SUSPENDED 0x00000004
#define STACK_SIZE_PARAM_IS_A_RESERVATION 0x00010000
#define THREAD_PRIORITY_IDLE -15
#define THREAD_PRIORITY_LOWEST -2
#define THREAD_PRIORITY_BELOW_NORMAL -1
#define THREAD_PRIORITY_NORMAL 0
#define THREAD_PRIORITY_ABOVE_NORMAL 1
#define THREAD_PRIORITY_HIGHEST 2
#define THREAD_PRIORITY_TIME_CRITICAL 15

#define WT_EXECUTEDEFAULT 0x00000000
#define WT_EXECUTEINIOTHREAD 0x00000001
#define WT_EXECUTEINUITHREAD 0x00000002
#define WT_EXECUTEINWAITTHREAD 0x00000004
#define WT_EXECUTEONLYONCE 0x00000008
#define WT_EXECUTEINTIMERTHREAD 0x00000020
#define WT_EXECUTELONGFUNCTION 0x00000010
#define WT_TRANSFER_IMPERSONATION 0x00000100

#define GET_MODULE_HANDLE_EX_FLAG_PIN 0x00000001
#define GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT 0x00000002
#define GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS 0x00000004

typedef void(CALLBACK *WAITORTIMERCALLBACK)(void *, BOOLEAN);
typedef DWORD(CALLBACK *LPTHREAD_START_ROUTINE)(LPVOID);
typedef void(CALLBACK *PAPCFUNC)(ULONG_PTR);

typedef struct tagBITMAPINFOHEADER {
    DWORD biSize;
    LONG biWidth;
    LONG biHeight;
    WORD biPlanes;
    WORD biBitCount;
    DWORD biCompression;
    DWORD biSizeImage;
    LONG biXPelsPerMeter;
    LONG biYPelsPerMeter;
    DWORD biClrUsed;
    DWORD biClrImportant;
} BITMAPINFOHEADER, *PBITMAPINFOHEADER, *LPBITMAPINFOHEADER;
typedef struct tagRGBQUAD {
    BYTE rgbBlue;
    BYTE rgbGreen;
    BYTE rgbRed;
    BYTE rgbReserved;
} RGBQUAD;
typedef struct tagBITMAPINFO {
    BITMAPINFOHEADER bmiHeader;
    RGBQUAD bmiColors[1];
} BITMAPINFO, *LPBITMAPINFO;

typedef struct _MEMORY_BASIC_INFORMATION {
    PVOID BaseAddress;
    PVOID AllocationBase;
    DWORD AllocationProtect;
    DWORD RegionSize;
    DWORD State;
    DWORD Protect;
    DWORD Type;
} MEMORY_BASIC_INFORMATION, *PMEMORY_BASIC_INFORMATION;

#define MEM_COMMIT 0x00001000
#define MEM_RESERVE 0x00002000
#define MEM_DECOMMIT 0x00004000
#define MEM_RELEASE 0x00008000
#define MEM_FREE 0x00010000
#define MEM_PRIVATE 0x00020000
#define MEM_MAPPED 0x00040000
#define PAGE_NOACCESS 0x01
#define PAGE_READONLY 0x02
#define PAGE_READWRITE 0x04
#define PAGE_WRITECOPY 0x08
#define PAGE_EXECUTE 0x10
#define PAGE_EXECUTE_READ 0x20
#define PAGE_EXECUTE_READWRITE 0x40
#define PAGE_GUARD 0x100

#define TLS_OUT_OF_INDEXES 0xFFFFFFFFu

// ---------------------------------------------------------------------------
// Misc constants used by dsoal
// ---------------------------------------------------------------------------
#define CP_ACP 0
#define CP_UTF8 65001
#define MB_ERR_INVALID_CHARS 0x00000008
#define WC_ERR_INVALID_CHARS 0x00000080

#define STGM_READ 0x00000000
#define STGM_WRITE 0x00000001
#define STGM_READWRITE 0x00000002

#define COINIT_APARTMENTTHREADED 0x2
#define COINIT_MULTITHREADED 0x0
#define CLSCTX_INPROC_SERVER 0x1
#define CLSCTX_INPROC_HANDLER 0x2
#define CLSCTX_LOCAL_SERVER 0x4
#define CLSCTX_ALL 0x17

#define E_POINTER_ 0x80004003

#define DUPLICATE_CLOSE_SOURCE 0x00000001

#define ZeroMemory(p, n) memset((p), 0, (n))
#define CopyMemory(d, s, n) memcpy((d), (s), (n))
#define RtlZeroMemory(p, n) memset((p), 0, (n))
#define RtlCopyMemory(d, s, n) memcpy((d), (s), (n))
#define SecureZeroMemory(p, n) memset((p), 0, (n))

#define CONTAINING_RECORD(address, type, field) \
    ((type *)((char *)(address) - offsetof(type, field)))
#define FIELD_OFFSET(type, field) ((LONG)offsetof(type, field))

#define LOWORD(l) ((WORD)(((DWORD_PTR)(l)) & 0xffff))
#define HIWORD(l) ((WORD)((((DWORD_PTR)(l)) >> 16) & 0xffff))
#define LOBYTE(w) ((BYTE)(((DWORD_PTR)(w)) & 0xff))
#define HIBYTE(w) ((BYTE)((((DWORD_PTR)(w)) >> 8) & 0xff))
#define MAKEWORD(a, b) ((WORD)(((BYTE)((DWORD_PTR)(a) & 0xff)) | ((WORD)((BYTE)((DWORD_PTR)(b) & 0xff))) << 8))
#define MAKELONG(a, b) ((LONG)(((WORD)((DWORD_PTR)(a) & 0xffff)) | ((DWORD)((WORD)((DWORD_PTR)(b) & 0xffff))) << 16))

#define MAKEFOURCC(ch0, ch1, ch2, ch3)                                    \
    ((DWORD)(BYTE)(ch0) | ((DWORD)(BYTE)(ch1) << 8) |                     \
     ((DWORD)(BYTE)(ch2) << 16) | ((DWORD)(BYTE)(ch3) << 24))
#define mmioFOURCC(ch0, ch1, ch2, ch3) MAKEFOURCC(ch0, ch1, ch2, ch3)

#ifndef min
#define min(a, b) (((a) < (b)) ? (a) : (b))
#endif
#ifndef max
#define max(a, b) (((a) > (b)) ? (a) : (b))
#endif

#define InterlockedIncrement(p) __sync_add_and_fetch((volatile LONG *)(p), 1)
#define InterlockedDecrement(p) __sync_sub_and_fetch((volatile LONG *)(p), 1)
#define InterlockedExchange(p, v) __sync_lock_test_and_set((volatile LONG *)(p), (v))
#define InterlockedExchangeAdd(p, v) __sync_fetch_and_add((volatile LONG *)(p), (v))
#define InterlockedCompareExchange(p, v, c) __sync_val_compare_and_swap((volatile LONG *)(p), (c), (v))

// ---------------------------------------------------------------------------
// Win32 API surface used by dsoal, backed by the runtime implementations.
// ---------------------------------------------------------------------------
HANDLE WINAPI GetProcessHeap(void);
LPVOID WINAPI HeapAlloc(HANDLE heap, DWORD flags, SIZE_T bytes);
BOOL WINAPI HeapFree(HANDLE heap, DWORD flags, LPVOID mem);
LPVOID WINAPI HeapReAlloc(HANDLE heap, DWORD flags, LPVOID mem, SIZE_T bytes);

void WINAPI InitializeCriticalSection(LPCRITICAL_SECTION cs);
void WINAPI EnterCriticalSection(LPCRITICAL_SECTION cs);
void WINAPI LeaveCriticalSection(LPCRITICAL_SECTION cs);
void WINAPI DeleteCriticalSection(LPCRITICAL_SECTION cs);

HANDLE WINAPI CreateEventA(LPSECURITY_ATTRIBUTES attrs, BOOL manual_reset, BOOL initial_state,
                           LPCSTR name);
BOOL WINAPI SetEvent(HANDLE event);
BOOL WINAPI ResetEvent(HANDLE event);
BOOL WINAPI CloseHandle(HANDLE handle);
DWORD WINAPI WaitForSingleObject(HANDLE handle, DWORD milliseconds);

HANDLE WINAPI CreateThread(LPSECURITY_ATTRIBUTES attrs, SIZE_T stack_size,
                           LPTHREAD_START_ROUTINE start, LPVOID param, DWORD flags,
                           LPDWORD thread_id);
HANDLE WINAPI GetCurrentThread(void);
DWORD WINAPI GetCurrentThreadId(void);
BOOL WINAPI SetThreadPriority(HANDLE thread, int priority);
void WINAPI Sleep(DWORD milliseconds);

DWORD WINAPI TlsAlloc(void);
BOOL WINAPI TlsFree(DWORD index);
LPVOID WINAPI TlsGetValue(DWORD index);
BOOL WINAPI TlsSetValue(DWORD index, LPVOID value);

BOOL WINAPI CreateTimerQueueTimer(void **timer, HANDLE queue, WAITORTIMERCALLBACK callback,
                                  void *param, DWORD due_time, DWORD period, ULONG flags);
BOOL WINAPI DeleteTimerQueueTimer(HANDLE queue, HANDLE timer, HANDLE event);

SIZE_T WINAPI VirtualQuery(LPCVOID address, PMEMORY_BASIC_INFORMATION info, SIZE_T length);
BOOL WINAPI VirtualProtect(LPVOID address, SIZE_T size, DWORD new_protect,
                           LPDWORD old_protect);

int WINAPI MultiByteToWideChar(UINT codepage, DWORD flags, LPCSTR src, int src_len, LPWSTR dst,
                               int dst_len);
int WINAPI WideCharToMultiByte(UINT codepage, DWORD flags, LPCWSTR src, int src_len, LPSTR dst,
                               int dst_len, LPCSTR default_char, LPBOOL used_default);
int WINAPI lstrlenW(LPCWSTR str);
LPWSTR WINAPI _wgetenv(LPCWSTR name);
int WINAPI lstrcmpW(LPCWSTR a, LPCWSTR b);
LPWSTR WINAPI lstrcpynW(LPWSTR dst, LPCWSTR src, int count);

DWORD WINAPI GetLastError(void);
void WINAPI SetLastError(DWORD error);

HMODULE WINAPI LoadLibraryW(LPCWSTR name);
HMODULE WINAPI GetModuleHandleW(LPCWSTR name);
BOOL WINAPI GetModuleHandleExW(DWORD flags, LPCWSTR name, HMODULE *module);
FARPROC WINAPI GetProcAddress(HMODULE module, LPCSTR name);
BOOL WINAPI FreeLibrary(HMODULE module);

HRESULT WINAPI CoInitialize(LPVOID reserved);
void WINAPI CoUninitialize(void);
HRESULT WINAPI CoCreateInstance(REFCLSID clsid, LPUNKNOWN outer, DWORD clsctx, REFIID iid,
                                LPVOID *out);
LPVOID WINAPI CoTaskMemAlloc(SIZE_T bytes);
void WINAPI CoTaskMemFree(LPVOID mem);
HRESULT WINAPI StringFromCLSID(REFCLSID clsid, LPWSTR *out);
HRESULT WINAPI CLSIDFromString(LPCWSTR str, LPCLSID clsid);
HRESULT WINAPI IIDFromString(LPCWSTR str, LPIID iid);
HRESULT WINAPI PropVariantClear(PROPVARIANT *var);
FILE *WINAPI _wfopen(LPCWSTR name, LPCWSTR mode);

// opengl/gl only used inside dsoal for OpenAL; no Win32 GL surface needed.
