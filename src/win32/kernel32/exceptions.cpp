#include "win32/kernel32/exceptions.h"
#include "win32/win32.h"
#include "core/arena.h"
#include "core/fp_state.h"
#include "core/guest_thread.h"
#include "core/log.h"
#include "core/sync.h"
#include "core/teb.h"
#include "module/module.h"

#include <signal.h>
#include <sys/syscall.h>
#include <ucontext.h>
#include <unistd.h>

struct EXCEPTION_RECORD {
    u32 ExceptionCode;
    u32 ExceptionFlags;
    void* ExceptionRecord;
    void* ExceptionAddress;
    u32 NumberParameters;
    u32 ExceptionInformation[15];
};

struct XContext {
    u32 ContextFlags;                 // 0x00
    u32 Dr0, Dr1, Dr2, Dr3, Dr6, Dr7; // 0x04..0x18
    u8 FloatSave[0x70];               // 0x1c
    u32 SegGs, SegFs, SegEs, SegDs;    // 0x8c
    u32 Edi, Esi, Ebx, Edx, Ecx, Eax; // 0x9c
    u32 Ebp, Eip, SegCs, EFlags;       // 0xb4
    u32 Esp, SegSs;                    // 0xc4
    u8 ExtendedRegisters[0x200];       // 0xcc
};

struct EXCEPTION_POINTERS {
    EXCEPTION_RECORD* ExceptionRecord;
    XContext* ContextRecord;
};

static_assert(sizeof(XContext) == 0x2cc, "x86 CONTEXT size");
static_assert(offsetof(XContext, Eip) == 0xb8, "x86 CONTEXT Eip");
static_assert(offsetof(XContext, Esp) == 0xc4, "x86 CONTEXT Esp");

// Capture the live FP environment into a Windows CONTEXT. The fxsave image
// in ExtendedRegisters is the authority for the resume path (fxrstor in
// seh_resume, mirroring NtContinue with CONTEXT_EXTENDED_REGISTERS);
// FloatSave gets a sane default x87 header for guest code that inspects it.
// MEW4GALIGN: hosts an FpState local; callers reach this from signal frames
// with 4-byte stack alignment, which fxsave cannot tolerate.
static MEW4GALIGN void xcontext_capture_fp(XContext* c) {
    FpState fx;
    fp_save(&fx);
    memcpy(c->ExtendedRegisters, fx.image, 0x200);
    memset(c->FloatSave, 0, sizeof(c->FloatSave));
    *(u32*)(c->FloatSave + 0) = 0x037f; // ControlWord
    *(u32*)(c->FloatSave + 8) = 0xffff; // TagWord: all registers empty
}

// Sane FP environment for synthesized resume contexts (unwind targets). The
// Windows x86 ABI makes the FP environment volatile across an abnormal
// transfer, so a clean environment is what the target expects. fxsave image
// header: x87 control word at +0, abridged tag word at +4 (0 = empty, 1 =
// valid; opposite of FSAVE's 0xffff), MXCSR at +24.
static void xcontext_sane_fp(XContext* c) {
    memset(c->ExtendedRegisters, 0, 0x200);
    u16 cw = 0x027f; // Windows default 53-bit x87 precision, all masked
    memcpy(c->ExtendedRegisters + 0, &cw, sizeof(cw));
    // ExtendedRegisters[4] (abridged FTW) stays 0x00: all 8 x87 registers empty.
    u32 mxcsr = 0x1f80;
    memcpy(c->ExtendedRegisters + 24, &mxcsr, sizeof(mxcsr));
    memset(c->FloatSave, 0, sizeof(c->FloatSave));
    *(u32*)(c->FloatSave + 0) = 0x027f;
    *(u32*)(c->FloatSave + 8) = 0xffff;
}

// NtContinue-style FP restore from a CONTEXT before the integer resume;
// MEW4GALIGN realigns the stack for the FpState copy (fxrstor requires
// 16-byte alignment and callers run on guest-aligned or signal stacks).
static MEW4GALIGN NORETURN void seh_resume(XContext* c) {
    // NtContinue-style FP restore from the CONTEXT before the integer
    // resume; the image is 16-byte aligned as fxrstor requires.
    {
        FpState fx;
        memcpy(fx.image, c->ExtendedRegisters, 0x200);
        fp_restore(&fx);
    }
    __asm__ __volatile__(
        "movl %0, %%edx\n"
        "movl 0xc4(%%edx), %%esp\n"
        "movl 0xb8(%%edx), %%ecx\n"
        "pushl %%ecx\n"
        "movl 0xb0(%%edx), %%eax\n"
        "movl 0xa4(%%edx), %%ebx\n"
        "movl 0xa0(%%edx), %%esi\n"
        "movl 0x9c(%%edx), %%edi\n"
        "movl 0xb4(%%edx), %%ebp\n"
        "pushl 0xc0(%%edx)\n"
        "popfl\n"
        "movl 0xac(%%edx), %%ecx\n"
        "movl 0xa8(%%edx), %%edx\n"
        "ret\n"
        :
        : "r"(c)
        : "memory");
    __builtin_unreachable();
}

