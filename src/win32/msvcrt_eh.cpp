// MSVC x86 C++ exception handling built on the runtime's SEH dispatcher.
//
// This is intentionally a compact implementation of the classic 32-bit MSVC
// EH tables (VC6 through VC8). It translates _CxxThrowException() into a
// RaiseException(0xE06D7363) record, finds matching catch blocks from the
// FuncInfo/TryBlockMap, runs destructor funclets, and transfers control to the
// generated catch funclet. Non-C++ SEH records can still match catch(...)
// blocks in functions compiled with /EHa.

#include "core/common.h"
#include "core/fp_state.h"
#include "core/log.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern "C" void MEW4GAPI RaiseException(u32 code, u32 flags, u32 nargs, const u32* args);
extern "C" void MEW4GAPI RtlUnwind(void* target_frame, void* target_ip,
                                 void* exception_record, void* return_value);

extern "C" void* msvcrt_eh_call_handler(void* func, void* ebp);
extern "C" i32 msvcrt_eh_call_filter(void* filter, void* arg, void* ebp);
extern "C" NORETURN void msvcrt_eh_call_finally(void* code, void* ebp);
extern "C" NORETURN void msvcrt_eh_continue_after_catch(void* frame, void* addr);

namespace {

constexpr u32 CXX_EXCEPTION = 0xe06d7363u;
constexpr u32 CXX_MAGIC_VC6 = 0x19930520u;
constexpr u32 CXX_MAGIC_VC7 = 0x19930521u;
constexpr u32 CXX_MAGIC_VC8 = 0x19930522u;

constexpr u32 EXCEPTION_UNWINDING = 0x2;
constexpr u32 EXCEPTION_EXIT_UNWIND = 0x4;

constexpr u32 FUNC_DESCR_SYNCHRONOUS = 1;

constexpr u32 CLASS_IS_SIMPLE_TYPE = 1;
constexpr u32 CLASS_HAS_VIRTUAL_BASE_CLASS = 4;
constexpr u32 TYPE_FLAG_REFERENCE = 8;

constexpr i32 DISPOSITION_CONTINUE_EXECUTION = 0;
constexpr i32 DISPOSITION_CONTINUE_SEARCH = 1;

struct TypeInfo {
    void* vtable;
    void* spare;
    char name[1];
};

struct ThisPtrOffsets {
    i32 this_offset;
    i32 vbase_descr;
    i32 vbase_offset;
};

struct CatchableType {
    u32 flags;
    TypeInfo* type_info;
    ThisPtrOffsets offsets;
    u32 size;
    void* copy_ctor;
};

struct CatchableTypeArray {
    u32 count;
    CatchableType* types[1];
};

struct ThrowInfo {
    u32 attributes;
    void* pmfn_unwind;
    void* forward_compat;
    CatchableTypeArray* catchable_types;
};

struct UnwindMapEntry {
    i32 to_state;
    void* action;
};

struct HandlerType {
    u32 adjectives;
    TypeInfo* type_info;
    i32 catch_obj_offset;
    void* handler;
};

struct TryBlockMapEntry {
    i32 try_low;
    i32 try_high;
    i32 catch_high;
    u32 catch_count;
    HandlerType* handlers;
};

struct FuncInfo {
    u32 magic;
    i32 max_state;
    UnwindMapEntry* unwind_map;
    u32 try_block_count;
    TryBlockMapEntry* try_blocks;
    u32 ip_map_count;
    void* ip_map;
    void* es_type_list;
    u32 flags;
};

struct CxxFrame {
    u32 prev;
    u32 handler;
    i32 trylevel;
    u32 ebp;
};

struct ExceptionRecord {
    u32 code;
    u32 flags;
    void* record;
    void* address;
    u32 number_parameters;
    u32 information[15];
};

struct ExceptionPointers {
    ExceptionRecord* record;
    void* context;
};

static_assert(offsetof(CxxFrame, trylevel) == 8, "MSVC EH frame trylevel");
static_assert(offsetof(CxxFrame, ebp) == 12, "MSVC EH frame ebp");
static_assert(offsetof(HandlerType, handler) == 12, "MSVC handler entry");
static_assert(offsetof(ThrowInfo, catchable_types) == 12, "MSVC throw info");

// One heap copy per thrown object, shared by every propagation of the same
// exception (a rethrow adds a reference instead of copying again). The copy is
// freed only when the last reference goes away, so a catch that is still
// running never sees a dangling exception object.
struct ExcObject {
    u32 refs;
    void* object;
    ThrowInfo* info;
    void* allocation;
};

// One entry per propagation on this thread. Nested throws push a new entry, so
// `throw;` resolves to the exception of the catch it is lexically inside while
// an outer exception stays alive underneath it.
struct ActiveThrow {
    ActiveThrow* prev;
    ExcObject* exc;
};

// A catch clause that is currently executing. Its node is removed (and the
// exception object released) when the compiler unwinds that frame after the
// catch body finishes.
struct PendingCatch {
    PendingCatch* prev;
    void* frame;
    ActiveThrow* entry;
};

static __thread ActiveThrow* g_active_throw = nullptr;
static __thread PendingCatch* g_pending_catches = nullptr;
static __thread ExceptionPointers g_seh_pointers = {};

static const char* type_name(const TypeInfo* ti) {
    return ti ? ti->name : "";
}

static bool same_type(const TypeInfo* a, const TypeInfo* b) {
    if (a == b)
        return true;
    if (!a || !b)
        return false;
    return strcmp(type_name(a), type_name(b)) == 0;
}

static void* get_this_pointer(const ThisPtrOffsets& offsets, void* object) {
    if (!object)
        return nullptr;
    char* p = (char*)object;
    if (offsets.vbase_descr >= 0) {
        p += offsets.vbase_descr;
        int* offset = (int*)(*(char**)p + offsets.vbase_offset);
        p = (char*)p + *offset;
    }
    return p + offsets.this_offset;
}

static const CatchableType* find_caught_type(ThrowInfo* info,
                                             const TypeInfo* catch_ti) {
    if (!info || !info->catchable_types)
        return nullptr;
    CatchableTypeArray* types = info->catchable_types;
    for (u32 i = 0; i < types->count; i++) {
        const CatchableType* type = types->types[i];
        if (!type)
            continue;
        if (!catch_ti)
            return type;
        if (same_type(type->type_info, catch_ti))
            return type;
    }
    return nullptr;
}

static void copy_exception_object(void* object, u8* dest,
                                  const HandlerType* block,
                                  const CatchableType* type) {
    if (!object || !dest || !type || !type->size)
        return;
    if (block->adjectives & TYPE_FLAG_REFERENCE) {
        *(void**)dest = get_this_pointer(type->offsets, object);
        return;
    }
    if (type->flags & CLASS_IS_SIMPLE_TYPE) {
        memmove(dest, object, type->size);
        return;
    }
    void* src = get_this_pointer(type->offsets, object);
    if (type->copy_ctor) {
        GuestCallFp fp;
        if (type->flags & CLASS_HAS_VIRTUAL_BASE_CLASS) {
            typedef void (MEW4GTHIS *CopyCtorVb)(void* dst, void* src, i32 is_most_derived);
            ((CopyCtorVb)type->copy_ctor)(dest, src, 1);
        } else {
            typedef void (MEW4GTHIS *CopyCtor)(void* dst, void* src);
            ((CopyCtor)type->copy_ctor)(dest, src);
        }
        return;
    }
    memmove(dest, src, type->size);
}

static const HandlerType* find_catch_handler(const TryBlockMapEntry* tryblock,
                                             ThrowInfo* info,
                                             const CatchableType** out_type) {
    *out_type = nullptr;
    for (u32 i = 0; i < tryblock->catch_count; i++) {
        const HandlerType* block = &tryblock->handlers[i];
        TypeInfo* catch_ti = block->type_info;

        if (info) {
            const CatchableType* type = find_caught_type(info, catch_ti);
            if (!type)
                continue;
            *out_type = type;
        } else {
            // A non-C++ (SEH) exception can only be caught by catch(...).
            if (catch_ti)
                continue;
        }
        return block;
    }
    return nullptr;
}

static void release_exc_object(ExcObject* exc) {
    if (!exc || __atomic_sub_fetch(&exc->refs, 1, __ATOMIC_ACQ_REL) != 0)
        return;
    if (exc->object && exc->info && exc->info->pmfn_unwind) {
        GuestCallFp fp;
        typedef void (MEW4GTHIS* UnwindFn)(void*);
        ((UnwindFn)exc->info->pmfn_unwind)(exc->object);
    }
    if (exc->allocation)
        free(exc->allocation);
    free(exc);
}

static ActiveThrow* find_active_throw(void* object) {
    for (ActiveThrow* t = g_active_throw; t; t = t->prev)
        if (t->exc->object == object)
            return t;
    return nullptr;
}

static void remove_active_throw(ActiveThrow* entry) {
    ActiveThrow** pp = &g_active_throw;
    while (*pp && *pp != entry)
        pp = &(*pp)->prev;
    if (*pp)
        *pp = entry->prev;
    ExcObject* exc = entry->exc;
    free(entry);
    release_exc_object(exc);
}

// Called from the unwind pass for a frame whose catch clause has finished.
static void finish_catch(void* frame, void* object) {
    PendingCatch** pp = &g_pending_catches;
    while (*pp && !((*pp)->frame == frame && (*pp)->entry->exc->object == object))
        pp = &(*pp)->prev;
    PendingCatch* node = *pp;
    if (!node)
        return;
    *pp = node->prev;
    remove_active_throw(node->entry);
    free(node);
}

static void cxx_local_unwind(CxxFrame* frame, const FuncInfo* descr, i32 last_level) {
    while (frame->trylevel != last_level) {
        i32 trylevel = frame->trylevel;
        if (trylevel < 0 || trylevel >= descr->max_state) {
            LOG_ERROR("msvcrt: invalid C++ unwind level %d", trylevel);
            abort();
        }
        i32 to_state = descr->unwind_map[trylevel].to_state;
        frame->trylevel = to_state;
        void* handler = descr->unwind_map[trylevel].action;
        if (handler)
            msvcrt_eh_call_handler(handler, &frame->ebp);
        if (to_state < last_level)
            break;
    }
    frame->trylevel = last_level;
}

static bool call_catch_block(ExceptionRecord* rec, CxxFrame* frame,
                             const FuncInfo* descr, ThrowInfo* info) {
    void* object = (void*)(uptr)rec->information[1];
    i32 trylevel = frame->trylevel;
    u32 saved_esp = ((u32*)frame)[-1];

    for (u32 i = 0; i < descr->try_block_count; i++) {
        const TryBlockMapEntry* tryblock = &descr->try_blocks[i];
        if (trylevel < tryblock->try_low || trylevel > tryblock->try_high)
            continue;

        const CatchableType* caught_type = nullptr;
        const HandlerType* block = find_catch_handler(tryblock, info, &caught_type);
        if (!block || !block->handler)
            continue;

        RtlUnwind(frame, nullptr, rec, nullptr);
        cxx_local_unwind(frame, descr, tryblock->try_low);
        frame->trylevel = tryblock->try_high + 1;

        if (info && block->type_info && block->catch_obj_offset && caught_type) {
            copy_exception_object(object, (u8*)&frame->ebp + block->catch_obj_offset,
                                  block, caught_type);
        }

        // Remember which live throw this catch belongs to. The compiler runs
        // the unwind pass for this frame when the catch body ends, which is
        // where the exception object is released.
        if (info) {
            ActiveThrow* entry = find_active_throw(object);
            PendingCatch* node = entry ? (PendingCatch*)malloc(sizeof(*node)) : nullptr;
            if (node) {
                node->prev = g_pending_catches;
                node->frame = frame;
                node->entry = entry;
                g_pending_catches = node;
            }
        }

        LOG_DEBUG("msvcrt: C++ catch frame=%p handler=%p try=%d..%d",
                  (void*)frame, block->handler, tryblock->try_low, tryblock->try_high);
        void* continuation = msvcrt_eh_call_handler(block->handler, &frame->ebp);
        ((u32*)frame)[-1] = saved_esp;
        msvcrt_eh_continue_after_catch(frame, continuation);
    }
    return false;
}

} // namespace

