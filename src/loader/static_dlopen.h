#pragma once

#include "core/common.h"

// Minimal view of the host dynamic linker, captured by the bootstrap stub.
struct Mew4gDlopen {
    void* (*dlopen)(const char* filename, int flags);
    void* (*dlsym)(void* handle, const char* symbol);
    void* (*dlvsym)(void* handle, const char* symbol, const char* version);
    int (*dlclose)(void* handle);
    char* (*dlerror)(void);
};

// Bootstraps the host dynamic linker from a statically linked musl binary.
// `argv` is the argv passed to main(); the embedded helper ELF is extracted to
// an anonymous file and run through the host's ld-linux.
//
// On return the host libc has been loaded into this process and
// mew4g_static_dlopen() is valid. The caller's %gs (musl TLS) is restored
// before returning; host calls must switch to mew4g_static_host_gs().
bool mew4g_static_dlopen_init(char** argv);
const Mew4gDlopen* mew4g_static_dlopen(void);

// i386 TLS selectors. A thread runs with either its host libc selector or its
// musl selector in %gs; these switch between the two.
u16 mew4g_gs_get(void);
void mew4g_gs_set(u16 selector);

// Selector installed by the host loader on the thread that ran the bootstrap.
u16 mew4g_static_host_gs(void);
u16 mew4g_static_musl_gs(void);
