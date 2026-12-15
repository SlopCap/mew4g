// Minimal IP Helper API. Report one host non-loopback IPv4 adapter and its
// hardware address; the rest of the interface table remains a limited shim.

#include "win32/iphlpapi.h"

#include "core/common.h"
#include "core/handles.h"
#include "core/sync.h"
#include "win32/win32.h"
#include "module/module.h"
#include "core/log.h"
#include "core/teb.h"
#include "core/time.h"

#include <errno.h>
#include <poll.h>
#include <unistd.h>
#include <sys/socket.h>
#include <string.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netpacket/packet.h>
#include <arpa/inet.h>

namespace {

struct IpAddrString {
    u32 next;
    char ip[16];
    char mask[16];
    u32 context;
};

struct IpAdapterInfo {
    u32 next;
    u32 combo_index;
    char adapter_name[260];       // MAX_ADAPTER_NAME_LENGTH + 4
    char description[132];        // MAX_ADAPTER_DESCRIPTION_LENGTH + 4
    u32 address_length;
    u8 address[8];                // MAX_ADAPTER_ADDRESS_LENGTH
    u32 index;
    u32 type;                     // MIB_IF_TYPE_ETHERNET
    u32 dhcp_enabled;
    u32 current_ip_address;       // pointer to IpAddrString
    IpAddrString ip_address_list;
    IpAddrString gateway_list;
    IpAddrString dhcp_server;
    u32 have_wins;
    IpAddrString primary_wins;
    IpAddrString secondary_wins;
    u32 lease_obtained;
    u32 lease_expires;
};

static_assert(sizeof(IpAdapterInfo) == 640, "IP_ADAPTER_INFO layout");
static_assert(sizeof(IpAddrString) == 40, "IP_ADDR_STRING layout");

// MIB_IFROW, the interface record GetIfEntry fills. The synthetic adapter is
// the only interface, so the index GetBestInterface and GetAdaptersInfo report
// resolves here to the same address, type, and description.
struct MibIfRow {
    u16 name[256];        // MAX_INTERFACE_NAME_LEN
    u32 index;
    u32 type;
    u32 mtu;
    u32 speed;
    u32 phys_addr_len;
    u8 phys_addr[8];      // MAXLEN_PHYSADDR
    u32 admin_status;
    u32 oper_status;
    u32 last_change;
    u32 in_octets;
    u32 in_ucast_pkts;
    u32 in_nucast_pkts;
    u32 in_discards;
    u32 in_errors;
    u32 in_unknown_protos;
    u32 out_octets;
    u32 out_ucast_pkts;
    u32 out_nucast_pkts;
    u32 out_discards;
    u32 out_errors;
    u32 out_qlen;
    u32 descr_len;
    u8 descr[256];        // MAXLEN_IFDESCR
};

static_assert(sizeof(MibIfRow) == 860, "MIB_IFROW layout");

constexpr u32 kErrorBufferOverflow = 111;
constexpr u32 kErrorInsufficientBuffer = 122;
constexpr u32 kErrorInvalidParameter = 87;

constexpr u32 kAdapterIndex = 1;
constexpr u32 kIfTypeEthernet = 6;            // IF_TYPE_ETHERNET_CSMACD
constexpr u32 kIfAdminStatusUp = 1;           // MIB_IF_ADMIN_STATUS_UP
constexpr u32 kIfOperStatusOperational = 5;   // MIB_IF_OPER_STATUS_OPERATIONAL
constexpr u32 kIfMtu = 1500;
constexpr u32 kIfSpeed = 100000000;

struct HostAdapter {
    char name[IF_NAMESIZE];
    u8 mac[6];
    u32 address;
    u32 mask;
    u32 flags;
};

// Ask the kernel routing table which local IPv4 address handles external
// traffic (UDP connect sends no packets). Returns 0 if no route exists.
static u32 default_route_ipv4(void) {
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0)
        return 0;
    sockaddr_in dst = {};
    dst.sin_family = AF_INET;
    dst.sin_port = htons(53);
    dst.sin_addr.s_addr = htonl(0x01010101u); // 1.1.1.1
    u32 local_addr = 0;
    if (connect(fd, (const sockaddr*)&dst, sizeof(dst)) == 0) {
        sockaddr_in local = {};
        socklen_t len = sizeof(local);
        if (getsockname(fd, (sockaddr*)&local, &len) == 0 &&
            local.sin_family == AF_INET)
            local_addr = local.sin_addr.s_addr;
    }
    close(fd);
    return local_addr;
}

