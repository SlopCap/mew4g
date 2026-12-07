/*
 * M0/M1 probe for the static-musl runtime: bootstrap the host loader, resolve
 * the host SDL, and exercise a few wrappers. This is a build-system smoke test,
 * not part of the runtime.
 */
#include <SDL3/SDL.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>

#include <exception>
#include <stdexcept>

#include "bridge/sdl_dlopen.h"
#include "loader/static_dlopen.h"

struct probe_teb {
    unsigned char pad[0xE00];
    uint32_t host_gs;
    uint32_t musl_gs;
    unsigned char tail[0x1000 - 0xE08];
};

static struct probe_teb* g_teb;

static int g_probe_destroyed;
struct ProbeGuard {
    ~ProbeGuard() { g_probe_destroyed++; }
};

static void probe_deep(int n) {
    ProbeGuard guard;
    if (n == 0)
        throw std::runtime_error("probe exception");
    probe_deep(n - 1);
}

static void bind_fs(void* base) {
    struct user_desc {
        uint32_t entry_number;
        uint32_t base_addr;
        uint32_t limit;
        uint32_t seg_32bit : 1;
        uint32_t contents : 2;
        uint32_t read_exec_only : 1;
        uint32_t limit_in_pages : 1;
        uint32_t seg_not_present : 1;
        uint32_t useable : 1;
        uint32_t lm : 1;
    } desc;
    memset(&desc, 0, sizeof desc);
    desc.entry_number = 0xffffffffu;
    desc.base_addr = (uint32_t)(uintptr_t)base;
    desc.limit = 0xfffff;
    desc.seg_32bit = 1;
    desc.useable = 1;
    desc.limit_in_pages = 1;
    int ret;
    __asm__ __volatile__("int $0x80" : "=a"(ret) : "a"(243), "b"(&desc) : "memory", "cc");
    if (ret < 0) {
        fprintf(stderr, "probe: set_thread_area failed\n");
        return;
    }
    uint16_t sel = (uint16_t)((desc.entry_number << 3) | 3);
    __asm__ __volatile__("movw %0, %%fs" : : "r"(sel));
}

int main(int argc, char** argv) {
    (void)argc;
    if (!mew4g_static_dlopen_init(argv)) {
        fprintf(stderr, "probe: static dlopen bootstrap failed\n");
        return 2;
    }

    g_teb = (struct probe_teb*)mmap(NULL, 0x1000, PROT_READ | PROT_WRITE,
                 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (g_teb == MAP_FAILED)
        return 2;
    g_teb->host_gs = mew4g_static_host_gs();
    g_teb->musl_gs = mew4g_static_musl_gs();
    bind_fs(g_teb);

    if (!sdl_dlopen_init()) {
        fprintf(stderr, "probe: cannot resolve SDL\n");
        return 3;
    }

    int v = SDL_GetVersion();
    printf("probe: SDL %d.%d.%d revision=%s\n", SDL_VERSIONNUM_MAJOR(v),
           SDL_VERSIONNUM_MINOR(v), SDL_VERSIONNUM_MICRO(v), SDL_GetRevision());
    bool ok = SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD);
    printf("probe: SDL_Init(video|gamepad) -> %d (%s) driver=%s\n", ok ? 1 : 0,
           ok ? "ok" : SDL_GetError(), SDL_GetCurrentVideoDriver());
    int n = 0;
    SDL_JoystickID* pads = ok ? SDL_GetGamepads(&n) : nullptr;
    printf("probe: gamepads=%d\n", n);
    if (pads) SDL_free(pads);
    SDL_Quit();

    // C++ unwinding goes through libunwind in this build.
    int caught = 0;
    try {
        probe_deep(4);
    } catch (const std::exception& e) {
        caught = strcmp(e.what(), "probe exception") == 0;
    }
    int rethrown = 0;
    try {
        try {
            throw 7;
        } catch (int) {
            throw;
        }
    } catch (int v) {
        rethrown = v == 7;
    }
    std::exception_ptr ep;
    try {
        throw std::logic_error("probe ptr");
    } catch (...) {
        ep = std::current_exception();
    }
    int replayed = 0;
    try {
        std::rethrow_exception(ep);
    } catch (const std::exception&) {
        replayed = 1;
    }
    bool eh = caught && g_probe_destroyed == 5 && rethrown && replayed;
    printf("probe: c++ exceptions %s (caught=%d destroyed=%d rethrow=%d ptr=%d)\n",
           eh ? "ok" : "FAILED", caught, g_probe_destroyed, rethrown, replayed);
    if (!eh)
        return 5;
    printf("probe: done\n");
    return ok ? 0 : 4;
}
