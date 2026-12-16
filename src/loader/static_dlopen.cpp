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
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "config.h"
#include "loader/static_dlopen.h"
#include "core/log.h"

#include <elf.h>
#include <errno.h>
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
#ifndef MFD_CLOEXEC
#define MFD_CLOEXEC 0x0001u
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
    __asm__ __volatile__("movw %%gs,%0" : "=r"(v) : : "memory");
    return v;
}

void mew4g_gs_set(u16 selector) {
    __asm__ __volatile__("movw %0,%%gs" : : "r"(selector) : "memory");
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

static bool pread_all(int fd, void* dst, usize len, off_t off) {
    u8* p = (u8*)dst;
    usize done = 0;
    while (done < len) {
        ssize_t n = pread(fd, p + done, len - done, off + (off_t)done);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return false;
        }
        if (n == 0)
            return false;
        done += (usize)n;
    }
    return true;
}

static bool write_all(int fd, const void* src, usize len) {
    const u8* p = (const u8*)src;
    usize done = 0;
    while (done < len) {
        ssize_t n = write(fd, p + done, len - done);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return false;
        }
        if (n == 0)
            return false;
        done += (usize)n;
    }
    return true;
}

static int phdr_prot(u32 p_flags) {
    int prot = 0;
    if (p_flags & PF_R)
        prot |= PROT_READ;
    if (p_flags & PF_W)
        prot |= PROT_WRITE;
    if (p_flags & PF_X)
        prot |= PROT_EXEC;
    return prot;
}

