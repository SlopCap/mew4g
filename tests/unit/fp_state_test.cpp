#include "core/fp_state.h"
#include <math.h>
#include <stdio.h>

#define CHECK(x)                                                               \
    do {                                                                       \
        if (!(x)) {                                                            \
            fprintf(stderr, "failed line %d: %s\n", __LINE__, #x);             \
            return 1;                                                          \
        }                                                                      \
    } while (0)

static u16 read_cw(void) {
    u16 cw = 0;
    __asm__ __volatile__("fnstcw %0" : "=m"(cw));
    return cw;
}

static u32 read_mxcsr(void) {
    u32 mxcsr = 0;
    __asm__ __volatile__("stmxcsr %0" : "=m"(mxcsr));
    return mxcsr;
}

static void write_cw(u16 cw) {
    __asm__ __volatile__("fldcw %0" : : "m"(cw));
}

static void write_mxcsr(u32 mxcsr) {
    __asm__ __volatile__("ldmxcsr %0" : : "m"(mxcsr));
}

int main() {
    fp_reset_host_env();
    CHECK(read_cw() == 0x037f);
    CHECK((read_mxcsr() & 0xffc0u) == 0x1f80u);

    // Baseline double-precision exp2 under host 64-bit x87 CW.
    volatile double arg = -3.7;
    double ref = exp2(arg);

    // GuestCallFp switches to 53-bit Windows CW (0x027f) and restores the
    // caller's host FP environment even if guest code narrows precision to
    // 24-bit (0x007f, like D3D9 without D3DCREATE_FPU_PRESERVE) and alters
    // MXCSR rounding mode.
    {
        GuestCallFp fp;
        CHECK(read_cw() == 0x027f);
        CHECK((read_mxcsr() & 0xffc0u) == 0x1f80u);
        write_cw(0x007f);
        write_mxcsr(0x5f80u); // round toward +inf
    }
    CHECK(read_cw() == 0x037f);
    CHECK((read_mxcsr() & 0xffc0u) == 0x1f80u);

    // HostCallFp saves a guest's narrowed 24-bit CW (0x007f) and altered
    // MXCSR, switches to the clean host FP environment so libm/FFmpeg double
    // precision is unaffected, and restores the guest's state on exit.
    write_cw(0x007f);
    write_mxcsr(0x3f80u); // round toward -inf
    CHECK(read_cw() == 0x007f);
    {
        HostCallFp fp;
        CHECK(read_cw() == 0x037f);
        CHECK((read_mxcsr() & 0xffc0u) == 0x1f80u);
        double got = exp2(arg);
        CHECK(fabs(got - ref) < 1e-12);
    }
    CHECK(read_cw() == 0x007f);
    CHECK((read_mxcsr() & 0xffc0u) == 0x3f80u);

    fp_reset_host_env();
    puts("fp_state ok");
    return 0;
}
