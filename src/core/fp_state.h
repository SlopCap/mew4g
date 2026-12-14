#pragma once

#include "core/common.h"

// Guest PE code runs on host threads and freely writes the x87 register
// stack, control word, and MXCSR: game DLLs routinely leave values pushed on
// the x87 stack when their DllMain returns, and some change the precision
// control or unmask FP exceptions. Both the Win32 and SysV i386 ABIs treat
// the FP environment as volatile across calls, so the runtime must never
// expose guest FP state to host code. A stale x87 stack is fatal: the next
// host `fld` overflows the stack, reads an indefinite NaN, and every FP
// comparison goes unordered - GLib's param-spec checks and GTK's cairo
// surface setup both break exactly that way when a game's DllMains have run
// on the loader thread. The helpers below restore the host default FP
// environment across every host<->guest transition.

static inline void fp_reset_host_env(void) {
    // fninit: CW = 0x037f (extended precision, round to nearest, all
    // exceptions masked), empty register stack, cleared status word.
    __asm__ __volatile__("fninit");
    const u32 mxcsr = 0x1f80; // all SSE exceptions masked, round to nearest
    __asm__ __volatile__("ldmxcsr %0" : : "m"(mxcsr));
}

static inline void fp_reset_guest_env(void) {
    // Windows i386 threads start with 53-bit (double) x87 precision, unlike
    // the host's default extended precision. Guest code that relies on
    // rounding at double precision must not see the host setting.
    __asm__ __volatile__("fninit");
    const u16 cw = 0x027f;
    __asm__ __volatile__("fldcw %0" : : "m"(cw));
    const u32 mxcsr = 0x1f80;
    __asm__ __volatile__("ldmxcsr %0" : : "m"(mxcsr));
}

// Full x87 + MMX + SSE state image (fxsave layout). fxsave/fxrstor require a
// 16-byte aligned memory operand.
struct FpState {
    u8 image[512] __attribute__((aligned(16)));
};

static inline void fp_save(FpState* s) {
    __asm__ __volatile__("fxsave %0" : "=m"(*s));
}

static inline void fp_restore(const FpState* s) {
    __asm__ __volatile__("fxrstor %0" : : "m"(*s) : "memory");
}

// Host->guest call boundary. Saves the caller's FP state (whether host default
// or an active guest caller's precision/rounding/XMM state), runs the guest
// callback in a clean Windows 53-bit FP environment, and restores the caller's
// saved state on return (discarding any stale x87 stack entries left behind).
struct GuestCallFp {
    FpState saved_;
    GuestCallFp(void) {
        fp_save(&saved_);
        fp_reset_guest_env();
    }
    ~GuestCallFp(void) { fp_restore(&saved_); }
    GuestCallFp(const GuestCallFp&) = delete;
    GuestCallFp& operator=(const GuestCallFp&) = delete;
};

// Guest->host call boundary for host libraries (such as FFmpeg/libm) called
// directly from a guest thread. Saves the guest's FP state (e.g. D3D9 24-bit
// single-precision x87 CW 0x007f without D3DCREATE_FPU_PRESERVE), runs host
// code with the clean SysV i386 FP environment, and restores the guest's state
// on return.
struct HostCallFp {
    FpState saved_;
    HostCallFp(void) {
        fp_save(&saved_);
        fp_reset_host_env();
    }
    ~HostCallFp(void) { fp_restore(&saved_); }
    HostCallFp(const HostCallFp&) = delete;
    HostCallFp& operator=(const HostCallFp&) = delete;
};

// Lightweight control-word guard for host libm calls returning in st(0).
// Preserves the x87 register stack (st(0)..st(7)) while temporarily restoring
// host 64-bit x87 precision (0x037f) and default MXCSR (0x1f80), so musl
// libm's double-precision polynomial arithmetic does not break when D3D9 has
// lowered the guest x87 control word to 24-bit single precision (0x007f).
struct HostFpCwGuard {
    u16 saved_cw_;
    u32 saved_mxcsr_;
    HostFpCwGuard(void) {
        __asm__ __volatile__("fnstcw %0" : "=m"(saved_cw_));
        __asm__ __volatile__("stmxcsr %0" : "=m"(saved_mxcsr_));
        const u16 host_cw = 0x037f;
        const u32 host_mxcsr = 0x1f80;
        __asm__ __volatile__("fldcw %0" : : "m"(host_cw));
        __asm__ __volatile__("ldmxcsr %0" : : "m"(host_mxcsr));
    }
    ~HostFpCwGuard(void) {
        __asm__ __volatile__("fldcw %0" : : "m"(saved_cw_));
        __asm__ __volatile__("ldmxcsr %0" : : "m"(saved_mxcsr_));
    }
    HostFpCwGuard(const HostFpCwGuard&) = delete;
    HostFpCwGuard& operator=(const HostFpCwGuard&) = delete;
};

// Guest FP context while the runtime dispatches guest SEH handlers or
// filters. Runtime dispatch code runs with the host default environment;
// guest handlers run with the guest's own environment. Whatever a handler
// leaves behind stays visible to the next handler and to the resumed guest,
// matching Windows, where the FP environment is simply the thread's live
// state throughout exception dispatch.
struct GuestFpContext {
    FpState state;

    GuestFpContext(void) {
        fp_save(&state);
        fp_reset_host_env();
    }

    // Enter guest code (SEH handler, exception filter, unwind target).
    void enter_guest(void) { fp_restore(&state); }

    // Return to runtime code after guest code ran: keep what the guest left
    // for the next handler or for the resume, then protect the runtime.
    void exit_guest(void) {
        fp_save(&state);
        fp_reset_host_env();
    }
};
