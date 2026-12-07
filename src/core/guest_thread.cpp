#include "core/guest_thread.h"
#include "core/sdl_thread.h"
#include "core/arena.h"
#include "core/fp_state.h"
#include "bridge/ui_bridge.h"
#include "win32/opengl32.h"
#include "win32/thread.h"
#include "pe/loader.h"

#include <sys/mman.h>
#include "core/log.h"

#include <pthread.h>
#include <setjmp.h>
#include <unistd.h>
#include <stdio.h>
#include <signal.h>

#ifdef MEW4G_STATIC_MUSL
#include <SDL3/SDL.h>
#include "bridge/sdl_dlopen.h"
#include "bridge/host_thread.h"
#include "core/sync.h"

// Provided by the vendored musl (src/env/mew4g_tls.c).
extern "C" int __mew4g_tls_pool_init(void);
extern "C" unsigned short __mew4g_tls_install(void);
extern "C" void __mew4g_tls_release(unsigned short);
// src/core/guest_stack.S
extern "C" void* mew4g_call_on_stack(void* sp, void* (*fn)(void*), void* arg);
#endif

static u32 g_next_thread_id = 1;
// __thread state lives in musl TLS; every thread installs a TCB before
// touching it (see trampoline).
static __thread u32 g_current_thread_id = 0;
static __thread u32 g_thread_exit_code = 0;
static u32 g_main_thread_id = 0;
static TEB* g_main_teb = nullptr;
static u32 g_exit_code = 0;
static volatile bool g_process_exited = false;
static volatile bool g_exit_process_from_worker = false;
static __thread bool g_exit_is_process = false;

u32 guest_thread_next_id(void) {
    // Called before a thread has bound its TEB, so it must not take a lock
    // that goes through SDL.
    return __atomic_fetch_add(&g_next_thread_id, 1, __ATOMIC_RELAXED);
}

static void* setup_altstack(void) {
    const usize size = 64 * 1024;
    void* mem = malloc(size);
    if (!mem)
        return nullptr;
    stack_t ss;
    memset(&ss, 0, sizeof(ss));
    ss.ss_sp = mem;
    ss.ss_size = size;
    ss.ss_flags = 0;
    if (sigaltstack(&ss, nullptr) != 0) {
        free(mem);
        return nullptr;
    }
    return mem;
}

static void teardown_altstack(void* mem) {
    if (!mem)
        return;
    stack_t ss;
    memset(&ss, 0, sizeof(ss));
    ss.ss_flags = SS_DISABLE;
    sigaltstack(&ss, nullptr);
    free(mem);
}

// ExitThread/ExitProcess abandon the guest stack with a longjmp back into
// run_entry; there is no way to unwind arbitrary x86 guest code.
static __thread jmp_buf g_exit_jmp;
static __thread bool g_exit_armed;

static void* run_entry(void* p) {
    GuestThread* t = (GuestThread*)p;
    if (setjmp(g_exit_jmp) == 0) {
        g_exit_armed = true;
        t->result = t->start(t->arg);
    } else {
        t->result = (void*)(uptr)g_thread_exit_code;
    }
    // Windows notifies every loaded DLL when a thread exits, and runs
    // DLL_PROCESS_DETACH once for the process when its main thread ends. Both
    // need the thread's TEB and TLS blocks, which are still installed here.
    if (t->is_main || g_exit_is_process || g_process_exited) {
        guest_thread_arm_exit_watchdog(g_exit_is_process ? g_exit_code : (u32)(uptr)t->result, 2);
        loader_process_detach();
    } else {
        loader_thread_detach();
    }
    bool is_main = t->is_main;
    void* result = t->result;
    u32 tid = t->id;
    // Detach notifications are done, so unloading another module on this
    // thread must no longer target this one.
    teb_unlink_thread(t->teb);
    if (t->finished)
        t->finished(t);
    // t may have been freed by t->finished(t); do not dereference it below.
    opengl32_thread_detach();
    g_exit_armed = false;
    if (is_main || g_exit_is_process) {
        if (is_main)
            thread_main_finished((u32)(uptr)result);
        __atomic_store_n(&g_process_exited, true, __ATOMIC_RELEASE);
        ui_bridge_wake();
    }
    LOG_DEBUG("guest_thread %u returned %p", tid, result);
    return result;
}