constexpr i32 EXCEPTION_CONTINUE_SEARCH = 0;
constexpr i32 EXCEPTION_EXECUTE_HANDLER = 1;
constexpr i32 EXCEPTION_CONTINUE_EXECUTION = -1;
constexpr u32 EXCEPTION_NONCONTINUABLE = 0x1u;
constexpr u32 STATUS_NONCONTINUABLE_EXCEPTION = 0xC0000025u;
// dispatch_guest_exception return values
constexpr i32 DISPATCH_UNHANDLED = 1;
constexpr i32 DISPATCH_RESUME = 2;

static void* g_unhandled_filter = nullptr;
static u32 g_error_mode = 0;

constexpr u32 kMaxVectoredHandlers = 32;
constexpr u32 kVectoredSnapshotSlots = 8;
struct VectoredEntry {
    u32 handle;
    void* handler;
};
struct VectoredSnapshot {
    u32 count;
    VectoredEntry entries[kMaxVectoredHandlers];
};
struct VectoredList {
    mew4g_mutex_t lock;
    u32 next_handle;
    u32 active;
    VectoredSnapshot snaps[kVectoredSnapshotSlots];
};
static VectoredList g_veh_list = {MEW4G_MUTEX_INITIALIZER, 1, 0, {}};
static VectoredList g_vch_list = {MEW4G_MUTEX_INITIALIZER, 1, 0, {}};

static __thread int g_in_signal_handler = 0;

static void unblock_fault_signals(void) {
    g_in_signal_handler = 0;
    sigset_t set;
    sigemptyset(&set);
    sigaddset(&set, SIGSEGV);
    sigaddset(&set, SIGFPE);
    sigaddset(&set, SIGILL);
    sigaddset(&set, SIGBUS);
    sigaddset(&set, SIGTRAP);
    // Raw syscall: musl's sigprocmask() is a wrapper around
    // pthread_sigmask(), and the runtime must not link pthread.
    syscall(SYS_rt_sigprocmask, SIG_UNBLOCK, &set, nullptr, 8);
}

extern "C" void MEW4GAPI RtlUnwind(void* target_frame, void* target_ip,
                                  EXCEPTION_RECORD* record, void* return_value);

// The FP environment at dispatch entry is the guest's live environment.
// Runtime dispatch code runs with the host default; each guest handler
// runs with the guest environment, and what a handler leaves stays
// visible to the next handler and to the resumed guest, as on Windows.
// MEW4GALIGN: hosts the GuestFpContext save image; reached from signal
// frames whose stack is only 4-byte aligned.
static MEW4GALIGN i32 dispatch_guest_exception(EXCEPTION_RECORD* record, XContext* context) {
    TEB* teb = teb_current();
    if (!teb)
        return DISPATCH_UNHANDLED;
    GuestFpContext fp;
    u32 frame = teb->exception_list;
    for (u32 depth = 0; depth < 1024 && frame != 0xffffffffu; depth++) {
        if (!is_guest_range((void*)(uptr)frame, 8))
            break;
        u32 next = *(u32*)(uptr)frame;
        u32 handler = *(u32*)(uptr)(frame + 4);
        if (handler && is_guest_range((void*)(uptr)handler, 1)) {
            typedef i32(MEW4GCDECL *SehHandler)(EXCEPTION_RECORD*, void*, XContext*, void*);
            u32 disp_ctx = 0;
            fp.enter_guest();
            i32 disp = ((SehHandler)(uptr)handler)(record, (void*)(uptr)frame, context,
                                                    &disp_ctx);
            fp.exit_guest();
            static __thread int dbg_count = 0;
            if (dbg_count < 12) {
                dbg_count++;
                LOG_DEBUG("seh: frame=%08x handler=%08x disp=%d eip=%08x", frame, handler,
                          disp, context->Eip);
            }
            // Exception handler dispositions: 0 = continue execution,
            // 1 = continue search. A handler that wants to take over (__except,
            // C++ catch) unwinds and transfers control itself and never returns.
            if (disp == 0 && context->Eip)
                return DISPATCH_RESUME;
        }
        if (next == frame)
            break;
        frame = next;
    }
    return DISPATCH_UNHANDLED;
}

static i32 call_filter(void* filter, EXCEPTION_POINTERS* ep, GuestFpContext* fp) {
    if (!filter)
        return EXCEPTION_CONTINUE_SEARCH;
    typedef i32(MEW4GAPI *Filter)(EXCEPTION_POINTERS*);
    fp->enter_guest();
    i32 r = ((Filter)(uptr)filter)(ep);
    fp->exit_guest();
    return r;
}