extern "C" i32 MEW4GCDECL msvcrt_cxx_frame_handler(void* rec_ptr, void* frame_ptr,
                                               void* context, void* dispatch,
                                               void* descr_ptr, void* nested) {
    (void)context;
    (void)dispatch;
    (void)nested;
    ExceptionRecord* rec = (ExceptionRecord*)rec_ptr;
    CxxFrame* frame = (CxxFrame*)frame_ptr;
    FuncInfo* descr = (FuncInfo*)descr_ptr;
    if (!rec || !frame || !descr)
        return DISPOSITION_CONTINUE_SEARCH;

    u32 magic = descr->magic & 0x1fffffffu;
    if (magic < CXX_MAGIC_VC6 || magic > CXX_MAGIC_VC8) {
        LOG_WARN("msvcrt: unknown C++ EH magic %08x", descr->magic);
        return DISPOSITION_CONTINUE_SEARCH;
    }

    if (magic >= CXX_MAGIC_VC8 &&
        (descr->flags & FUNC_DESCR_SYNCHRONOUS) &&
        rec->code != CXX_EXCEPTION)
        return DISPOSITION_CONTINUE_SEARCH;

    if (rec->flags & (EXCEPTION_UNWINDING | EXCEPTION_EXIT_UNWIND)) {
        if (rec->code == CXX_EXCEPTION && rec->number_parameters >= 3)
            finish_catch(frame, (void*)(uptr)rec->information[1]);
        if (descr->unwind_map && descr->max_state)
            cxx_local_unwind(frame, descr, -1);
        return DISPOSITION_CONTINUE_SEARCH;
    }

    if (!descr->try_block_count)
        return DISPOSITION_CONTINUE_SEARCH;

    ThrowInfo* info = nullptr;
    if (rec->code == CXX_EXCEPTION) {
        if (rec->number_parameters >= 3)
            info = (ThrowInfo*)(uptr)rec->information[2];
    }

    if (call_catch_block(rec, frame, descr, info))
        return DISPOSITION_CONTINUE_SEARCH;
    return DISPOSITION_CONTINUE_SEARCH;
}


