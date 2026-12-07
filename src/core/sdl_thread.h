#pragma once

#include "core/common.h"

struct Mew4gThread;

// Source-level replacement for pthread_create.
//
// In the static-musl build the thread is created through SDL, so the host libc
// already owns it, and the entry trampoline installs the runtime's musl TCB
// before calling `fn`. In the ordinary build this is a plain pthread.
extern "C" {

Mew4gThread* mew4g_thread_create(const char* name, void* (*fn)(void*), void* arg,
                                 unsigned long stack_size, int detached);
bool mew4g_thread_join(Mew4gThread* t, void** result);
void mew4g_thread_detach(Mew4gThread* t);

// Rename the calling thread (PR_SET_NAME; no pthread needed).
void mew4g_thread_set_name(const char* name);

// Thread identity, used by libc++'s external threading API.
unsigned long long mew4g_thread_current_id(void);
unsigned long long mew4g_thread_id(const Mew4gThread* t);

} // extern "C"
