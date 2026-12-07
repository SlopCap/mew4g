#include "core/common.h"
#include "win32/win32.h"
#include "module/module.h"
#include "core/teb.h"
#include <ifaddrs.h>
#include <net/if.h>
#include <sys/socket.h>

namespace {

constexpr u32 NETWORK_ALIVE_LAN = 0x00000001;

struct QOCINFO {
    u32 dwSize;
    u32 dwFlags;
    u32 dwInSpeed;
    u32 dwOutSpeed;
};

BOOL MEW4GAPI IsNetworkAlive(u32* flags) {
    if (flags) *flags = 0;
    struct ifaddrs* interfaces = nullptr;
    if (getifaddrs(&interfaces) != 0) return FALSE_;
    bool alive = false;
    for (struct ifaddrs* p = interfaces; p; p = p->ifa_next) {
        if (p->ifa_addr && (p->ifa_flags & IFF_UP) && (p->ifa_flags & IFF_RUNNING) &&
            !(p->ifa_flags & IFF_LOOPBACK) &&
            (p->ifa_addr->sa_family == AF_INET || p->ifa_addr->sa_family == AF_INET6)) {
            alive = true;
            break;
        }
    }
    freeifaddrs(interfaces);
    if (alive && flags) *flags = NETWORK_ALIVE_LAN;
    return alive ? TRUE_ : FALSE_;
}

BOOL MEW4GAPI IsDestinationReachableA(const char* destination, QOCINFO* info) {
    (void)destination;
    if (info) {
        info->dwFlags = 0;
        info->dwInSpeed = 0;
        info->dwOutSpeed = 0;
    }
    teb_set_last_error(ERROR_CALL_NOT_IMPLEMENTED);
    return FALSE_;
}

BOOL MEW4GAPI IsDestinationReachableW(const u16* destination, QOCINFO* info) {
    (void)destination;
    if (info) {
        info->dwFlags = 0;
        info->dwInSpeed = 0;
        info->dwOutSpeed = 0;
    }
    teb_set_last_error(ERROR_CALL_NOT_IMPLEMENTED);
    return FALSE_;
}

} // namespace

extern "C" BOOL MEW4GAPI mew4g_network_alive(u32* flags) {
    return IsNetworkAlive(flags);
}

static const ModuleExport g_sensapi_exports[] = {
    {"IsNetworkAlive", 0, (void*)&IsNetworkAlive, nullptr},
    {"IsDestinationReachableA", 0, (void*)&IsDestinationReachableA, nullptr},
    {"IsDestinationReachableW", 0, (void*)&IsDestinationReachableW, nullptr},
};

void sensapi_init(void) {
    module_register_builtin("sensapi.dll", g_sensapi_exports,
                            (u32)ARRAY_SIZE(g_sensapi_exports), 0, nullptr);
}
