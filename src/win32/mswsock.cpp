// Minimal MSWSOCK. Galaxy's SDK imports AcceptEx/GetAcceptExSockaddrs at load
// time even when it never accepts peer connections. Answering failure cleanly
// keeps the module loadable; Galaxy then treats peer networking as unavailable.

#include "win32/mswsock.h"

#include "core/common.h"
#include "win32/win32.h"
#include "core/teb.h"
#include "module/module.h"

namespace {

constexpr u32 kWsaenotsock = 10038;

BOOL MEW4GAPI AcceptEx(u32 listen_socket, u32 accept_socket, void* output_buffer,
                       u32 receive_len, u32 local_len, u32 remote_len,
                       u32* bytes_received, void* overlapped) {
    (void)listen_socket;
    (void)accept_socket;
    (void)output_buffer;
    (void)receive_len;
    (void)local_len;
    (void)remote_len;
    (void)overlapped;
    if (bytes_received)
        *bytes_received = 0;
    teb_set_last_error(kWsaenotsock);
    return FALSE_;
}

void MEW4GAPI GetAcceptExSockaddrs(void* output_buffer, u32 receive_len,
                                   u32 local_len, u32 remote_len,
                                   void** local_sockaddr, i32* local_sockaddr_len,
                                   void** remote_sockaddr,
                                   i32* remote_sockaddr_len) {
    (void)output_buffer;
    (void)receive_len;
    (void)local_len;
    (void)remote_len;
    if (local_sockaddr)
        *local_sockaddr = nullptr;
    if (local_sockaddr_len)
        *local_sockaddr_len = 0;
    if (remote_sockaddr)
        *remote_sockaddr = nullptr;
    if (remote_sockaddr_len)
        *remote_sockaddr_len = 0;
}

} // namespace

static const ModuleExport g_mswsock_exports[] = {
    {"AcceptEx", 0, (void*)&AcceptEx, nullptr},
    {"GetAcceptExSockaddrs", 0, (void*)&GetAcceptExSockaddrs, nullptr},
};

void mswsock_init(void) {
    module_register_builtin("mswsock.dll", g_mswsock_exports,
                            (u32)ARRAY_SIZE(g_mswsock_exports), 0, nullptr);
}
