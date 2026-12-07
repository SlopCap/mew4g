#pragma once

#include "core/common.h"

// Guest heap suballocator.
//
// Windows HeapAlloc hands out small blocks from large committed regions; games
// routinely make hundreds of thousands of small allocations. The guest arena
// works at page granularity, so allocating one arena block per HeapAlloc wastes
// the 32-bit address space (and the arena) at a 4 KiB block per object. This
// allocator carves fixed-size blocks out of arena chunks and keeps per-size
// free lists, while still giving every block the readable zeroed redzone the
// guest ABI expects in front of its metadata.
//
// The native VC9 CRT (MSVCR90.DLL) is a thin wrapper over HeapAlloc/HeapFree/
// HeapReAlloc/HeapSize, so these functions must follow the Windows semantics
// closely. Guest heap pointers are always validated before their header is
// dereferenced: a stale or foreign pointer must fail the call, not fault.

// Guest-visible process heap handle, also stored in PEB.ProcessHeap.
constexpr u32 kProcessHeapHandle = 1;

void* heap_alloc(u32 flags, usize size);
bool heap_free(void* mem);
void* heap_realloc(u32 flags, void* mem, usize size);
// Release any cached empty slabs back to the guest arena. Returns the number
// of slabs freed.
u32 heap_reclaim_empty(void);
usize heap_size(const void* mem);
bool heap_valid(const void* mem);
// Owner 0 denotes the process heap; private heaps use their guest handle.
bool heap_owned(const void* mem, u32 owner);
void heap_set_owner(void* mem, u32 owner);

// Private heap variants. A private heap keeps the guest's handle as the owner
// and passes the head of its intrusive live-block list, so HeapDestroy can
// release outstanding blocks. All three are O(1) in the number of live blocks;
// `head` must stay valid (it lives in the heap object) for the block's life.
void* heap_alloc_owned(u32 flags, usize size, u32 owner, u32* head);
bool heap_free_owned(void* mem, u32 owner, u32* head);
void* heap_realloc_owned(u32 flags, void* mem, usize size, u32 owner, u32* head);
void heap_free_owner_blocks(u32 owner, u32* head);

// Aligned allocations, as used by the CRT's _aligned_malloc family. The
// returned pointer is aligned to at least `alignment` (power of two) and is
// released with heap_aligned_free(); it must not be passed to heap_free().
void* heap_aligned_alloc(usize alignment, usize size);
bool heap_aligned_free(void* mem);
void* heap_aligned_realloc(usize alignment, void* mem, usize size);
usize heap_aligned_size(const void* mem);