// ── MSVC SEH (__try/__except/__finally) ──────────────────────────────────
struct MsvcrtScopeEntry {
    i32 previous_trylevel;
    void* filter;
    void* handler;
};

struct MsvcrtExceptionFrame {
    u32 prev;
    u32 handler;
    MsvcrtScopeEntry* scopetable;
    i32 trylevel;
    u32 ebp;
    void* xpointers;
};

static constexpr i32 TRYLEVEL_END = -1;

static void msvcrt_local_unwind2(MsvcrtExceptionFrame* frame, i32 trylevel, void* ebp) {
    while (frame->trylevel != TRYLEVEL_END && frame->trylevel != trylevel) {
        if (frame->trylevel < 0) {
            LOG_ERROR("msvcrt: invalid SEH trylevel %d", frame->trylevel);
            abort();
        }
        i32 level = frame->trylevel;
        frame->trylevel = frame->scopetable[level].previous_trylevel;
        if (!frame->scopetable[level].filter)
            msvcrt_eh_call_handler(frame->scopetable[level].handler, ebp);
    }
}

extern "C" i32 MEW4GCDECL _except_handler3(void* rec_ptr, void* frame_ptr,
                                          void* context, void* dispatcher) {
    ExceptionRecord* rec = (ExceptionRecord*)rec_ptr;
    MsvcrtExceptionFrame* frame = (MsvcrtExceptionFrame*)frame_ptr;
    (void)context;
    (void)dispatcher;

    if (!rec || !frame || !frame->scopetable)
        return DISPOSITION_CONTINUE_SEARCH;

    if (rec->flags & (EXCEPTION_UNWINDING | EXCEPTION_EXIT_UNWIND)) {
        msvcrt_local_unwind2(frame, TRYLEVEL_END, &frame->ebp);
        return DISPOSITION_CONTINUE_SEARCH;
    }

    g_seh_pointers.record = rec;
    g_seh_pointers.context = context;
    ((void**)frame)[-1] = &g_seh_pointers;

    i32 trylevel = frame->trylevel;
    while (trylevel != TRYLEVEL_END) {
        if (trylevel < 0) {
            LOG_ERROR("msvcrt: invalid SEH trylevel %d", trylevel);
            abort();
        }
        MsvcrtScopeEntry* entry = &frame->scopetable[trylevel];
        if (entry->filter) {
            i32 disposition = msvcrt_eh_call_filter(entry->filter, &g_seh_pointers,
                                                     &frame->ebp);
            if (disposition == -1) // EXCEPTION_CONTINUE_EXECUTION
                return DISPOSITION_CONTINUE_EXECUTION;
            if (disposition == 1) { // EXCEPTION_EXECUTE_HANDLER
                RtlUnwind(frame, nullptr, rec, nullptr);
                msvcrt_local_unwind2(frame, trylevel, &frame->ebp);
                frame->trylevel = entry->previous_trylevel;
                LOG_DEBUG("msvcrt: SEH __except frame=%p level=%d handler=%p",
                          (void*)frame, trylevel, entry->handler);
                msvcrt_eh_call_finally(entry->handler, &frame->ebp);
            }
        }
        trylevel = entry->previous_trylevel;
    }
    return DISPOSITION_CONTINUE_SEARCH;
}

