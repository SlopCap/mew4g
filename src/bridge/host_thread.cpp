// Attach host-created threads to the static runtime's musl TLS.
//
// SDL and the host libraries create threads with glibc's pthread_create. Those
// threads have a glibc TCB but no musl TCB, and the runtime (including dsoal,
// OpenAL, FAudio and libc++) is musl code. Any callback or thread entry that
// runs runtime code therefore has to install a musl TCB and switch %gs before
// the first instruction that touches TLS.

#include "bridge/host_thread.h"

#ifdef MEW4G_STATIC_MUSL

#include "core/log.h"
#include "core/teb.h"
#include "core/guest_thread.h"
#include "bridge/sdl_dlopen.h"
#include "loader/static_dlopen.h"

#include <sys/mman.h>
#include <errno.h>
#include <unistd.h>

struct user_desc {
    u32 entry_number;
    u32 base_addr;
    u32 limit;
    u32 seg_32bit : 1;
    u32 contents : 2;
    u32 read_exec_only : 1;
    u32 limit_in_pages : 1;
    u32 seg_not_present : 1;
    u32 useable : 1;
    u32 lm : 1;
};

static int sys_modify_ldt(int func, void* ptr, unsigned long count) {
    int ret;
    __asm__ __volatile__("int $0x80"
                         : "=a"(ret)
                         : "a"(123), "b"(func), "c"(ptr), "d"(count)
                         : "memory", "cc");
    return ret;
}

// Host TCB selectors live in the LDT, above the range used for Windows TEBs
// (src/core/teb.cpp starts at 1).
#define MEW4G_HOST_LDT_START 4096
#define MEW4G_HOST_LDT_END 8191
#define MEW4G_HOST_LDT_COUNT (MEW4G_HOST_LDT_END - MEW4G_HOST_LDT_START + 1)
static u32 g_host_ldt_next = MEW4G_HOST_LDT_START;
static u32 g_host_ldt_bases[MEW4G_HOST_LDT_COUNT];
static volatile int g_host_ldt_lock;

static inline void host_ldt_lock(void) {
    while (__atomic_exchange_n(&g_host_ldt_lock, 1, __ATOMIC_ACQUIRE) != 0)
        __asm__ __volatile__("pause");
}

static inline void host_ldt_unlock(void) {
    __atomic_store_n(&g_host_ldt_lock, 0, __ATOMIC_RELEASE);
}

extern "C" int __mew4g_tls_pool_init(void);
extern "C" unsigned short __mew4g_tls_install(void);
extern "C" void __mew4g_tls_release(unsigned short);

// TEBs for host threads come from a dedicated pool: allocating through the
// arena would take a lock (SDL) before this thread has bound a TEB, and the
// SDL wrappers keep their per-call state in that TEB.
#define MEW4G_HOST_TEB_COUNT 1024

static void* g_teb_pool;
static u8 g_teb_used[MEW4G_HOST_TEB_COUNT];