static bool elf_load(int fd, LoadedElf* out, char* interp, usize interp_cap) {
    Elf32_Ehdr eh;
    if (!pread_all(fd, &eh, sizeof eh, 0))
        return false;
    if (memcmp(eh.e_ident, ELFMAG, SELFMAG) || eh.e_ident[EI_CLASS] != ELFCLASS32 ||
        eh.e_machine != EM_386 || eh.e_phnum == 0 || eh.e_phnum > 64 ||
        eh.e_phentsize != sizeof(Elf32_Phdr))
        return false;
    Elf32_Phdr ph[64];
    if (!pread_all(fd, ph, eh.e_phnum * sizeof(Elf32_Phdr), (off_t)eh.e_phoff))
        return false;

    bool any_load = false;
    u32 min_va = 0xffffffffu, max_va = 0;
    for (u32 i = 0; i < eh.e_phnum; i++) {
        if (ph[i].p_type != PT_LOAD || ph[i].p_memsz == 0)
            continue;
        if (ph[i].p_filesz > ph[i].p_memsz)
            return false;
        u32 seg_end = ph[i].p_vaddr + ph[i].p_memsz;
        if (seg_end < ph[i].p_vaddr)
            return false;
        any_load = true;
        if (ph[i].p_vaddr < min_va)
            min_va = ph[i].p_vaddr;
        if (seg_end > max_va)
            max_va = seg_end;
    }
    if (!any_load)
        return false;
    min_va &= 0xfffff000u;
    max_va = (max_va + 0xfffu) & 0xfffff000u;
    if (max_va <= min_va)
        return false;
    u32 span = max_va - min_va;
    bool dyn = eh.e_type == ET_DYN;
    int flags = MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE;
    if (!dyn)
        flags |= MAP_FIXED;
    void* base = mmap(dyn ? nullptr : (void*)(uptr)min_va, span, PROT_NONE, flags, -1, 0);
    if (base == MAP_FAILED)
        return false;
    u32 load_bias = dyn ? ((u32)(uptr)base - min_va) : 0;

    struct MappedSeg {
        u32 beg;
        u32 end;
        int prot;
    };
    MappedSeg segs[64];
    u32 nsegs = 0;

    // Populate all PT_LOAD segments inside the single reservation without
    // unmapping, so adjacent segments sharing a 4 KiB page boundary never
    // zero out each other's bytes.
    for (u32 i = 0; i < eh.e_phnum; i++) {
        if (ph[i].p_type != PT_LOAD || ph[i].p_memsz == 0)
            continue;
        u32 off = ph[i].p_vaddr & 0xfffu;
        u32 beg = load_bias + (ph[i].p_vaddr & 0xfffff000u);
        u32 sz = (ph[i].p_memsz + off + 0xfffu) & 0xfffff000u;
        if (mprotect((void*)(uptr)beg, sz, PROT_READ | PROT_WRITE) != 0) {
            munmap(base, span);
            return false;
        }
        if (ph[i].p_filesz &&
            !pread_all(fd, (u8*)(uptr)beg + off, ph[i].p_filesz, (off_t)ph[i].p_offset)) {
            munmap(base, span);
            return false;
        }
        segs[nsegs++] = {beg, beg + sz, phdr_prot(ph[i].p_flags)};
    }

    // Apply final segment permissions, taking the union on any shared boundary pages.
    for (u32 i = 0; i < nsegs; i++) {
        if (mprotect((void*)(uptr)segs[i].beg, segs[i].end - segs[i].beg, segs[i].prot) != 0) {
            munmap(base, span);
            return false;
        }
    }
    for (u32 i = 0; i < nsegs; i++) {
        for (u32 j = i + 1; j < nsegs; j++) {
            u32 ov_beg = segs[i].beg > segs[j].beg ? segs[i].beg : segs[j].beg;
            u32 ov_end = segs[i].end < segs[j].end ? segs[i].end : segs[j].end;
            if (ov_beg < ov_end) {
                int combined = segs[i].prot | segs[j].prot;
                if (mprotect((void*)(uptr)ov_beg, ov_end - ov_beg, combined) != 0) {
                    munmap(base, span);
                    return false;
                }
            }
        }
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
            if (!pread_all(fd, interp, n, (off_t)ph[i].p_offset)) {
                munmap(base, span);
                return false;
            }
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
    constexpr usize kStackBufSize = 1u << 20;
    usize str_bytes = 7 + strlen(hex) + 1 + strlen(stub_path) + 1;
    usize vec_bytes = (usize)words * 4 + 16;
    if (str_bytes + vec_bytes + 4096 > kStackBufSize)
        return 0;

    u8* buf = (u8*)malloc(kStackBufSize);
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

    u8* top = buf + kStackBufSize;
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
    if (__atomic_load_n(&g_initialized, __ATOMIC_ACQUIRE))
        return true;

    const u8* stub = nullptr;
    usize stub_size = 0;
#ifdef MEW4G_STUB_EMBEDDED
    stub = mew4g_stub_elf;
    stub_size = mew4g_stub_elf_len;
#endif
    char stub_path[64];
    if (stub) {
        g_stub_fd = memfd_create("mew4g-ldstub", MFD_CLOEXEC);
        if (g_stub_fd < 0 || !write_all(g_stub_fd, stub, stub_size)) {
            if (g_stub_fd >= 0) {
                close(g_stub_fd);
                g_stub_fd = -1;
            }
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
        if (!interp[0]) {
            LOG_ERROR("static_dlopen: helper %s has no PT_INTERP", stub_path);
            return false;
        }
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
        u32* early_block = nullptr;
        u32* orig_sp = nullptr;
        if (argv) {
            orig_sp = (u32*)argv - 1;
        } else {
            early_block = early_sp_block();
            orig_sp = early_block;
        }
        if (!orig_sp) {
            LOG_ERROR("static_dlopen: cannot reconstruct the initial stack");
            return false;
        }
        u32 sp = build_stack(orig_sp, stub_path, hex, &stub_elf, &interp_elf);
        free(early_block);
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

    __atomic_store_n(&g_initialized, true, __ATOMIC_RELEASE);
    LOG_DEBUG("static_dlopen: host loader ready (host gs=%04x musl gs=%04x)",
             g_host_gs, g_musl_gs);
    return true;
}

const Mew4gDlopen* mew4g_static_dlopen(void) {
    return __atomic_load_n(&g_initialized, __ATOMIC_ACQUIRE) ? &g_linker : nullptr;
}
