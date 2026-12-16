#include "config.h"
#include "win32/win32.h"
#include "core/arena.h"
#include "core/fp_state.h"
#include "core/guest_thread.h"
#include "core/log.h"
#include "core/teb.h"
#include "core/sync.h"
#include "module/module.h"

#include <sys/mman.h>

extern "C" void MEW4GAPI ExitThread(u32 code) NORETURN;

// Fibers are cooperative stacks. A switch saves the callee-saved registers and
// the stack pointer on the current stack and resumes the target stack; the
// guest TEB (and therefore the thread identity and TLS) stays with the thread,
// which is enough for the code that uses fibers for stack switching.

constexpr u32 ERROR_ALREADY_FIBER = 1280;
constexpr u32 FIBER_FLAG_FLOAT_SWITCH = 0x1;
constexpr usize kDefaultFiberStack = 1024 * 1024;
constexpr usize kMinFiberStack = 64 * 1024;

struct FlsData;

// Windows GetCurrentFiber() returns fs:[0x10] (FiberObj*) and GetFiberData()
// dereferences *(void**)fs:[0x10], so `param` MUST stay at offset 0.
struct FiberObj {
    u32 param;
    FlsData* fls;
    u32* sp;
    u32 start;
    u32 flags;
    u32 exception_list;
    u32 stack_base;
    u32 stack_limit;
    u8* stack;
    usize stack_size;
    FpState fp_state;
    bool has_fp_state;
    bool started;
    bool thread_fiber;
    bool deleted;
};
static_assert(offsetof(FiberObj, param) == 0, "GetFiberData() expects param at offset 0");

static __thread FiberObj* g_current_fiber = nullptr;
static __thread FiberObj* g_thread_fiber = nullptr;
static __thread FiberObj* g_starting_fiber = nullptr;

// FLS indexes are process-wide, but their values belong to individual fibers
// (or to the thread until it is converted into a fiber).
constexpr u32 kFlsSlots = 128;
struct FlsData {
    FlsData* next;
    u32 values[kFlsSlots];
};
struct FlsSlot {
    u32 callback;
    u8 state; // 0 free, 1 allocated, 2 being freed
};
static FlsSlot g_fls_slots[kFlsSlots];
static FlsData* g_fls_data;
static mew4g_mutex_t g_fls_lock = MEW4G_MUTEX_INITIALIZER;
static __thread FlsData* g_thread_fls;
static __thread bool g_fls_detaching;

typedef void (MEW4GAPI* FlsCallback)(void*);

static FlsData** current_fls(void) {
    return g_current_fiber ? &g_current_fiber->fls : &g_thread_fls;
}

static void fls_destroy(FlsData* data) {
    if (!data) return;
    // Callbacks can invoke FLS APIs, so never call guest code while locked.
    for (u32 i = 0; i < kFlsSlots; ++i) {
        mew4g_mutex_lock(&g_fls_lock);
        u32 value = data->values[i];
        u32 callback = g_fls_slots[i].state ? g_fls_slots[i].callback : 0;
        data->values[i] = 0;
        mew4g_mutex_unlock(&g_fls_lock);
        if (callback && value) {
            GuestCallFp fp;
            ((FlsCallback)(uptr)callback)((void*)(uptr)value);
        }
    }
    mew4g_mutex_lock(&g_fls_lock);
    FlsData** link = &g_fls_data;
    while (*link && *link != data) link = &(*link)->next;
    if (*link) *link = data->next;
    mew4g_mutex_unlock(&g_fls_lock);
    free(data);
}

void fibers_thread_detach(void) {
    if (g_fls_detaching) return;
    g_fls_detaching = true;
    FiberObj* current = g_current_fiber;
    if (current) {
        fls_destroy(current->fls);
        current->fls = nullptr;
        g_current_fiber = nullptr;
        if (TEB* teb = teb_current())
            teb->fiber_data = 0;
        free(current);
    } else {
        fls_destroy(g_thread_fls);
        g_thread_fls = nullptr;
    }
    // Switching away from the conversion fiber leaves it allocated; it has no
    // guest stack, but its object and FLS data still need to be released.
    if (g_thread_fiber && g_thread_fiber != current) {
        fls_destroy(g_thread_fiber->fls);
        g_thread_fiber->fls = nullptr;
        free(g_thread_fiber);
    }
    g_thread_fiber = nullptr;
    g_fls_detaching = false;
}