static bool host_adapter(HostAdapter* result) {
    struct ifaddrs* list = nullptr;
    if (getifaddrs(&list) != 0) return false;
    memset(result, 0, sizeof(*result));
    // Pass 0: prefer the default-route interface so Docker/VM bridges do not
    // shadow the host's real NIC. Pass 1: any up+running non-loopback IPv4
    // interface. Pass 2: any non-loopback IPv4 interface (containers).
    u32 preferred_ip = default_route_ipv4();
    struct ifaddrs* chosen = nullptr;
    for (int pass = (preferred_ip ? 0 : 1); pass < 3 && !chosen; pass++) {
        for (struct ifaddrs* i = list; i; i = i->ifa_next) {
            if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET ||
                (i->ifa_flags & IFF_LOOPBACK)) continue;
            if (pass == 0) {
                if (((struct sockaddr_in*)i->ifa_addr)->sin_addr.s_addr != preferred_ip)
                    continue;
            } else if (pass == 1 && (!(i->ifa_flags & IFF_UP) || !(i->ifa_flags & IFF_RUNNING))) {
                continue;
            }
            chosen = i;
            break;
        }
    }
    if (chosen) {
        strncpy(result->name, chosen->ifa_name, sizeof(result->name) - 1);
        result->address = ((struct sockaddr_in*)chosen->ifa_addr)->sin_addr.s_addr;
        result->flags = chosen->ifa_flags;
        if (chosen->ifa_netmask)
            result->mask = ((struct sockaddr_in*)chosen->ifa_netmask)->sin_addr.s_addr;
    }
    if (result->name[0]) {
        for (struct ifaddrs* i = list; i; i = i->ifa_next) {
            if (!i->ifa_addr || i->ifa_addr->sa_family != AF_PACKET ||
                strcmp(i->ifa_name, result->name)) continue;
            const struct sockaddr_ll* addr = (const struct sockaddr_ll*)i->ifa_addr;
            if (addr->sll_halen >= 6) memcpy(result->mac, addr->sll_addr, 6);
            break;
        }
    }
    freeifaddrs(list);
    return result->name[0] != 0;
}

void set_interface_name(u16* dst, usize cap, const char* src) {
    usize i = 0;
    for (; i + 1 < cap && src[i]; i++)
        dst[i] = (u16)(u8)src[i];
    dst[i] = 0;
}

u32 MEW4GAPI GetAdaptersInfo(void* info, u32* size) {
    if (!size)
        return kErrorInvalidParameter;
    HostAdapter host;
    if (!host_adapter(&host)) return 232; // ERROR_NO_DATA
    const u32 needed = (u32)sizeof(IpAdapterInfo);
    if (!info || *size < needed) {
        *size = needed;
        return kErrorBufferOverflow;
    }

    IpAdapterInfo* a = (IpAdapterInfo*)info;
    memset(a, 0, sizeof(*a));
    strncpy(a->adapter_name, host.name, sizeof(a->adapter_name) - 1);
    strncpy(a->description, host.name, sizeof(a->description) - 1);
    a->address_length = 6;
    memcpy(a->address, host.mac, sizeof(host.mac));
    a->index = kAdapterIndex;
    a->type = kIfTypeEthernet;
    a->dhcp_enabled = 0;
    inet_ntop(AF_INET, &host.address, a->ip_address_list.ip, sizeof(a->ip_address_list.ip));
    inet_ntop(AF_INET, &host.mask, a->ip_address_list.mask, sizeof(a->ip_address_list.mask));
    a->current_ip_address = (u32)(uptr)&a->ip_address_list;
    *size = needed;
    return 0; // NO_ERROR
}