static void* trampoline(void* p) {
    GuestThread* t = (GuestThread*)p;

#ifdef MEW4G_STATIC_MUSL
    // The host created this thread (SDL/glibc) and gave it a glibc TCB. Save
    // that selector, then install a musl TCB for the runtime. The code before
    // __mew4g_tls_install must not touch thread-local storage.
    u16 host_gs = 0;
    __asm__ __volatile__("movw %%gs, %0" : "=r"(host_gs));
    u32 host_base = 0;
    __asm__ __volatile__("movl %%gs:0, %0" : "=r"(host_base));
    unsigned short musl_gs = __mew4g_tls_install();
    if (!musl_gs) {
        // %gs is still the host TCB; do not touch musl TLS/stdio here.
        return nullptr;
    }
#endif

    void* altstack = setup_altstack();
    u32 stack_base = (u32)(uptr)t->teb->stack_base;
    void* stack_mem = (void*)(uptr)t->teb->stack_limit;
    if (!teb_bind_thread(t->teb, teb_peb(), t->id, stack_base, t->teb->stack_limit)) {
        LOG_ERROR("guest_thread %u: failed to bind TEB", t->id);
        teardown_altstack(altstack);
#ifdef MEW4G_STATIC_MUSL
        // %fs is not bound, so restore %gs directly instead of calling
        // sdl_host_enter() (which reads fs:0xE00), and release the musl TCB.
        u16 host_selector = mew4g_host_sel_fixup(host_gs, musl_gs, host_base);
        __asm__ __volatile__("movw %0, %%gs" : : "r"(host_selector));
        __mew4g_tls_release(musl_gs);
#endif
        return nullptr;
    }
#ifdef MEW4G_STATIC_MUSL
    u16 host_selector = mew4g_host_sel_fixup(host_gs, musl_gs, host_base);
    t->teb->host_gs_sel = host_selector;
    t->teb->musl_gs_sel = musl_gs;
#endif
    g_current_thread_id = t->id;
    mew4g_thread_set_name(t->name);
    // Linux clone()/pthread_create() inherits the parent thread's x87 CW and
    // MXCSR. A guest thread whose x87 precision was narrowed (e.g. D3D9
    // without D3DCREATE_FPU_PRESERVE sets 24-bit 0x007f) would otherwise pass
    // that state to new runtime worker threads (breaking libm/FFmpeg double
    // precision) and guest threads. Start every new thread in the clean host
    // FP environment; guest entry points switch to 53-bit via GuestCallFp.
    fp_reset_host_env();
    // The initial thread only receives DLL_PROCESS_ATTACH notifications for
    // the modules it started with.
    if (!t->is_main)
        loader_thread_attach();
    LOG_DEBUG("guest_thread %u running (teb=%p stack=%08x-%08x)", t->id, t->teb,
              t->teb->stack_limit, t->teb->stack_base);

    void* result;
#ifdef MEW4G_STATIC_MUSL
    // Guest code runs on the Win32 thread stack; the host frame keeps its own.
    // Do not dereference `t` after run_entry returns: once the guest signals
    // completion, another thread may CloseHandle + free the owning ThreadObj.
    result = mew4g_call_on_stack((void*)(uptr)stack_base, run_entry, t);
    // Back in the (musl) trampoline frame on the host stack: the guest stack
    // and sigaltstack are no longer in use, so reclaim them before unbinding.
    arena_free(&g_arena, stack_mem, 0);
    teardown_altstack(altstack);
    teb_unbind_current();
    __asm__ __volatile__("movw %0, %%gs" : : "r"(host_selector));
    // Hand the pool TCB back so the next thread can use it; the TEB itself is
    // arena-owned and released with the process.
    __mew4g_tls_release(musl_gs);
#else
    (void)stack_mem;
    result = run_entry(t);
    teardown_altstack(altstack);
    teb_unbind_current();
#endif
    return result;
}

#ifdef MEW4G_STATIC_MUSL
// SDL thread entry points return int; the runtime's thread functions return
// void*.
static int SDLCALL sdl_trampoline(void* p) {
    return (int)(intptr_t)trampoline(p);
}
#endif

bool guest_thread_create(usize stack_size, void* (*start)(void*), void* arg, GuestThread* out,
                         bool is_main, void (*finished)(GuestThread*)) {
    if (!teb_peb()) {
        LOG_ERROR("guest_thread: PEB not initialized");
        return false;
    }
    if (stack_size < 64 * 1024)
        stack_size = 64 * 1024;
    stack_size = (stack_size + kPageSize - 1) & ~(usize)(kPageSize - 1);

    TEB* teb = (TEB*)arena_alloc_top(&g_arena, sizeof(TEB), kPageSize,
                                     PROT_READ | PROT_WRITE);
    if (!teb)
        return false;
    void* stack = arena_alloc_top(&g_arena, stack_size, kPageSize,
                                  PROT_READ | PROT_WRITE);
    if (!stack) {
        arena_free(&g_arena, teb, sizeof(TEB));
        return false;
    }

    memset(teb, 0, sizeof(TEB));
    teb->stack_base = (u32)(uptr)stack + (u32)stack_size;
    teb->stack_limit = (u32)(uptr)stack;
    teb->self = (u32)(uptr)teb;
    teb->peb = (u32)(uptr)teb_peb();
    teb->unique_process = 1;
    teb->unique_thread = guest_thread_next_id();
    teb->exception_list = 0xffffffffu;

    memset(out, 0, sizeof(*out));
    out->teb = teb;
    out->id = teb->unique_thread;
    out->start = start;
    out->arg = arg;
    out->is_main = is_main;
    out->finished = finished;
    snprintf(out->name, sizeof(out->name), "mew4g-g%u", out->id);
    if (is_main) {
        g_main_thread_id = out->id;
        g_main_teb = teb;
    }

#ifdef MEW4G_STATIC_MUSL
    out->host = SDL_CreateThread(sdl_trampoline, out->name, out);
    if (!out->host) {
        LOG_ERROR("guest_thread: SDL_CreateThread failed: %s", SDL_GetError());
        arena_free(&g_arena, stack, stack_size);
        arena_free(&g_arena, teb, sizeof(TEB));
        return false;
    }
#else
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstack(&attr, stack, stack_size);
    int rc = pthread_create((pthread_t*)&out->host, &attr, trampoline, out);
    pthread_attr_destroy(&attr);
    if (rc != 0) {
        LOG_ERROR("guest_thread: pthread_create failed: %s", strerror(rc));
        arena_free(&g_arena, stack, stack_size);
        arena_free(&g_arena, teb, sizeof(TEB));
        return false;
    }
#endif
    LOG_DEBUG("guest_thread %u created (host %p, stack %08x-%08x)", out->id, out->host,
             (u32)(uptr)stack, (u32)(uptr)stack + (u32)stack_size);
    return true;
}

