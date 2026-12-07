#pragma once

#include "core/common.h"

// Minimal i386 TEB/PEB. The offsets are the Windows x86 ABI ones that
// games actually read. TlsSlots is at 0xE10, matching modern Windows.
struct PEB {
    u8 inherited_address_space;   // 0x00
    u8 read_image_file_exec;      // 0x01
    u8 being_debugged;            // 0x02
    u8 bit_field;                 // 0x03
    u32 mutant;                   // 0x04
    u32 image_base_address;       // 0x08
    u32 ldr;                      // 0x0c
    u32 process_parameters;       // 0x10
    u32 subsystem_data;           // 0x14
    u32 process_heap;             // 0x18
    u32 fast_peb_lock;            // 0x1c
    u32 atl_thunk_slist_ptr;      // 0x20
    u8 rest[0x1000 - 0x24];
};

struct TEB {
    u32 exception_list;           // 0x00
    u32 stack_base;               // 0x04
    u32 stack_limit;              // 0x08
    u32 subsystem_tib;            // 0x0c
    u32 fiber_data;               // 0x10
    u32 arbitrary_user_pointer;   // 0x14
    u32 self;                     // 0x18
    u32 environment_pointer;      // 0x1c
    u32 unique_process;           // 0x20
    u32 unique_thread;            // 0x24
    u32 active_rpc_handle;        // 0x28
    u32 tls_pointer;              // 0x2c
    u32 peb;                      // 0x30
    u32 last_error;               // 0x34
    u8 rest[0xD00 - 0x38];
    // Saved caller x87 CW / MXCSR per nested bridge call depth (used by the
    // generated SDL/Vulkan wrappers in tools/gen_sdl_wrappers.py).
    u16 fp_cw_stack[33];          // 0xD00
    u16 fp_pad;                   // 0xD42
    u32 fp_mxcsr_stack[33];       // 0xD44
    u8 pad_dc8[0xE00 - 0xDC8];
    // Host/musl TLS selectors, used by the generated SDL wrappers to switch
    // %gs at the libc boundary. Guest code never reads these.
    u32 host_gs_sel;              // 0xE00
    u32 musl_gs_sel;              // 0xE04
    u32 call_depth;               // 0xE08, managed by the generated wrappers
    u32 host_tid;                 // 0xE0C, owning host thread (clone inherits %fs)
    u32 tls_slots[64];            // 0xE10
    u8 tail[0x84];                // 0xF10: bridge return-address stack (33 slots)
    u32 tls_expansion_slots;      // 0xF94: Windows TlsExpansionSlots (1024 slots)
    u8 pad_f98[0x1C];             // 0xF98..0xFB4
    u32 fls_data;                 // 0xFB4: Windows FlsData
    u8 pad_fb8[0x18];             // 0xFB8..0xFD0
    u32 host_attach_depth;        // 0xFD0: nested host callbacks
    u32 host_owned;               // 0xFD4: TEB allocated by host bridge
    u8 tail_end[0x1000 - 0xFD8];
};

static_assert(offsetof(PEB, image_base_address) == 0x08, "PEB layout");
static_assert(offsetof(PEB, ldr) == 0x0c, "PEB layout");
static_assert(offsetof(PEB, process_parameters) == 0x10, "PEB layout");
static_assert(offsetof(TEB, self) == 0x18, "TEB layout");
static_assert(offsetof(TEB, peb) == 0x30, "TEB layout");
static_assert(offsetof(TEB, last_error) == 0x34, "TEB layout");
static_assert(offsetof(TEB, fp_cw_stack) == 0xD00, "TEB layout");
static_assert(offsetof(TEB, fp_mxcsr_stack) == 0xD44, "TEB layout");
static_assert(offsetof(TEB, host_gs_sel) == 0xE00, "TEB layout");
static_assert(offsetof(TEB, musl_gs_sel) == 0xE04, "TEB layout");
static_assert(offsetof(TEB, call_depth) == 0xE08, "TEB layout");
static_assert(offsetof(TEB, host_tid) == 0xE0C, "TEB layout");
static_assert(offsetof(TEB, tls_slots) == 0xE10, "TEB layout");
static_assert(offsetof(TEB, tls_expansion_slots) == 0xF94, "TEB layout");
static_assert(offsetof(TEB, fls_data) == 0xFB4, "TEB layout");
static_assert(offsetof(TEB, host_attach_depth) == 0xFD0, "TEB layout");
static_assert(sizeof(TEB) == 0x1000, "TEB size");