extern "C" void MEW4GCDECL _local_unwind2(void* frame, i32 trylevel) {
    msvcrt_local_unwind2((MsvcrtExceptionFrame*)frame, trylevel,
                         &((MsvcrtExceptionFrame*)frame)->ebp);
}

extern "C" void MEW4GCDECL _global_unwind2(void* frame) {
    RtlUnwind(frame, nullptr, nullptr, nullptr);
}

extern "C" i32 MEW4GCDECL _except_handler2(void*, void*, void*, void*) {
    return DISPOSITION_CONTINUE_SEARCH;
}

extern "C" void msvcrt_eh_throw(void* object, ThrowInfo* info) {
    ActiveThrow* entry = (ActiveThrow*)malloc(sizeof(*entry));
    if (!entry)
        abort();

    if (!object && !info) {
        // Rethrow the exception handled by the innermost active catch. The
        // reference keeps it alive while the catch frame itself unwinds.
        if (!g_active_throw) {
            free(entry);
            abort();
        }
        entry->exc = g_active_throw->exc;
        __atomic_add_fetch(&entry->exc->refs, 1, __ATOMIC_RELAXED);
    } else {
        ExcObject* exc = (ExcObject*)malloc(sizeof(*exc));
        if (!exc) {
            free(entry);
            abort();
        }
        exc->refs = 1;
        exc->object = object;
        exc->info = info;
        exc->allocation = nullptr;

        const CatchableType* type = find_caught_type(info, nullptr);
        if (type && type->size && type->size < (1u << 24)) {
            void* copy = malloc(type->size);
            if (copy) {
                HandlerType by_value = {};
                copy_exception_object(object, (u8*)copy, &by_value, type);
                exc->allocation = copy;
                exc->object = copy;
            }
        }
        entry->exc = exc;
    }

    entry->prev = g_active_throw;
    g_active_throw = entry;
    object = entry->exc->object;
    info = entry->exc->info;

    u32 args[3] = {
        CXX_MAGIC_VC6,
        (u32)(uptr)object,
        (u32)(uptr)info,
    };
    LOG_DEBUG("msvcrt: throw object=%p info=%p", object, (void*)info);
    RaiseException(CXX_EXCEPTION, 1 /* EXCEPTION_NONCONTINUABLE */, 3, args);

    // RaiseException only returns when nothing handled the exception; destroy
    // the exception object and terminate like the CRT.
    remove_active_throw(entry);
    abort();
}
