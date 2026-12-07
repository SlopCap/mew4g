#include "module/module.h"
#include "core/guest_thread.h"
#include "core/log.h"
#include "core/teb.h"

extern "C" char mew4g_stubs_begin[], mew4g_stubs_end[];

bool module_is_placeholder(const void* fn) {
    uptr address = (uptr)fn;
    return address >= (uptr)mew4g_stubs_begin && address < (uptr)mew4g_stubs_end;
}

extern "C" void MEW4GAPI mew4g_unimplemented_stub(void) {
    LOG_ERROR("placeholder called for unresolved export from %p; terminating",
              __builtin_return_address(0));
    guest_thread_exit_process(0xC0000139u); // STATUS_ENTRYPOINT_NOT_FOUND
}

extern "C" void MEW4GALIGN mew4g_stub_log_c(const char* name, u32 guest_ret) {
    LOG_ERROR("placeholder called: %s from guest %08x; terminating", name, guest_ret);
    guest_thread_exit_process(0xC0000139u); // STATUS_ENTRYPOINT_NOT_FOUND
}
