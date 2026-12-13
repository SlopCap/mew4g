#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Attach the calling host thread (SDL audio callback thread, thread created by
// a host library, ...) to the runtime: install a musl TCB the first time and
// switch %gs to it. Every enter must be paired with a leave.
void mew4g_host_thread_enter(void);
void mew4g_host_thread_leave(void);
// Call once, right before a host thread that went through
// mew4g_host_thread_enter() exits. Leave only restores the host TCB, so
// callbacks on a long-lived thread (SDL audio) keep their runtime state.
void mew4g_host_thread_release(void);
// True when the calling thread already owns a bound guest TEB (%fs) and a
// runtime musl TCB. Host-library callbacks (FAudio's mixing thread) use this
// to attach/leave only on threads that are not already guest threads.
bool mew4g_host_thread_attached(void);

// The kernel hands out GDT TLS entries first-come-first-served. When musl's
// TCB lands on the same entry glibc was using, reloading the glibc selector
// would point at the musl TCB. This returns a selector that still resolves to
// the host TCB (an LDT descriptor) in that case.
unsigned short mew4g_host_sel_fixup(unsigned short host_sel,
                                    unsigned short musl_sel, uint32_t host_base);

#ifdef __cplusplus
}
#endif