static TEB* alloc_teb(void) {
    void* pool = __atomic_load_n(&g_teb_pool, __ATOMIC_ACQUIRE);
    if (!pool) {
        void* fresh = mmap(nullptr, MEW4G_HOST_TEB_COUNT * sizeof(TEB),
                           PROT_READ | PROT_WRITE,
                           MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (fresh == MAP_FAILED)
            return nullptr;
        void* expected = nullptr;
        if (!__atomic_compare_exchange_n(&g_teb_pool, &expected, fresh, false,
                                         __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            munmap(fresh, MEW4G_HOST_TEB_COUNT * sizeof(TEB));
            pool = expected;
        } else {
            pool = fresh;
        }
    }
    for (u32 i = 0; i < MEW4G_HOST_TEB_COUNT; ++i) {
        u8 expected = 0;
        if (__atomic_compare_exchange_n(&g_teb_used[i], &expected, 1, false,
                                        __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
            return (TEB*)((u8*)pool + (usize)i * sizeof(TEB));
    }
    return nullptr;
}

unsigned short mew4g_host_sel_fixup(unsigned short host_sel,
                                               unsigned short musl_sel,
                                               u32 host_base) {
    if (!host_sel || !musl_sel || host_sel != musl_sel || !host_base)
        return host_sel;
    host_ldt_lock();
    u32 allocated = g_host_ldt_next - MEW4G_HOST_LDT_START;
    for (u32 i = 0; i < allocated; ++i) {
        if (g_host_ldt_bases[i] == host_base) {
            u32 index = MEW4G_HOST_LDT_START + i;
            host_ldt_unlock();
            return (unsigned short)((index << 3) | 7);
        }
    }
    if (g_host_ldt_next > MEW4G_HOST_LDT_END) {
        host_ldt_unlock();
        return host_sel;
    }
    u32 index = g_host_ldt_next++;
    user_desc desc;
    memset(&desc, 0, sizeof(desc));
    desc.entry_number = index;
    desc.base_addr = host_base;
    desc.limit = 0xfffff;
    desc.seg_32bit = 1;
    desc.contents = 0;
    desc.read_exec_only = 0;
    desc.limit_in_pages = 1;
    desc.seg_not_present = 0;
    desc.useable = 1;
    int rc = sys_modify_ldt(1, &desc, sizeof(desc));
    if (rc < 0) {
        --g_host_ldt_next;
        host_ldt_unlock();
        LOG_ERROR("host_thread: cannot create the host TCB LDT selector: %s",
                  strerror(-rc));
        return host_sel;
    }
    g_host_ldt_bases[index - MEW4G_HOST_LDT_START] = host_base;
    host_ldt_unlock();
    return (unsigned short)((index << 3) | 7);
}

static u32 raw_gettid(void) {
    u32 tid;
    __asm__ __volatile__("int $0x80" : "=a"(tid) : "0"(224) : "memory");
    return tid;
}

void mew4g_host_thread_enter(void) {
    // clone() copies %fs, so a freshly created host thread inherits the
    // creator's TEB. Only trust it when it belongs to this thread.
    u32 tid = raw_gettid();
    u32 teb_tid = 0;
    u16 fs = 0, musl_sel = 0;
    __asm__ __volatile__("movw %%fs, %0" : "=r"(fs));
    if (fs) {
        __asm__ __volatile__("movl %%fs:%c1, %0" : "=r"(teb_tid) : "i"(0xE0C));
        __asm__ __volatile__("movw %%fs:%c1, %0" : "=r"(musl_sel) : "i"(0xE04));
    }
    if (teb_tid == tid && musl_sel) {
        mew4g_gs_set(musl_sel);
        TEB* teb = teb_current();
        if (teb) ++teb->host_attach_depth;
        return;
    }

    // First entry on this thread. Capture the host selector before the musl
    // TCB takes over.
    u16 host_sel = 0;
    __asm__ __volatile__("movw %%gs, %0" : "=r"(host_sel));
    u16 raw_sel = host_sel;
    u32 host_base = 0;
    __asm__ __volatile__("movl %%gs:0, %0" : "=r"(host_base));
    unsigned short new_musl = __mew4g_tls_install();
    if (!new_musl) {
        // Runtime logging itself requires musl TLS. Continuing would corrupt
        // the host TCB, so fail closed before entering any runtime code.
        static const char msg[] = "host_thread: cannot install musl TLS\n";
        long ignored;
        __asm__ __volatile__("int $0x80"
                             : "=a"(ignored)
                             : "a"(4), "b"(2), "c"(msg), "d"(sizeof(msg) - 1)
                             : "memory");
        _exit(127);
    }

    TEB* teb = alloc_teb();
    if (!teb) {
        LOG_ERROR("host_thread: cannot allocate TEB");
        _exit(127);
    }
    u32 id = guest_thread_next_id();
    if (!teb_bind_thread(teb, teb_peb(), id, 0, 0)) {
        LOG_ERROR("host_thread: cannot bind TEB");
        _exit(127);
    }
    teb->host_owned = 1;
    teb->host_attach_depth = 1;
    host_sel = mew4g_host_sel_fixup(host_sel, new_musl, host_base);
    teb->host_gs_sel = host_sel;
    teb->musl_gs_sel = new_musl;
    LOG_DEBUG("host_thread: attached thread %u tid=%u (raw gs=%04x base=%p musl gs=%04x host gs=%04x)",
              id, tid, (unsigned)raw_sel, (void*)host_base, (unsigned)new_musl,
              (unsigned)host_sel);
}

bool mew4g_host_thread_attached(void) {
    // Same test mew4g_host_thread_enter uses: clone() copies %fs, so a host
    // thread can point at its creator's TEB. Only trust a TEB whose host_tid
    // matches this thread.
    u32 tid = raw_gettid();
    u16 fs = 0, musl_sel = 0;
    u32 teb_tid = 0;
    __asm__ __volatile__("movw %%fs, %0" : "=r"(fs));
    if (!fs)
        return false;
    __asm__ __volatile__("movl %%fs:%c1, %0" : "=r"(teb_tid) : "i"(0xE0C));
    __asm__ __volatile__("movw %%fs:%c1, %0" : "=r"(musl_sel) : "i"(0xE04));
    return teb_tid == tid && musl_sel;
}

void mew4g_host_thread_leave(void) {
    TEB* teb = teb_current();
    if (!teb) {
        LOG_ERROR("host_thread: leave without a bound TEB");
        _exit(127);
    }
    if (teb->host_attach_depth > 1) {
        --teb->host_attach_depth;
        return;
    }
    teb->host_attach_depth = 0;
    mew4g_gs_set((u16)teb->host_gs_sel);
}

void mew4g_host_thread_release(void) {
    // This runs after leave(), so %gs is the host TCB and musl TLS cannot be
    // read here. The TEB is still installed on %fs.
    u32 self = 0;
    __asm__ __volatile__("movl %%fs:0x18, %0" : "=r"(self));
    TEB* teb = (TEB*)(uptr)self;
    if (!teb || !teb->host_owned || teb->host_attach_depth != 0)
        return;
    u16 musl = (u16)teb->musl_gs_sel;
    u16 host = (u16)teb->host_gs_sel;
    usize index = ((u8*)teb - (u8*)g_teb_pool) / sizeof(TEB);
    // teb_unbind_current() frees the guest TLS blocks through the runtime's
    // allocator, which reads musl TLS, so run it on the musl TCB; the host TCB
    // is restored once nothing else touches runtime state.
    mew4g_gs_set(musl);
    teb_unbind_current();
    mew4g_gs_set(host);
    __mew4g_tls_release(musl);
    __atomic_store_n(&g_teb_used[index], 0, __ATOMIC_RELEASE);
}

#else

void mew4g_host_thread_enter(void) {}
void mew4g_host_thread_leave(void) {}
void mew4g_host_thread_release(void) {}
bool mew4g_host_thread_attached(void) { return true; }

#endif