u32 MEW4GAPI GetIfEntry(MibIfRow* row) {
    if (!row)
        return kErrorInvalidParameter;
    // dwIndex is the caller's request; only the reported adapter exists.
    if (row->index != kAdapterIndex)
        return kErrorInvalidParameter;
    HostAdapter host;
    if (!host_adapter(&host)) return 232;
    memset(row, 0, sizeof(*row));
    set_interface_name(row->name, ARRAY_SIZE(row->name), host.name);
    row->index = kAdapterIndex;
    row->type = kIfTypeEthernet;
    row->mtu = kIfMtu;
    row->speed = kIfSpeed;
    row->phys_addr_len = (u32)sizeof(host.mac);
    memcpy(row->phys_addr, host.mac, sizeof(host.mac));
    row->admin_status = (host.flags & IFF_UP) ? kIfAdminStatusUp : 2;
    row->oper_status = (host.flags & IFF_UP) ? kIfOperStatusOperational : 2;
    usize len = strlen(host.name);
    memcpy(row->descr, host.name, len);
    row->descr_len = (u32)len;
    return 0; // NO_ERROR
}

// Every destination, loopback or not, leaves through the virtual adapter, so
// the best interface is always the one GetAdaptersInfo reports. Returning
// success without writing the index made the caller route over garbage.
u32 MEW4GAPI GetBestInterface(u32 dest_addr, u32* best_index) {
    (void)dest_addr;
    if (!best_index)
        return kErrorInvalidParameter;
    *best_index = kAdapterIndex;
    return 0; // NO_ERROR
}

u32 MEW4GAPI GetNumberOfInterfaces(u32* count) {
    if (!count)
        return kErrorInvalidParameter;
    *count = 1;
    return 0;
}

// Empty forwarding table: the virtual adapter is point-to-point.
u32 MEW4GAPI GetIpForwardTable(void* table, u32* size, BOOL order) {
    (void)order;
    if (!size)
        return kErrorInvalidParameter;
    const u32 needed = 4;
    if (!table || *size < needed) {
        *size = needed;
        return kErrorInsufficientBuffer;
    }
    *(u32*)table = 0;
    *size = needed;
    return 0;
}

struct MibIpAddrRow {
    u32 addr;
    u32 index;
    u32 mask;
    u32 bcast_addr;
    u32 reasm_size;
    u16 unused1;
    u16 type;
};

// One loopback row, matching the single adapter GetAdaptersInfo reports.
u32 MEW4GAPI GetIpAddrTable(void* table, u32* size, BOOL order) {
    (void)order;
    if (!size)
        return kErrorInvalidParameter;
    const u32 needed = 4 + (u32)sizeof(MibIpAddrRow);
    if (!table || *size < needed) {
        *size = needed;
        return kErrorInsufficientBuffer;
    }
    HostAdapter host;
    if (!host_adapter(&host)) return 232;
    u8* p = (u8*)table;
    *(u32*)p = 1;
    MibIpAddrRow* row = (MibIpAddrRow*)(p + 4);
    memset(row, 0, sizeof(*row));
    row->addr = host.address;
    row->index = kAdapterIndex;
    row->mask = host.mask;
    row->bcast_addr = 1;
    row->reasm_size = 0xffff;
    row->type = 1; // MIB_IPADDR_PRIMARY
    *size = needed;
    return 0;
}

u32 MEW4GAPI GetBestInterfaceEx(const void* dest_addr, u32* best_index) {
    (void)dest_addr;
    if (!best_index)
        return kErrorInvalidParameter;
    *best_index = kAdapterIndex;
    return 0;
}

struct MibIpForwardRow {
    u32 dest;
    u32 mask;
    u32 policy;
    u32 next_hop;
    u32 if_index;
    u32 type;
    u32 proto;
    u32 age;
    u32 next_hop_as;
    u32 metric1;
    u32 metric2;
    u32 metric3;
    u32 metric4;
    u32 metric5;
};

u32 MEW4GAPI GetBestRoute(u32 dest_addr, u32 source_addr, void* route) {
    (void)source_addr;
    if (!route)
        return kErrorInvalidParameter;
    MibIpForwardRow* row = (MibIpForwardRow*)route;
    memset(row, 0, sizeof(*row));
    row->dest = dest_addr;
    row->mask = 0xffffffffu;
    row->if_index = kAdapterIndex;
    row->type = 3; // MIB_IPROUTE_TYPE_DIRECT
    row->proto = 3; // MIB_IPPROTO_NETMGMT
    return 0;
}