bool guest_thread_join(GuestThread* t) {
    if (!t || t->joined)
        return false;
    // If ExitProcess was called from a worker thread, the guest main thread
    // may still be blocked indefinitely and will never exit on its own.
    if (t->is_main && __atomic_load_n(&g_exit_process_from_worker, __ATOMIC_ACQUIRE)) {
        guest_thread_detach(t);
        return true;
    }
#ifdef MEW4G_STATIC_MUSL
    int status = 0;
    SDL_WaitThread((SDL_Thread*)t->host, &status);
    t->result = (void*)(uptr)status;
#else
    void* ret = nullptr;
    int rc = pthread_join((pthread_t)t->host, &ret);
    if (rc != 0) {
        LOG_ERROR("guest_thread: join %u failed: %s", t->id, strerror(rc));
        return false;
    }
    t->result = ret;
#endif
    t->joined = true;
    return true;
}

void guest_thread_detach(GuestThread* t) {
    if (!t || t->joined)
        return;
#ifdef MEW4G_STATIC_MUSL
    SDL_DetachThread((SDL_Thread*)t->host);
#else
    pthread_detach((pthread_t)t->host);
#endif
    t->joined = true;
}

static void exit_current(u32 code, bool process) NORETURN;
static void exit_current(u32 code, bool process) {
    g_thread_exit_code = code;
    if (process) {
        g_exit_code = code;
        g_exit_is_process = true;
        if (g_current_thread_id != g_main_thread_id)
            __atomic_store_n(&g_exit_process_from_worker, true, __ATOMIC_RELEASE);
    }
    if (g_exit_armed)
        longjmp(g_exit_jmp, 1);
    if (process) {
        __atomic_store_n(&g_process_exited, true, __ATOMIC_RELEASE);
        ui_bridge_wake();
    }
    // Not a guest thread (should not happen): there is no guest frame to
    // unwind to, and musl's pthread_exit is deliberately not part of the
    // static-musl link (it would pull in pthread_create).
    LOG_ERROR("guest: exit(%u) from a thread without a guest frame", code);
    _exit((int)code);
}

void guest_thread_exit_current(u32 exit_code) {
    LOG_DEBUG("guest: ExitThread(%u) from thread %u", exit_code, g_current_thread_id);
    exit_current(exit_code, false);
}

u32 guest_thread_current_id(void) {
    return g_current_thread_id;
}

u32 guest_thread_main_id(void) {
    return g_main_thread_id;
}

TEB* guest_thread_main_teb(void) {
    return g_main_teb;
}

static volatile int g_exit_watchdog_code;
static u32 g_exit_watchdog_armed;

static void exit_watchdog_handler(int) {
    _exit(g_exit_watchdog_code);
}

void guest_thread_arm_exit_watchdog(u32 exit_code, u32 seconds) {
    if (__atomic_exchange_n(&g_exit_watchdog_armed, 1u, __ATOMIC_ACQ_REL))
        return;
    g_exit_watchdog_code = (int)exit_code;
    struct sigaction sa = {};
    sa.sa_handler = exit_watchdog_handler;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGALRM, &sa, nullptr);
    alarm(seconds ? seconds : 1u);
}

void guest_thread_exit_process(u32 exit_code) {
    LOG_INFO("guest: ExitProcess(%u) from thread %u", exit_code, g_current_thread_id);
    guest_thread_arm_exit_watchdog(exit_code, 2);
    exit_current(exit_code, true);
}

u32 guest_thread_exit_code(void) {
    return g_exit_code;
}

bool guest_thread_process_exited(void) {
    return g_process_exited;
}
