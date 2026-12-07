/*
 * Static-dlopen bootstrap for the i386 musl build.
 *
 * musl does not support dlopen in statically linked binaries. The established
 * way around that (detour, Cosmopolitan, graphics.gd's "musl + dlopen") is to
 * pretend to be the kernel for a tiny dynamically linked helper: map the
 * helper, map its PT_INTERP (the host ld-linux), enter the host loader with a
 * synthetic initial stack, and have the helper's main() hand back the host
 * dlopen/dlsym and longjmp into the static program.
 *
 * The helper cannot return normally: the host loader has its own libc and its
 * own %gs thread pointer. We save musl's selector before entering and restore
 * it in mew4g_static_dlopen_link() before longjmp, so the static runtime keeps
 * its TLS. Guest-visible code and musl stay on musl TLS; host calls switch to
 * the host selector.
 */
#define _GNU_SOURCE
#include "config.h"
#include "loader/static_dlopen.h"
#include "core/log.h"

#include <elf.h>
#include <fcntl.h>
#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000
#endif

#ifdef MEW4G_STUB_EMBEDDED
#include "generated/static_dlopen_stub.h"
#endif

static Mew4gDlopen g_linker;
static jmp_buf g_jmp;
static u16 g_musl_gs;
static u16 g_host_gs;
static bool g_initialized;
static int g_stub_fd = -1;

u16 mew4g_gs_get(void) {
    u16 v;
    __asm__ __volatile__("movw %%gs,%0" : "=r"(v));
    return v;
}

void mew4g_gs_set(u16 selector) {
    __asm__ __volatile__("movw %0,%%gs" : : "r"(selector));
}

u16 mew4g_static_host_gs(void) { return g_host_gs; }
u16 mew4g_static_musl_gs(void) { return g_musl_gs; }

// Called by the helper's main() (running on host libc) with the captured
// dl* table. We are on the host thread pointer here.
__attribute__((used)) void mew4g_static_dlopen_link(Mew4gDlopen* linker) {
    g_linker = *linker;
    g_host_gs = mew4g_gs_get();
    mew4g_gs_set(g_musl_gs);
    longjmp(g_jmp, 1);
}

typedef struct {
    u32 base;
    u32 entry;
    u32 phdr;
    u16 phnum;
    u16 phent;
} LoadedElf;