u32 MEW4GAPI NotifyAddrChange(void** handle, void* overlapped) {
    (void)overlapped;
    if (handle)
        *handle = nullptr;
    return 50; // ERROR_NOT_SUPPORTED: address changes are not reported
}

BOOL MEW4GAPI CancelIPChangeNotify(void* overlapped) {
    (void)overlapped;
    return TRUE_;
}

// The XP SP1 layout is a documented prefix of newer adapter structures. Use
// explicit 32-bit guest pointers and advertise the actual structure length.
struct AdapterAddresses32 {
    u32 length, if_index, next, name, unicast, anycast, multicast, dns;
    u32 suffix, description, friendly;
    u8 physical[8];
    u32 physical_len, flags, mtu, if_type, oper_status, ipv6_index;
    u32 zones[16], prefix;
};
struct UnicastAddress32 {
    u32 length, flags, next, sockaddr_ptr, sockaddr_len;
    u32 prefix_origin, suffix_origin, dad_state, valid, preferred, lease;
    u32 padding;
};
static_assert(sizeof(AdapterAddresses32) == 144, "guest adapter layout");
static_assert(sizeof(UnicastAddress32) == 48, "guest unicast layout");

u32 MEW4GAPI GetAdaptersAddresses(u32 family, u32 flags, void* reserved,
                                  void* addresses, u32* size) {
    if (!size || reserved || (family != 0 && family != 2 && family != 23))
        return kErrorInvalidParameter;
    // Accept every documented GAA_FLAG_* value. Flags for data this runtime
    // does not model (gateways, WINS servers, tunnels) simply leave the
    // corresponding list empty; only unknown bits are rejected.
    if (flags & ~0x0fffu) return kErrorInvalidParameter;
    if (family == 23) { *size = 0; return 232; }
    HostAdapter host;
    if (!host_adapter(&host)) { *size = 0; return 232; }
    usize name_bytes = strlen(host.name) + 1;
    usize wide_bytes = name_bytes * sizeof(u16);
    usize offset = sizeof(AdapterAddresses32);
    usize unicast_offset = offset;
    if (!(flags & 1u)) offset += sizeof(UnicastAddress32) + 16;
    usize name_offset = offset;
    offset += name_bytes;
    offset = (offset + 1) & ~(usize)1;
    usize wide_offset = offset;
    offset += wide_bytes;
    offset = (offset + 1) & ~(usize)1;
    usize suffix_offset = offset;
    offset += sizeof(u16); // empty DNS suffix
    const u32 needed = (u32)offset;
    if (!addresses || *size < needed) {
        *size = needed;
        return kErrorBufferOverflow;
    }
    memset(addresses, 0, needed);
    u8* base = (u8*)addresses;
    AdapterAddresses32* a = (AdapterAddresses32*)base;
    a->length = sizeof(*a);
    a->if_index = kAdapterIndex;
    a->name = (u32)(uptr)(base + name_offset);
    a->description = (u32)(uptr)(base + wide_offset);
    a->friendly = (flags & 0x20u) ? 0 : a->description;
    a->suffix = (u32)(uptr)(base + suffix_offset);
    *(u16*)(base + suffix_offset) = 0;
    memcpy(base + name_offset, host.name, name_bytes);
    set_interface_name((u16*)(base + wide_offset), name_bytes, host.name);
    memcpy(a->physical, host.mac, sizeof(host.mac));
    a->physical_len = sizeof(host.mac);
    a->flags = 0x80; // IP_ADAPTER_IPV4_ENABLED
    a->mtu = kIfMtu;
    a->if_type = kIfTypeEthernet;
    a->oper_status = (host.flags & IFF_UP) ? 1 : 2; // IfOperStatusUp/Down
    if (!(flags & 1u)) {
        UnicastAddress32* u = (UnicastAddress32*)(base + unicast_offset);
        a->unicast = (u32)(uptr)u;
        u->length = sizeof(*u);
        u->sockaddr_ptr = (u32)(uptr)(base + unicast_offset + sizeof(*u));
        u->sockaddr_len = 16;
        u->dad_state = 4; // IpDadStatePreferred
        u->valid = u->preferred = u->lease = 0xffffffffu;
        // OnLinkPrefixLength is the final byte of the XP/LH unicast layout.
        ((u8*)u)[44] = (u8)__builtin_popcount(host.mask);
        u8* sa = (u8*)(uptr)u->sockaddr_ptr;
        *(u16*)sa = 2; // Windows AF_INET
        memcpy(sa + 4, &host.address, sizeof(host.address));
    }
    *size = needed;
    return 0;
}