// Guest LIST_ENTRY and UNICODE_STRING, x86 layout.
struct GuestListEntry {
    u32 flink;
    u32 blink;
};

struct GuestUnicodeString {
    u16 length;
    u16 maximum_length;
    u32 buffer;
};

// PEB_LDR_DATA as laid out on 32-bit Windows.
struct PEB_LDR_DATA {
    u32 length;                                       // 0x00
    u8 initialized;                                  // 0x04
    u8 ss_handle[2];                                 // 0x05
    u8 pad0;                                         // 0x07
    GuestListEntry in_load_order_module_list;        // 0x08
    GuestListEntry in_memory_order_module_list;      // 0x10
    GuestListEntry in_initialization_order_module_list; // 0x18
    u32 entry_in_progress;                           // 0x20
    u32 shutdown_in_progress;                        // 0x24
    u32 shutdown_thread_id;                          // 0x28
};

// LDR_DATA_TABLE_ENTRY as laid out on 32-bit Windows.
struct LdrDataTableEntry {
    GuestListEntry in_load_order_links;      // 0x00
    GuestListEntry in_memory_order_links;    // 0x08
    GuestListEntry in_initialization_order_links; // 0x10
    u32 dll_base;                            // 0x18
    u32 entry_point;                         // 0x1c
    u32 size_of_image;                       // 0x20
    GuestUnicodeString full_dll_name;        // 0x24
    GuestUnicodeString base_dll_name;        // 0x2c
    u32 flags;                               // 0x34
    u16 load_count;                          // 0x38
    u16 pad0;                                // 0x3a
    u32 pad1[6];
};

static_assert(offsetof(PEB_LDR_DATA, in_load_order_module_list) == 0x08, "LDR layout");
static_assert(offsetof(PEB_LDR_DATA, in_memory_order_module_list) == 0x10, "LDR layout");
static_assert(offsetof(PEB_LDR_DATA, in_initialization_order_module_list) == 0x18, "LDR layout");
static_assert(offsetof(LdrDataTableEntry, dll_base) == 0x18, "LDR entry layout");
static_assert(offsetof(LdrDataTableEntry, full_dll_name) == 0x24, "LDR entry layout");
static_assert(offsetof(LdrDataTableEntry, base_dll_name) == 0x2c, "LDR entry layout");

// PEB->Ldr loaded-module list, as exposed to guest code walking the loader
// data (CRT startup checks, Toolhelp-style walks, SxS/actctx queries).
bool teb_ldr_init(void);
u32 teb_ldr_add(const char* full_name, const char* base_name, u32 base,
                u32 entry_point, u32 size_of_image);
void teb_ldr_remove(u32 base);

bool teb_init_process(u32 image_base);
PEB* teb_peb(void);

// Bind a TEB for the calling thread before the runtime's normal startup (used
// by a static constructor so the libc++ synchronization objects can call into
// the host SDL). The caller releases it with teb_unbind_current().
bool teb_bind_bootstrap(TEB* teb);

// Must be called once per guest thread, on that thread, before entering guest code.
bool teb_bind_thread(TEB* teb, PEB* peb, u32 thread_id, u32 stack_base, u32 stack_limit);
TEB* teb_current(void);
void teb_unbind_current(void);
// Call `fn(teb, arg)` for every bound guest thread except the calling one.
// Host-attached threads (SDL callbacks) are skipped. Used to deliver
// DLL_THREAD_DETACH for threads that cannot run the callback themselves.
void teb_for_each_bound_thread(void (*fn)(TEB*, void*), void* arg);
// Stop targeting `teb` with teb_for_each_bound_thread(). Called once the
// thread's detach notifications have run, before the thread reports exit.
void teb_unlink_thread(TEB* teb);
PEB* teb_current_peb(void);

u32 teb_get_last_error(void);
void teb_set_last_error(u32 err);

// Register a module's static TLS (PE TLS directory). Allocates an index,
// writes it through address_of_index, and initializes the current thread's
// slot. New threads get their blocks in teb_bind_thread().
bool teb_register_tls_module(u32 module_base, u32 start, u32 end, u32 zero_fill,
                             u32 characteristics, u32 address_of_index,
                             bool main_module);
// Remove a failed image's static TLS registration and its per-thread blocks.
void teb_unregister_tls_module(u32 module_base);
u32 teb_alloc_tls_slot(void);
bool teb_free_tls_slot(u32 slot);
u32 teb_get_tls(u32 slot);
bool teb_set_tls(u32 slot, u32 value);