static void* vectored_list_add(VectoredList* list, u32 first, void* handler) {
    if (!handler)
        return nullptr;
    mew4g_mutex_lock(&list->lock);
    u32 cur = __atomic_load_n(&list->active, __ATOMIC_RELAXED);
    const VectoredSnapshot& src = list->snaps[cur];
    if (src.count >= kMaxVectoredHandlers) {
        mew4g_mutex_unlock(&list->lock);
        return nullptr;
    }
    u32 h = list->next_handle++;
    if (!h)
        h = list->next_handle++;
    u32 nxt = (cur + 1) % kVectoredSnapshotSlots;
    VectoredSnapshot& dst = list->snaps[nxt];
    if (first) {
        dst.entries[0] = {h, handler};
        if (src.count > 0)
            memcpy(&dst.entries[1], &src.entries[0], src.count * sizeof(VectoredEntry));
    } else {
        if (src.count > 0)
            memcpy(&dst.entries[0], &src.entries[0], src.count * sizeof(VectoredEntry));
        dst.entries[src.count] = {h, handler};
    }
    dst.count = src.count + 1;
    __atomic_store_n(&list->active, nxt, __ATOMIC_RELEASE);
    mew4g_mutex_unlock(&list->lock);
    return (void*)(uptr)h;
}

static u32 vectored_list_remove(VectoredList* list, void* handle) {
    u32 h = (u32)(uptr)handle;
    if (!h)
        return 0;
    mew4g_mutex_lock(&list->lock);
    u32 cur = __atomic_load_n(&list->active, __ATOMIC_RELAXED);
    const VectoredSnapshot& src = list->snaps[cur];
    for (u32 i = 0; i < src.count; i++) {
        if (src.entries[i].handle == h) {
            u32 nxt = (cur + 1) % kVectoredSnapshotSlots;
            VectoredSnapshot& dst = list->snaps[nxt];
            if (i > 0)
                memcpy(&dst.entries[0], &src.entries[0], i * sizeof(VectoredEntry));
            if (i + 1 < src.count) {
                memcpy(&dst.entries[i], &src.entries[i + 1],
                       (src.count - i - 1) * sizeof(VectoredEntry));
            }
            dst.count = src.count - 1;
            __atomic_store_n(&list->active, nxt, __ATOMIC_RELEASE);
            mew4g_mutex_unlock(&list->lock);
            return 1;
        }
    }
    mew4g_mutex_unlock(&list->lock);
    return 0;
}

