#pragma once

#include "core/common.h"

void kernel32_init(void);
// Host CPU count and compacted affinity mask (bit i = i-th usable CPU).
extern "C" void mew4g_host_cpu_info(u32* count, u32* mask);
// Applies a compacted affinity mask to the calling thread/process.
extern "C" bool mew4g_host_apply_affinity(u32 mask);
// Applies a compacted affinity mask to another host thread by its Linux tid.
extern "C" bool mew4g_host_apply_affinity_tid(u32 mask, u32 tid);
// The process affinity mask; the full system mask until it is restricted.
extern "C" u32 mew4g_process_affinity_mask(void);
// Index of the CPU the calling thread is running on, in compacted order.
extern "C" u32 mew4g_host_current_cpu_index(void);
extern "C" void kernel32_set_command_line(const char* cmdline);
extern "C" void kernel32_ensure_process_params(void);

// I/O completion ports. Overlapped file and socket operations complete
// synchronously here, so they queue their packet through this hook to wake a
// thread blocked in GetQueuedCompletionStatus.
extern "C" bool iocp_complete(u32 handle, void* overlapped, u32 bytes, u32 status);
// Drops the completion-port association of a handle that is being closed.
extern "C" void iocp_forget_handle(u32 handle);
// Queue and cancel a waitable-timer APC for the thread that set it.
extern "C" bool kernel32_queue_timer_apc(u32 thread_id, u32 timer, u32 routine, u32 arg, u32 low, u32 high);
extern "C" void kernel32_cancel_timer_apc(u32 timer);
extern "C" void kernel32_apc_thread_exit(u32 thread_id);
extern "C" bool kernel32_queue_socket_apc(u32 thread_id, u32 routine, u32 error,
                                           u32 bytes, u32 overlapped, u32 flags);