static bool elf_load(int fd, LoadedElf* out, char* interp, usize interp_cap) {
    Elf32_Ehdr eh;
    if (pread(fd, &eh, sizeof eh, 0) != (ssize_t)sizeof eh)
        return false;
    if (memcmp(eh.e_ident, ELFMAG, SELFMAG) || eh.e_ident[EI_CLASS] != ELFCLASS32 ||
        eh.e_machine != EM_386 || eh.e_phnum > 64)
        return false;
    Elf32_Phdr ph[64];
    if (pread(fd, ph, eh.e_phnum * sizeof(Elf32_Phdr), eh.e_phoff) !=
        (ssize_t)(eh.e_phnum * sizeof(Elf32_Phdr)))
        return false;

    u32 min_va = 0xffffffffu, max_va = 0;
    for (u32 i = 0; i < eh.e_phnum; i++) {
        if (ph[i].p_type != PT_LOAD)
            continue;
        if (ph[i].p_vaddr < min_va)
            min_va = ph[i].p_vaddr;
        if (ph[i].p_vaddr + ph[i].p_memsz > max_va)
            max_va = ph[i].p_vaddr + ph[i].p_memsz;
    }
    min_va &= 0xfffff000u;
    max_va = (max_va + 0xfffu) & 0xfffff000u;
    u32 span = max_va - min_va;
    bool dyn = eh.e_type == ET_DYN;
    int flags = MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE;
    if (!dyn)
        flags |= MAP_FIXED;
    void* base = mmap(dyn ? nullptr : (void*)(uptr)min_va, span, PROT_NONE, flags, -1, 0);
    if (base == MAP_FAILED)
        return false;
    munmap(base, span);
    u32 load_bias = dyn ? ((u32)(uptr)base - min_va) : 0;

    for (u32 i = 0; i < eh.e_phnum; i++) {
        if (ph[i].p_type != PT_LOAD)
            continue;
        u32 off = ph[i].p_vaddr & 0xfffu;
        u32 beg = load_bias + (ph[i].p_vaddr & 0xfffff000u);
        u32 sz = (ph[i].p_memsz + off + 0xfffu) & 0xfffff000u;
        void* m = mmap((void*)(uptr)beg, sz, PROT_READ | PROT_WRITE,
                       MAP_FIXED | MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (m == MAP_FAILED)
            return false;
        if (ph[i].p_filesz &&
            pread(fd, (u8*)m + off, ph[i].p_filesz, ph[i].p_offset) !=
                (ssize_t)ph[i].p_filesz)
            return false;
        int prot = 0;
        if (ph[i].p_flags & PF_R)
            prot |= PROT_READ;
        if (ph[i].p_flags & PF_W)
            prot |= PROT_WRITE;
        if (ph[i].p_flags & PF_X)
            prot |= PROT_EXEC;
        mprotect(m, sz, prot);
    }

    u32 phdr_va = load_bias + eh.e_phoff;
    bool have_phdr = false;
    for (u32 i = 0; i < eh.e_phnum; i++) {
        if (ph[i].p_type == PT_PHDR) {
            phdr_va = load_bias + ph[i].p_vaddr;
            have_phdr = true;
            break;
        }
    }
    if (!have_phdr) {
        for (u32 i = 0; i < eh.e_phnum; i++) {
            if (ph[i].p_type == PT_LOAD && eh.e_phoff >= ph[i].p_offset &&
                eh.e_phoff < ph[i].p_offset + ph[i].p_filesz) {
                phdr_va = load_bias + ph[i].p_vaddr + (eh.e_phoff - ph[i].p_offset);
                break;
            }
        }
    }

    out->base = load_bias;
    out->entry = load_bias + eh.e_entry;
    out->phdr = phdr_va;
    out->phnum = eh.e_phnum;
    out->phent = eh.e_phentsize;
    if (interp && interp_cap) {
        interp[0] = 0;
        for (u32 i = 0; i < eh.e_phnum; i++) {
            if (ph[i].p_type != PT_INTERP)
                continue;
            usize n = ph[i].p_filesz < interp_cap - 1 ? ph[i].p_filesz : interp_cap - 1;
            if (pread(fd, interp, n, ph[i].p_offset) != (ssize_t)n)
                return false;
            interp[n] = 0;
            break;
        }
    }
    return true;
}

static u32 build_stack(u32* orig_sp, const char* stub_path, const char* hex,
                       const LoadedElf* stub, const LoadedElf* interp) {
    i32 argc = (i32)orig_sp[0];
    char** argv = (char**)(orig_sp + 1);
    char** envp = argv + argc + 1;
    u32 envc = 0;
    while (envp[envc])
        envc++;
    Elf32_auxv_t* auxv = (Elf32_auxv_t*)(envp + envc + 1);
    u32 auxc = 0;
    while (auxv[auxc].a_type)
        auxc++;

    u32 words = 1 + 2 + 1 + envc + 1 + auxc * 2 + 2;
    u8* buf = (u8*)malloc(1 << 20);
    if (!buf)
        return 0;

    // Strings live at the low end; the initial stack block at the high end so
    // that pushes grow down into the buffer.
    char* strings = (char*)buf;
    char* linker = strings;
    strcpy(linker, "linker");
    strings += 7;
    char* hx = strings;
    strcpy(hx, hex);
    strings += strlen(hex) + 1;
    char* path = strings;
    strcpy(path, stub_path);
    strings += strlen(stub_path) + 1;

    u8* top = buf + (1 << 20);
    u32* st = (u32*)(((uptr)(top - (usize)words * 4)) & ~(uptr)15u);
    u32* x = st;
    *x++ = 2;
    *x++ = (u32)(uptr)linker;
    *x++ = (u32)(uptr)hx;
    *x++ = 0;
    memcpy(x, envp, envc * 4);
    x += envc;
    *x++ = 0;
    Elf32_auxv_t* na = (Elf32_auxv_t*)x;
    memcpy(na, auxv, auxc * sizeof(Elf32_auxv_t));
    for (u32 i = 0; i < auxc; i++) {
        switch (na[i].a_type) {
        case AT_PHDR: na[i].a_un.a_val = stub->phdr; break;
        case AT_PHENT: na[i].a_un.a_val = stub->phent; break;
        case AT_PHNUM: na[i].a_un.a_val = stub->phnum; break;
        case AT_BASE: na[i].a_un.a_val = interp->base; break;
        case AT_ENTRY: na[i].a_un.a_val = stub->entry; break;
        case AT_EXECFN: na[i].a_un.a_val = (u32)(uptr)path; break;
        case AT_FLAGS: na[i].a_un.a_val = 0; break;
        case AT_PAGESZ: na[i].a_un.a_val = 4096; break;
        default: break;
        }
    }
    x += auxc * 2;
    *x++ = 0;
    *x++ = 0;
    return (u32)(uptr)st;
}

__attribute__((noreturn)) static void enter_loader(u32 sp, u32 entry) {
    register u32 e __asm__("eax") = entry;
    __asm__ __volatile__(
        "movl %0, %%esp\n\t"
        "xorl %%edx, %%edx\n\t" // rtld_fini
        "jmp *%%eax\n\t"
        :: "r"(sp), "a"(e) : "memory");
    __builtin_unreachable();
}

static void hex_u32(char* out, u32 v) {
    char tmp[16];
    int n = 0;
    do {
        tmp[n++] = "0123456789abcdef"[v & 15];
        v >>= 4;
    } while (v);
    for (int i = 0; i < n; i++)
        out[i] = tmp[n - 1 - i];
    out[n] = 0;
}

extern "C" char** environ;

namespace {

// Before main() there is no argv to derive argc/envp/auxv from. environ still
// points into the initial stack, and the auxiliary vector follows the
// environment pointers there, so a block with the layout build_stack() expects
// can be rebuilt from it.
u32* early_sp_block() {
    char** envp = environ;
    if (!envp)
        return nullptr;
    u32 envc = 0;
    while (envp[envc])
        envc++;
    Elf32_auxv_t* auxv = (Elf32_auxv_t*)(envp + envc + 1);
    u32 auxc = 0;
    while (auxv[auxc].a_type)
        auxc++;

    u32 words = 1 + 1 + envc + 1 + auxc * 2 + 2;
    u32* block = (u32*)calloc(words, sizeof(u32));
    if (!block)
        return nullptr;
    // block[0] = argc (0), block[1] = argv terminator, then the real envp.
    memcpy(block + 2, envp, envc * sizeof(char*));
    memcpy(block + 3 + envc, auxv, auxc * sizeof(Elf32_auxv_t));
    return block;
}

} // namespace

bool mew4g_static_dlopen_init(char** argv) {
    if (g_initialized)
        return true;

    const u8* stub = nullptr;
    usize stub_size = 0;
#ifdef MEW4G_STUB_EMBEDDED
    stub = mew4g_stub_elf;
    stub_size = mew4g_stub_elf_len;
#endif
    char stub_path[64];
    if (stub) {
        g_stub_fd = memfd_create("mew4g-ldstub", 0);
        if (g_stub_fd < 0 || write(g_stub_fd, stub, stub_size) != (ssize_t)stub_size) {
            LOG_ERROR("static_dlopen: cannot create helper memfd");
            return false;
        }
        snprintf(stub_path, sizeof(stub_path), "/proc/self/fd/%d", g_stub_fd);
    } else {
        const char* path = MEW4G_STATIC_DLOPEN_STUB;
        if (!path[0]) {
            LOG_ERROR("static_dlopen: no embedded helper and MEW4G_STATIC_DLOPEN_STUB is empty");
            return false;
        }
        snprintf(stub_path, sizeof(stub_path), "%s", path);
    }

    g_musl_gs = mew4g_gs_get();
    if (setjmp(g_jmp) == 0) {
        LoadedElf stub_elf = {};
        LoadedElf interp_elf = {};
        char interp[256];
        int fd = open(stub_path, O_RDONLY | O_CLOEXEC);
        if (fd < 0 || !elf_load(fd, &stub_elf, interp, sizeof(interp))) {
            LOG_ERROR("static_dlopen: cannot load helper %s", stub_path);
            if (fd >= 0)
                close(fd);
            return false;
        }
        close(fd);
        int ifd = open(interp, O_RDONLY | O_CLOEXEC);
        if (ifd < 0 || !elf_load(ifd, &interp_elf, nullptr, 0)) {
            LOG_ERROR("static_dlopen: cannot load interpreter %s", interp);
            if (ifd >= 0)
                close(ifd);
            return false;
        }
        close(ifd);
        char hex[16];
        hex_u32(hex, (u32)(uptr)&mew4g_static_dlopen_link);
        u32* orig_sp = nullptr;
        if (argv) {
            orig_sp = (u32*)argv - 1;
        } else {
            orig_sp = early_sp_block();
        }
        if (!orig_sp) {
            LOG_ERROR("static_dlopen: cannot reconstruct the initial stack");
            return false;
        }
        u32 sp = build_stack(orig_sp, stub_path, hex, &stub_elf, &interp_elf);
        if (!sp)
            return false;
        enter_loader(sp, interp_elf.entry);
    }

    // The host glibc malloc uses brk, which starts right after this static
    // (musl) image. A randomized brk base can overlap the mappings made by the
    // loader, so fence off the heap: glibc's malloc then falls back to mmap.
    void* cur = sbrk(0);
    if (cur != (void*)-1) {
        uptr start = ((uptr)cur + 0xfffu) & ~(uptr)0xfffu;
        void* fence = mmap((void*)start, 64u << 20, PROT_NONE,
                           MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE | MAP_NORESERVE,
                           -1, 0);
        if (fence != MAP_FAILED && (uptr)fence != start) {
            munmap(fence, 64u << 20);
            fence = MAP_FAILED;
        }
        if (fence != MAP_FAILED)
            LOG_DEBUG("static_dlopen: fenced host brk at %p", (void*)start);
    }

    g_initialized = true;
    LOG_DEBUG("static_dlopen: host loader ready (host gs=%04x musl gs=%04x)",
             g_host_gs, g_musl_gs);
    return true;
}

const Mew4gDlopen* mew4g_static_dlopen(void) {
    return g_initialized ? &g_linker : nullptr;
}
