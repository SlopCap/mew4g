#pragma once

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "config.h"

using u8 = uint8_t;
using u16 = uint16_t;
using u32 = uint32_t;
using u64 = uint64_t;
using i8 = int8_t;
using i16 = int16_t;
using i32 = int32_t;
using i64 = int64_t;
using usize = size_t;
using uptr = uintptr_t;

// PE-callable host functions use the Windows stdcall ABI. force_align_arg_pointer
// is required because Windows x86 callers only guarantee 4-byte stack alignment,
// while the Linux ABI (and GCC's SSE codegen) expects 16-byte alignment.
#define MEW4GAPI __attribute__((stdcall, force_align_arg_pointer))
#define MEW4GCDECL __attribute__((cdecl, force_align_arg_pointer))
#define MEW4GFASTCALL __attribute__((fastcall, force_align_arg_pointer))
#define MEW4GTHIS __attribute__((thiscall, force_align_arg_pointer))
#define MEW4GALIGN __attribute__((force_align_arg_pointer))
#define ARRAY_SIZE(x) (sizeof(x) / sizeof((x)[0]))
#define PACKED __attribute__((packed))
#define NORETURN __attribute__((noreturn))

constexpr u32 kPageSize = 0x1000;
constexpr u32 kArenaBase = 0x20000000;
// Guest address space. The host ELF is linked below kArenaBase (at
// kMainElfBase) and the host's shared libraries sit near the top of the 32-bit
// address space. With the default MEW4G_ARENA_SIZE (0x60000000, 1.5 GiB), the
// arena spans 0x20000000..0x80000000, leaving room above it for DXVK and host
// mmaps; it can be raised up to 2 GiB (0x80000000, ending at 0xa0000000).
//
// The arena used to be 1279 MiB (kArenaSizeMin). That is not enough for a game
// played through WineD3D: wined3d keeps a system-memory copy of every
// CPU-accessible D3D resource in this space, and a level of Call of Juarez:
// Gunslinger needs more than the old size for its own data plus those copies.
// The resource allocations then fail (wined3d's "Failed to allocate system
// memory") after the whole arena is exhausted. DXVK keeps the same resource
// data in host memory, which is why only the OpenGL backend ran out.
constexpr u32 kArenaSizeMax = MEW4G_ARENA_SIZE;
constexpr u32 kArenaSizeMin = 0x4ff00000; // 0x20000000 .. 0x6ff00000 (1279 MiB)
constexpr u32 kMainElfBase = 0x08048000;

struct GuestString {
    const char* p;
};

// The guest is a 32-bit process: any user address below 2 GiB (or within the
// configured guest arena when it extends past 2 GiB) is potentially valid.
constexpr u32 kGuestUpperBound =
    (kArenaBase + kArenaSizeMax) > 0x80000000u ? (kArenaBase + kArenaSizeMax) : 0x80000000u;

inline bool is_guest_ptr(const void* p) {
    uptr v = (uptr)p;
    return v >= 0x00010000u && v < kGuestUpperBound;
}

inline bool is_guest_range(const void* p, usize n) {
    uptr v = (uptr)p;
    return v >= 0x00010000u && v < kGuestUpperBound && n <= (usize)(kGuestUpperBound - v);
}
