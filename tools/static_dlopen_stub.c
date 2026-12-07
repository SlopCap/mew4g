/*
 * Tiny dynamically linked i386 helper used by the static-musl runtime to get
 * access to the host dynamic linker's dlopen/dlsym.
 *
 * This program is built against the *host* (glibc) and only ever runs during
 * the static-dlopen bootstrap: the loader maps it, maps its PT_INTERP
 * (ld-linux.so.2), enters the host loader, and this main() captures the host
 * dl* entry points and longjmps back into the static runtime.
 *
 * The .symver lines pin the symbols to the oldest glibc versions available on
 * i386, so the stub links and runs on old and new glibc alike.
 */
#define _GNU_SOURCE
#include <dlfcn.h>

__asm__(".symver dlopen,dlopen@GLIBC_2.1");
__asm__(".symver dlsym,dlsym@GLIBC_2.0");
__asm__(".symver dlvsym,dlvsym@GLIBC_2.1");
__asm__(".symver dlclose,dlclose@GLIBC_2.0");
__asm__(".symver dlerror,dlerror@GLIBC_2.0");
__asm__(".symver __libc_start_main,__libc_start_main@GLIBC_2.0");

void _ITM_registerTMCloneTable(void) {}
void _ITM_deregisterTMCloneTable(void) {}
void __gmon_start__(void) {}
__attribute__((visibility("hidden"))) void __cxa_finalize(void) {}

typedef struct {
    void* (*dlopen)(const char*, int);
    void* (*dlsym)(void*, const char*);
    void* (*dlvsym)(void*, const char*, const char*);
    int (*dlclose)(void*);
    char* (*dlerror)(void);
} DTLinker;

static unsigned long hexstrtoul(const char* s)
{
    unsigned long result = 0;
    for (int c; (c = *s++);) {
        if (c >= '0' && c <= '9')
            c -= '0';
        else {
            c &= ~0x20;
            c -= 'A' - 0xa;
        }
        result = (result << 4) | (unsigned long)c;
    }
    return result;
}

int main(int argc, char** argv)
{
    if (argc != 2)
        return 1;
    void (*jump)(DTLinker*) = (void (*)(DTLinker*))hexstrtoul(argv[1]);
    DTLinker linker;
    linker.dlopen = dlopen;
    linker.dlsym = dlsym;
    linker.dlvsym = dlvsym;
    linker.dlclose = dlclose;
    linker.dlerror = dlerror;
    jump(&linker);
    return 0;
}