static MEW4GALIGN i32 dispatch_vectored_list(VectoredList* list, EXCEPTION_POINTERS* ep,
                                             bool stop_on_continue) {
    // Async-signal-safe wait-free snapshot read: writers publish complete
    // immutable snapshots into the next ring slot before advancing `active`.
    u32 idx = __atomic_load_n(&list->active, __ATOMIC_ACQUIRE);
    if (idx >= kVectoredSnapshotSlots)
        return EXCEPTION_CONTINUE_SEARCH;
    const VectoredSnapshot& snap = list->snaps[idx];
    u32 count = snap.count;
    if (count > kMaxVectoredHandlers)
        count = kMaxVectoredHandlers;
    if (!count)
        return EXCEPTION_CONTINUE_SEARCH;
    void* handlers[kMaxVectoredHandlers];
    for (u32 i = 0; i < count; i++)
        handlers[i] = snap.entries[i].handler;
    GuestFpContext fp;
    for (u32 i = 0; i < count; i++) {
        if (!handlers[i])
            continue;
        i32 r = call_filter(handlers[i], ep, &fp);
        if (stop_on_continue && r == EXCEPTION_CONTINUE_EXECUTION)
            return EXCEPTION_CONTINUE_EXECUTION;
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

static MEW4GALIGN i32 dispatch_vectored_handlers(EXCEPTION_POINTERS* ep) {
    return dispatch_vectored_list(&g_veh_list, ep, true);
}

static MEW4GALIGN void dispatch_vectored_continue_handlers(EXCEPTION_POINTERS* ep) {
    dispatch_vectored_list(&g_vch_list, ep, false);
}

extern "C" i32 MEW4GAPI UnhandledExceptionFilter(EXCEPTION_POINTERS* ep);

// Best-effort guest backtrace for hard faults: the EBP chain where the
// faulting code kept frame pointers, plus a raw stack scan filtered to
// addresses that land in a loaded image. Purely diagnostic - all reads are
// bounds-checked against the guest address space.
static bool guest_code_address(u32 addr) {
    for (u32 i = 0; i < module_count(); i++) {
        Module* m = module_at(i);
        if (m && m->loaded && addr >= m->base && addr < m->base + m->size)
            return true;
    }
    return false;
}

static void log_module_addr(u32 addr, const char* what) {
    Module* m = module_find_containing(addr);
    if (m)
        LOG_ERROR("  %s %08x = %s+0x%x (base %08x size %x)", what, addr, m->name, addr - m->base, m->base, m->size);
    else
        LOG_ERROR("  %s %08x = <no module>", what, addr);
}

static void log_guest_backtrace(const XContext* ctx) {
    LOG_ERROR("fault eip=%08x esp=%08x ebp=%08x", ctx->Eip, ctx->Esp, ctx->Ebp);
    log_module_addr(ctx->Eip, "eip");
    // Bound every read to this thread's stack so the diagnostic itself can
    // never fault on an unmapped arena page.
    TEB* teb = teb_current();
    u32 lo = teb ? teb->stack_limit : 0;
    u32 hi = teb ? teb->stack_base : 0;
    if (!lo || !hi || lo >= hi) {
        lo = ctx->Esp;
        hi = ctx->Esp + 0x1000;
    }
    u32 frame = ctx->Ebp;
    u32 n = 0;
    for (u32 i = 0; i < 16; i++) {
        if (frame < lo || frame + 8 > hi)
            break;
        u32 ret = *(u32*)(uptr)(frame + 4);
        u32 next = *(u32*)(uptr)frame;
        if (!is_guest_range((void*)(uptr)ret, 1))
            break;
        LOG_ERROR("  bt #%u ebp=%08x ret=%08x", n, frame, ret);
        log_module_addr(ret, "bt-ret");
        n++;
        if (next <= frame || next >= hi)
            break;
        frame = next;
    }
    for (u32 i = 0; i < 128; i++) {
        u32 sp = ctx->Esp + i * 4;
        if (sp < lo || sp + 4 > hi)
            break;
        u32 v = *(u32*)(uptr)sp;
        if (guest_code_address(v))
            LOG_ERROR("  st [esp+%03x] %08x", i * 4, v);
    }
}

static void crash_handler(int sig, siginfo_t* info, void* ucv) {
    if (g_in_signal_handler)
        _exit(128 + sig);
    g_in_signal_handler = 1;

    ucontext_t* uc = (ucontext_t*)ucv;
    XContext ctx = {};
    ctx.ContextFlags = 0x00010007u; // CONTEXT_FULL
    ctx.Eax = (u32)uc->uc_mcontext.gregs[REG_EAX];
    ctx.Ebx = (u32)uc->uc_mcontext.gregs[REG_EBX];
    ctx.Ecx = (u32)uc->uc_mcontext.gregs[REG_ECX];
    ctx.Edx = (u32)uc->uc_mcontext.gregs[REG_EDX];
    ctx.Esi = (u32)uc->uc_mcontext.gregs[REG_ESI];
    ctx.Edi = (u32)uc->uc_mcontext.gregs[REG_EDI];
    ctx.Ebp = (u32)uc->uc_mcontext.gregs[REG_EBP];
    ctx.Esp = (u32)uc->uc_mcontext.gregs[REG_ESP];
    ctx.Eip = (u32)uc->uc_mcontext.gregs[REG_EIP];
    ctx.EFlags = (u32)uc->uc_mcontext.gregs[REG_EFL];
    ctx.SegCs = (u32)uc->uc_mcontext.gregs[REG_CS];
    ctx.SegSs = (u32)uc->uc_mcontext.gregs[REG_SS];
    ctx.SegDs = (u32)uc->uc_mcontext.gregs[REG_DS];
    ctx.SegEs = (u32)uc->uc_mcontext.gregs[REG_ES];
    ctx.SegFs = (u32)uc->uc_mcontext.gregs[REG_FS];
    ctx.SegGs = (u32)uc->uc_mcontext.gregs[REG_GS];

    if (uc->uc_mcontext.fpregs) {
        memcpy(ctx.FloatSave, uc->uc_mcontext.fpregs, sizeof(ctx.FloatSave));
        if ((uc->uc_mcontext.fpregs->status >> 16) == 0) {
            // Linux i386 signal frames place the 512-byte FXSAVE image
            // immediately after the 112-byte legacy x87 state prefix.
            memcpy(ctx.ExtendedRegisters,
                   (const u8*)uc->uc_mcontext.fpregs + 112,
                   sizeof(ctx.ExtendedRegisters));
        } else {
            xcontext_capture_fp(&ctx);
        }
    } else {
        xcontext_capture_fp(&ctx);
    }

    EXCEPTION_RECORD record = {};
    if (sig == SIGFPE) {
        int code = info ? info->si_code : 0;
        switch (code) {
        case FPE_INTDIV: record.ExceptionCode = 0xC0000094u; break; // INTEGER_DIVIDE_BY_ZERO
        case FPE_INTOVF: record.ExceptionCode = 0xC0000095u; break; // INTEGER_OVERFLOW
        case FPE_FLTDIV: record.ExceptionCode = 0xC000008Eu; break; // FLOAT_DIVIDE_BY_ZERO
        case FPE_FLTOVF: record.ExceptionCode = 0xC0000091u; break; // FLOAT_OVERFLOW
        case FPE_FLTUND: record.ExceptionCode = 0xC0000093u; break; // FLOAT_UNDERFLOW
        case FPE_FLTRES: record.ExceptionCode = 0xC000008Fu; break; // FLOAT_INEXACT_RESULT
        case FPE_FLTINV: record.ExceptionCode = 0xC0000090u; break; // FLOAT_INVALID_OPERATION
        default:         record.ExceptionCode = 0xC0000094u; break;
        }
    } else if (sig == SIGILL) {
        record.ExceptionCode = 0xC000001Du; // ILLEGAL_INSTRUCTION
    } else if (sig == SIGTRAP) {
        record.ExceptionCode = (info && info->si_code == TRAP_TRACE)
                                   ? 0x80000004u  // SINGLE_STEP
                                   : 0x80000003u; // BREAKPOINT
    } else {
        record.ExceptionCode = 0xC0000005u; // ACCESS_VIOLATION
        u32 err = (u32)uc->uc_mcontext.gregs[REG_ERR];
        record.NumberParameters = 2;
        record.ExceptionInformation[0] = (err & 0x10u) ? 8u : (err & 0x02u) ? 1u : 0u;
        record.ExceptionInformation[1] = (u32)(uptr)(info ? info->si_addr : nullptr);
    }
    if (sig == SIGTRAP && !(info && info->si_code == TRAP_TRACE)) {
        // The kernel saves EIP after the INT3 opcode, while Windows reports the
        // breakpoint instruction itself.
        ctx.Eip = ctx.Eip ? ctx.Eip - 1 : ctx.Eip;
    }
    record.ExceptionAddress = (void*)(uptr)ctx.Eip;

    EXCEPTION_POINTERS ep = {&record, &ctx};
    if (dispatch_vectored_handlers(&ep) == EXCEPTION_CONTINUE_EXECUTION) {
        if (ctx.Eip) {
            dispatch_vectored_continue_handlers(&ep);
            unblock_fault_signals();
            seh_resume(&ctx);
        }
        _exit(128 + sig);
    }

    i32 disp = dispatch_guest_exception(&record, &ctx);
    if (disp == 0 || disp == DISPATCH_RESUME) {
        if (ctx.Eip) {
            dispatch_vectored_continue_handlers(&ep);
            unblock_fault_signals();
            seh_resume(&ctx);
        }
        _exit(128 + sig);
    }

    u32 fault_addr = (u32)(uptr)(info ? info->si_addr : nullptr);
    LOG_ERROR("hard fault sig=%d addr=%p eip=%08x esp=%08x", sig,
              info ? info->si_addr : nullptr, ctx.Eip, ctx.Esp);
    LOG_ERROR("fault thread=%u eax=%08x ebx=%08x ecx=%08x edx=%08x esi=%08x edi=%08x efl=%08x",
              guest_thread_current_id(), ctx.Eax, ctx.Ebx, ctx.Ecx, ctx.Edx, ctx.Esi,
              ctx.Edi, ctx.EFlags);
    log_module_addr(fault_addr, "fault addr");
    {
        u32 blk_size = 0;
        uptr blk = arena_block_for(&g_arena, fault_addr, &blk_size);
        if (blk)
            LOG_ERROR("fault in arena block base=%08x size=%08x (fault offset +%x)",
                      (u32)blk, blk_size, fault_addr - (u32)blk);
    }
    log_guest_backtrace(&ctx);

    i32 r = UnhandledExceptionFilter(&ep);
    if (r == EXCEPTION_CONTINUE_EXECUTION && ctx.Eip) {
        dispatch_vectored_continue_handlers(&ep);
        unblock_fault_signals();
        seh_resume(&ctx);
    }
    _exit(128 + sig);
}

void exceptions_install_signal_handlers(void) {
    struct sigaction sa = {};
    sa.sa_sigaction = crash_handler;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESTART;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, nullptr);
    sigaction(SIGFPE, &sa, nullptr);
    sigaction(SIGILL, &sa, nullptr);
    sigaction(SIGBUS, &sa, nullptr);
    sigaction(SIGTRAP, &sa, nullptr);
    LOG_DEBUG("exception: installed hard-fault handlers");
}

extern "C" {

void* MEW4GAPI SetUnhandledExceptionFilter(void* filter) {
    void* old = __atomic_exchange_n(&g_unhandled_filter, filter, __ATOMIC_ACQ_REL);
    LOG_DEBUG("exception: SetUnhandledExceptionFilter(%p)", filter);
    return old;
}

i32 MEW4GAPI UnhandledExceptionFilter(EXCEPTION_POINTERS* ep) {
    void* filter = __atomic_load_n(&g_unhandled_filter, __ATOMIC_ACQUIRE);
    GuestFpContext fp;
    i32 r = call_filter(filter, ep, &fp);
    if (r == EXCEPTION_CONTINUE_EXECUTION)
        return r;
    return EXCEPTION_EXECUTE_HANDLER;
}

struct RaiseEntryFrame {
    u32 eax;
    u32 ecx;
    u32 edx;
    u32 ebx;
    u32 esi;
    u32 edi;
    u32 ebp;
    u32 eflags;
    u32 ret_addr;
    u32 code;
    u32 flags;
    u32 nargs;
    const u32* args;
};

extern "C" void MEW4GAPI RaiseException(u32 code, u32 flags, u32 nargs, const u32* args);

static void raise_continue_or_abort(const EXCEPTION_RECORD* record, XContext* context,
                                    EXCEPTION_POINTERS* ep) {
    if (record->ExceptionFlags & EXCEPTION_NONCONTINUABLE) {
        if (record->ExceptionCode != STATUS_NONCONTINUABLE_EXCEPTION) {
            RaiseException(STATUS_NONCONTINUABLE_EXCEPTION, EXCEPTION_NONCONTINUABLE, 0, nullptr);
        }
        guest_thread_exit_process(STATUS_NONCONTINUABLE_EXCEPTION);
    }
    if (context->Eip) {
        dispatch_vectored_continue_handlers(ep);
        seh_resume(context);
    }
}

extern "C" MEW4GALIGN void MEW4GCDECL raise_exception_impl(const RaiseEntryFrame* f) {
    u32 code = f->code;
    u32 flags = f->flags;
    u32 nargs = f->nargs;
    const u32* args = f->args;
    if (code == 0x406D1388u) {
        // MSVC SetThreadName convention; no debugger is attached.
        return;
    }
    EXCEPTION_RECORD record = {};
    record.ExceptionCode = code;
    record.ExceptionFlags = flags;
    record.ExceptionAddress = (void*)(uptr)f->ret_addr;
    record.NumberParameters = nargs > 15 ? 15 : nargs;
    if (args) {
        for (u32 i = 0; i < record.NumberParameters; i++)
            record.ExceptionInformation[i] = args[i];
    }
    XContext context = {};
    context.ContextFlags = 0x00010007u; // CONTEXT_FULL
    context.Eax = f->eax;
    context.Ebx = f->ebx;
    context.Ecx = f->ecx;
    context.Edx = f->edx;
    context.Esi = f->esi;
    context.Edi = f->edi;
    context.Ebp = f->ebp;
    context.Eip = f->ret_addr;
    context.EFlags = f->eflags;
    // Caller's post-stdcall ESP sits immediately past the 4 arguments.
    context.Esp = (u32)(uptr)&f->args + 4;
    EXCEPTION_POINTERS ep = {&record, &context};
    {
        TEB* teb = teb_current();
        u32 fs0 = teb ? teb->exception_list : 0xffffffffu;
        LOG_DEBUG("exception: fs0=%08x teb=%p", fs0, (void*)teb);
    }
    xcontext_capture_fp(&context);
    LOG_DEBUG("exception: RaiseException(%08x, flags=%x, nargs=%u) args=%08x,%08x,%08x",
              code, flags, nargs,
              nargs > 0 && args ? args[0] : 0,
              nargs > 1 && args ? args[1] : 0,
              nargs > 2 && args ? args[2] : 0);

    if (dispatch_vectored_handlers(&ep) == EXCEPTION_CONTINUE_EXECUTION) {
        raise_continue_or_abort(&record, &context, &ep);
        return;
    }

    i32 disp = dispatch_guest_exception(&record, &context);
    if (disp == 0 || disp == DISPATCH_RESUME) {
        raise_continue_or_abort(&record, &context, &ep);
        return;
    }

    i32 r = UnhandledExceptionFilter(&ep);
    if (r == EXCEPTION_CONTINUE_EXECUTION) {
        raise_continue_or_abort(&record, &context, &ep);
    }
    guest_thread_exit_process(code);
}

__asm__(
    ".text\n"
    ".globl RaiseException\n"
    "RaiseException:\n"
    "  pushfl\n"
    "  pushl %ebp\n"
    "  pushl %edi\n"
    "  pushl %esi\n"
    "  pushl %ebx\n"
    "  pushl %edx\n"
    "  pushl %ecx\n"
    "  pushl %eax\n"
    "  movl %esp, %eax\n"
    "  pushl %eax\n"
    "  call raise_exception_impl\n"
    "  addl $4, %esp\n"
    "  popl %eax\n"
    "  popl %ecx\n"
    "  popl %edx\n"
    "  popl %ebx\n"
    "  popl %esi\n"
    "  popl %edi\n"
    "  popl %ebp\n"
    "  popfl\n"
    "  ret $16\n"
);

// Fill a guest CONTEXT with the live register state, as the CRT and crash
// reporters expect from the real RtlCaptureContext.
__attribute__((naked)) void MEW4GAPI RtlCaptureContext(void* context) {
    __asm__ volatile(
        "pushfl\n\t"
        "pushl %eax\n\t"
        "movl 12(%esp), %eax\n\t"
        "testl %eax, %eax\n\t"
        "jz 1f\n\t"
        "movl $0x10007, 0(%eax)\n\t"
        "movl %edi, 0x9c(%eax)\n\t"
        "movl %esi, 0xa0(%eax)\n\t"
        "movl %ebx, 0xa4(%eax)\n\t"
        "movl %edx, 0xa8(%eax)\n\t"
        "movl %ecx, 0xac(%eax)\n\t"
        "pushl %edx\n\t"
        "movl $0, 0x8c(%eax)\n\t"
        "movl $0, 0x90(%eax)\n\t"
        "movl $0, 0x94(%eax)\n\t"
        "movl $0, 0x98(%eax)\n\t"
        "movl $0, 0xbc(%eax)\n\t"
        "movl $0, 0xc8(%eax)\n\t"
        "movl 4(%esp), %edx\n\t"
        "movl %edx, 0xb0(%eax)\n\t"
        "movl %ebp, 0xb4(%eax)\n\t"
        "movl 12(%esp), %edx\n\t"
        "movl %edx, 0xb8(%eax)\n\t"
        "leal 20(%esp), %edx\n\t"
        "movl %edx, 0xc4(%eax)\n\t"
        "movl 8(%esp), %edx\n\t"
        "movl %edx, 0xc0(%eax)\n\t"
        "movw %gs, 0x8c(%eax)\n\t"
        "movw %fs, 0x90(%eax)\n\t"
        "movw %es, 0x94(%eax)\n\t"
        "movw %ds, 0x98(%eax)\n\t"
        "movw %cs, 0xbc(%eax)\n\t"
        "movw %ss, 0xc8(%eax)\n\t"
        "popl %edx\n"
        "1: popl %eax\n\t"
        "popfl\n\t"
        "ret $4\n\t");
}

void* MEW4GAPI AddVectoredExceptionHandler(u32 first, void* handler) {
    return vectored_list_add(&g_veh_list, first, handler);
}

u32 MEW4GAPI RemoveVectoredExceptionHandler(void* handle) {
    return vectored_list_remove(&g_veh_list, handle);
}

void* MEW4GAPI AddVectoredContinueHandler(u32 first, void* handler) {
    return vectored_list_add(&g_vch_list, first, handler);
}

u32 MEW4GAPI RemoveVectoredContinueHandler(void* handle) {
    return vectored_list_remove(&g_vch_list, handle);
}

// Windows x86 RtlUnwind behaves as if it returned normally to its caller,
// except control resumes at TargetIp instead of the real return address:
// the caller's nonvolatile registers (ebp/ebx/esi/edi) are restored,
// ReturnValue is left in Eax, and Esp is the post-return value (entry esp
// plus the return address and the 16 bytes of stdcall arguments). The CRT
// unwind helpers rely on this: their TargetIp continuation is an ordinary
// epilogue that pops the helper's own frame. The walk itself stays in C;
// the register capture needs the entry values, so it lives in an asm stub.
extern "C" MEW4GALIGN u32 MEW4GCDECL rtl_unwind_impl(void* target_frame, void* target_ip,
                                          EXCEPTION_RECORD* record, void* return_value,
                                          u32 entry_ebp, u32 entry_ebx, u32 entry_esi,
                                          u32 entry_edi, u32 entry_esp) {
    TEB* teb = teb_current();
    u32 frame = teb ? teb->exception_list : 0xffffffffu;
    EXCEPTION_RECORD local = {};
    if (record) {
        local = *record;
    } else {
        local.ExceptionCode = 0xC0000027u; // STATUS_UNWIND
    }
    local.ExceptionFlags |= 0x00000002u; // EXCEPTION_UNWINDING
    if (!target_frame)
        local.ExceptionFlags |= 0x00000004u; // EXCEPTION_EXIT_UNWIND
    XContext context = {};
    context.ContextFlags = 0x00010007u; // CONTEXT_FULL
    context.Eax = (u32)(uptr)return_value;
    context.Ebx = entry_ebx;
    context.Esi = entry_esi;
    context.Edi = entry_edi;
    context.Ebp = entry_ebp;
    context.Esp = entry_esp + 0x14;
    context.Eip = (u32)(uptr)target_ip;
    context.EFlags = 0x202;
    LOG_DEBUG("exception: RtlUnwind target=%p start=%08x", target_frame, frame);
    // The walk runs host code between guest handlers; the FP environment is
    // the guest's live state at RtlUnwind entry.
    GuestFpContext fp;
    for (u32 depth = 0; depth < 1024 && frame != 0xffffffffu; depth++) {
        if (target_frame && frame == (u32)(uptr)target_frame)
            break;
        if (!is_guest_range((void*)(uptr)frame, 8))
            break;
        u32 next = *(u32*)(uptr)frame;
        u32 handler = *(u32*)(uptr)(frame + 4);
        if (teb)
            teb->exception_list = next;
        if (handler && is_guest_range((void*)(uptr)handler, 1)) {
            LOG_DEBUG("exception: RtlUnwind handler frame=%08x handler=%08x", frame, handler);
            typedef i32(MEW4GCDECL *SehHandler)(EXCEPTION_RECORD*, void*, XContext*, void*);
            u32 disp_ctx = 0;
            fp.enter_guest();
            i32 disp = ((SehHandler)(uptr)handler)(&local, (void*)(uptr)frame, &context, &disp_ctx);
            fp.exit_guest();
            if (disp == 3 /* ExceptionCollidedUnwind */ && disp_ctx) {
                next = disp_ctx;
                if (teb)
                    teb->exception_list = next;
            }
        }
        if (next == frame)
            break;
        frame = next;
    }
    if (teb)
        teb->exception_list = target_frame ? (u32)(uptr)target_frame : 0xffffffffu;
    unblock_fault_signals();
    if (target_ip) {
        XContext resume = {};
        resume.Eip = (u32)(uptr)target_ip;
        resume.Esp = entry_esp + 0x14; // as a stdcall ret 16 would leave it
        resume.EFlags = 0x202;
        resume.Eax = (u32)(uptr)return_value;
        resume.Ebx = entry_ebx;
        resume.Esi = entry_esi;
        resume.Edi = entry_edi;
        resume.Ebp = entry_ebp;
        xcontext_sane_fp(&resume);
        seh_resume(&resume);
    }
    return (u32)(uptr)return_value;
}

__asm__(
    ".text\n"
    ".globl RtlUnwind\n"
    "RtlUnwind:\n"
    "  pushl %edi\n"
    "  pushl %esi\n"
    "  pushl %ebx\n"
    "  pushl %ebp\n"
    "  leal 16(%esp), %eax\n"
    "  pushl %eax\n"
    "  pushl %edi\n"
    "  pushl %esi\n"
    "  pushl %ebx\n"
    "  pushl %ebp\n"
    "  pushl 52(%esp)\n"
    "  pushl 52(%esp)\n"
    "  pushl 52(%esp)\n"
    "  pushl 52(%esp)\n"
    "  call rtl_unwind_impl\n"
    "  addl $36, %esp\n"
    "  popl %ebp\n"
    "  popl %ebx\n"
    "  popl %esi\n"
    "  popl %edi\n"
    "  ret $16\n"
);

u32 MEW4GAPI SetErrorMode(u32 mode) {
    return __atomic_exchange_n(&g_error_mode, mode, __ATOMIC_ACQ_REL);
}

u32 MEW4GAPI GetErrorMode(void) {
    return __atomic_load_n(&g_error_mode, __ATOMIC_ACQUIRE);
}

} // extern "C"

static const ModuleExport g_exception_exports[] = {
    {"SetUnhandledExceptionFilter", 0, (void*)(uptr)&SetUnhandledExceptionFilter, nullptr},
    {"UnhandledExceptionFilter", 0, (void*)(uptr)&UnhandledExceptionFilter, nullptr},
    {"RaiseException", 0, (void*)(uptr)&RaiseException, nullptr},
    {"AddVectoredExceptionHandler", 0, (void*)(uptr)&AddVectoredExceptionHandler, nullptr},
    {"RemoveVectoredExceptionHandler", 0, (void*)(uptr)&RemoveVectoredExceptionHandler, nullptr},
    {"AddVectoredContinueHandler", 0, (void*)(uptr)&AddVectoredContinueHandler, nullptr},
    {"RemoveVectoredContinueHandler", 0, (void*)(uptr)&RemoveVectoredContinueHandler, nullptr},
    {"RtlUnwind", 0, (void*)(uptr)&RtlUnwind, nullptr},
    {"RtlCaptureContext", 0, (void*)(uptr)&RtlCaptureContext, nullptr},
    {"SetErrorMode", 0, (void*)(uptr)&SetErrorMode, nullptr},
    {"GetErrorMode", 0, (void*)(uptr)&GetErrorMode, nullptr},
};

void exceptions_init(void) {
    Module* m = module_find("kernel32.dll");
    if (!m)
        return;
    u32 installed = 0;
    for (u32 i = 0; i < ARRAY_SIZE(g_exception_exports); i++)
        installed += module_set_export_fn(m, g_exception_exports[i].name,
                                          g_exception_exports[i].fn);
    LOG_DEBUG("kernel32: installed %u exception exports", installed);
}