static mew4g_mutex_t g_icmp_lock = MEW4G_MUTEX_INITIALIZER;

void* MEW4GAPI IcmpCreateFile(void) {
    int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_ICMP);
    if (fd < 0) {
        teb_set_last_error(ERROR_ACCESS_DENIED);
        return (void*)(uptr)0xffffffffu;
    }
    int* handle = (int*)malloc(sizeof(*handle));
    if (!handle) {
        close(fd);
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return (void*)(uptr)0xffffffffu;
    }
    *handle = fd;
    u32 id = handle_alloc(HANDLE_ICMP, handle);
    if (!id) {
        close(fd);
        free(handle);
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return (void*)(uptr)0xffffffffu;
    }
    return (void*)(uptr)id;
}

BOOL MEW4GAPI IcmpCloseHandle(void* handle) {
    void* object = nullptr;
    mew4g_mutex_lock(&g_icmp_lock);
    bool ok = handle_close((u32)(uptr)handle, &object, nullptr, HANDLE_NONE, false, HANDLE_ICMP);
    mew4g_mutex_unlock(&g_icmp_lock);
    if (!ok) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    int* fd = (int*)object;
    close(*fd);
    free(fd);
    return TRUE_;
}

u32 MEW4GAPI IcmpSendEcho(void* handle, u32 address, const void* request,
                          u16 request_size, const void* options, void* reply,
                          u32 reply_size, u32 timeout) {
    constexpr u32 kIcmpEchoReplySize = 28;
    mew4g_mutex_lock(&g_icmp_lock);
    int* stored = (int*)handle_get((u32)(uptr)handle, HANDLE_ICMP);
    bool valid_handle = stored != nullptr;
    // Each request needs an independent receive queue; dup() would share the
    // original socket and concurrent callers could consume each other's echo.
    int fd = valid_handle ? socket(AF_INET, SOCK_DGRAM, IPPROTO_ICMP) : -1;
    mew4g_mutex_unlock(&g_icmp_lock);
    if (fd < 0) {
        teb_set_last_error(valid_handle ? ERROR_ACCESS_DENIED : ERROR_INVALID_HANDLE);
        return 0;
    }
    if (!reply || (request_size && !request)) {
        close(fd);
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    if (reply_size < kIcmpEchoReplySize + (u32)request_size) {
        close(fd);
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER);
        return 0;
    }
    // Accept default IP_OPTION_INFORMATION (OptionsSize == 0); only reject
    // raw IP header options that require IP_OPTIONS.
    if (options) {
        const u8* opt = (const u8*)options;
        u8 ttl = opt[0];
        u8 opt_size = opt[3];
        if (opt_size != 0) {
            close(fd);
            teb_set_last_error(50); // ERROR_NOT_SUPPORTED
            return 0;
        }
        if (ttl > 0) {
            int ittl = ttl;
            (void)setsockopt(fd, IPPROTO_IP, IP_TTL, &ittl, sizeof(ittl));
        }
    }
    usize packet_size = 8u + request_size;
    u8* packet = (u8*)calloc(1, packet_size);
    if (!packet) {
        close(fd);
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return 0;
    }
    packet[0] = 8; // ICMP_ECHO; Linux ping sockets fill identifier/checksum.
    packet[7] = 1;
    if (request_size) memcpy(packet + 8, request, request_size);
    sockaddr_in dest = {};
    dest.sin_family = AF_INET;
    dest.sin_addr.s_addr = address;
    u64 start = time_monotonic_ns();
    ssize_t sent = sendto(fd, packet, packet_size, 0, (sockaddr*)&dest, sizeof(dest));
    if (sent != (ssize_t)packet_size) {
        close(fd);
        free(packet);
        teb_set_last_error(11010); // IP_REQ_TIMED_OUT (no successful echo)
        return 0;
    }
    pollfd pfd = {fd, POLLIN, 0};
    sockaddr_in source = {};
    ssize_t received = -1;
    u64 deadline = start + (u64)timeout * 1000000ull;
    bool first = true;
    for (;;) {
        u64 now = time_monotonic_ns();
        if (!first && now >= deadline)
            break;
        first = false;
        u64 rem_ms = now < deadline ? (deadline - now + 999999ull) / 1000000ull : 0;
        int wait_ms = rem_ms > 0x7fffffffu ? 0x7fffffff : (int)rem_ms;
        int ready = poll(&pfd, 1, wait_ms);
        if (ready < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (ready == 0)
            break;
        socklen_t source_len = sizeof(source);
        ssize_t got = recvfrom(fd, packet, packet_size, 0,
                               (sockaddr*)&source, &source_len);
        if (got >= 8 && packet[0] == 0 && source.sin_addr.s_addr == address) {
            received = got;
            break;
        }
    }
    close(fd);
    if (received < 8) {
        free(packet);
        teb_set_last_error(11010); // IP_REQ_TIMED_OUT
        return 0;
    }
    u32 data_size = (u32)received - 8;
    memset(reply, 0, kIcmpEchoReplySize);
    u32* r = (u32*)reply;
    r[0] = source.sin_addr.s_addr;
    r[1] = 0; // IP_SUCCESS
    r[2] = (u32)((time_monotonic_ns() - start) / 1000000ull);
    ((u16*)reply)[6] = (u16)data_size;
    r[4] = (u32)(uptr)((u8*)reply + kIcmpEchoReplySize);
    if (data_size) memcpy((u8*)reply + kIcmpEchoReplySize, packet + 8, data_size);
    free(packet);
    return 1;
}

u32 MEW4GAPI mew4g_if_nametoindex(const char* name) {
    if (!name || !*name)
        return 0;
    return (u32)::if_nametoindex(name);
}

} // namespace

