#pragma once

#include "core/common.h"
#include "module/module.h"

void loader_init(void);

// Acquire/release the recursive loader lock for LdrLockLoaderLock. Each lock
// must be paired with an unlock on the same thread.
void loader_api_lock(void);
void loader_api_unlock(void);
void loader_add_search_dir(const char* dir);
Module* loader_load_exe(const char* path);
Module* loader_load_library(const char* name);
Module* loader_load_library_exact(const char* name);
Module* loader_load_library_ex(const char* name, u32 flags);
// Drop one reference. Returns false for an invalid or already unreferenced
// module; unloading happens when the last reference goes away.
bool loader_free_library(Module* m);
// DllMain/TLS callback notifications for a newly started guest thread and for
// one that is exiting. The initial thread gets neither.
void loader_thread_attach(void);
void loader_thread_detach(void);
// DLL_PROCESS_DETACH for every module still loaded, in reverse load order.
// Runs at most once; called on the exiting main thread while its TEB exists.
void loader_process_detach(void);
void* loader_get_proc(const char* module_name, const char* name, u16 ordinal);
// Translate a pointer into a loaded image's original (pre-relocation) range to
// the corresponding address in its relocated mapping. Unmodified images and
// pointers that are already mapped are returned unchanged. Some binaries carry
// hand-patched code with absolute references that lack base relocations and
// only work when the image lands at its preferred base.
const void* loader_rebase_image_pointer(const void* ptr);
bool loader_run_exe(Module* m, int argc, char** argv);
void loader_dump_modules(void);
