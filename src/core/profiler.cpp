#include "core/profiler.h"
#include "core/log.h"

#include <signal.h>
#include <sys/time.h>
#include <ucontext.h>
#include <string.h>
#include <stdio.h>
#include <unistd.h>
#include <sys/mman.h>
#include <stdint.h>

// Extremely small statistical sampler. Guest code runs natively, so a SIGPROF
// handler observes the interrupted guest EIP directly. Enabled with
// MEW4G_PROFILE=1; the histogram is dumped on SIGUSR2 so a stall can be
// captured without detaching a debugger (ptrace is restricted here).

static constexpr u32 kBuckets = 4096;
static u32 g_eips[kBuckets];
static u32 g_counts[kBuckets];
static u32 g_bucket_count = 0;

static void prof_handler(int, siginfo_t*, void* ctx) {
    ucontext_t* uc = (ucontext_t*)ctx;
    uptr eip = (uptr)uc->uc_mcontext.gregs[REG_EIP];
    uptr key = eip & ~(uptr)0x3f;
    for (u32 i = 0; i < g_bucket_count; i++) {
        if (g_eips[i] == (u32)key) {
            g_counts[i]++;
            return;
        }
    }
    if (g_bucket_count < kBuckets) {
        g_eips[g_bucket_count] = (u32)key;
        g_counts[g_bucket_count] = 1;
        g_bucket_count++;
    }
}

// Lightweight counters for the runtime primitives that dominate startup.
struct ProfCounter {
    const char* name;
    u64 count;
    u64 ns;
};
static ProfCounter g_counters[8];
static u32 g_counter_count = 0;
static bool g_profiling = false;

bool profiler_active(void) {
    return g_profiling;
}

void prof_note(const char* name, u64 ns) {
    for (u32 i = 0; i < g_counter_count; i++) {
        if (g_counters[i].name == name) {
            g_counters[i].count++;
            g_counters[i].ns += ns;
            return;
        }
    }
    if (g_counter_count < 8) {
        g_counters[g_counter_count].name = name;
        g_counters[g_counter_count].count = 1;
        g_counters[g_counter_count].ns = ns;
        g_counter_count++;
    }
}

static void dump_handler(int, siginfo_t*, void*) {
    char cline[128];
    for (u32 i = 0; i < g_counter_count; i++) {
        int cn = snprintf(cline, sizeof(cline), "COUNTER %s count=%llu total=%llums avg=%.1fus\n",
                          g_counters[i].name, (unsigned long long)g_counters[i].count,
                          (unsigned long long)(g_counters[i].ns / 1000000ull),
                          g_counters[i].count ? (double)g_counters[i].ns / 1000.0 / (double)g_counters[i].count : 0.0);
        if (cn > 0) {
            ssize_t ig = write(2, cline, (usize)cn);
            (void)ig;
        }
    }
    char line[96];
    for (u32 i = 0; i < g_bucket_count; i++) {
        if (g_counts[i] < 3)
            continue;
        int n = snprintf(line, sizeof(line), "PROF %08x %u\n", g_eips[i], g_counts[i]);
        if (n > 0) {
            ssize_t ignored = write(2, line, (usize)n);
            (void)ignored;
        }
    }
}

void profiler_init(void) {
    g_profiling = true;
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = prof_handler;
    sa.sa_flags = SA_SIGINFO | SA_RESTART;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGPROF, &sa, nullptr);

    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = dump_handler;
    sa.sa_flags = SA_SIGINFO | SA_RESTART;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGUSR2, &sa, nullptr);

    struct itimerval it;
    memset(&it, 0, sizeof(it));
    it.it_interval.tv_usec = 5000; // 5 ms
    it.it_value.tv_usec = 5000;
    setitimer(ITIMER_PROF, &it, nullptr);
    LOG_INFO("profiler: sampling enabled (kill -USR2 %d to dump)", (int)getpid());
}