static const ModuleExport g_iphlpapi_exports[] = {
    {"GetAdaptersInfo", 0, (void*)&GetAdaptersInfo, nullptr},
    {"GetIfEntry", 0, (void*)&GetIfEntry, nullptr},
    {"GetBestInterface", 0, (void*)&GetBestInterface, nullptr},
    {"GetAdaptersAddresses", 0, (void*)&GetAdaptersAddresses, nullptr},
    {"GetNumberOfInterfaces", 0, (void*)&GetNumberOfInterfaces, nullptr},
    {"GetIpForwardTable", 0, (void*)&GetIpForwardTable, nullptr},
    {"GetIpAddrTable", 0, (void*)&GetIpAddrTable, nullptr},
    {"GetBestInterfaceEx", 0, (void*)&GetBestInterfaceEx, nullptr},
    {"GetBestRoute", 0, (void*)&GetBestRoute, nullptr},
    {"NotifyAddrChange", 0, (void*)&NotifyAddrChange, nullptr},
    {"CancelIPChangeNotify", 0, (void*)&CancelIPChangeNotify, nullptr},
    {"IcmpCreateFile", 0, (void*)&IcmpCreateFile, nullptr},
    {"IcmpCloseHandle", 0, (void*)&IcmpCloseHandle, nullptr},
    {"IcmpSendEcho", 0, (void*)&IcmpSendEcho, nullptr},
    {"if_nametoindex", 0, (void*)&mew4g_if_nametoindex, nullptr},
};

void iphlpapi_init(void) {
    Module* m = module_find("iphlpapi.dll");
    if (!m)
        return;
    u32 installed = 0;
    for (u32 i = 0; i < ARRAY_SIZE(g_iphlpapi_exports); i++) {
        if (module_set_export_fn(m, g_iphlpapi_exports[i].name,
                                 g_iphlpapi_exports[i].fn))
            installed++;
        else if (module_add_export(m, g_iphlpapi_exports[i].name,
                                   g_iphlpapi_exports[i].fn))
            installed++;
    }
    LOG_DEBUG("iphlpapi: installed %u adapter exports", installed);
}
