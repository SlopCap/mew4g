#pragma once

#include "core/common.h"

enum HandleType : u32 {
    HANDLE_NONE = 0,
    HANDLE_FILE,
    HANDLE_EVENT,
    HANDLE_MUTEX,
    HANDLE_SEMAPHORE,
    HANDLE_THREAD,
    HANDLE_PROCESS,
    HANDLE_MAPPING,
    HANDLE_HEAP,
    HANDLE_MODULE,
    HANDLE_FIND,
    HANDLE_REGKEY,
    HANDLE_FONT,
    HANDLE_DC,
    HANDLE_BITMAP,
    HANDLE_BRUSH,
    HANDLE_PEN,
    HANDLE_SOCKET,
    HANDLE_WINDOW,
    HANDLE_CRYPTPROV,
    HANDLE_CRYPTHASH,
    HANDLE_CRYPTKEY,
    HANDLE_WSAEVENT,
    HANDLE_TIMER,
    HANDLE_REGION,
    HANDLE_PALETTE,
    HANDLE_METAFILE,
    HANDLE_MENU,
    HANDLE_ICON,
    HANDLE_ACCEL,
    HANDLE_DDE_CONV,
    HANDLE_DDE_STRING,
    HANDLE_INTERNET,
    HANDLE_COMPLETION,
    HANDLE_TOKEN,
    HANDLE_SCM,
    HANDLE_SERVICE,
    HANDLE_SNAPSHOT,
    HANDLE_CHANGE,
    HANDLE_OTHER,
    HANDLE_WINHTTP,
    HANDLE_WAVEOUT,
    HANDLE_ICMP,
    HANDLE_FONT_RESOURCE
};

struct HandleEntry {
    u16 generation;
    HandleType type;
    void* ptr;
    u32 flags;
    u32 next_free;
};

constexpr u32 kInvalidHandleValue = 0xffffffffu;
// GetCurrentProcess() is (HANDLE)-1 (the same value as INVALID_HANDLE_VALUE)
// and GetCurrentThread() is (HANDLE)-2. Using -2 for the process made every
// *Ex API reject the handle returned by GetCurrentProcess().
constexpr u32 kCurrentProcessHandle = 0xffffffffu; // -1
constexpr u32 kCurrentThreadHandle = 0xfffffffeu;  // -2

u32 handle_alloc(HandleType type, void* ptr, u32 flags = 0);
void* handle_get(u32 handle, HandleType type);
// Retain an object while the handle table lock prevents concurrent close.
void* handle_acquire(u32 handle, HandleType type, void (*retain)(void*));
void* handle_get_any(u32 handle, HandleType* type_out);
bool handle_close(u32 handle, void** ptr_out, HandleType* type_out,
                  HandleType excluded_type = HANDLE_NONE, bool allow_special_handles = false,
                  HandleType required_type = HANDLE_NONE);
bool handle_duplicate(u32 handle, u32* out);
// Per-handle flags (HANDLE_FLAG_INHERIT / HANDLE_FLAG_PROTECT_FROM_CLOSE).
bool handle_flags_get(u32 handle, u32* out);
bool handle_flags_set(u32 handle, u32 mask, u32 flags);
u32 handle_count(void);
bool handle_is_current_process(u32 handle);
u32 handle_current_process_duplicate(void);