extern "C" u32 MEW4GAPI FlsAlloc(void* callback) {
    mew4g_mutex_lock(&g_fls_lock);
    // Windows reserves index zero.
    for (u32 i = 1; i < kFlsSlots; ++i) {
        if (!g_fls_slots[i].state) {
            g_fls_slots[i] = {(u32)(uptr)callback, 1};
            mew4g_mutex_unlock(&g_fls_lock);
            return i;
        }
    }
    mew4g_mutex_unlock(&g_fls_lock);
    teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
    return 0xffffffffu;
}

extern "C" BOOL MEW4GAPI FlsFree(u32 index) {
    mew4g_mutex_lock(&g_fls_lock);
    if (index >= kFlsSlots || g_fls_slots[index].state != 1) {
        mew4g_mutex_unlock(&g_fls_lock);
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    u32 callback = g_fls_slots[index].callback;
    g_fls_slots[index].state = 2;
    for (;;) {
        u32 value = 0;
        for (FlsData* data = g_fls_data; data; data = data->next) {
            if (data->values[index]) {
                value = data->values[index];
                data->values[index] = 0;
                break;
            }
        }
        if (!value) break;
        mew4g_mutex_unlock(&g_fls_lock);
        if (callback) {
            GuestCallFp fp;
            ((FlsCallback)(uptr)callback)((void*)(uptr)value);
        }
        mew4g_mutex_lock(&g_fls_lock);
    }
    g_fls_slots[index] = {};
    mew4g_mutex_unlock(&g_fls_lock);
    return TRUE_;
}

extern "C" u32 MEW4GAPI FlsGetValue(u32 index) {
    mew4g_mutex_lock(&g_fls_lock);
    if (index >= kFlsSlots || g_fls_slots[index].state != 1) {
        mew4g_mutex_unlock(&g_fls_lock);
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    FlsData* data = *current_fls();
    u32 value = data ? data->values[index] : 0;
    mew4g_mutex_unlock(&g_fls_lock);
    teb_set_last_error(0);
    return value;
}

// Win11 FlsGetValue2: same lookup as FlsGetValue without modifying LastError.
extern "C" u32 MEW4GAPI FlsGetValue2(u32 index) {
    mew4g_mutex_lock(&g_fls_lock);
    if (index >= kFlsSlots || g_fls_slots[index].state != 1) {
        mew4g_mutex_unlock(&g_fls_lock);
        return 0;
    }
    FlsData* data = *current_fls();
    u32 value = data ? data->values[index] : 0;
    mew4g_mutex_unlock(&g_fls_lock);
    return value;
}

extern "C" BOOL MEW4GAPI FlsSetValue(u32 index, u32 value) {
    mew4g_mutex_lock(&g_fls_lock);
    if (index >= kFlsSlots || g_fls_slots[index].state != 1) {
        mew4g_mutex_unlock(&g_fls_lock);
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    FlsData** slot = current_fls();
    if (!*slot) {
        *slot = (FlsData*)calloc(1, sizeof(FlsData));
        if (!*slot) {
            mew4g_mutex_unlock(&g_fls_lock);
            teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
            return FALSE_;
        }
        (*slot)->next = g_fls_data;
        g_fls_data = *slot;
    }
    (*slot)->values[index] = value;
    mew4g_mutex_unlock(&g_fls_lock);
    return TRUE_;
}

// void fiber_switch(u32** save_sp, u32* new_sp)
//
// Push the callee-saved registers, publish esp through save_sp, load the
// target esp, restore the registers and return into the target stack. The
// return address consumed by `ret` was pushed by the caller on that stack, so
// both directions resume exactly after their own fiber_switch call.
extern "C" __attribute__((naked)) void fiber_switch(u32** save_sp, u32* new_sp) {
    __asm__ __volatile__(
        "movl 4(%esp), %eax\n\t"
        "movl 8(%esp), %ecx\n\t"
        "pushl %ebp\n\t"
        "pushl %ebx\n\t"
        "pushl %esi\n\t"
        "pushl %edi\n\t"
        "movl %esp, (%eax)\n\t"
        "movl %ecx, %esp\n\t"
        "popl %edi\n\t"
        "popl %esi\n\t"
        "popl %ebx\n\t"
        "popl %ebp\n\t"
        "ret\n\t");
}

extern "C" void fiber_entry(void);

// First code to run on a new fiber stack. It is entered through `ret`, so it
// has no caller frame; it never returns to it.
extern "C" __attribute__((noinline)) void fiber_entry(void) {
    FiberObj* f = g_starting_fiber;
    g_starting_fiber = nullptr;
    if (!f) {
        LOG_ERROR("fiber: entered without a starting fiber");
        guest_thread_exit_current(0);
    }
    f->started = true;
    typedef void(MEW4GAPI* FiberProc)(void*);
    {
        GuestCallFp fp;
        ((FiberProc)(uptr)f->start)((void*)(uptr)f->param);
    }
    // A fiber routine returning terminates its thread on Windows.
    LOG_WARN("fiber: start routine returned; ending the thread");
    ExitThread(0);
}

static void* fiber_object(u32 start, u32 param, u32 flags, bool thread_fiber, usize stack_size) {
    void* mem = nullptr;
    if (posix_memalign(&mem, 16, sizeof(FiberObj)) != 0 || !mem)
        return nullptr;
    FiberObj* f = (FiberObj*)mem;
    memset(f, 0, sizeof(*f));
    f->start = start;
    f->param = param;
    f->flags = flags;
    f->thread_fiber = thread_fiber;
    f->exception_list = 0xffffffffu;
    if (thread_fiber) {
        f->started = true;
        if (TEB* teb = teb_current()) {
            f->exception_list = teb->exception_list;
            f->stack_base = teb->stack_base;
            f->stack_limit = teb->stack_limit;
        }
        return f;
    }
    if (stack_size < kMinFiberStack)
        stack_size = kMinFiberStack;
    stack_size = (stack_size + kPageSize - 1) & ~(usize)(kPageSize - 1);
    f->stack = (u8*)arena_alloc(&g_arena, stack_size, kPageSize, 0,
                                PROT_READ | PROT_WRITE);
    if (!f->stack) {
        free(f);
        return nullptr;
    }
    f->stack_size = stack_size;
    f->stack_base = (u32)((uptr)f->stack + stack_size);
    f->stack_limit = (u32)(uptr)f->stack;
    // The switch pops four registers, then `ret` enters fiber_entry. sp+20 is
    // the entry esp, so sp+24 sits at the 16-aligned top: the callee sees
    // esp % 16 == 12, exactly as if it had been reached through `call`.
    uptr top = ((uptr)f->stack + stack_size) & ~(uptr)15;
    u32* sp = (u32*)(top - 24);
    sp[0] = 0; // edi
    sp[1] = 0; // esi
    sp[2] = 0; // ebx
    sp[3] = 0; // ebp
    sp[4] = (u32)(uptr)&fiber_entry;
    sp[5] = 0; // dummy return address for fiber_entry
    f->sp = sp;
    return f;
}

extern "C" {

void* MEW4GAPI CreateFiber(SIZE_T stack_size, void* start, void* param) {
    if (!start) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return nullptr;
    }
    FiberObj* f = (FiberObj*)fiber_object((u32)(uptr)start, (u32)(uptr)param, 0, false,
                                          stack_size ? stack_size : kDefaultFiberStack);
    if (!f) {
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return nullptr;
    }
    return f;
}

void* MEW4GAPI CreateFiberEx(SIZE_T commit, SIZE_T reserve, u32 flags, void* start,
                             void* param) {
    if (!start) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return nullptr;
    }
    usize size = reserve ? (usize)reserve : (usize)(commit ? commit : kDefaultFiberStack);
    FiberObj* f = (FiberObj*)fiber_object((u32)(uptr)start, (u32)(uptr)param, flags, false, size);
    if (!f) {
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return nullptr;
    }
    return f;
}

void* MEW4GAPI ConvertThreadToFiberEx(void* param, u32 flags) {
    if (g_current_fiber) {
        teb_set_last_error(ERROR_ALREADY_FIBER);
        return nullptr;
    }
    FiberObj* f = (FiberObj*)fiber_object(0, (u32)(uptr)param, flags, true, 0);
    if (!f) {
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return nullptr;
    }
    f->fls = g_thread_fls;
    g_thread_fls = nullptr;
    g_current_fiber = f;
    g_thread_fiber = f;
    if (TEB* teb = teb_current())
        teb->fiber_data = (u32)(uptr)f;
    return f;
}

void* MEW4GAPI ConvertThreadToFiber(void* param) {
    return ConvertThreadToFiberEx(param, 0);
}

BOOL MEW4GAPI ConvertFiberToThread(void) {
    FiberObj* f = g_current_fiber;
    if (!f || !f->thread_fiber) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    g_thread_fls = f->fls;
    g_current_fiber = nullptr;
    g_thread_fiber = nullptr;
    if (TEB* teb = teb_current())
        teb->fiber_data = 0;
    free(f);
    return TRUE_;
}

void MEW4GAPI DeleteFiber(void* fiber) {
    FiberObj* f = (FiberObj*)fiber;
    if (!f || f->deleted)
        return;
    if (f == g_current_fiber) {
        // Deleting the running fiber terminates the thread; the stack cannot be
        // released while it is still in use, so leave it to process teardown.
        f->deleted = true;
        ExitThread(0);
    }
    f->deleted = true;
    if (f == g_thread_fiber)
        g_thread_fiber = nullptr;
    fls_destroy(f->fls);
    f->fls = nullptr;
    if (f->stack)
        arena_free(&g_arena, f->stack, f->stack_size);
    free(f);
}

BOOL MEW4GAPI SwitchToFiber(void* fiber) {
    FiberObj* target = (FiberObj*)fiber;
    FiberObj* current = g_current_fiber;
    if (!current || !target || target->deleted) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    if (target == current)
        return TRUE_;
    bool switch_fp = ((current->flags | target->flags) & FIBER_FLAG_FLOAT_SWITCH) != 0;
    if (switch_fp) {
        fp_save(&current->fp_state);
        current->has_fp_state = true;
    }
    g_starting_fiber = target->started ? nullptr : target;
    if (TEB* teb = teb_current()) {
        current->exception_list = teb->exception_list;
        current->stack_base = teb->stack_base;
        current->stack_limit = teb->stack_limit;
        teb->exception_list = target->exception_list;
        teb->stack_base = target->stack_base;
        teb->stack_limit = target->stack_limit;
        teb->fiber_data = (u32)(uptr)target;
    }
    g_current_fiber = target;
    if (switch_fp) {
        if (target->has_fp_state)
            fp_restore(&target->fp_state);
        else
            fp_reset_host_env();
    }
    fiber_switch(&current->sp, target->sp);
    // Resumed by another fiber that switched back here.
    g_current_fiber = current;
    if (TEB* teb = teb_current())
        teb->fiber_data = (u32)(uptr)current;
    return TRUE_;
}

BOOL MEW4GAPI IsThreadAFiber(void) {
    return g_current_fiber ? TRUE_ : FALSE_;
}

} // extern "C"

static const ModuleExport g_fiber_exports[] = {
    {"CreateFiber", 0, (void*)(uptr)&CreateFiber, nullptr},
    {"CreateFiberEx", 0, (void*)(uptr)&CreateFiberEx, nullptr},
    {"ConvertThreadToFiber", 0, (void*)(uptr)&ConvertThreadToFiber, nullptr},
    {"ConvertThreadToFiberEx", 0, (void*)(uptr)&ConvertThreadToFiberEx, nullptr},
    {"ConvertFiberToThread", 0, (void*)(uptr)&ConvertFiberToThread, nullptr},
    {"DeleteFiber", 0, (void*)(uptr)&DeleteFiber, nullptr},
    {"SwitchToFiber", 0, (void*)(uptr)&SwitchToFiber, nullptr},
    {"IsThreadAFiber", 0, (void*)(uptr)&IsThreadAFiber, nullptr},
};

void fibers_init(void) {
    Module* m = module_find("kernel32.dll");
    if (!m)
        return;
    u32 installed = 0;
    for (u32 i = 0; i < (u32)ARRAY_SIZE(g_fiber_exports); i++)
        installed += module_add_export(m, g_fiber_exports[i].name,
                                       g_fiber_exports[i].fn) ? 1 : 0;
    if (Module* api = module_find("api-ms-win-core-fibers-l1-1-1.dll"))
        module_add_export(api, "FlsGetValue2", (void*)(uptr)&FlsGetValue2);
    LOG_DEBUG("kernel32: installed %u fiber exports", installed);
}
