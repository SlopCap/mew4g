#pragma once

#include "core/common.h"
#include "core/handles.h"

void thread_init(void);
void thread_main_started(void);
extern "C" void thread_main_finished(u32 exit_code);
extern "C" bool thread_duplicate_current(u32* out);
extern "C" bool thread_duplicate_handle(u32 source, u32* out);
void thread_close_object(HandleType type, void* ptr);
bool thread_get_id(u32 handle, u32* id);
// Reads a thread's affinity mask, falling back to the process mask for threads
// that have not had an explicit affinity set.
bool thread_get_affinity(u32 handle, u32* mask);
// Stores a thread's affinity mask and returns the previous one. The calling
// thread is pinned immediately; another live thread is pinned by its host tid.
bool thread_set_affinity(u32 handle, u32 mask, u32* previous);
// Apply a new process mask to the main thread and live guest threads.
bool thread_set_process_affinity(u32 mask);
// Start time of the thread in FILETIME ticks; false for unknown threads.
extern "C" bool thread_get_start_filetime(u32 handle, u64* ticks);
// ntdll!NtQueryInformationThread. Implemented here because the thread objects
// are private to this translation unit.
extern "C" u32 MEW4GAPI NtQueryInformationThread(u32 handle, u32 info_class,
                                                 void* info, u32 info_len,
                                                 u32* return_len);
bool thread_duplicate_sync_handle(u32 handle, u32* out);
// Open a process-local named synchronization object without creating it.
u32 thread_open_named_sync(const char* name, HandleType type);
// Fills the IDs of the process thread (first) and live guest threads for a
// Toolhelp snapshot; returns the number written.
u32 thread_snapshot_ids(u32* out, u32 cap);
// Exits the calling guest thread when TerminateThread() was requested for it.
// Blocking Win32 calls invoke this after they return so a terminated thread
// unwinds at the next safe point instead of running guest code forever.
extern "C" void thread_check_terminate(void);
