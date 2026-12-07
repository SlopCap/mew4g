#pragma once

#include "core/common.h"
#include "core/teb.h"

#include <pthread.h>

struct GuestThread {
    TEB* teb;
    u32 id;
    void* host;                // pthread_t or SDL_Thread*
    char name[16];
    void* (*start)(void*);
    void* arg;
    void* result;
    bool joined;
    bool is_main;
    // Runtime completion hook, called after DLL thread/process detach
    // notifications. The Win32 thread object is only signaled from here so a
    // thread that has been joined can no longer receive notifications.
    void (*finished)(GuestThread*);
};

u32 guest_thread_next_id(void);
bool guest_thread_create(usize stack_size, void* (*start)(void*), void* arg, GuestThread* out,
                         bool is_main, void (*finished)(GuestThread*) = nullptr);
bool guest_thread_join(GuestThread* t);
void guest_thread_detach(GuestThread* t);
void guest_thread_exit_current(u32 exit_code) NORETURN;
u32 guest_thread_current_id(void);
// ID of the primary guest thread (the one running WinMain). Used to route
// messages posted from the host/SDL thread.
u32 guest_thread_main_id(void);
// TEB of the primary guest thread, for handle queries that need its base.
TEB* guest_thread_main_teb(void);
void guest_thread_exit_process(u32 exit_code) NORETURN;
void guest_thread_arm_exit_watchdog(u32 exit_code, u32 seconds);
u32 guest_thread_exit_code(void);
bool guest_thread_process_exited(void);
